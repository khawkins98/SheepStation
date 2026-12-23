"""Tests that `sheep doctor`'s newcomer-facing remedies stay actionable.

WHY THIS FILE EXISTS: a first-run walkthrough (#2527, 2026-10-19) found doctor remedies that
had drifted from the documented setup: the frontend remedy said Node 18 and `npm i -g pnpm`
while GETTING-STARTED and CI use Node 26 and corepack's pinned pnpm, and the missing-installer
remedy said only "Choose supported universal Mac OS 9.2.2 media." with no file name, variable or
page to read. A remedy is the line a newcomer acts on, so these tests pin what it must name and
that every repository document it cites still exists.

They do not check the readiness logic itself; test_golden_path_readiness and
e2e/tests/test_readiness_shared own that.

Offline: no assets, no build, no launch.
Run: python3 -m unittest test_sheep_doctor_remedies  (from SheepShaver/tools/)
"""

import contextlib
import importlib.machinery
import io
import importlib.util
import re
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

TOOLS = Path(__file__).resolve().parents[1]
REPO = TOOLS.parents[1]

# `sheep` has no .py extension, so import it by path (same as test_sheep_boot_argv).
_spec = importlib.util.spec_from_loader(
    "sheep_cli_remedies", importlib.machinery.SourceFileLoader("sheep_cli_remedies", str(TOOLS / "core/sheep")))
sheep_cli = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sheep_cli)

SHEEP_SOURCE = (TOOLS / "core/sheep").read_text(encoding="utf-8")


class FrontendToolchainRemedy(unittest.TestCase):
    def test_missing_pnpm_points_at_node26_and_corepack(self):
        with mock.patch.object(sheep_cli.shutil, "which", return_value=None):
            check = sheep_cli.check_frontend_toolchain()
        self.assertEqual(check.name, "frontend-toolchain")
        self.assertIn("Node 26", check.remedy)
        self.assertIn("node@26", check.remedy)
        self.assertIn("corepack enable", check.remedy)
        self.assertNotIn("npm i -g pnpm", check.remedy)

    def test_missing_node_modules_names_the_install_command(self):
        with mock.patch.object(sheep_cli.shutil, "which", return_value="/usr/bin/pnpm"), \
                mock.patch.object(sheep_cli.Path, "is_dir", return_value=False):
            check = sheep_cli.check_frontend_toolchain()
        self.assertIn("pnpm install", check.remedy)
        self.assertIn("SheepStation/", check.remedy)


class InstallerRemedy(unittest.TestCase):
    def test_media_rom_remedy_names_staging_name_variable_and_doc(self):
        # The remedy is a literal in cmd_doctor; reaching it at run time needs a missing or
        # unadmitted installer, which this offline test cannot stage portably. Pin the text.
        start = SHEEP_SOURCE.index('derived = preflight_mod.Check("media-rom", preflight_mod.FAIL')
        block = SHEEP_SOURCE[start:start + 800]
        for needle in ("assets/macos-922-universal.iso", "NS_SHEEP_ISO_922",
                       "docs/INSTALLER-MEDIA.md", "rom-from-media.py"):
            self.assertIn(needle, block)


