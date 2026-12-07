import fcntl
import json
import plistlib
import subprocess
import sys
import time
from types import SimpleNamespace

import pytest

import native_image_fixture as native


@pytest.mark.parametrize("operation", ["attach", "stage"])
def test_native_timeout_kills_descendant_and_recovers_exact_image(tmp_path, monkeypatch, operation):
    scratch = tmp_path.resolve()
    image = scratch / (".fixture.partial" if operation == "stage" else "fixture.img")
    image.touch()
    state = scratch / (f".{image.name}.native-mount.json" if operation == "stage"
                      else "mount.json")
    fake = scratch / "fake_native.py"
    fake.write_text(
        """import json, plistlib, subprocess, sys
from pathlib import Path

root = Path(__file__).parent
image, state = map(Path, (root / "paths").read_text().splitlines())
mount = root / "volume"
command = sys.argv[1]
if command in ("attach", "stage"):
    state.write_text(json.dumps({"image": str(image), "mountpoint": str(mount),
                                 "device": "", "phase": "attaching"}))
    child = subprocess.Popen([sys.executable, "-c",
        "import fcntl, sys, time; "
        "lock = open(sys.argv[1], 'w'); fcntl.flock(lock, fcntl.LOCK_EX); "
        "lock.write('descendant ready'); lock.flush(); time.sleep(30)",
        str(root / "leaf.lock")])
    sys.exit(child.wait())
if command == "info":
    def attached(path, device, at):
        return {"image-path": path, "system-entities": [
            {"dev-entry": device}, {"dev-entry": device + "s1", "mount-point": str(at)},
        ]}
    probe = root / "probed"
    images = [attached([str(root / "neighbor.img")], "/dev/disk41", root / "neighbor-volume")]
    if probe.exists():
        images.append(attached(str(image), "/dev/disk42", mount))
    probe.touch()
    sys.stdout.buffer.write(plistlib.dumps({"images": images}))
if command == "detach":
    assert sys.argv[2:] == [str(mount)]
    (root / "detached").write_text(sys.argv[2])
""",
        encoding="utf-8",
    )
    (scratch / "paths").write_text(f"{image}\n{state}\n")
    monkeypatch.setattr(native, "NATIVE", fake)
    monkeypatch.setattr(native, "HDIUTIL", (sys.executable, str(fake)))

    start = time.monotonic()
    with pytest.raises(subprocess.TimeoutExpired):
        if operation == "stage":
            native.run_staging([sys.executable, str(fake), "stage"], scratch, timeout=1)
        else:
            with native.mounted_image(image, state, timeout=1):
                pytest.fail("the interrupted attach yielded a volume")

    # The leaf held an independent lock, so the launch marker and the released
    # lock together distinguish group cleanup from merely reaping the wrapper.
    with (scratch / "leaf.lock").open() as leaf:
        assert leaf.read() == "descendant ready"
        fcntl.flock(leaf, fcntl.LOCK_EX | fcntl.LOCK_NB)
    assert (scratch / "detached").read_text() == str(scratch / "volume")
    assert not state.exists()
    assert image.exists()
    assert time.monotonic() - start < 10


def test_native_recovery_rejects_receipt_for_another_image(tmp_path):
    image = tmp_path / "fixture.img"
    image.touch()
    state = tmp_path / "mount.json"
    state.write_text(json.dumps({
        "image": str((tmp_path / "another.img").resolve()),
        "mountpoint": str((tmp_path / "volume").resolve()),
    }))
    with pytest.raises(RuntimeError, match="mismatched receipt"):
        native.recover_mount(image, state)
    assert state.exists()


def _attachment(image, mountpoint, device="/dev/disk42"):
    entities = [{"dev-entry": device}]
    if mountpoint is not None:
        entities.append({"dev-entry": f"{device}s1", "mount-point": str(mountpoint)})
    return {"image-path": str(image), "system-entities": entities}


def test_native_detach_retry_cannot_target_recycled_device(tmp_path, monkeypatch):
    root = tmp_path.resolve()
    image = root / "fixture.img"
    image.touch()
    mountpoint = root / "volume"
    state = root / "mount.json"
    receipt = json.dumps({"image": str(image), "mountpoint": str(mountpoint),
                          "device": "/dev/disk42", "phase": "mounted"})
    calls = []
    neighbor_mounted = False

    def fake_run(argv, *, timeout):
        nonlocal neighbor_mounted
        if argv[0] == sys.executable and argv[2] == "attach":
            state.write_text(receipt)
            return subprocess.CompletedProcess(argv, 0, "", "")
        if argv == [*native.HDIUTIL, "info", "-plist"]:
            # Even the retry inventory sees the fixture. The device is recycled
            # after that response, while the timed-out detach finishes.
            listing = plistlib.dumps({"images": [_attachment(image, mountpoint)]}).decode()
            if calls:
                neighbor_mounted = True
            return subprocess.CompletedProcess(argv, 0, listing, "")
        calls.append(argv)
        if len(calls) == 1:
            raise subprocess.TimeoutExpired(argv, timeout)
        if argv[0] == sys.executable and argv[2] == "detach":
            # Model the old helper reading the stored numeric selector. By
            # dispatch time the number belongs to the neighbor.
            if json.loads(state.read_text())["device"] == "/dev/disk42":
                neighbor_mounted = False
                state.unlink()
                return subprocess.CompletedProcess(argv, 0, "", "")
        elif argv == [*native.HDIUTIL, "detach", "/dev/disk42"]:
            neighbor_mounted = False
            return subprocess.CompletedProcess(argv, 0, "", "")
        return subprocess.CompletedProcess(argv, 1, "", "private mountpoint is no longer mounted")

    monkeypatch.setattr(native, "run_group", fake_run)
    with pytest.raises(subprocess.CalledProcessError, match="detach") as refused:
        with native.mounted_image(image, state, timeout=1):
            pass
    expected = [*native.HDIUTIL, "detach", str(mountpoint)]
    assert calls == [expected, expected]
    assert refused.value.stderr == "private mountpoint is no longer mounted"
    assert neighbor_mounted
    assert state.read_text() == receipt
    assert image.exists()


