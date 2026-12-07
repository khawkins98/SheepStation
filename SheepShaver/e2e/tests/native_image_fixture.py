"""Bound native commands and recover mounts created by the offline image tests."""

import json
import os
import plistlib
import signal
import subprocess
import sys
import time
from contextlib import contextmanager, suppress
from pathlib import Path

NATIVE = Path(__file__).resolve().parents[2] / "tools" / "native-hfsplus.py"
HDIUTIL = ("/usr/bin/hdiutil",)
BUSY_RETRY_DELAYS = (0.25, 0.5, 1, 2, 4)
BUSY_RETRY_BUDGET = 10


def run_group(argv, *, timeout):
    child = subprocess.Popen(
        argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, start_new_session=True,
    )
    try:
        stdout, stderr = child.communicate(timeout=timeout)
    except BaseException:
        # hdiutil and ditto inherit this session's group. Signal it before reaping
        # the leader so killing a Python wrapper cannot leave its native child running.
        with suppress(ProcessLookupError):
            os.killpg(child.pid, signal.SIGKILL)
        child.wait(timeout=5)
        raise
    finally:
        child.stdout.close()
        child.stderr.close()
    return subprocess.CompletedProcess(argv, child.returncode, stdout, stderr)


def _read_receipt(image, state, volume):
    if state.is_symlink() or image.is_symlink() or not image.is_file() or volume.is_symlink():
        raise RuntimeError(f"refusing mount recovery from mismatched receipt {state}")
    record = json.loads(state.read_text())
    if (record.get("image") != str(image.resolve())
            or record.get("mountpoint") != str(volume.resolve())):
        raise RuntimeError(f"refusing mount recovery from mismatched receipt {state}")
    return record


def _owns_mount(image_path, mountpoint, state, *, timeout):
    listing = run_group([*HDIUTIL, "info", "-plist"], timeout=timeout)
    listing.check_returncode()
    image_count = 0
    mount_owners = []
    for attached in plistlib.loads(listing.stdout.encode())["images"]:
        paths = attached.get("image-path", ())
        if isinstance(paths, str):
            paths = [paths]
        owns_image = any(Path(path).resolve() == image_path for path in paths)
        image_count += owns_image
        mounts = [Path(entity["mount-point"]).resolve() for entity in attached["system-entities"]
                  if entity.get("mount-point")]
        mount_owners.extend(owns_image and mounts == [mountpoint]
                            for mount in mounts if mount == mountpoint)
    if image_count == 1 and mount_owners == [True]:
        return True
    if mount_owners or image_count > 1:
        raise RuntimeError(f"ambiguous native mount for {image_path}; preserving {state}")
    return False


def recover_mount(image: Path, state: Path, *, timeout=30):
    if not state.exists() and not state.is_symlink():
        return
    volume = state.parent / "volume"
    receipt = _read_receipt(image, state, volume)
    image_path, mountpoint = Path(receipt["image"]), Path(receipt["mountpoint"])

    def confirm_receipt():
        if _read_receipt(image, state, volume) != receipt:
            raise RuntimeError(f"mount receipt changed; preserving {state}")

    # DiskImages may publish an interrupted attach after the client exits.
    for attempt in range(5):
        if attempt:
            time.sleep(0.25)
        confirm_receipt()
        if _owns_mount(image_path, mountpoint, state, timeout=5):
            break
    else:
        raise RuntimeError(f"mount recovery could not confirm a private mountpoint for {image}; preserving {state}")

    # A foreign process can briefly hold the fixture device. Retry only ordinary
    # detach, re-prove the private mount, and never dispatch a recycled device ID.
    command = [*HDIUTIL, "detach", str(mountpoint)]
    confirm_receipt()
    result = run_group(command, timeout=timeout)
    deadline = time.monotonic() + BUSY_RETRY_BUDGET
    for delay in BUSY_RETRY_DELAYS:
        if result.returncode == 0 or "Resource busy" not in result.stderr:
            break
        if time.monotonic() + delay >= deadline:
            break
        time.sleep(delay)
        confirm_receipt()
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            break
        try:
            if not _owns_mount(image_path, mountpoint, state, timeout=min(5, remaining)):
                raise RuntimeError(f"private mount disappeared during busy detach; preserving {state}")
            confirm_receipt()
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            result = run_group(command, timeout=min(timeout, remaining))
        except subprocess.TimeoutExpired as exc:
            # The initial command's timeout can request ownership recovery.
            # Expiry inside busy retry must not start a fresh recovery budget.
            raise RuntimeError(f"busy detach recovery timed out; preserving {state}") from exc
    result.check_returncode()
    confirm_receipt()
    state.unlink()


@contextmanager
def mounted_image(image: Path, state: Path, *, timeout=60):
    if state.exists():
        raise RuntimeError(f"mount receipt already exists at {state}")
    try:
        run_group(
            [sys.executable, str(NATIVE), "attach", "--image", str(image), "--state", str(state)],
            timeout=timeout,
        ).check_returncode()
    except BaseException:
        recover_mount(image, state)
        raise
    try:
        yield state.parent / "volume"
    finally:
        try:
            recover_mount(image, state, timeout=timeout)
        except subprocess.TimeoutExpired:
            recover_mount(image, state)
            raise


def run_staging(argv, cache: Path, *, timeout):
    # A cold stage can wait for the native build lock, then create and copy a
    # volume. A killed build may leave a receipt beside its private partial image.
    try:
        return run_group(argv, timeout=timeout)
    finally:
        for state in cache.glob("..*.partial.native-mount.json"):
            image = state.with_name(state.name[1:].removesuffix(".native-mount.json"))
            recover_mount(image, state)