class MissingSupportedMediaNote(unittest.TestCase):
    """#3646: with no media staged (every public checkout) doctor names the needed assets and the
    page that says which file to use, not only "not found"; a fully staged host prints nothing."""

    def specs(self):
        A = sheep_cli.assets_mod
        iso = A.AssetSpec(name="iso-922", size=5, tier=A.TIER_SUPPORTED,
                          filename="macos-922-universal.iso", env=("NS_SHEEP_ISO_922",))
        rom = A.AssetSpec(name="rom-newworld-922", size=7, tier=A.TIER_SUPPORTED,
                          derive_from="iso-922")
        advanced = A.AssetSpec(name="rom-oldworld", size=9)
        return A, iso, rom, advanced

    def test_public_machine_names_assets_and_installer_media_doc(self):
        A, iso, rom, advanced = self.specs()
        note = sheep_cli.missing_supported_media_note({
            "iso-922": A.Resolution(spec=iso), "rom-newworld-922": A.Resolution(spec=rom),
            "rom-oldworld": A.Resolution(spec=advanced)})
        self.assertIn("docs/INSTALLER-MEDIA.md", note)
        self.assertIn("iso-922 (stage it as assets/macos-922-universal.iso or set $NS_SHEEP_ISO_922)",
                      note)
        self.assertIn("rom-newworld-922 (extracted automatically from iso-922)", note)
        self.assertNotIn("rom-oldworld", note)  # advanced assets never gate and are not named
        self.assertTrue((REPO / sheep_cli.INSTALLER_MEDIA_DOC).is_file())

    def test_maintainer_host_with_media_prints_no_note(self):
        A, iso, rom, advanced = self.specs()
        self.assertIsNone(sheep_cli.missing_supported_media_note({
            "iso-922": A.Resolution(spec=iso, path=Path("/x/iso"), source="repo-assets"),
            "rom-newworld-922": A.Resolution(spec=rom, path=Path("/x/rom"), source="rom-cache"),
            "rom-oldworld": A.Resolution(spec=advanced)}))

    def test_wrong_file_keeps_its_own_remedy_and_is_not_called_missing(self):
        A, iso, _, _ = self.specs()
        self.assertIsNone(sheep_cli.missing_supported_media_note({
            "iso-922": A.Resolution(spec=iso, path=Path("/x/iso"), problems=["size 1 != 5"])}))

    def test_doctor_prints_the_note_and_points_the_fail_line_at_the_doc(self):
        start = SHEEP_SOURCE.index("asset_checks.append(preflight_mod.Check(name, preflight_mod.FAIL,")
        self.assertIn('else f"not found (see {INSTALLER_MEDIA_DOC})")', SHEEP_SOURCE[start - 200:start])
        self.assertIn("media_note = missing_supported_media_note(results)", SHEEP_SOURCE)


class SetupSearchesOnlyTheSupportedPath(unittest.TestCase):
    """#2532: `sheep setup` on a newcomer machine must not list or search advanced assets."""

    def results(self):
        A = sheep_cli.assets_mod
        iso = A.AssetSpec(name="iso-922", size=5, tier=A.TIER_SUPPORTED)
        rom = A.AssetSpec(name="rom-oldworld", size=7)
        wrong = A.AssetSpec(name="disk-x", size=9)
        return {
            "iso-922": A.Resolution(spec=iso, path=Path("/x/iso"), source="repo-assets"),
            "rom-oldworld": A.Resolution(spec=rom),
            "disk-x": A.Resolution(spec=wrong, path=Path("/x/disk"), problems=["size 1 != 9"]),
        }

    def run_setup(self, *argv):
        import contextlib
        import io
        import argparse
        args = argparse.Namespace(non_interactive=True, force=False, advanced="--advanced" in argv)
        out = io.StringIO()
        results = self.results()
        # Every asset lookup comes from the fixture, including setup's single `resolve(iso-922)`
        # check: unmocked, it read the real host, so this passed only where the installer is
        # staged and failed on CI (#2541).
        with mock.patch.object(sheep_cli.assets_mod, "resolve_all", return_value=results), \
                mock.patch.object(sheep_cli.assets_mod, "resolve", side_effect=lambda n: results[n]), \
                mock.patch.object(sheep_cli.assets_mod, "find_size_candidates",
                                  return_value=({}, False)) as search, \
                mock.patch.object(sheep_cli, "prefs_lines_for_86", return_value=None), \
                mock.patch.object(sheep_cli, "USER_PREFS", Path("/nonexistent/prefs")), \
                contextlib.redirect_stdout(out):
            rc = sheep_cli.cmd_setup(args)
        searched = sorted(s.name for s in search.call_args.args[0]) if search.called else []
        return rc, out.getvalue(), searched

    def test_partition_uses_the_doctor_tier(self):
        supported, advanced = sheep_cli.setup_partition(self.results())
        self.assertEqual(list(supported), [])
        self.assertEqual(sorted(advanced), ["disk-x", "rom-oldworld"])

    def test_default_skips_absent_advanced_assets_but_reports_a_wrong_staged_file(self):
        rc, out, searched = self.run_setup()
        self.assertEqual(rc, 0)
        self.assertEqual(searched, ["disk-x"])
        self.assertIn("1 optional advanced asset(s) are not staged", out)
        self.assertIn("rom-oldworld", out)
        self.assertIn("sheep setup --advanced", out)
        self.assertIn("1 asset(s) need attention", out)

    def test_setup_parser_declares_the_advanced_flag(self):
        start = SHEEP_SOURCE.index('sub.add_parser("setup"')
        self.assertIn('s.add_argument("--advanced"', SHEEP_SOURCE[start:start + 1200])

    def test_advanced_flag_searches_them_all(self):
        _, out, searched = self.run_setup("--advanced")
        self.assertEqual(searched, ["disk-x", "rom-oldworld"])
        self.assertNotIn("not searched for", out)


