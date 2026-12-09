#!/usr/bin/env python3
"""Create and exclusively mount NewSheep's native writable HFS+ media.

This is the single product boundary around hdiutil.  Both `sheep stage` and
SheepStation can run it directly; diagnostic/legacy HFS tooling remains separate.
"""
import argparse
import contextlib
import fcntl
import json
import os
import platform
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path


class NativeHfsError(RuntimeError):
    pass


@contextlib.contextmanager
def _native_build_lock():
    """Serialize native image construction for this macOS login session.

    `hdiutil` assigns and tears down real host devices. Two otherwise isolated
    `sheep stage` processes can overlap their private attach/copy/detach phases;
    that was measured as one process failing to detach the other's concurrent
    cold-cache build with `Resource busy`. The per-user temporary directory is
    stable across processes but does not coordinate unrelated host users.
    """
    lock_path = Path(tempfile.gettempdir()) / "newsheep-native-hfsplus-build.lock"
    lock_path.parent.mkdir(parents=True, exist_ok=True)
    with lock_path.open("a+b") as lock_file:
        fcntl.flock(lock_file.fileno(), fcntl.LOCK_EX)
        try:
            yield
        finally:
            fcntl.flock(lock_file.fileno(), fcntl.LOCK_UN)


def _darwin():
    if platform.system() != "Darwin":
        raise NativeHfsError(
            "Writable HFS+ product media requires native macOS disk-image support; "
            "nothing was created or mounted.")


def _run(argv):
    fault = os.environ.get("NS_NATIVE_HFSPLUS_FAULT", "")
    operation = Path(str(argv[0])).name if argv else ""
    if fault == "detach" and operation == "hdiutil" and "detach" in argv:
        raise NativeHfsError("injected exact-device detach failure")
    result = subprocess.run(argv, text=True, capture_output=True)
    if result.returncode:
        raise NativeHfsError(
            f"{' '.join(map(str, argv))} failed: {(result.stdout + result.stderr).strip()}")
    return result.stdout


def _write_state(state: Path, record: dict):
    if (os.environ.get("NS_NATIVE_HFSPLUS_FAULT") == "state-write"
            and record.get("phase") == "mounted"):
        raise OSError("injected mount-state write failure")
    state.parent.mkdir(parents=True, exist_ok=True)
    temporary = state.with_name(state.name + ".tmp")
    temporary.write_text(json.dumps(record, sort_keys=True))
    temporary.replace(state)


def _detach_exact_device(device: str):
    """Detach one persisted device, recovering only the measured busy case."""
    try:
        _run(["/usr/bin/hdiutil", "detach", device])
    except NativeHfsError as exc:
        # A cold-cache acceptance run measured macOS retaining our private,
        # nobrowse mount after ditto had exited. The image and device identities
        # are already durable and this process is the only writer under the
        # build lock, so a forced unmount of THIS exact device is bounded. Never
        # broaden the fallback to ambiguous identity or unrelated detach errors.
        if "Resource busy" not in str(exc):
            raise
        try:
            _run(["/usr/bin/hdiutil", "detach", "-force", device])
        except NativeHfsError as force_exc:
            if "Resource busy" not in str(force_exc):
                raise
            # The measured second-level busy case retained the exact device but
            # no longer showed a mountpoint in hdiutil. diskutil successfully
            # released that device's filesystems, after which normal detach
            # ejected it. Both commands remain pinned to the persisted identity.
            _run(["/usr/sbin/diskutil", "unmountDisk", "force", device])
            _run(["/usr/bin/hdiutil", "detach", device])


def _recover_device(record: dict):
    """Resolve one exact device from hdiutil's durable image + mountpoint identity."""
    image = str(Path(record["image"]).resolve())
    mountpoint = str(Path(record["mountpoint"]).resolve())
    raw = _run(["/usr/bin/hdiutil", "info", "-plist"])
    info = plistlib.loads(raw.encode())
    matches = []
    for attached in info.get("images", []):
        paths = [str(Path(p).resolve()) for p in attached.get("image-path", [])]
        if image not in paths:
            continue
        entities = attached.get("system-entities", [])
        mounted_here = [entity for entity in entities
                        if entity.get("mount-point")
                        and str(Path(entity["mount-point"]).resolve()) == mountpoint]
        roots = [entity.get("dev-entry", "") for entity in entities
                 if entity.get("dev-entry", "").startswith("/dev/disk")]
        # hdiutil attach reports the image's whole device first, and that is the detach
        # identity originally persisted on the normal path. The mounted partition proves
        # which image record owns the requested mountpoint; it is not substituted as identity.
        if len(mounted_here) == 1 and roots:
            matches.append(roots[0])
    if len(matches) != 1:
        raise NativeHfsError(
            f"could not resolve one exact device for image {image} at {mountpoint}; "
            "ownership is uncertain and the image must not be returned to the guest")
    return matches[0]


