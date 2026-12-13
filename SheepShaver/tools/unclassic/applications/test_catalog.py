"""Catalogue lifecycle on synthetic ELF headers. No binary is executed."""

import hashlib
import json
import os
import stat
import subprocess
import sys
import tempfile
import threading
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from unittest import mock

import catalog


def digest(data):
    return hashlib.sha256(data).hexdigest()


def header(name):
    return (
        b"\x7fELF\x02\x01\x01" + bytes(9) + b"\x02\0\xb7\0" + bytes(44) + name.encode()
    )


class EditorCatalog(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(dir=Path(__file__).parent)
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.active = self.root / ".uc-editor-catalog" / "active.json"
        self.artifacts = []
        for v in (1, 2):
            path = self.root / f"editor v{v}"
            data = header(str(v))
            path.write_bytes(data)
            self.artifacts.append((v, path, digest(data)))
        self.v1, self.v2 = self.artifacts

    def test_lifecycle_and_relaunch(self):
        self.assertIsNone(catalog.current(self.root))
        doc = self.root / "report"
        doc.write_bytes(b"important")
        first = catalog.install(self.root, *self.v1)
        self.assertRegex(first["token"], r"^[A-F0-9]{16}$")
        self.assertTrue(first["visible"])
        self.assertEqual(first, catalog.install(self.root, *self.v1))
        hidden = catalog.visible(self.root, False)
        self.assertFalse(hidden["visible"])
        self.assertEqual(hidden, catalog.resolve(self.root, first["token"]))
        second = catalog.install(self.root, *self.v2)
        self.assertEqual(second["token"], first["token"])
        self.assertFalse(second["visible"])
        self.assertFalse(Path(first["binary"]).exists())
        self.assertEqual(Path(second["binary"]).read_bytes(), self.v2[1].read_bytes())
        self.assertTrue(catalog.visible(self.root, True)["visible"])
        catalog.uninstall(self.root)
        catalog.uninstall(self.root)
        self.assertIsNone(catalog.current(self.root))
        self.assertFalse(Path(second["binary"]).exists())
        with self.assertRaises(ValueError):
            catalog.resolve(self.root, first["token"])
        new = catalog.install(self.root, *self.v1)
        self.assertNotEqual(new["token"], first["token"])
        with self.assertRaises(ValueError):
            catalog.resolve(self.root, first["token"])
        self.assertEqual(doc.read_bytes(), b"important")

    def test_bad_args_never_publish(self):
        for v, path, pin in [
            (True, *self.v1[1:]),
            (3, *self.v1[1:]),
            (1, self.v1[1], self.v2[2]),
            (1, self.v1[1], ".."),
        ]:
            with self.subTest(v=v, pin=pin), self.assertRaises(ValueError):
                catalog.install(self.root, v, path, pin)
        path = self.root / "host"
        path.write_bytes(b"bad")
        with self.assertRaises(ValueError):
            catalog.install(self.root, 1, path, digest(b"bad"))
        with self.assertRaises(ValueError):
            catalog.visible(self.root, True)
        self.assertFalse(self.active.exists())

    def test_pins_and_version(self):
        first = catalog.install(self.root, *self.v1)
        self.assertTrue(Path(first["binary"]).is_absolute())
        self.assertEqual(os.stat(first["binary"]).st_mode & 0o777, 0o500)
        for args in [(1, *self.v2[1:]), (2, *self.v1[1:])]:
            with self.assertRaises(ValueError):
                catalog.install(self.root, *args)
            self.assertEqual(first, catalog.current(self.root))
        new = catalog.install(self.root, *self.v2)
        with self.assertRaises(ValueError):
            catalog.install(self.root, *self.v1)
        self.assertEqual(catalog.current(self.root), new)

    def test_tamper_detected(self):
        r = catalog.install(self.root, *self.v1)
        path = Path(r["binary"])
        path.chmod(0o600)
        path.write_bytes(header("other"))
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            catalog.resolve(self.root, r["token"])
        with self.assertRaises(ValueError):
            catalog.visible(self.root, False)
        self.assertEqual(catalog.install(self.root, *self.v1), r)
        path.unlink()
        path.symlink_to(self.v1[1])
        with self.assertRaises(OSError):
            catalog.resolve(self.root, r["token"])
        catalog.uninstall(self.root)
        self.assertTrue(self.v1[1].exists())

    def test_invalid_selector_and_manifest(self):
        r = catalog.install(self.root, *self.v1)
        for token in ("", "A" * 15, "A" * 17, "../source", 1, "G" * 16, None):
            with self.assertRaises(ValueError):
                catalog.resolve(self.root, token)
        with self.assertRaises(ValueError):
            catalog.visible(self.root, 1)
        orig = json.loads(self.active.read_text())
        for change in (
            {"version": True},
            {"token": "../outside"},
            {"binary": str(self.v1[1])},
            {"visible": 1},
            {"digest": "../" + "0" * 61},
        ):
            state = dict(orig, release=dict(orig["release"], **change))
            self.active.write_text(json.dumps(state))
            with self.assertRaises(ValueError):
                catalog.resolve(self.root, r["token"])
        self.active.write_text(json.dumps(dict(orig, app="other")))
        with self.assertRaises(ValueError):
            catalog.uninstall(self.root)
        self.assertTrue(self.v1[1].exists())

    def test_interrupted_promotion(self):
        first = catalog.install(self.root, *self.v1)
        replace = os.replace

        def fail_pointer(src, dst):
            if dst == self.active:
                raise OSError("injected full disk")
            replace(src, dst)

        with mock.patch.object(catalog.os, "replace", fail_pointer):
            with self.assertRaisesRegex(OSError, "injected"):
                catalog.install(self.root, *self.v2)
            with self.assertRaises(OSError):
                catalog.uninstall(self.root)
        self.assertEqual(catalog.resolve(self.root, first["token"]), first)
        self.assertEqual(catalog.install(self.root, *self.v2)["version"], 2)

    def test_post_publication_sync_failure(self):
        old = catalog.install(self.root, *self.v1)
        sync = os.fsync

        def fail_pointer_dir(fd):
            if stat.S_ISDIR(os.fstat(fd).st_mode):
                raise OSError("injected sync failure")
            return sync(fd)

        # Revocation only writes the pointer. The directory sync runs
        # after rename, so failure must not imply the old token is usable.
        with mock.patch.object(catalog.os, "fsync", fail_pointer_dir):
            with self.assertRaises(catalog.PublishedError):
                catalog.uninstall(self.root)
        self.assertIsNone(catalog.current(self.root))
        with self.assertRaises(ValueError):
            catalog.resolve(self.root, old["token"])

    def test_pin_and_write_are_serialized(self):
        started = threading.Event()
        first = catalog.install(self.root, *self.v1)

        def upgrade():
            started.set()
            return catalog.install(self.root, *self.v2)

        with ThreadPoolExecutor(1) as pool:
            with catalog.pin(self.root, first["token"]) as pinned:
                updated = pool.submit(upgrade)
                self.assertTrue(started.wait(1))
                with self.assertRaises(TimeoutError):
                    updated.result(timeout=0.1)
                self.assertTrue(Path(pinned["binary"]).is_file())
            self.assertEqual(updated.result(timeout=3)["version"], 2)

    def test_cli_fresh_process(self):
        def run(*args, expected=0):
            p = subprocess.run(
                [sys.executable, catalog.__file__, self.root, *map(str, args)],
                text=True,
                capture_output=True,
                timeout=5,
            )
            self.assertEqual(p.returncode, expected, p.stderr)
            return json.loads(p.stdout) if not expected else None

        first = run("install", *self.v1)
        self.assertEqual(run("current"), first)
        run("hide")
        self.assertFalse(run("resolve", first["token"])["visible"])
        run("show")
        self.assertTrue(run("install", *self.v2)["visible"])
        run("uninstall")
        self.assertIsNone(run("current"))
        run("resolve", first["token"], expected=2)


if __name__ == "__main__":
    unittest.main()