class GoldenBannerPlacement(unittest.TestCase):
    def test_stdout_is_flushed_before_the_receipt_child_writes(self):
        # #2532: piped, the child's banner printed before doctor's own buffered report.
        call = SHEEP_SOURCE.index('"golden_path_receipt.py"')
        self.assertIn("sys.stdout.flush()", SHEEP_SOURCE[call - 400:call])

    def test_doctor_prints_the_one_line_summary_for_a_foreign_artifact(self):
        start = SHEEP_SOURCE.index("receipt = golden_path_mod.receipt_summary(REPO_ROOT)")
        self.assertIn("if receipt is not None and not receipt[1]:", SHEEP_SOURCE[start:start + 200])


class PythonVersionGuard(unittest.TestCase):
    """#2571: on Python < 3.11 `sheep` (and so `make doctor`) must print one remedy line and exit
    non-zero instead of a `No module named 'tomllib'` traceback."""

    # Runs tools/sheep with sys.version_info faked to 3.9.6. The guard must fire before any
    # sheeplib import, so a fake that leaks past it would surface as a traceback, not the line.
    FAKE_OLD = (
        "import runpy, sys\n"
        "sys.version_info = (3, 9, 6, 'final', 0)\n"
        "sys.argv = [sys.argv[1], 'doctor']\n"
        "runpy.run_path(sys.argv[0], run_name='__main__')\n"
    )

    def run_sheep(self, python, *prefix):
        import os
        import subprocess
        import tempfile
        # A minimal PATH and empty temporary HOME keep the host's Python, config and assets out
        # of the child without triggering Apple's CLT Python cache fallback into `./nonexistent/`.
        # Dynamic-loader variables must survive: CI's setup-python interpreter links libpython
        # via LD_LIBRARY_PATH and exits 127 without it (#2577 CI, Linux).
        with tempfile.TemporaryDirectory() as home_dir:
            env = {"PATH": "/usr/bin:/bin", "HOME": home_dir}
            for key in ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH", "DYLD_FALLBACK_LIBRARY_PATH"):
                if key in os.environ:
                    env[key] = os.environ[key]
            return subprocess.run([python, *prefix, str(TOOLS / "core/sheep")], capture_output=True,
                                  text=True, timeout=60, env=env)

    def assert_guard_message(self, proc, found):
        self.assertEqual(proc.returncode, 1, proc.stderr)
        self.assertEqual(proc.stdout, "")
        lines = proc.stderr.strip().splitlines()
        self.assertEqual(len(lines), 1, proc.stderr)
        self.assertIn("needs Python 3.11 or newer", lines[0])
        self.assertIn(f"found {found}", lines[0])
        self.assertIn("brew install python@3.13", lines[0])
        self.assertIn("`python3` on PATH is", lines[0])
        self.assertNotIn("Traceback", proc.stderr)

    def test_faked_old_interpreter_gets_one_remedy_line(self):
        import sys
        proc = self.run_sheep(sys.executable, "-c", self.FAKE_OLD)
        self.assert_guard_message(proc, "3.9.6")

    def test_real_old_interpreter_if_present(self):
        # The CLT python3 is the real-world trigger; it also proves the guard PARSES under 3.9.
        import subprocess
        old = "/usr/bin/python3"
        if not Path(old).exists():
            self.skipTest(f"{old} not present")
        ver = subprocess.run([old, "-c", "import sys; print('.'.join(map(str, sys.version_info[:3])))"],
                             capture_output=True, text=True, timeout=60)
        if ver.returncode != 0 or tuple(int(p) for p in ver.stdout.strip().split(".")[:2]) >= (3, 11):
            self.skipTest(f"{old} is not an old Python ({ver.stdout.strip() or ver.stderr.strip()})")
        self.assert_guard_message(self.run_sheep(old), ver.stdout.strip())

    def test_guard_precedes_every_sheeplib_import(self):
        guard = SHEEP_SOURCE.index("if sys.version_info < (3, 11):")
        self.assertLess(guard, SHEEP_SOURCE.index("from sheeplib import"))
        self.assertLess(guard, SHEEP_SOURCE.index("import argparse"))

    def test_current_interpreter_passes_the_guard(self):
        import sys
        proc = self.run_sheep(sys.executable, "-c",
                              "import runpy, sys\nsys.argv = [sys.argv[1], '--help']\n"
                              "runpy.run_path(sys.argv[0], run_name='__main__')\n")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertNotIn("needs Python 3.11", proc.stderr)


