"""A synthetic SheepStation-Apps bundle, its lock, and a launcher directory holding it.

Not a test module. The programs are MacBinary shells, so nothing here needs a compiler.
"""
import binascii
import json
import shutil
import sys
from pathlib import Path
from unittest import mock

TOOLS = Path(__file__).resolve().parents[1]
if str(TOOLS / "core") not in sys.path:
    sys.path.insert(0, str(TOOLS / "core"))
import guest_apps  # noqa: E402

TOOLCHAIN = "sheepstation-retro68:" + "ab" * 20
NOTICE = ("SheepStation-Apps programs, built with Retro68 " + "ab" * 20 + ".\nlibretrocrt and "
          "libgcc: GCC Runtime Library Exception. newlib.\n").encode()


def macbinary(program, resource=bytes(256), data=b""):
    name = program.encode("ascii")
    head = bytearray(128)
    head[1] = len(name)
    head[2:2 + len(name)] = name
    head[65:73] = b"APPLNSGT"
    head[83:87], head[87:91] = len(data).to_bytes(4, "big"), len(resource).to_bytes(4, "big")
    head[122] = head[123] = 129
    head[124:126] = binascii.crc_hqx(head[:124], 0).to_bytes(2, "big")
    return b"".join([bytes(head), data, bytes(-len(data) % 128),
                     resource, bytes(-len(resource) % 128)])


def write_manifest(root, manifest):
    manifest["content_sha256"] = guest_apps.content_sha256(manifest)
    (root / "bundle.json").write_text(json.dumps(manifest))


def make_bundle(root, **program_args):
    """Write a valid bundle for every program in guest_apps.APPS and return its manifest."""
    (root / "icons").mkdir(parents=True)
    artifacts, files = {}, {"NOTICE.txt": guest_apps.sha(NOTICE)}
    (root / "NOTICE.txt").write_bytes(NOTICE)
    for key, (program, icon) in guest_apps.APPS.items():
        raw = macbinary(program, **program_args)
        size = int.from_bytes(raw[83:87], "big")
        start, rsize = 128 + (size + 127) // 128 * 128, int.from_bytes(raw[87:91], "big")
        (root / f"{program}.bin").write_bytes(raw)
        artifacts[key] = {
            "file": f"{program}.bin", "type": "APPL", "creator": "NSGT",
            "data_sha256": guest_apps.sha(raw[128:128 + size]),
            "resource_sha256": guest_apps.sha(raw[start:start + rsize]),
            "file_sha256": guest_apps.sha(raw)}
        art = f"resource 'ics#' (-16455) {{ /* {icon} */ }};\n".encode()
        (root / f"icons/{icon}_icon.r").write_bytes(art)
        files[f"icons/{icon}_icon.r"] = guest_apps.sha(art)
    headers = guest_apps.local_headers()
    manifest = {"schema": guest_apps.SCHEMA, "version": 1, "toolchain": TOOLCHAIN,
                "shared_headers": headers, "artifacts": artifacts, "files": files,
                "provenance": {"repository": "https://github.com/example/apps",
                               "commit": "1" * 40, "dirty": False}}
    write_manifest(root, manifest)
    return manifest


def write_lock(path, manifest):
    path.write_text(json.dumps({
        "schema": guest_apps.LOCK_SCHEMA, "version": manifest["version"],
        "content_sha256": manifest["content_sha256"],
        "shared_headers": manifest["shared_headers"],
        "repository": "https://github.com/example/apps", "commit": "2" * 40}))


def pin_launcher_dir(test, launcher_dir, lock):
    """Add the bundle and its programs to launcher_dir, and pin it for the rest of the test."""
    manifest = make_bundle(launcher_dir / guest_apps.STAGED)
    write_lock(lock, manifest)
    for program, _ in guest_apps.APPS.values():
        shutil.copyfile(launcher_dir / guest_apps.STAGED / f"{program}.bin",
                        launcher_dir / f"{program}.bin")
    patch = mock.patch.object(guest_apps, "LOCK", lock)
    patch.start()
    test.addCleanup(patch.stop)
    return manifest