# `hdiutil create` failed twice on 2026-11-06 under heavy host load with the opaque
# DiskImages code below (offline `make e2e-test`, test_software_stage_cache: once for
# test_landed_volume_name_matches_the_cache_key_for_directory, once for
# test_a_cache_hit_replays_the_renames_from_its_sidecar); both passed alone and on
# rerun, and 12 concurrent creates on a load-13 host did not reproduce it. The cause
# inside DiskImages is UNMEASURED: the unified log kept no error for either run.
# A user's `sheep stage` meets the same transient, so retry here rather than in the
# tests. Deliberately narrow: only this exact code, only `create` (nothing is
# attached yet, so a retry cannot leak a device), at most CREATE_ATTEMPTS tries, and
# only after removing a partial output that this attempt itself produced. Any other
# failure, including a POSIX-message one such as "Resource busy" or "File exists",
# propagates on the first attempt exactly as before.
TRANSIENT_CREATE_ERROR = "create failed - error 0xf8da0001"
CREATE_ATTEMPTS = 3
CREATE_RETRY_DELAY_S = 1.0


def _create_with_bounded_retry(argv, generated: Path, sleep=None):
    sleep = sleep or time.sleep
    failures = []
    for attempt in range(1, CREATE_ATTEMPTS + 1):
        existed = generated.exists()
        try:
            _run(argv)
            if failures:
                print(f"native-hfsplus: hdiutil create succeeded on attempt {attempt} "
                      f"after transient {TRANSIENT_CREATE_ERROR!r}", file=sys.stderr)
            return
        except NativeHfsError as exc:
            if TRANSIENT_CREATE_ERROR not in str(exc) or attempt == CREATE_ATTEMPTS:
                if failures:
                    raise NativeHfsError(
                        f"{exc} (attempt {attempt} of {CREATE_ATTEMPTS}; earlier: "
                        f"{'; '.join(failures)})") from exc
                raise
            failures.append(f"attempt {attempt}: {TRANSIENT_CREATE_ERROR}")
            print(f"native-hfsplus: hdiutil create attempt {attempt} hit transient "
                  f"{TRANSIENT_CREATE_ERROR!r}; retrying", file=sys.stderr)
            # Remove only a file this attempt created; a pre-existing path is never ours.
            if not existed and generated.exists():
                generated.unlink()
            sleep(CREATE_RETRY_DELAY_S * attempt)


def create(image: Path, size: int, name: str):
    _darwin()
    if image.exists():
        # `sheep stage` reserves its atomic destination with mkstemp. Only that
        # zero-byte placeholder is replaceable; real media is never overwritten.
        if image.stat().st_size != 0:
            raise NativeHfsError(f"refusing to replace existing image: {image}")
        image.unlink()
    image.parent.mkdir(parents=True, exist_ok=True)
    generated = image if image.suffix == ".dmg" else image.with_name(image.name + ".dmg")
    _create_with_bounded_retry(
        ["/usr/bin/hdiutil", "create", "-size", str(size), "-fs", "HFS+",
         "-volname", name, "-layout", "SPUD", "-type", "UDIF", str(generated)],
        generated)
    if generated != image:
        generated.replace(image)
    # hdiutil labels the partition generically as "disk image" even though the
    # HFS+ volume has the requested name. Keep media.inspect/preflight useful by
    # giving the APM data entry the same bounded MacRoman identity.
    with image.open("r+b") as fp:
        fp.seek(512); first = fp.read(512)
        count = struct.unpack_from(">I", first, 4)[0]
        for index in range(1, count + 1):
            fp.seek(index * 512); entry = bytearray(fp.read(512))
            if entry[48:80].split(b"\0", 1)[0] == b"Apple_HFS":
                encoded = name.encode("mac_roman", "replace")[:31]
                entry[16:48] = encoded.ljust(32, b"\0")
                fp.seek(index * 512); fp.write(entry)
    verify(image)