class CitedDocsExist(unittest.TestCase):
    def test_every_docs_path_cited_by_sheep_exists(self):
        cited = set(re.findall(r"(?<![\w/])docs/[A-Za-z0-9_./-]+\.md", SHEEP_SOURCE))
        self.assertTrue(cited, "expected sheep to cite at least one docs/ page")
        missing = sorted(p for p in cited if not (REPO / p).is_file())
        self.assertEqual(missing, [], f"sheep cites docs that do not exist: {missing}")


class FinderdiskExampleHint(unittest.TestCase):
    def _finderdisk_check(self, remedy="place at assets/finder.dsk"):
        return sheep_cli.preflight_mod.Check(
            "e2e-asset:finderdisk",
            sheep_cli.preflight_mod.WARN,
            "not staged",
            remedy,
            scope="e2e",
        )

    def test_hints_shared_e2e_master_when_present_and_env_unset(self):
        import os

        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("NS_E2E_FINDER_DISK", None)
            with mock.patch.object(sheep_cli.readiness_e2e_mod, "asset_problem", return_value=None):
                updated = sheep_cli._with_finderdisk_hint([self._finderdisk_check()])
        self.assertEqual(len(updated), 1)
        self.assertIn("/Users/Shared/macemu/e2e_master.dsk", updated[0].remedy)
        self.assertIn("NS_E2E_FINDER_DISK", updated[0].remedy)

    def test_omits_hint_when_shared_e2e_master_absent(self):
        import os

        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("NS_E2E_FINDER_DISK", None)
            with mock.patch.object(
                sheep_cli.readiness_e2e_mod, "asset_problem", return_value="is not a regular file"
            ):
                updated = sheep_cli._with_finderdisk_hint([self._finderdisk_check()])
        self.assertNotIn("e2e_master.dsk", updated[0].remedy)

    def test_omits_hint_when_env_override_already_set(self):
        import os

        with mock.patch.dict(os.environ, {"NS_E2E_FINDER_DISK": "/custom/finder.dsk"}):
            with mock.patch.object(sheep_cli.readiness_e2e_mod, "asset_problem", return_value=None):
                updated = sheep_cli._with_finderdisk_hint([self._finderdisk_check()])
        self.assertNotIn("e2e_master.dsk", updated[0].remedy)

    def test_fix_offers_shared_e2e_master_candidate_when_present(self):
        import contextlib
        import io
        import os
        import sys

        fake_tty = type("FakeTty", (), {"isatty": staticmethod(lambda: False)})()
        out = io.StringIO()
        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("NS_E2E_FINDER_DISK", None)
            with mock.patch.object(
                sheep_cli.readiness_e2e_mod,
                "asset_slots",
                return_value=[("finderdisk", "NS_E2E_FINDER_DISK", "finder.dsk", "finder.dsk")],
            ), mock.patch.object(
                sheep_cli.readiness_e2e_mod, "asset_candidates", return_value=[]
            ), mock.patch.object(
                sheep_cli.readiness_e2e_mod, "asset_problem", return_value=None
            ), mock.patch.object(
                sheep_cli.readiness_e2e_mod, "check_assets", return_value=[]
            ), mock.patch.object(
                sys, "stdin", fake_tty
            ), contextlib.redirect_stdout(out):
                sheep_cli.fix_e2e_assets([self._finderdisk_check()])
        self.assertIn("/Users/Shared/macemu/e2e_master.dsk", out.getvalue())