@pytest.mark.parametrize("ownership", ["absent", "unmounted", "foreign", "duplicate"])
def test_native_recovery_keeps_receipt_when_ownership_unresolved(tmp_path, monkeypatch, ownership):
    root = tmp_path.resolve()
    image = root / "fixture.img"
    image.touch()
    mountpoint = root / "volume"
    state = root / "mount.json"
    receipt = json.dumps({"image": str(image), "mountpoint": str(mountpoint),
                          "device": "/dev/disk42", "phase": "attaching"})
    state.write_text(receipt)
    neighbor = _attachment(root / "neighbor.img", mountpoint, device="/dev/disk43")
    attachments = {
        "absent": [],
        "unmounted": [_attachment(image, None)],
        "foreign": [neighbor],
        "duplicate": [_attachment(image, mountpoint), neighbor],
    }[ownership]
    listing = plistlib.dumps({"images": attachments}).decode()

    def fake_run(argv, *, timeout):
        assert argv == [*native.HDIUTIL, "info", "-plist"]
        return subprocess.CompletedProcess(argv, 0, listing, "")

    monkeypatch.setattr(native, "run_group", fake_run)
    with pytest.raises(RuntimeError, match="preserving"):
        native.recover_mount(image, state)
    assert state.read_text() == receipt
    assert image.exists()


@pytest.mark.parametrize("outcome", [
    "released", "busy", "foreign", "reused", "other-error", "deadline", "retry-timeout",
])
def test_native_busy_detach_is_bounded_and_revalidates_private_mount(tmp_path, monkeypatch, outcome):
    root = tmp_path.resolve()
    image = root / "fixture.img"
    image.touch()
    mount = root / "volume"
    state = root / "mount.json"
    receipt = json.dumps({"image": str(image), "mountpoint": str(mount),
                          "device": "/dev/disk42", "phase": "mounted"})
    state.write_text(receipt)
    detach = [*native.HDIUTIL, "detach", str(mount)]
    info = [*native.HDIUTIL, "info", "-plist"]
    calls = []
    sleeps = []
    elapsed = 0

    def sleep(delay):
        nonlocal elapsed
        sleeps.append(delay)
        elapsed += delay

    def fake_run(argv, *, timeout):
        nonlocal elapsed
        calls.append(argv)
        if argv == info:
            attachments = [_attachment(image, mount)]
            if len(calls) > 1:
                assert timeout <= native.BUSY_RETRY_BUDGET - elapsed
                if outcome == "foreign":
                    attachments = [_attachment(root / "foreign.img", mount, "/dev/disk99")]
                if outcome == "reused":
                    attachments = [_attachment(root / "foreign.img", root / "other-volume")]
                if outcome == "deadline":
                    elapsed = native.BUSY_RETRY_BUDGET
            return subprocess.CompletedProcess(argv, 0, plistlib.dumps({"images": attachments}).decode(), "")
        assert argv == detach
        if len(calls) > 2:
            assert timeout <= native.BUSY_RETRY_BUDGET - elapsed
            if outcome == "released":
                return subprocess.CompletedProcess(argv, 0, "", "")
            if outcome == "retry-timeout":
                raise subprocess.TimeoutExpired(argv, timeout)
        error = "Permission denied" if outcome == "other-error" else "Resource busy"
        return subprocess.CompletedProcess(argv, 1, "", error)

    monkeypatch.setattr(native, "run_group", fake_run)
    monkeypatch.setattr(native, "time", SimpleNamespace(sleep=sleep, monotonic=lambda: elapsed))
    if outcome == "released":
        native.recover_mount(image, state)
        assert calls == [info, detach] * 2
        assert sleeps == [native.BUSY_RETRY_DELAYS[0]]
        assert not state.exists()
    else:
        error = RuntimeError if outcome in ("foreign", "reused", "retry-timeout") else subprocess.CalledProcessError
        with pytest.raises(error):
            native.recover_mount(image, state)
        assert state.read_text() == receipt
        expected_detaches = 1 + len(native.BUSY_RETRY_DELAYS) if outcome == "busy" else 1
        if outcome == "retry-timeout":
            expected_detaches = 2
        assert calls.count(detach) == expected_detaches
        assert calls.count(info) == expected_detaches + (outcome in ("foreign", "reused", "deadline"))
        assert elapsed <= native.BUSY_RETRY_BUDGET
    assert image.exists()
