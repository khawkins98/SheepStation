#!/usr/bin/env python3
"""Unit tests for SheepShaver/tools/unclassic/package-runtime.py."""

import importlib.util
import io
import json
import tarfile
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

MODULE_PATH = Path(__file__).resolve().parent / "package-runtime.py"
SPEC = importlib.util.spec_from_file_location("package_runtime", MODULE_PATH)
assert SPEC and SPEC.loader
package_runtime = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(package_runtime)


def _make_sample_kit(root: Path) -> Path:
    kit = root / "kit"
    (kit / "debian").mkdir(parents=True)
    (kit / "qemu" / "bin").mkdir(parents=True)
    (kit / "krun" / "lib").mkdir(parents=True)
    for rel, content, mode in [
        ("uc-supervisor", b"#!/bin/sh\necho sup\n", 0o755),
        ("uc-egress", b"#!/bin/sh\necho egress\n", 0o755),
        ("uc-krun", b"#!/bin/sh\necho krun\n", 0o755),
        ("UnClassic.dsk", b"HFSPLUSDSK", 0o644),
        ("LICENSE", b"GPLv2\n", 0o644),
        ("debian/appliance.qcow2", b"QCOW2DATA", 0o644),
        ("debian/vmlinuz", b"VMLINUZ", 0o644),
        ("debian/initrd.img", b"INITRD", 0o644),
        ("debian/vmlinuz-16k", b"VMLINUZ16K", 0o644),
        ("debian/initrd-16k.img", b"INITRD16K", 0o644),
        ("debian/metadata.json", b'{"distro":"debian 13"}\n', 0o644),
        ("qemu/bin/qemu-system-aarch64", b"QEMU", 0o755),
        ("krun/lib/libkrun.dylib", b"KRUNLIB", 0o755),
    ]:
        p = kit / rel
        p.write_bytes(content)
        p.chmod(mode)
    return kit


class PackageRuntimeTests(unittest.TestCase):
    def test_deterministic_tar_and_manifest_output(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            kit = _make_sample_kit(root)
            out1 = root / "out1.tar.gz"
            out2 = root / "out2.tar.gz"
            res1 = package_runtime.build_runtime_archive(kit, out1)
            res2 = package_runtime.build_runtime_archive(kit, out2)

            self.assertEqual(res1["sha256"], res2["sha256"])
            self.assertEqual(res1["bytes"], res2["bytes"])
            self.assertEqual(out1.read_bytes(), out2.read_bytes())

            with tarfile.open(out1, "r:gz") as tf:
                names = {m.name for m in tf.getmembers() if m.isfile()}
                self.assertIn("uc-supervisor", names)
                self.assertIn("UnClassic.dsk", names)
                self.assertIn("debian/metadata.json", names)
                self.assertIn("qemu/bin/qemu-system-aarch64", names)
                self.assertIn("krun/lib/libkrun.dylib", names)
                sup_info = tf.getmember("uc-supervisor")
                self.assertEqual(sup_info.mode & 0o777, 0o755)
                self.assertEqual(sup_info.mtime, 0)

            buf = io.StringIO()
            with redirect_stdout(buf):
                rc = package_runtime.main(
                    [
                        "--kit",
                        str(kit),
                        "--out",
                        str(out1),
                        "--version",
                        "0.3.0",
                        "--url",
                        "https://example.invalid/unclassic-0.3.0.tar.gz",
                        "--print-manifest",
                    ]
                )
            self.assertEqual(rc, 0)
            stanza = json.loads(buf.getvalue())
            self.assertEqual(stanza["version"], "0.3.0")
            self.assertEqual(
                stanza["targets"]["aarch64-macos"]["sha256"],
                res1["sha256"],
            )

    def test_rejects_symlinks_and_missing_required_files(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            kit = _make_sample_kit(root)
            (kit / "qemu" / "bin" / "badlink").symlink_to("/bin/sh")
            with self.assertRaises(ValueError):
                package_runtime.build_runtime_archive(kit, root / "bad.tar.gz")

            (kit / "qemu" / "bin" / "badlink").unlink()
            (kit / "debian" / "metadata.json").unlink()
            with self.assertRaises(FileNotFoundError):
                package_runtime.build_runtime_archive(kit, root / "missing.tar.gz")


if __name__ == "__main__":
    unittest.main()