class SheepSslCheckTests(unittest.TestCase):
    def test_reports_absent_without_sheepssl_and_with_sheepssl_on_or_off(self):
        import os
        import tempfile

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            ca_dir = root / "ca"
            missing = sheep_cli.readiness_mod.check_sheepssl(root / "missing", state_dir=ca_dir)
            self.assertEqual(missing.status, sheep_cli.preflight_mod.OK)
            self.assertIn("binary not built", missing.detail)
            self.assertIn("CA absent", missing.detail)

            plain = root / "plain"
            plain.write_bytes(b"NewSheep-Engine-Marker/1\0")
            c_plain = sheep_cli.readiness_mod.check_sheepssl(plain, state_dir=ca_dir)
            self.assertEqual(c_plain.status, sheep_cli.preflight_mod.OK)
            self.assertIn("not built (--without-sheepssl)", c_plain.detail)

            on_bin = root / "sheepssl-on"
            on_bin.write_bytes(b"NewSheep-Engine-Capability/sheepssl/2\0NewSheep-Engine-SheepSSL-Auto/on\0")
            ca_dir.mkdir()
            (ca_dir / "sheepssl-ca.der").write_bytes(b"DER")
            c_on = sheep_cli.readiness_mod.check_sheepssl(on_bin, state_dir=ca_dir)
            self.assertEqual(c_on.status, sheep_cli.preflight_mod.OK)
            self.assertIn("default=on", c_on.detail)
            self.assertIn("CA present", c_on.detail)

            off_bin = root / "sheepssl-off"
            off_bin.write_bytes(b"NewSheep-Engine-Capability/sheepssl/2\0NewSheep-Engine-SheepSSL-Auto/off\0")
            with mock.patch.dict(os.environ, {"NS_SHEEPSSL_DIR": str(ca_dir)}):
                c_off = sheep_cli.readiness_mod.check_sheepssl(off_bin)
            self.assertEqual(c_off.status, sheep_cli.preflight_mod.OK)
            self.assertIn("default=off", c_off.detail)
            self.assertIn(str(ca_dir / "sheepssl-ca.der"), c_off.detail)

            # #47: the simplifier's Automatic default, or absent on an older engine.
            self.assertIn("simplify=absent", c_on.detail)
            cap = b"NewSheep-Engine-Capability/sheepssl-simplify/1\0"
            ssl = b"NewSheep-Engine-Capability/sheepssl/2\0NewSheep-Engine-SheepSSL-Auto/on\0"
            for extra, want in [
                (cap + b"NewSheep-Engine-SheepSSL-Simplify-Auto/on\0", "simplify=on"),
                (cap + b"NewSheep-Engine-SheepSSL-Simplify-Auto/off\0", "simplify=off"),
                (cap, "simplify=unknown"),
                (b"NewSheep-Engine-SheepSSL-Simplify-Auto/on\0", "simplify=absent"),
                (b"NewSheep-Engine-Capability/sheepssl-simplify/10\0", "simplify=absent"),
            ]:
                s_bin = root / "simplify"
                s_bin.write_bytes(ssl + extra)
                c_s = sheep_cli.readiness_mod.check_sheepssl(s_bin, state_dir=ca_dir)
                self.assertEqual(c_s.status, sheep_cli.preflight_mod.OK)
                self.assertIn(want, c_s.detail, extra)
                self.assertIn("default=on", c_s.detail)

    def test_default_ca_dir_uses_pw_dir_not_home(self):
        import os
        import pwd
        import tempfile

        with tempfile.TemporaryDirectory() as tmp:
            bin_path = Path(tmp) / "sheepssl-on"
            bin_path.write_bytes(b"NewSheep-Engine-Capability/sheepssl/2\0NewSheep-Engine-SheepSSL-Auto/on\0")
            fake_pw_dir = Path(tmp) / "pw-home"
            fake_pw = mock.MagicMock(pw_dir=str(fake_pw_dir))
            env = {k: v for k, v in os.environ.items() if k != "NS_SHEEPSSL_DIR"}
            env["HOME"] = str(Path(tmp) / "ignored-env-home")
            with mock.patch.dict(os.environ, env, clear=True), mock.patch.object(
                pwd, "getpwuid", return_value=fake_pw
            ):
                check = sheep_cli.readiness_mod.check_sheepssl(bin_path)
            expected = fake_pw_dir / "Library" / "Application Support" / "SheepStation" / "sheepssl" / "sheepssl-ca.der"
            self.assertIn(str(expected), check.detail)
            self.assertNotIn("ignored-env-home", check.detail)

