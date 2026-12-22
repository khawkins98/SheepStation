"""Offline tests for bundled-unar resolution and fingerprinting in `sheeplib/software_stage.py`."""

import os
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

TOOLS = Path(__file__).resolve().parents[1]
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

from sheeplib import software_stage as stage  # noqa: E402


class BundledUnarResolutionTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="ss-stage-unar-"))
        self.addCleanup(lambda: __import__("shutil").rmtree(self.tmp, ignore_errors=True))
        stage._normalizer_fingerprint.cache_clear()
        self.addCleanup(stage._normalizer_fingerprint.cache_clear)

    def fake_packaged_module(
        self, *, with_unar=True, executable=True, release=True, license_marker=False,
    ):
        contents = self.tmp / "SheepStation.app" / "Contents"
        tools = contents / "Resources" / "launcher" / "SheepShaver" / "tools"
        module = tools / "sheeplib" / "software_stage.py"
        module.parent.mkdir(parents=True, exist_ok=True)
        module.write_text("# packaged copy\n")
        (tools / "core").mkdir(parents=True, exist_ok=True)
        (tools / "core/native-hfsplus.py").write_text("# packaged native helper\n")
        if release:
            emulator = contents / "MacOS" / "SheepShaver"
            emulator.parent.mkdir(parents=True, exist_ok=True)
            emulator.write_text("#!/bin/sh\nexit 0\n")
            emulator.chmod(0o755)
        if license_marker:
            (contents / "Resources" / "Licenses").mkdir(parents=True, exist_ok=True)
        unar = contents / "MacOS" / "unar"
        if with_unar:
            unar.parent.mkdir(parents=True, exist_ok=True)
            unar.write_text("#!/bin/sh\necho v1.10.8-bundled\n")
            unar.chmod(0o755 if executable else 0o644)
        return module, unar

    def fake_dev_module(self):
        module = self.tmp / "checkout" / "SheepShaver" / "tools" / "sheeplib" / "software_stage.py"
        module.parent.mkdir(parents=True, exist_ok=True)
        module.write_text("# dev checkout\n")
        return module

    def test_packaged_app_resolves_bundled_unar_first_ignoring_path(self):
        module, bundled_unar = self.fake_packaged_module(with_unar=True, executable=True)
        dev_bin = self.tmp / "homebrew-bin"
        dev_bin.mkdir()
        path_unar = dev_bin / "unar"
        path_unar.write_text("#!/bin/sh\necho v1.9.9-brew\n")
        path_unar.chmod(0o755)

        with mock.patch.object(stage, "__file__", str(module)), \
                mock.patch.dict(os.environ, {"PATH": str(dev_bin)}):
            self.assertEqual(stage._packaged_unar_path(), bundled_unar.resolve())
            self.assertEqual(stage._resolve_tool("unar"), str(bundled_unar.resolve()))
            self.assertEqual(stage._require("unar"), str(bundled_unar.resolve()))

            # Missing or non-executable bundled unar inside a packaged release .app does NOT
            # silently fall back to Homebrew on PATH; it reports the missing bundled path cleanly.
            bundled_unar.chmod(stat.S_IRUSR | stat.S_IWUSR)
            self.assertIsNone(stage._resolve_tool("unar"))
            with self.assertRaisesRegex(
                stage.StageError,
                r"required host tool not found: unar \(expected bundled helper at ",
            ):
                stage._require("unar")

    def test_release_license_marker_alone_fails_closed_when_bundled_unar_missing(self):
        module, _bundled_unar = self.fake_packaged_module(
            with_unar=False, release=False, license_marker=True,
        )
        dev_bin = self.tmp / "homebrew-bin"
        dev_bin.mkdir()
        path_unar = dev_bin / "unar"
        path_unar.write_text("#!/bin/sh\necho v1.9.9-brew\n")
        path_unar.chmod(0o755)

        with mock.patch.object(stage, "__file__", str(module)), \
                mock.patch.dict(os.environ, {"PATH": str(dev_bin)}):
            self.assertIsNone(stage._resolve_tool("unar"))
            with self.assertRaisesRegex(
                stage.StageError,
                r"required host tool not found: unar \(expected bundled helper at ",
            ):
                stage._require("unar")

    def test_dev_app_bundle_falls_back_to_path_when_not_release_packaged(self):
        module, bundled_unar = self.fake_packaged_module(with_unar=False, release=False)
        dev_bin = self.tmp / "dev-app-bin"
        dev_bin.mkdir()
        path_unar = dev_bin / "unar"
        path_unar.write_text("#!/bin/sh\necho v1.10.8-dev\n")
        path_unar.chmod(0o755)

        with mock.patch.object(stage, "__file__", str(module)):
            self.assertEqual(stage._packaged_unar_path(), bundled_unar.resolve())
            with mock.patch.dict(os.environ, {"PATH": str(dev_bin)}):
                self.assertEqual(stage._resolve_tool("unar"), str(path_unar))
                self.assertEqual(stage._require("unar"), str(path_unar))
            empty_bin = self.tmp / "empty-bin"
            empty_bin.mkdir()
            with mock.patch.dict(os.environ, {"PATH": str(empty_bin)}):
                with self.assertRaisesRegex(
                    stage.StageError,
                    r"required host tool not found: unar \(brew install unar\)",
                ):
                    stage._require("unar")

            # If a dev .app happens to carry executable MacOS/unar, prefer it over PATH.
            bundled_unar.parent.mkdir(parents=True, exist_ok=True)
            bundled_unar.write_text("#!/bin/sh\necho v1.10.8-dev-bundled\n")
            bundled_unar.chmod(0o755)
            with mock.patch.dict(os.environ, {"PATH": str(dev_bin)}):
                self.assertEqual(stage._resolve_tool("unar"), str(bundled_unar.resolve()))

    def test_dev_checkout_falls_back_to_path_and_keeps_brew_install_error_when_missing(self):
        module = self.fake_dev_module()
        dev_bin = self.tmp / "dev-bin"
        dev_bin.mkdir()
        path_unar = dev_bin / "unar"
        path_unar.write_text("#!/bin/sh\necho v1.10.8-dev\n")
        path_unar.chmod(0o755)

        with mock.patch.object(stage, "__file__", str(module)):
            self.assertIsNone(stage._packaged_unar_path())
            with mock.patch.dict(os.environ, {"PATH": str(dev_bin)}):
                self.assertEqual(stage._require("unar"), str(path_unar))
            empty_bin = self.tmp / "empty-bin"
            empty_bin.mkdir()
            with mock.patch.dict(os.environ, {"PATH": str(empty_bin)}):
                with self.assertRaisesRegex(stage.StageError,
                                            r"required host tool not found: unar \(brew install unar\)"):
                    stage._require("unar")

    def test_unpack_and_fingerprint_invoke_resolved_bundled_unar_without_path(self):
        module, bundled_unar = self.fake_packaged_module(with_unar=True, executable=True)
        archive = self.tmp / "demo.sit"
        archive.write_bytes(b"SIT!")
        into = self.tmp / "unpacked"
        into.mkdir()
        seen = []

        def fake_run(argv, **kwargs):
            seen.append(list(argv))
            if argv[1:] == ["--version"]:
                return subprocess.CompletedProcess(argv, 0, "v1.10.8-bundled\n", "")
            (into / "ReadMe").write_text("ok")
            return subprocess.CompletedProcess(argv, 0, "", "")

        # Empty PATH: only bundled unar resolution can succeed here.
        empty_bin = self.tmp / "no-path-bin"
        empty_bin.mkdir()
        with mock.patch.object(stage, "__file__", str(module)), \
                mock.patch.dict(os.environ, {"PATH": str(empty_bin)}), \
                mock.patch.object(stage.subprocess, "run", side_effect=fake_run):
            out = stage._unpack(archive, into)
            ver = stage._tool_version("unar", "--version")
            fp1 = stage._normalizer_fingerprint()

        self.assertEqual(out, into)
        self.assertEqual(ver, "unar:v1.10.8-bundled")
        self.assertEqual(seen[0], [str(bundled_unar.resolve()), "-quiet",
                                   "-output-directory", str(into), str(archive)])
        self.assertEqual(seen[1], [str(bundled_unar.resolve()), "--version"])

        # Cache fingerprint changes when bundled unar version changes.
        stage._normalizer_fingerprint.cache_clear()
        with mock.patch.object(stage, "__file__", str(module)), \
                mock.patch.dict(os.environ, {"PATH": str(empty_bin)}), \
                mock.patch.object(
                    stage.subprocess, "run",
                    side_effect=lambda argv, **k: subprocess.CompletedProcess(argv, 0, "v1.10.9\n", "")):
            fp2 = stage._normalizer_fingerprint()
        self.assertNotEqual(fp1, fp2)


if __name__ == "__main__":
    unittest.main()