def verify(image: Path):
    """Fail closed unless the complete product media contract is on disk."""
    size = image.stat().st_size
    if size < 3 * 512 or size % 512:
        raise NativeHfsError("created media is not complete 512-byte blocks")
    media_blocks = size // 512
    with image.open("rb") as fp:
        block0 = fp.read(512)
        fp.seek(512); first = fp.read(512)
        if block0[:2] != b"ER" or first[:2] != b"PM":
            raise NativeHfsError("created media lacks a DDM or Apple Partition Map")
        block_size, block_count = struct.unpack_from(">HI", block0, 2)
        if block_size != 512 or block_count != media_blocks:
            raise NativeHfsError("DDM does not describe the complete 512-byte-block media")
        count = struct.unpack_from(">I", first, 4)[0]
        if not 1 <= count <= 256:
            raise NativeHfsError(f"unsafe APM entry count: {count}")
        entries = []
        for index in range(1, count + 1):
            fp.seek(index * 512); entry = fp.read(512)
            if entry[:2] != b"PM":
                raise NativeHfsError(f"invalid APM entry {index}")
            if struct.unpack_from(">I", entry, 4)[0] != count:
                raise NativeHfsError(f"APM entry {index} disagrees about the map size")
            start, blocks = struct.unpack_from(">II", entry, 8)
            ptype = entry[48:80].split(b"\0", 1)[0]
            status = struct.unpack_from(">I", entry, 0x58)[0]
            if blocks == 0 or start >= media_blocks or blocks > media_blocks - start:
                raise NativeHfsError(f"APM entry {index} is empty or outside the media")
            entries.append((index, ptype, start, blocks, status))
        _, map_type, map_start, map_blocks, _ = entries[0]
        if map_type != b"Apple_partition_map" or map_start != 1 or map_blocks < count:
            raise NativeHfsError(
                "APM entry 1 is not an exact Apple_partition_map self-entry")
        for left, entry in enumerate(entries):
            a0, a1 = entry[2], entry[2] + entry[3]
            for other in entries[left + 1:]:
                b0, b1 = other[2], other[2] + other[3]
                if max(a0, b0) < min(a1, b1):
                    raise NativeHfsError(
                        f"APM entries {entry[0]} and {other[0]} overlap")
        hfs = [(start, blocks, status) for _, t, start, blocks, status in entries
               if t == b"Apple_HFS"]
        if len(hfs) != 1:
            raise NativeHfsError("APM must contain exactly one Apple_HFS partition")
        start, _, status = hfs[0]
        if not status & 0x20:
            raise NativeHfsError("writable product Apple_HFS partition is locked")
        fp.seek((start + 2) * 512); header = fp.read(512)
        if header[:2] == b"HX":
            raise NativeHfsError("HFSX is not an accepted product filesystem")
        if header[:2] != b"H+":
            raise NativeHfsError("Apple_HFS partition is not HFS+")
        attributes = struct.unpack_from(">I", header, 4)[0]
        if attributes & 0x00002000:
            raise NativeHfsError("journaled HFS+ is not accepted product media")


def _has_matching_attachment(record: dict) -> bool:
    """Return True if hdiutil still has this image or mountpoint attached (or check fails)."""
    try:
        raw = _run(["/usr/bin/hdiutil", "info", "-plist"])
        info = plistlib.loads(raw.encode())
    except (OSError, plistlib.InvalidFileException, NativeHfsError):
        return True
    image = record.get("image", "")
    mountpoint = record.get("mountpoint", "")
    for attached in info.get("images", []):
        paths = [str(Path(p).resolve()) for p in attached.get("image-path", [])]
        if image in paths:
            return True
        for entity in attached.get("system-entities", []):
            mp = entity.get("mount-point")
            if mp and str(Path(mp).resolve()) == mountpoint:
                return True
    return False