class AssetDriverChecks(unittest.TestCase):
    """#70 stage 3: doctor names stale generated ATA drivers in resolved assets with the
    copy-only refresh command, keeps the asset's scope (an advanced asset never gates), and says
    nothing about media whose driver this project did not write."""

    def run_checks(self, states, tier=None):
        A = sheep_cli.assets_mod
        results = {}
        for name in states:
            spec = A.AssetSpec(name=name, tier=tier or A.TIER_ADVANCED)
            results[name] = A.Resolution(spec=spec, path=Path(f"/m/{name}.dsk"), source="legacy")
        results["missing"] = A.Resolution(spec=A.AssetSpec(name="missing"))
        by_path = {f"/m/{name}.dsk": state for name, state in states.items()}

        def identity(path):
            found = by_path[str(path)]
            if found is None:
                raise sheep_cli.media_mod.MediaError("vanished")
            return found

        with mock.patch.object(sheep_cli.media_mod, "generated_driver_identity",
                               side_effect=identity) as probe:
            checks = sheep_cli.asset_driver_checks(results)
        self.assertEqual(probe.call_count, len(states))  # unresolved assets are not read
        return {c.name: c for c in checks}

    def test_stale_current_unknown_unmanaged_and_vanished(self):
        checks = self.run_checks({
            "stale": ("stale", "bdc8c141" + "0" * 56),
            "fresh": ("current", "51051b20" + "0" * 56),
            "odd": ("unknown-generated", "abcdef12" + "0" * 56),
            "apple": ("unmanaged", None),
            "gone": None,
        })
        self.assertEqual(sorted(checks), ["ata-driver:fresh", "ata-driver:odd", "ata-driver:stale"])
        stale = checks["ata-driver:stale"]
        # B2: an advanced asset follows the wrong-file convention -- WARN, never FAIL.
        self.assertEqual(stale.status, sheep_cli.preflight_mod.WARN)
        self.assertEqual(stale.scope, sheep_cli.SCOPE_ADVANCED)
        self.assertIn("bdc8c141", stale.detail)
        self.assertIn("blinking ?", stale.detail)
        self.assertIn("media refresh-driver /m/stale.dsk -o /m/stale-refreshed.dsk", stale.remedy)
        self.assertEqual(checks["ata-driver:fresh"].status, sheep_cli.preflight_mod.OK)
        self.assertEqual(checks["ata-driver:odd"].status, sheep_cli.preflight_mod.WARN)

    def test_stale_supported_asset_fails_and_gates_boot(self):
        checks = self.run_checks({"stale": ("stale", "b" * 64)},
                                 tier=sheep_cli.assets_mod.TIER_SUPPORTED)
        self.assertEqual(checks["ata-driver:stale"].status, sheep_cli.preflight_mod.FAIL)
        self.assertEqual(checks["ata-driver:stale"].scope, sheep_cli.preflight_mod.SCOPE_BOOT)


