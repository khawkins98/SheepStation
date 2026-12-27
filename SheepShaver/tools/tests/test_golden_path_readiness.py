import hashlib
import os
import plistlib
import subprocess
from types import SimpleNamespace
from unittest.mock import patch
from pathlib import Path
import tempfile
import unittest

import sys as _ns_sys; from pathlib import Path as _NsPath; _ns_tools = str(_NsPath(__file__).resolve().parents[1]); _ns_tools in _ns_sys.path or _ns_sys.path.insert(0, _ns_tools)
from sheeplib import assets, golden_path, preflight, readiness


class GoldenPathReadinessTests(unittest.TestCase):
    def test_storage_uses_wizard_constants_and_explicit_work_filesystem(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source = root / "vm.rs"
            source.write_text("pub const NATIVE_SYSTEM_DISK_BYTES: u64 = 4 * 1024 * 1024 * 1024;\n"
                              "const NATIVE_SYSTEM_DISK_HEADROOM_BYTES: u64 = 256 * 1024 * 1024;\n")
            e2e = root / "repo" / "SheepShaver" / "e2e"
            e2e.mkdir(parents=True)
            work = root / "other-volume" / "run"
            work.parent.mkdir()
            required = 4 * 1024 ** 3 + 256 * 1024 ** 2
            stat = type("Stat", (), {"f_bavail": required - 1, "f_frsize": 1})()
            with patch("sheeplib.golden_path.os.statvfs", return_value=stat) as measure:
                result = golden_path.check_storage(golden_args=f"--all --work {work}",
                                                   e2e_dir=e2e, vm_source=source)
            self.assertEqual(result.status, preflight.FAIL)
            measure.assert_called_once_with(work.parent.resolve())
            self.assertIn(f"required {required} bytes", result.detail)
            self.assertIn(f"available {required - 1} bytes", result.detail)
            self.assertIn("free at least 1 more bytes", result.remedy)

    def test_media_rom_replaces_global_rom_readiness(self):
        checks = [preflight.Check(name, preflight.OK, "ready")
                  for name in golden_path.PREREQUISITES]
        checks.append(preflight.Check("rom-newworld", preflight.FAIL, "not staged"))
        self.assertEqual(golden_path.blockers(checks), [])
        checks = [c for c in checks if c.name != "media-rom"]
        checks.append(preflight.Check("media-rom", preflight.FAIL, "unsupported media"))
        self.assertIn("media-rom", [c.name for c in golden_path.blockers(checks)])

    def test_storage_accepts_exact_bound_and_uses_explicit_library(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source = root / "vm.rs"
            source.write_text("pub const NATIVE_SYSTEM_DISK_BYTES: u64 = 4 * 1024 * 1024 * 1024;\n"
                              "const NATIVE_SYSTEM_DISK_HEADROOM_BYTES: u64 = 256 * 1024 * 1024;\n")
            e2e = root / "e2e"
            e2e.mkdir()
            library = root / "volume" / "VMs"
            library.parent.mkdir()
            required = 4 * 1024 ** 3 + 256 * 1024 ** 2
            stat = type("Stat", (), {"f_bavail": required, "f_frsize": 1})()
            with patch("sheeplib.golden_path.os.statvfs", return_value=stat) as measure:
                result = golden_path.check_storage(
                    golden_args=f"--all --work /unrelated --library {library}",
                    e2e_dir=e2e, vm_source=source)
            self.assertEqual(result.status, preflight.OK)
            measure.assert_called_once_with(library.parent.resolve())

    def test_storage_skips_create_check_for_resume_stage(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            result = golden_path.check_storage(golden_args="--stage install --library /abs/VMs",
                                               e2e_dir=root, vm_source=root / "absent.rs")
            self.assertEqual(result.status, preflight.OK)
            self.assertIn("no create stage", result.detail)

    def test_storage_refuses_changed_wizard_expression(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            source = root / "vm.rs"
            source.write_text("pub const NATIVE_SYSTEM_DISK_BYTES: u64 = 1 << 32;\n"
                              "const NATIVE_SYSTEM_DISK_HEADROOM_BYTES: u64 = 256 * 1024 * 1024;\n")
            result = golden_path.check_storage(golden_args="--all", e2e_dir=root,
                                               vm_source=source)
            self.assertEqual(result.status, preflight.FAIL)
            self.assertIn("cannot read wizard capacity constant", result.detail)

    def test_same_size_wrong_installer_is_rejected_by_deep_manifest_identity(self):
        expected, wrong = b"right", b"wrong"
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            manifest = root / "assets.toml"
            manifest.write_text(
                "version = 1\n[defaults]\nmd5_max_bytes = 1\n"
                "[assets.iso-922]\nfilename = 'installer.iso'\n"
                f"size = {len(expected)}\nmd5 = '{hashlib.md5(expected).hexdigest()}'\n",
                encoding="utf-8")
            asset = root / "repo-assets" / "installer.iso"
            asset.parent.mkdir()
            asset.write_bytes(wrong)

            def resolve(name, *, deep):
                return assets.resolve_all(
                    [name], manifest_path=manifest, user_config_path=root / "user.toml",
                    repo_assets_dir=root / "repo-assets", deep=deep)[name]

            # Why (#2578): the fixture is "staged" in its own repo-assets dir, and the resolver
            # drops every staged copy of an asset named in $NS_SHEEP_ASSETS_IGNORE_STAGED. A
            # maintainer rehearsing a fresh clone with that set to iso-922 therefore made this
            # test resolve nothing and fail, although no host asset was ever read. Remove the
            # ambient variable for this call only (patch.dict restores it). The fixture
            # manifest declares no env overrides or legacy paths, so no other host state is
            # consulted. This does not test the ignore-staged behaviour itself;
            # test_sheep_assets owns that.
            results = {}
            with patch.dict(os.environ):
                os.environ.pop(assets.IGNORE_STAGED_ENV, None)
                golden_path.verify_installer_identity(results, resolve)
            # The witness that the identity check read the fixture, not some other copy.
            self.assertEqual(results["iso-922"].path, asset)
            self.assertTrue(results["iso-922"].md5_checked)
            self.assertFalse(results["iso-922"].ok)
            self.assertIn("md5 is", results["iso-922"].problems[0])

    def test_only_default_journey_inputs_block(self):
        checks = [
            preflight.Check("disk-ata-921-photoshop", preflight.FAIL),
            preflight.Check("iso-922", preflight.FAIL),
            preflight.Check("rom-oldworld", preflight.FAIL),
        ]
        self.assertEqual([c.name for c in golden_path.blockers(checks)], ["iso-922"])

    def test_build_and_degraded_frontend_or_gui_block_as_unmeasured_inputs(self):
        checks = [
            preflight.Check("configured", preflight.FAIL, scope=preflight.SCOPE_BUILD),
            preflight.Check("frontend-toolchain", preflight.WARN),
            preflight.Check("gui-session", preflight.WARN),
            preflight.Check("compile-cache", preflight.WARN, scope=preflight.SCOPE_BUILD),
            preflight.Check("rust-compile-cache", preflight.WARN, scope=preflight.SCOPE_BUILD),
        ]
        self.assertEqual([c.name for c in golden_path.blockers(checks)],
                         ["configured", "frontend-toolchain", "gui-session"])

class GoldenDesktopTests(unittest.TestCase):
    def query(self, sessions, *, returncode=0):
        with patch("sheeplib.golden_path.os.getuid", return_value=501), patch(
                "sheeplib.golden_path.subprocess.run",
                return_value=SimpleNamespace(returncode=returncode,
                    stdout=plistlib.dumps({"IOConsoleUsers": sessions}))) as query:
            result = golden_path.check_desktop()
        query.assert_called_once_with(["/usr/sbin/ioreg", "-a", "-l", "-d", "1"],
                                      capture_output=True, timeout=5)
        return result

    def session(self, *, locked=True, uid=501, console=True):
        return {"kCGSSessionUserIDKey": uid, "kCGSSessionOnConsoleKey": console,
                "CGSSessionScreenIsLocked": locked}

    def test_known_locked_current_console_blocks_only_golden(self):
        result = self.query([self.session()])
        self.assertEqual(result.status, preflight.FAIL)
        self.assertEqual(result.scope, "golden")
        self.assertIn("unlock", result.remedy)
        self.assertEqual(golden_path.blockers([result]), [result])

    def test_explicit_unlocked_flag_is_point_in_time(self):
        result = self.query([self.session(locked=False)])
        self.assertEqual(result.status, preflight.OK)
        self.assertIn("point-in-time", result.detail)
        self.assertEqual(golden_path.blockers([result]), [])

    def test_foreign_and_nonconsole_locked_sessions_do_not_block(self):
        result = self.query([self.session(uid=502), self.session(console=False),
                             self.session(locked=False)])
        self.assertEqual(result.status, preflight.OK)

    def test_unknown_absent_ambiguous_and_wrong_type_are_unmeasured(self):
        for sessions in [[], [self.session(), self.session()],
                         [{"kCGSSessionUserIDKey": 501, "kCGSSessionOnConsoleKey": True}],
                         [self.session(locked="Yes")], [self.session(locked=1)],
                         [self.session(uid=True)], [self.session(console=1)], ["bad entry"]]:
            with self.subTest(sessions=sessions):
                result = self.query(sessions)
                self.assertEqual(result.status, preflight.WARN)
                self.assertIn("UNMEASURED", result.detail)
                self.assertEqual(golden_path.blockers([result]), [])

    def test_unavailable_query_is_unmeasured_and_does_not_leak_raw_output(self):
        for failure in [FileNotFoundError("ioreg absent"), subprocess.TimeoutExpired("ioreg", 5)]:
            with self.subTest(failure=failure), patch(
                    "sheeplib.golden_path.subprocess.run", side_effect=failure):
                result = golden_path.check_desktop()
                self.assertEqual(result.status, preflight.WARN)
                self.assertEqual(golden_path.blockers([result]), [])
        self.assertEqual(self.query([], returncode=1).status, preflight.WARN)
        for payload in [b"invalid plist", plistlib.dumps([]), plistlib.dumps({})]:
            with self.subTest(payload=payload), patch(
                    "sheeplib.golden_path.subprocess.run",
                    return_value=SimpleNamespace(returncode=0, stdout=payload)):
                result = golden_path.check_desktop()
                self.assertEqual(result.status, preflight.WARN)
                self.assertEqual(golden_path.blockers([result]), [])

    def lock_state(self, sessions):
        with patch("sheeplib.golden_path.os.getuid", return_value=501), patch(
                "sheeplib.golden_path.subprocess.run",
                return_value=SimpleNamespace(returncode=0,
                    stdout=plistlib.dumps({"IOConsoleUsers": sessions}))):
            return golden_path.desktop_lock_state()

    def test_shared_lock_state_never_reads_unknown_as_unlocked(self):
        # #2501: the golden driver and the WebView spec read this, not check_desktop.
        self.assertEqual(self.lock_state([self.session()])[0], golden_path.DESKTOP_LOCKED)
        self.assertEqual(self.lock_state([self.session(locked=False)])[0],
                         golden_path.DESKTOP_UNLOCKED)
        for sessions in [[], [{"kCGSSessionUserIDKey": 501, "kCGSSessionOnConsoleKey": True}],
                         [self.session(locked=1)], [self.session(), self.session()]]:
            with self.subTest(sessions=sessions):
                self.assertEqual(self.lock_state(sessions)[0], golden_path.DESKTOP_UNKNOWN)

    def test_desktop_lock_cli_prints_one_json_verdict(self):
        import io
        import json
        from contextlib import redirect_stdout
        for state in (golden_path.DESKTOP_LOCKED, golden_path.DESKTOP_UNKNOWN):
            out = io.StringIO()
            with self.subTest(state=state), patch(
                    "sheeplib.golden_path.desktop_lock_state", return_value=(state, "why")), \
                    redirect_stdout(out):
                self.assertEqual(golden_path.main(["desktop-lock"]), 0)
            self.assertEqual(json.loads(out.getvalue()),
                             {"state": state, "detail": "why", "source": "ioreg IOConsoleUsers"})



class DoctorTestTierTests(unittest.TestCase):
    """`sheep doctor` without `--require golden` never runs golden-storage. An un-run check must
    read as unchecked, not as a failed requirement (it used to print "needs golden-storage")."""

    @classmethod
    def setUpClass(cls):
        import importlib.machinery
        import importlib.util
        tools = Path(__file__).resolve().parents[1]
        spec = importlib.util.spec_from_loader(
            "sheep_cli_tiers",
            importlib.machinery.SourceFileLoader("sheep_cli_tiers", str(tools / "core/sheep")))
        cls.sheep = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.sheep)

    def golden_line(self, checks):
        from contextlib import redirect_stdout
        from io import StringIO
        out = StringIO()
        with redirect_stdout(out):
            self.sheep.report_test_tiers(checks)
        return next(line for line in out.getvalue().splitlines() if "golden path" in line)

    def requirements(self):
        return next(reqs for tier, _, reqs in self.sheep.TEST_TIERS if tier == "golden path")

    def test_unrun_requirement_is_unchecked_not_needed(self):
        checks = [preflight.Check(name, preflight.OK) for name in self.requirements()
                  if name != "golden-storage"]
        line = self.golden_line(checks)
        self.assertNotIn("needs", line)
        self.assertIn("golden-storage not checked by this run", line)
        self.assertIn("--require golden", line)

    def test_measured_failure_still_needs(self):
        checks = [preflight.Check(name, preflight.OK) for name in self.requirements()]
        checks[-1] = preflight.Check(checks[-1].name, preflight.FAIL)
        self.assertIn(f"needs {checks[-1].name}", self.golden_line(checks))

    def test_all_measured_ok_is_ready(self):
        checks = [preflight.Check(name, preflight.OK) for name in self.requirements()]
        line = self.golden_line(checks)
        self.assertNotIn("needs", line)
        self.assertNotIn("not checked", line)

    # #2570: the advanced `variations` tier must not print FAIL on a 9.2.2-only machine.
    def variations_line(self, checks):
        from contextlib import redirect_stdout
        from io import StringIO
        out = StringIO()
        with redirect_stdout(out):
            self.sheep.report_test_tiers(checks)
        return next(line for line in out.getvalue().splitlines() if "] variations" in line)

    def oldworld(self, status, detail="optional — not found"):
        return preflight.Check("rom-oldworld", status, detail, scope=self.sheep.SCOPE_ADVANCED)

    def test_missing_advanced_asset_is_an_optional_advanced_warning(self):
        line = self.variations_line([preflight.Check("configured", preflight.OK),
                                     preflight.Check("binary", preflight.OK),
                                     self.oldworld(preflight.WARN)])
        self.assertNotIn("FAIL", line)
        self.assertIn("[warn]", line)
        self.assertIn("[advanced]", line)
        self.assertIn("optional", line)
        self.assertIn("needs rom-oldworld", line)
        self.assertIn("sheep resolve rom-oldworld", line)

    def test_hard_failure_in_variations_still_fails(self):
        # An unbuilt tree is a real problem for every tier; the advanced softening must not hide it.
        line = self.variations_line([preflight.Check("configured", preflight.OK),
                                     preflight.Check("binary", preflight.FAIL),
                                     self.oldworld(preflight.WARN)])
        self.assertIn("FAIL", line)
        self.assertIn("needs binary, rom-oldworld", line)

    def test_present_but_bad_advanced_asset_still_fails(self):
        # A FAIL on the asset itself (e.g. a checksum mismatch) is not "optional, absent".
        line = self.variations_line([preflight.Check("configured", preflight.OK),
                                     preflight.Check("binary", preflight.OK),
                                     self.oldworld(preflight.FAIL, "md5 mismatch")])
        self.assertIn("FAIL", line)

    def test_full_asset_host_is_unchanged(self):
        line = self.variations_line([preflight.Check("configured", preflight.OK),
                                     preflight.Check("binary", preflight.OK),
                                     self.oldworld(preflight.OK, "ok")])
        self.assertNotIn("FAIL", line)
        self.assertNotIn("warn", line)
        self.assertIn("[boot]", line)
        self.assertNotIn("needs", line)

    def test_golden_path_is_not_an_advanced_tier(self):
        self.assertNotIn("golden path", self.sheep.ADVANCED_TIERS)
        self.assertNotIn("smoke", self.sheep.ADVANCED_TIERS)


class GoldenReceiptSummaryTests(unittest.TestCase):
    """#2532: doctor shows the maintainer artifact path only where that artifact exists."""

    def write_receipt(self, root: Path, artifact: str, **extra) -> None:
        import json
        path = root / golden_path.RECEIPT_RELPATH
        path.parent.mkdir(parents=True, exist_ok=True)
        data = {"status": "PASS", "sha": "b370b09d16ae940fbd6b", "date": "2026-10-18",
                "artifact": artifact, "source": "manual-local", **extra}
        path.write_text(json.dumps(data), encoding="utf-8")

    def test_foreign_artifact_gives_one_line_without_the_path(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            self.write_receipt(root, "/nonexistent/maintainer/dumps/run/ (golden-path.json)")
            line, local = golden_path.receipt_summary(root)
        self.assertFalse(local)
        self.assertIn("b370b09d16ae", line)
        self.assertIn("2026-10-18", line)
        self.assertNotIn("/nonexistent", line)
        self.assertIn("tools/gates.sh golden", line)

    def test_local_artifact_keeps_the_full_report(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "dumps").mkdir()
            self.write_receipt(root, f"{root / 'dumps'}/ (golden-path.json)")
            _, local = golden_path.receipt_summary(root)
        self.assertTrue(local)

    def test_missing_or_non_pass_receipt_defers_to_the_full_report(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            self.assertIsNone(golden_path.receipt_summary(root))
            self.write_receipt(root, "/x", status="FAIL")
            self.assertIsNone(golden_path.receipt_summary(root))


class RustCompileCacheTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        import importlib.machinery
        import importlib.util
        tools = Path(__file__).resolve().parents[1]
        spec = importlib.util.spec_from_loader(
            "sheep_cli_rust_cache",
            importlib.machinery.SourceFileLoader("sheep_cli_rust_cache", str(tools / "core/sheep")))
        cls.sheep = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.sheep)

    def test_sccache_present_is_ok(self):
        with patch("sheeplib.readiness.shutil.which", return_value="/opt/homebrew/bin/sccache") as which:
            ch = readiness.check_rust_compile_cache()
        which.assert_called_once_with("sccache")
        self.assertEqual(ch.name, "rust-compile-cache")
        self.assertEqual(ch.status, preflight.OK)
        self.assertEqual(ch.scope, preflight.SCOPE_BUILD)
        self.assertFalse(ch.blocking)
        self.assertIn("/opt/homebrew/bin/sccache", ch.detail)

    def test_sccache_absent_warns_without_blocking_golden_or_non_rust_readiness(self):
        import contextlib
        import io
        with patch("sheeplib.readiness.shutil.which", return_value=None) as which:
            ch = readiness.check_rust_compile_cache()
        which.assert_called_once_with("sccache")
        self.assertEqual(ch.name, "rust-compile-cache")
        self.assertEqual(ch.status, preflight.WARN)
        self.assertEqual(ch.scope, preflight.SCOPE_BUILD)
        self.assertFalse(ch.blocking)
        self.assertIn("brew install sccache", ch.remedy)

        # Golden readiness must not block when sccache is absent.
        golden_checks = [preflight.Check(name, preflight.OK) for name in golden_path.PREREQUISITES]
        golden_checks.append(ch)
        self.assertEqual(golden_path.blockers(golden_checks), [])

        # Non-Rust boot readiness (`sheep doctor`) must still exit 0 when sccache is absent.
        ok = preflight.Check("stub", preflight.OK, "ready")
        out = io.StringIO()
        with patch("sheeplib.readiness.shutil.which", return_value=None), \
                patch.object(self.sheep.readiness_mod, "check_configured", return_value=ok), \
                patch.object(self.sheep.readiness_mod, "check_binary", return_value=[]), \
                patch.object(self.sheep.readiness_mod, "check_dylibs", return_value=[]), \
                patch.object(self.sheep.readiness_mod, "check_sheepssl", return_value=ok), \
                patch.object(self.sheep.readiness_mod, "check_compile_cache", return_value=ok), \
                patch.object(self.sheep.readiness_mod, "check_rage128ps_assets", return_value=[]), \
                patch.object(self.sheep.readiness_mod, "check_gui_session", return_value=ok), \
                patch.object(self.sheep.assets_mod, "resolve_all", return_value={}), \
                patch.object(self.sheep.rom_media_mod, "identify",
                             side_effect=self.sheep.rom_media_mod.RomMediaError("no installer")), \
                patch.object(self.sheep, "check_prefs", return_value=ok), \
                patch.object(self.sheep, "check_frontend_toolchain", return_value=ok), \
                patch.object(self.sheep.dumps_mod, "doctor_check", return_value=ok), \
                patch.object(self.sheep.readiness_e2e_mod, "all_checks", return_value=[]), \
                patch.object(self.sheep.golden_path_mod, "receipt_summary",
                             return_value=("receipt", False)), \
                contextlib.redirect_stdout(out):
            rc = self.sheep.cmd_doctor(SimpleNamespace(
                require=preflight.SCOPE_BOOT, deep=False, fix=False))
        self.assertEqual(rc, 0, out.getvalue())
        self.assertIn("rust-compile-cache", out.getvalue())
        self.assertIn("brew install sccache", out.getvalue())


if __name__ == "__main__":
    unittest.main()