def attach(image: Path, state: Path):
    # Verification must precede even the durable "attaching" marker: that marker is
    # recovery authority for a real host ownership transition, not a way for malformed
    # or tampered media to enter the native mount/recovery state machine.
    verify(image)
    _darwin()
    if state.exists():
        raise NativeHfsError(f"private mount state already exists: {state}")
    mountpoint = state.parent / "volume"
    mountpoint.mkdir(parents=True, exist_ok=True)
    # Persist recovery identity BEFORE attach. If hdiutil succeeds but its human output
    # changes, a restart can still identify precisely this image + mountpoint via plist.
    record = {"version": 1, "image": str(image.resolve()),
              "mountpoint": str(mountpoint.resolve()), "device": "", "phase": "attaching"}
    _write_state(state, record)
    # Force CRawDiskImage so wrapped .dsk ATA Exchange Disks attach just like SPUD .dsks
    # (`hdiutil` only auto-detects raw extensions .img/.dmg once Apple_Driver_ATA sits ahead
    # of Apple_HFS). Keeps SPUD Work Disks and ATA Exchange Disks on one mount implementation.
    try:
        output = _run(["/usr/bin/hdiutil", "attach", "-imagekey", "diskimage-class=CRawDiskImage",
                       "-readwrite", "-nobrowse", "-noverify", "-owners", "on",
                       "-mountpoint", str(mountpoint), str(image)])
    except NativeHfsError:
        # Remove pre-attach marker when hdiutil failed cleanly without attaching anything,
        # otherwise an EAGAIN/busy failure quarantines an unmounted image indefinitely.
        if not _has_matching_attachment(record):
            state.unlink(missing_ok=True)
        raise
    device = next((word for word in output.split() if word.startswith("/dev/disk")), None)
    if os.environ.get("NS_NATIVE_HFSPLUS_FAULT") == "missing-token":
        device = None
    if not device:
        raise NativeHfsError(
            "macOS mounted the image but did not identify its device; ownership is "
            f"uncertain and the image must not be returned to the guest: {output}")
    try:
        record.update({"device": device, "phase": "mounted"})
        _write_state(state, record)
    except OSError as exc:
        # Once attach succeeds, the exact device is the only safe cleanup target.  Detach
        # before reporting the bookkeeping error so a failed state write cannot hide a
        # host-owned disk from the caller.
        try:
            _detach_exact_device(device)
        except NativeHfsError as detach_exc:
            raise NativeHfsError(
                f"could not record private mount state ({exc}); {detach_exc}; ownership "
                "is uncertain and the image must not be returned to the guest")
        state.unlink(missing_ok=True)
        raise NativeHfsError(f"could not record private mount state: {exc}")


def detach(state: Path):
    _darwin()
    if not state.exists():
        return
    record = json.loads(state.read_text())
    device = record.get("device", "")
    if not device.startswith("/dev/disk"):
        try:
            device = _recover_device(record)
        except (KeyError, OSError, ValueError, plistlib.InvalidFileException, NativeHfsError) as exc:
            raise NativeHfsError(
                f"private mount state has no safe exact device identity ({exc}); ownership "
                "is uncertain and the image must not be returned to the guest")
    try:
        _detach_exact_device(device)
    except NativeHfsError as exc:
        raise NativeHfsError(
            f"{exc}; ownership is uncertain and the image must not be returned to the guest")
    state.unlink()


def build(source: Path, image: Path, size: int, name: str):
    # The lock spans create through exact-device detach. Narrowing it to attach
    # would let another builder enter while this image was still mounted, which
    # is the measured cold-cache collision this boundary exists to prevent.
    with _native_build_lock():
        create(image, size, name)
        state = image.parent / f".{image.name}.native-mount.json"
        try:
            attach(image, state)
            mountpoint = Path(json.loads(state.read_text())["mountpoint"])
            _run(["/usr/bin/ditto", "--rsrc", "--extattr", str(source), str(mountpoint)])
            # Hide macOS's auto-created .fseventsd folder from Classic Mac OS Finder
            # (which displays leading-dot folders unless the HFS+ kIsInvisible flag is set).
            fseventsd = mountpoint / ".fseventsd"
            if fseventsd.exists():
                subprocess.run(["/usr/bin/chflags", "hidden", str(fseventsd)],
                               capture_output=True, check=False)
        except Exception as original:
            try:
                detach(state)
            except Exception as cleanup:
                raise NativeHfsError(str(cleanup))
            # An attach that succeeded without yielding an exact device cannot be safely
            # cleaned up. Preserve its backing image for recovery and propagate quarantine;
            # unlinking a live backing file would erase the only durable identity we have.
            if "ownership is uncertain" not in str(original):
                image.unlink(missing_ok=True)
            raise
        detach(state)


def main():
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="command", required=True)
    p = sub.add_parser("create")
    p.add_argument("--image", type=Path, required=True); p.add_argument("--size", type=int, required=True); p.add_argument("--name", required=True)
    p = sub.add_parser("attach")
    p.add_argument("--image", type=Path, required=True); p.add_argument("--state", type=Path, required=True)
    p = sub.add_parser("verify"); p.add_argument("--image", type=Path, required=True)
    p = sub.add_parser("detach"); p.add_argument("--state", type=Path, required=True)
    p = sub.add_parser("build")
    p.add_argument("--source", type=Path, required=True); p.add_argument("--image", type=Path, required=True); p.add_argument("--size", type=int, required=True); p.add_argument("--name", required=True)
    args = parser.parse_args()
    try:
        if args.command == "create": create(args.image, args.size, args.name)
        elif args.command == "attach": attach(args.image, args.state)
        elif args.command == "verify": verify(args.image)
        elif args.command == "detach": detach(args.state)
        else: build(args.source, args.image, args.size, args.name)
    except (NativeHfsError, OSError, ValueError) as exc:
        print(f"native-hfsplus: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