class DoctorStaleAdvancedAsset(unittest.TestCase):
    """#70 review B2, behaviourally: a real `cmd_doctor` run with a stale ADVANCED asset prints
    the ata-driver line as a warning with its refresh remedy, never in the deferred "Not ready
    ... `make e2e-setup` fixes and gates on them" block, and does not change the exit code."""

    def run_doctor(self, stale: bool):
        A = sheep_cli.assets_mod
        spec = A.AssetSpec(name="disk-bench", tier=A.TIER_ADVANCED)
        results = {"disk-bench": A.Resolution(spec=spec, path=Path("/m/bench.dsk"),
                                              source="legacy")}
        identity = ("stale", "bdc8c141" + "0" * 56) if stale else ("current", "5" * 64)
        ok = sheep_cli.preflight_mod.Check("stub", sheep_cli.preflight_mod.OK, "")
        out = io.StringIO()
        patches = [
            mock.patch.object(A, "resolve_all", return_value=results),
            mock.patch.object(sheep_cli.media_mod, "generated_driver_identity",
                              return_value=identity),
            mock.patch.object(sheep_cli.readiness_mod, "check_configured", return_value=ok),
            mock.patch.object(sheep_cli.readiness_mod, "check_binary", return_value=[]),
            mock.patch.object(sheep_cli.readiness_mod, "check_dylibs", return_value=[]),
            mock.patch.object(sheep_cli.readiness_mod, "check_sheepssl", return_value=ok),
            mock.patch.object(sheep_cli.readiness_mod, "check_compile_cache", return_value=ok),
            mock.patch.object(sheep_cli.readiness_mod, "check_rage128ps_assets", return_value=[]),
            mock.patch.object(sheep_cli.readiness_mod, "check_gui_session", return_value=ok),
            mock.patch.object(sheep_cli, "check_prefs", return_value=ok),
            mock.patch.object(sheep_cli, "check_frontend_toolchain", return_value=ok),
            mock.patch.object(sheep_cli.dumps_mod, "doctor_check", return_value=ok),
            mock.patch.object(sheep_cli.readiness_e2e_mod, "all_checks", return_value=[]),
            mock.patch.object(sheep_cli.golden_path_mod, "receipt_summary",
                              return_value=("receipt", False)),
        ]
        with contextlib.ExitStack() as stack:
            for patch in patches:
                stack.enter_context(patch)
            stack.enter_context(contextlib.redirect_stdout(out))
            rc = sheep_cli.cmd_doctor(SimpleNamespace(
                require=sheep_cli.preflight_mod.SCOPE_BOOT, deep=False, fix=False))
        return rc, out.getvalue()

    def test_stale_advanced_asset_is_a_warning_not_a_deferred_problem(self):
        rc_stale, text = self.run_doctor(stale=True)
        rc_clean, _ = self.run_doctor(stale=False)
        self.assertEqual(rc_stale, rc_clean)
        line = next(l for l in text.splitlines() if "ata-driver:disk-bench" in l)
        self.assertIn("[warn]", line.lower())
        self.assertIn("STALE DRIVER", line)
        # The deferred block lists "NAME [scope]" and is headed "Not ready ... `make e2e-setup`
        # fixes"; the stale driver must not be in it (other stubbed findings may be).
        self.assertNotIn("ata-driver:disk-bench [advanced]", text)
        self.assertNotIn("── [advanced] ata-driver:disk-bench", text)
        self.assertIn("[advanced] ata-driver:disk-bench: refresh a copy", text)
        self.assertIn("media refresh-driver /m/bench.dsk -o /m/bench-refreshed.dsk", text)


class DoctorUnreadableAssetResilience(unittest.TestCase):
    """Unreadable / macOS TCC-blocked files must warn for [advanced], fail for [boot], never crash."""

    def test_asset_driver_checks_distinguishes_media_read_error_by_tier(self):
        A = sheep_cli.assets_mod
        perm = PermissionError(1, "Operation not permitted", "/m/disk.dsk")

        def raise_read_error(_path):
            try:
                raise perm
            except PermissionError as exc:
                raise sheep_cli.media_mod.MediaReadError("cannot read media") from exc

        adv_spec = A.AssetSpec(name="disk-copland-753", tier=A.TIER_ADVANCED)
        boot_spec = A.AssetSpec(name="boot-disk", tier=A.TIER_SUPPORTED)
        with mock.patch.object(sheep_cli.media_mod, "generated_driver_identity",
                               side_effect=raise_read_error):
            adv_checks = sheep_cli.asset_driver_checks({
                "disk-copland-753": A.Resolution(spec=adv_spec, path=Path("/m/adv.dsk"), source="legacy"),
            })
            boot_checks = sheep_cli.asset_driver_checks({
                "boot-disk": A.Resolution(spec=boot_spec, path=Path("/m/boot.dsk"), source="legacy"),
            })

        self.assertEqual(len(adv_checks), 1)
        self.assertEqual(adv_checks[0].status, sheep_cli.preflight_mod.WARN)
        self.assertEqual(adv_checks[0].scope, sheep_cli.SCOPE_ADVANCED)
        self.assertIn("TCC", adv_checks[0].detail)

        self.assertEqual(len(boot_checks), 1)
        self.assertEqual(boot_checks[0].status, sheep_cli.preflight_mod.FAIL)
        self.assertEqual(boot_checks[0].scope, sheep_cli.preflight_mod.SCOPE_BOOT)
        self.assertIn("TCC", boot_checks[0].detail)

    def test_cmd_doctor_exits_zero_when_only_advanced_asset_hits_permission_error_on_open(self):
        import tempfile
        A = sheep_cli.assets_mod
        with tempfile.TemporaryDirectory() as tmp:
            locked = Path(tmp) / "copland-753.dsk"
            locked.write_bytes(b"placeholder")
            adv_spec = A.AssetSpec(name="disk-copland-753", tier=A.TIER_ADVANCED)
            results = {
                "disk-copland-753": A.Resolution(spec=adv_spec, path=locked, source="user-config"),
            }
            ok = sheep_cli.preflight_mod.Check("stub", sheep_cli.preflight_mod.OK, "")
            out = io.StringIO()
            real_open = Path.open

            def deny_locked(path_self, mode="r", *args, **kwargs):
                if path_self == locked.resolve() and "r" in mode:
                    raise PermissionError(1, "Operation not permitted", str(path_self))
                return real_open(path_self, mode, *args, **kwargs)

            patches = [
                mock.patch.object(A, "resolve_all", return_value=results),
                mock.patch.object(Path, "open", deny_locked),
                mock.patch.object(sheep_cli.readiness_mod, "check_configured", return_value=ok),
                mock.patch.object(sheep_cli.readiness_mod, "check_binary", return_value=[]),
                mock.patch.object(sheep_cli.readiness_mod, "check_dylibs", return_value=[]),
                mock.patch.object(sheep_cli.readiness_mod, "check_sheepssl", return_value=ok),
                mock.patch.object(sheep_cli.readiness_mod, "check_compile_cache", return_value=ok),
                mock.patch.object(sheep_cli.readiness_mod, "check_rage128ps_assets", return_value=[]),
                mock.patch.object(sheep_cli.readiness_mod, "check_gui_session", return_value=ok),
                mock.patch.object(sheep_cli, "check_prefs", return_value=ok),
                mock.patch.object(sheep_cli, "check_frontend_toolchain", return_value=ok),
                mock.patch.object(sheep_cli.dumps_mod, "doctor_check", return_value=ok),
                mock.patch.object(sheep_cli.readiness_e2e_mod, "all_checks", return_value=[]),
                mock.patch.object(sheep_cli.golden_path_mod, "receipt_summary",
                                  return_value=("receipt", False)),
            ]
            with contextlib.ExitStack() as stack:
                for patch in patches:
                    stack.enter_context(patch)
                stack.enter_context(contextlib.redirect_stdout(out))
                rc = sheep_cli.cmd_doctor(SimpleNamespace(
                    require=sheep_cli.preflight_mod.SCOPE_BOOT, deep=False, fix=False))
        text = out.getvalue()
        self.assertEqual(rc, 0, text)
        self.assertIn("ata-driver:disk-copland-753", text)
        self.assertIn("TCC", text)

    def test_assets_resolve_guards_is_file_oserror(self):
        A = sheep_cli.assets_mod
        spec = A.AssetSpec(name="disk-copland-753", env=("NS_TEST_COPLAND",),
                           legacy=("/unreadable/dir/copland.dsk",))
        real_is_file = Path.is_file

        def deny_dir(path_self):
            if str(path_self).startswith("/unreadable/dir"):
                raise PermissionError(13, "Permission denied", str(path_self))
            return real_is_file(path_self)

        with mock.patch.object(Path, "is_file", deny_dir), \
                mock.patch.dict("os.environ", {}, clear=True):
            res = A.resolve("disk-copland-753", specs={"disk-copland-753": spec},
                            md5_max=0, user_paths={}, repo_assets_dir=Path("/nonexistent"))
        self.assertFalse(res.found)
        self.assertFalse(res.ok)
        self.assertTrue(any("cannot access" in p for p in res.problems))

        with mock.patch.object(Path, "is_file", deny_dir), \
                mock.patch.dict("os.environ", {"NS_TEST_COPLAND": "/unreadable/dir/env.dsk"}, clear=True):
            env_res = A.resolve("disk-copland-753", specs={"disk-copland-753": spec},
                                md5_max=0, user_paths={}, repo_assets_dir=Path("/nonexistent"))
        self.assertFalse(env_res.found)
        self.assertFalse(env_res.ok)
        self.assertTrue(any("NS_TEST_COPLAND" in p for p in env_res.problems))


if __name__ == "__main__":
    unittest.main()
