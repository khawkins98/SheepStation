#!/usr/bin/env python3
"""No guests: exercise the real tier runner and portable Makefile run loop."""
import json
import re
import os
from pathlib import Path
import select
import shutil
import signal
import subprocess
import tempfile
import time
import unittest
import sys

ROOT = Path(__file__).resolve().parents[3]
GATES = ROOT / "tools/gates.sh"
RECEIPT = ROOT / "tools/gate_receipt.py"
MACHINE = ROOT / "SheepShaver/src/machine/Makefile"
sys.path.insert(0, str(ROOT / "tools"))
import check_addresses_tsv as address_catalogue  # noqa: E402

# gates.sh now waits before each gate while a live `measurement=1` marker is published
# (ns-measurement-lease.sh). These tests run the real runner, so point that check at paths no
# measurement can hold: a real matrix on this host must neither stall these units nor be
# silently overridden by them. test_ns_measurement_lease owns the hold's own behaviour.
_NO_LEASE = tempfile.mkdtemp(prefix="gates-unit-no-measurement-")
os.environ["NS_BOOT_LOCK_ROOT"] = os.path.join(_NO_LEASE, "ns-boot-lock")
os.environ["NS_BOOT_FLOCK_ROOT"] = os.path.join(_NO_LEASE, "ns-boot-flock")
os.environ["NS_BOOT_SHARED_ROOT"] = os.path.join(_NO_LEASE, "ns-boot-flock")
os.environ["NS_HOST_EXCLUSIVE_ROOT"] = os.path.join(_NO_LEASE, "ss-host-exclusive")
os.environ["NS_GUI_LOCK_ROOT"] = os.path.join(_NO_LEASE, "ns-gui-lock")
os.environ.pop("NS_GATES_IGNORE_MEASUREMENT", None)
os.environ.pop("NS_GATES_QOS", None)
# gates.sh also queues on ONE host-wide gate lock. These units usually run INSIDE a real
# gates.sh (test-tools-ci under the observer/tools tiers) that holds /tmp/ns-gates-lock, so
# the fixture runners must queue on a private root or they would wait for their own parent.
os.environ["NS_GATES_LOCK_ROOT"] = os.path.join(_NO_LEASE, "ns-gates-lock")
os.environ.pop("NS_GATES_SKIP_HOST_LOCK", None)
os.environ.pop("NS_GATES_LOCK_WAIT", None)
os.environ.pop("NS_GUI_ADMITTED", None)


def init_fixture_repo(root):
    subprocess.run(["git", "init", "-q"], cwd=root, check=True, timeout=60)
    subprocess.run(["git", "config", "user.email", "fixture@example.invalid"], cwd=root, check=True, timeout=60)
    subprocess.run(["git", "config", "user.name", "Fixture"], cwd=root, check=True, timeout=60)
    subprocess.run(["git", "add", "-f", "."], cwd=root, check=True, timeout=60)
    subprocess.run(["git", "commit", "-qm", "fixture"], cwd=root, check=True, timeout=60)
    subprocess.run(["git", "update-ref", "refs/remotes/origin/main", "HEAD"], cwd=root, check=True, timeout=60)


def materialize_observer_registry(root):
    """Give synthetic checkouts every registry path without faking a route."""
    for line in (ROOT / "tools/observer-tier-surfaces.txt").read_text().splitlines():
        if not line or line.startswith("#"):
            continue
        path = root / line
        path.parent.mkdir(parents=True, exist_ok=True)
        path.touch(exist_ok=True)


def materialize_auxiliary_machine_fixture(machine, status=0):
    """Supply the copied Makefile's Python prerequisite in this gate sandbox.

    These tests qualify orchestration, row counts and freshness, not DMA memory.
    Keep the production target/recipe intact and execute an explicit fixture
    runner; the actual adapter is exercised by the real machine suite elsewhere.
    Its marker is deliberately not a portable PASS row or a rebuild-log entry.
    """
    tests = machine / "tests"
    tests.mkdir(parents=True, exist_ok=True)
    (tests / "test_ata_production_memory_join.py").write_text(
        "from pathlib import Path\n"
        "with Path(__file__).with_suffix('.calls').open('a') as out:\n"
        "    out.write('called\\n')\n"
        "print('auxiliary machine runner fixture; DMA qualification excluded')\n"
        f"raise SystemExit({status})\n")
    materialize_offline_suite_stubs(machine)


def materialize_offline_suite_stubs(machine):
    """Stub check-portable's offline Python suite prerequisites."""
    # check-portable also depends on offline Python suites (for example the
    # resource search/patch bounds).  Read their runner names from
    # the copied production recipe rather than a hand list, so a suite added
    # there cannot silently break this sandbox again, and stub each with a
    # passing no-op: these tests score orchestration, not those suites, which
    # the real machine suite runs.  The stubs print no PASS row of their own.
    makefile = (machine / "Makefile").read_text()
    deps = re.search(r"^check-portable:([^\n]*)", makefile, re.M)
    for target in (deps.group(1).split() if deps else ()):
        if target == "check-portable-build":
            continue
        recipe = re.search(rf"^{re.escape(target)}:\n((?:\t.*\n)+)", makefile, re.M)
        if recipe is None:
            continue
        for script in re.findall(r"python3\s+(\S+\.py)", recipe.group(1)):
            (machine / script).parent.mkdir(parents=True, exist_ok=True)
            (machine / script).write_text(
                "print('offline suite fixture; qualification excluded')\n")


class PortableScoring(unittest.TestCase):
    def test_sourced_library_mode_has_no_filesystem_side_effects(self):
        with tempfile.TemporaryDirectory() as tmp:
            untouched = Path(tmp) / "must-not-exist"
            result = subprocess.run(
                ["bash", "-c", 'source "$1"; gates_score_portable /dev/null 0',
                 "fixture", str(GATES)],
                env={**os.environ, "GATES_LIB_ONLY": "1", "GATES_TMPDIR": str(untouched)},
                text=True, capture_output=True, timeout=120)
            self.assertEqual(result.returncode, 2)
            self.assertFalse(untouched.exists())

    def score(self, text, status=0):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "run.log"
            log.write_text(text)
            return subprocess.run(
                ["bash", "-c", 'source "$1"; gates_score_portable "$2" "$3"',
                 "fixture", str(GATES), str(log), str(status)],
                env={**os.environ, "GATES_LIB_ONLY": "1", "GATES_TMPDIR": tmp},
                text=True, capture_output=True, timeout=120)

    def test_complete_run_requires_actual_rows(self):
        good = "  PASS test_a\n  PASS test_b\ncheck-portable: all 2/2 portable tests built, ran and passed\n"
        self.assertEqual(self.score(good).returncode, 0)
        for mutation in (good.replace("  PASS test_b\n", ""),
                         good.replace("test_b", "test_a"),
                         good.replace("all 2/2", "all 1/2"),
                         good.replace("all 2/2", "all 02/02"),
                         good + good.splitlines()[-1] + "\n",
                         "check-portable: all 0/0 portable tests built, ran and passed\n",
                         "ALL PASS\n", ""):
            with self.subTest(log=mutation):
                self.assertEqual(self.score(mutation).returncode, 2)
        self.assertEqual(self.score(good, status=2).returncode, 2)

    def test_advisory_unmeasured_is_named_not_laundered(self):
        """#2025: a cost budget UNMEASURED on a loaded host keeps the row and
        exit 0 but must appear in the gate detail; it never changes a verdict."""
        adv = "    ADVISORY UNMEASURED: test_b: cost budget (<5 ns/tick) over bound\n"
        good = ("  PASS test_a\n  PASS test_b\n" + adv +
                "check-portable: all 2/2 portable tests built, ran and passed\n")
        result = self.score(good)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("1 ADVISORY UNMEASURED line(s)", result.stdout)
        plain = self.score(good.replace(adv, ""))
        self.assertEqual(plain.returncode, 0)
        self.assertNotIn("ADVISORY", plain.stdout)
        # An advisory line cannot rescue a real failure.
        failed = self.score("  FAIL test_a\n" + adv + "check-portable: FAILURES above (2 ran)\n", 1)
        self.assertEqual(failed.returncode, 1)

    def test_make_exit_two_is_not_itself_a_test_verdict(self):
        for cause in ("BUILD/LINK FAILED", "REBUILD FAILED", "MISSING/STALE BINARIES"):
            self.assertEqual(self.score(f"check-portable: {cause} -- NOT A TEST RESULT.\n", 2).returncode, 2)
        failed = self.score("  FAIL test_late\ncheck-portable: FAILURES above (2 ran)\n", 2)
        self.assertEqual(failed.returncode, 1)
        self.assertIn("portable test failure", failed.stdout)


class MachineScoring(unittest.TestCase):
    """#1608: a missing proprietary machine input is UNMEASURED (2), never FAIL.

    Fixtures mirror the real log shape: make echoes each `./test_x` recipe line
    before running it, CHECK() prints `FAIL: ...` and aborts, and the two absent
    inputs print their [SKIP-LOUD] lines before `return 2`.
    """
    PRE = "./test_openfirmware_ci --ati-agp-topology\nALL PASS openfirmware\n./test_trampoline_loader\n"
    MAKE_ERR = "make: *** [test] Error 2\n"
    ROM_ABSENT = ("[SKIP-LOUD] exact ROM identity input absent. Set NS_TEST_TRAMP_ROM "
                  "to the source container matching NS_TEST_TRAMP_ROM_CHECKSUM.\n")
    ELF_ABSENT = ("[SKIP-LOUD] staged asset '/tmp/newsheep/dump-9.0.1/MacOS.elf' absent "
                  "(md5 1300a95e1a243c582c6c7d619075075a).\n  This is the A-4 residue\n")

    def score(self, text, status):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "machine.log"
            log.write_text(text)
            return subprocess.run(
                ["bash", "-c", 'source "$1"; gates_score_machine "$2" "$3"',
                 "fixture", str(GATES), str(log), str(status)],
                env={**os.environ, "GATES_LIB_ONLY": "1", "GATES_TMPDIR": tmp},
                text=True, capture_output=True, timeout=120)

    def test_input_present_is_scored_as_measured(self):
        passed = self.score(self.PRE + "test_trampoline_loader: 77305 checks passed\n"
                            "./test_trampoline_ofci_shim\nALL PASS\n", 0)
        self.assertEqual(passed.returncode, 0, passed.stdout)
        failed = self.score(self.PRE + "test_trampoline_loader: 77305 checks passed\n"
                            "./test_trampoline_launch\nsegfault\n" + self.MAKE_ERR, 2)
        self.assertEqual(failed.returncode, 1)
        self.assertIn("suite exited 2", failed.stdout)

    def test_advisory_unmeasured_is_named_in_detail(self):
        """#2025: the cost-budget advisory is surfaced, and cannot excuse a failure."""
        adv = ("ADVISORY UNMEASURED: test_ns_arena_work: cost budget (<5 ns/tick) "
               "over bound (host too loaded: load1=40.00 > 10.00)\n")
        passed = self.score("./test_ns_arena_work\n" + adv + "ALL PASS\n", 0)
        self.assertEqual(passed.returncode, 0, passed.stdout)
        self.assertIn("1 ADVISORY UNMEASURED line(s)", passed.stdout)
        failed = self.score("./test_ns_arena_work\n" + adv + "./test_x\n" + self.MAKE_ERR, 2)
        self.assertEqual(failed.returncode, 1, failed.stdout)
        self.assertIn("ADVISORY UNMEASURED", failed.stdout)

    def test_input_absent_is_unmeasured(self):
        for skip, name in ((self.ROM_ABSENT, "NS_TEST_TRAMP_ROM"), (self.ELF_ABSENT, "trampoline ELF")):
            with self.subTest(input=name):
                result = self.score(self.PRE + skip + self.MAKE_ERR, 2)
                self.assertEqual(result.returncode, 2, result.stdout)
                self.assertIn(name, result.stdout)
                self.assertIn("NOT MEASURED", result.stdout)

    def test_real_assertion_failure_stays_fail(self):
        cases = {
            # CHECK failed on a PRESENT input: the loader aborted before any skip.
            "identity assert": self.PRE + "FAIL: exact == selected (line 437)\n" + self.MAKE_ERR,
            # An assert and a skip in one log must not launder the assert.
            "assert plus skip": self.PRE + "FAIL: len == selected->trampoline_size (line 520)\n"
                                + self.ELF_ABSENT + self.MAKE_ERR,
            # A skip line from an earlier binary cannot excuse a later failing suite.
            "later suite fails": self.PRE + self.ELF_ABSENT + "./test_trampoline_ofci_shim\n" + self.MAKE_ERR,
            # A skip-shaped line without make reaching the loader is not this case.
            "loader never ran": "./test_paged_mmu\n" + self.ROM_ABSENT + self.MAKE_ERR,
        }
        for label, text in cases.items():
            with self.subTest(case=label):
                result = self.score(text, 2)
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertNotIn("NOT MEASURED", result.stdout)
        # A skip line with exit 0 is not a stopped suite either.
        self.assertEqual(self.score(self.PRE + self.ELF_ABSENT + "ALL PASS\n", 0).returncode, 0)

    def test_resolver_uses_only_a_verified_asset(self):
        with tempfile.TemporaryDirectory() as tmp:
            asset = Path(tmp) / "MacOS.elf"
            asset.write_bytes(b"elf")
            sheep = Path(tmp) / "sheep"
            # Exit status is the verification verdict: sheep prints a path on stdout
            # even when the md5 mismatches, and exits 1 in that case.
            sheep.write_text('#!/bin/bash\n[[ "$2" == --deep ]] || exit 9\necho "$ASSET_PATH"\nexit "$ASSET_RC"\n')
            sheep.chmod(0o755)

            def resolve(path, rc, sheep_path=sheep):
                return subprocess.run(
                    ["bash", "-c", 'source "$1"; gates_resolve_asset "$2" trampoline-elf',
                     "fixture", str(GATES), str(sheep_path)],
                    env={**os.environ, "GATES_LIB_ONLY": "1", "ASSET_PATH": path, "ASSET_RC": str(rc)},
                    text=True, capture_output=True, timeout=120)
            ok = resolve(str(asset), 0)
            self.assertEqual((ok.returncode, ok.stdout.strip()), (0, str(asset)))
            self.assertNotEqual(resolve(str(asset), 1).returncode, 0)
            self.assertNotEqual(resolve(str(Path(tmp) / "missing"), 0).returncode, 0)
            self.assertNotEqual(resolve(str(asset), 0, Path(tmp) / "no-sheep").returncode, 0)


class MachineRebase(unittest.TestCase):
    """#2527: the machine suite's v02.28 fallback helpers."""

    def lib(self, script, *args, env=None):
        return subprocess.run(["bash", "-c", 'source "$1"; shift; ' + script, "fixture", str(GATES), *args],
                              env={**os.environ, "GATES_LIB_ONLY": "1", **(env or {})},
                              text=True, capture_output=True, timeout=120)

    def test_advisory_wrapper_logs_and_keeps_the_exit_status(self):
        ok = self.lib('gates_with_advisory "v02.27 bind" true')
        self.assertEqual(ok.returncode, 0)
        self.assertIn("ADVISORY UNMEASURED: v02.27 bind", ok.stdout)
        self.assertEqual(self.lib('gates_with_advisory "x" false').returncode, 1)

    def test_extraction_refuses_a_rom_without_the_v0228_payload(self):
        with tempfile.TemporaryDirectory() as tmp:
            rom = Path(tmp) / "not-a-rom.rom"
            rom.write_bytes(b"\x7fELF" + b"\0" * 200000)
            out = self.lib('gates_extract_trampoline_v0228 "$@"', str(ROOT / "SheepShaver"),
                           str(rom), tmp)
            self.assertNotEqual(out.returncode, 0)
            self.assertEqual(out.stdout, "")
            self.assertFalse((Path(tmp) / "MacOS-v02.28.elf").exists())

    def test_checksum_matches_the_loader_header(self):
        header = (ROOT / "SheepShaver/src/include/trampoline_loader.h").read_text()
        value = self.lib('echo "$GATES_TRAMP_CHECKSUM_V0228"').stdout.strip()
        self.assertIn(f"#define TRAMP_ROM_CHECKSUM_V0228 {value}u", header)

    def test_v0227_stays_first_and_v0228_is_only_a_fallback(self):
        """Behaviour on a machine with the 9.0.1 ROM must not change."""
        source = GATES.read_text()
        first = source.index('gates_resolve_asset "$NS_DIR/tools/core/sheep" rom-newworld)')
        fallback = source.index('gates_resolve_asset "$NS_DIR/tools/core/sheep" rom-newworld-922)')
        self.assertLess(first, fallback)
        self.assertIn("elif _tramp_rom=", source[first:fallback])

    def test_oldworld_check_reports_missing_slots(self):
        with tempfile.TemporaryDirectory() as tmp:
            rom = Path(tmp) / "rom.rom"
            rom.write_bytes(b"\0" * (128 * 1024))
            iso = Path(tmp) / "smoke.iso"
            base = {"NS_E2E_ROM": str(rom), "NS_E2E_ISO": str(iso), "NS_E2E_MEDIUM": "iso"}

            def run(env):
                return self.lib('gates_oldworld_assets_missing "$1"', str(ROOT / "SheepShaver"),
                                env=env)
            missing = run(base)
            self.assertEqual((missing.returncode, missing.stdout.strip()), (0, "iso"))
            iso.write_bytes(b"\0" * (128 * 1024))
            self.assertEqual(run(base).returncode, 1)


class NewWorldScratchTests(unittest.TestCase):
    def test_missing_rom_skips_and_failed_run_cleans_private_prefs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rom = root / "placeholder rom"
            # Exercise only the recipe, substituting a local prefs reader for the engine.
            reader = root / "reader"
            reader.write_text('#!/bin/sh\necho "$2" > "$TMPDIR/seen"\ncat "$2" > "$TMPDIR/prefs"\n')
            reader.chmod(0o755)
            cmd = ["make", "-o", "build-ss", "test-nw-init", f"NW_ROM_PATH={rom}", f"NS_BIN={reader}"]

            def run():
                return subprocess.run(cmd, cwd=ROOT / "SheepShaver", text=True, capture_output=True,
                                      env={**os.environ, "TMPDIR": tmp}, timeout=30)

            skipped = run()
            self.assertEqual(skipped.returncode, 0, skipped.stderr)
            self.assertIn("SKIP", skipped.stdout)
            self.assertFalse((root / "seen").exists())
            rom.touch()
            failed = run()
            self.assertNotEqual(failed.returncode, 0)
            prefs = Path((root / "seen").read_text().strip())
            self.assertEqual(prefs.parent.parent.resolve(), root.resolve())
            self.assertFalse(prefs.parent.exists())
            self.assertIn(f"rom {rom}\n", (root / "prefs").read_text())


class TaskCoverage(unittest.TestCase):
    def run_tier(self, *, late_status=0, configured=True, build_failure=False, tier="task", force_stale_source=False,
                 node_modules=False, e2e_venv=False, e2e_test_status=0,
                 e2e_test_output="10 passed in 0.10s\n", golden_doctor_rc=0, golden_make_status=0,
                 golden_doctor_unmeasured=False, golden_lock_busy=False, golden_make_output="",
                 oldworld_assets=None, omit_auxiliary_runner=False, auxiliary_status=0, ci_steps=True,
                 machine_ci=False, machine_ci_path="SheepShaver/src/machine/ci_trigger_note.txt",
                 stale_configure=False, extra_env=None, platform=None,
                 e2e_host_status=0, e2e_host_output="3 passed in 0.05s\n",
                 capture_taskpolicy=False):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            shutil.copy2(GATES, root / "tools/gates.sh")
            shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
            shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt",
                         root / "tools/observer-tier-surfaces.txt")
            machine = root / "SheepShaver/src/machine"
            machine.mkdir(parents=True)
            unix = machine.parent / "Unix"
            unix.mkdir()
            sheep_tools = root / "SheepShaver/tools"
            (sheep_tools / "core").mkdir(parents=True)
            # The golden gate admits through ns-host-lease -> ns-boot-lock.sh -> ns_flock.py (#39).
            for name in ("golden_path_gate.py", "ns_flock.py", "ns-host-lease", "ns-boot-lock.sh"):
                shutil.copy2(ROOT / "SheepShaver/tools/core" / name, sheep_tools / "core" / name)
            sheep = sheep_tools / "core/sheep"
            sheep.write_text("#!/bin/sh\n"
                             "if [ \"$*\" = 'doctor --require golden' ]; then\n"
                             "  echo 'sheep doctor --require golden' >> \"$CALLS\"\n"
                             "  if [ \"$GOLDEN_DOCTOR_UNMEASURED\" = 1 ]; then\n"
                             "    echo 'GOLDEN-READINESS: UNMEASURED'\n"
                             "  fi\n"
                             "  exit \"$GOLDEN_DOCTOR_RC\"\n"
                             "fi\n"
                             "exit 0\n")
            sheep.chmod(0o755)
            if configured:
                # The configured Makefile carries src/Unix/Makefile.in's #1197 rule;
                # gates.sh reads its prerequisites from here (pre-lock preflight).
                (unix / "Makefile").write_text(
                    "Makefile: Makefile.in configure.ac $(wildcard m4/*.m4)\n\t@exit 1\n")
                (unix / "m4").mkdir()
                for name in ("Makefile.in", "configure.ac", "m4/ax.m4"):
                    (unix / name).write_text("input\n")
                old = time.time() - 3600
                for name in ("Makefile.in", "configure.ac", "m4/ax.m4"):
                    os.utime(unix / name, (old, old))
                if stale_configure:
                    # A checkout crossed commits: one m4 input is newer than the Makefile.
                    new = time.time() + 60
                    os.utime(unix / "m4/ax.m4", (new, new))
            # Keep the production check-portable recipe. Only its input set is
            # reduced: the later binary is intentionally absent from legacy test.
            # check-portable compares every source in this directory with its
            # selected binaries. Materialize the registry-owned fixture sources
            # before the synthetic targets build, then give those targets real
            # recipes so stale cleanup can recreate their executables.
            materialize_observer_registry(root)
            recipes = ""
            if build_failure:
                recipes = "test_legacy test_late:\n\t@false\n"
            else:
                for name, status in (("test_legacy", 0), ("test_late", late_status)):
                    recipes += (f"{name}:\n"
                                f"\t@printf '%s\\n' '#!/bin/sh' 'echo executable-fixture-{name}' 'exit {status}' > $@; chmod +x $@; echo $@ >> $(REBUILD_LOG)\n")
            (machine / "Makefile").write_text(MACHINE.read_text() +
                "\nTESTS_PORTABLE := test_legacy test_late\n"
                "AUTH_ADAPTER_VARIANTS :=\n"
                "AUTH_ADAPTER_VARIANT_COUNT := 0\n" + recipes)
            if not omit_auxiliary_runner:
                materialize_auxiliary_machine_fixture(machine, auxiliary_status)
            else:
                # Even if a future registry begins materializing this path,
                # the missing-dependency control must actually omit the helper.
                (machine / "tests/test_ata_production_memory_join.py").unlink(missing_ok=True)
                # Only the ATA runner is the omitted dependency under test.
                materialize_offline_suite_stubs(machine)
            # Stub unrelated emulator/doc gates. The portable target uses real
            # make and the repository recipe, so its result cannot be manufactured
            # by the orchestration shim. No real emulator binary is available.
            bindir = root / "bin"
            bindir.mkdir()
            real_make = shutil.which("make")
            shim = bindir / "make"
            shim.write_text('''#!/bin/bash
printf '%s\\n' "$*" >> "$CALLS"
case " $* " in
  *' check-portable '*) exec "$REAL_MAKE" "$@" ;;
  *' test-jit '*) printf 'METRIC pass=1\\nMETRIC fail=0\\nMETRIC total=1\\nMETRIC score=100\\n' ;;
  *' test '*) echo 'ALL PASS legacy fixture' ;;
  *' e2e '*) env >> "$CALLS.e2e_env"; [ "$FULL_GUEST_OK" = 1 ] && { echo 'e2e fixture'; exit 0; }; echo 'unexpected guest route' >&2; exit 99 ;;
  *' e2e-oldworld '*) echo 'oldworld fixture' ;;
  *' e2e-smoke-offline '*) echo 'product smoke offline fixture'; exit "${E2E_SMOKE_OFFLINE_STATUS:-0}" ;;
  *' e2e-smoke-tour '*|*' e2e-smoke '*) echo 'product smoke fixture'; printf '%s' "${E2E_SMOKE_TOUR_OUTPUT:-}"; echo "GUI_ADMITTED=${NS_GUI_ADMITTED:-}" >> "$CALLS.gui_env"; exit "${E2E_SMOKE_TOUR_STATUS:-0}" ;;
  *' e2e-test '*) printf '%s' "$E2E_TEST_OUTPUT"; exit "$E2E_TEST_STATUS" ;;
  *' e2e-test-host-integration '*)
    printf '%s' "$E2E_HOST_OUTPUT"; exit "$E2E_HOST_STATUS" ;;
  *' e2e-golden-path '*) echo "golden args: $GOLDEN_ARGS" >> "$CALLS"; printf '%s' "$GOLDEN_MAKE_OUTPUT"; exit "$GOLDEN_MAKE_STATUS" ;;
esac
''')
            shim.chmod(0o755)
            if platform is not None:
                uname = bindir / "uname"
                uname.write_text(f'#!/bin/sh\nif [ "$*" = "-s" ]; then echo {platform}; '
                                 'else exec /usr/bin/uname "$@"; fi\n')
                uname.chmod(0o755)
            taskpolicy_log = root / "taskpolicy_calls"
            if capture_taskpolicy:
                tp = bindir / "taskpolicy"
                tp.write_text(
                    '#!/bin/sh\n'
                    'printf "%s\\n" "$*" >> "$TASKPOLICY_CALLS"\n'
                    'if [ "$1" = "-c" ]; then shift 2; fi\n'
                    'exec "$@"\n'
                )
                tp.chmod(0o755)
            # product-smoke needs pnpm on PATH and an installed SheepStation; stub pnpm so the
            # fixture does not depend on the host toolchain (the Linux CI runner has none).
            (bindir / "pnpm").write_text("#!/bin/sh\nexit 0\n")
            (bindir / "pnpm").chmod(0o755)
            # e2e-offline checks for cargo before it builds the shared driver library. The
            # synthetic make builds nothing, so do not depend on the host having Rust.
            (bindir / "cargo").write_text("#!/bin/sh\nexit 0\n")
            (bindir / "cargo").chmod(0o755)
            if node_modules:
                (root / "SheepStation/node_modules").mkdir(parents=True)
            if e2e_venv:
                venv_bin = root / "SheepShaver/e2e/.venv/bin"
                venv_bin.mkdir(parents=True)
                venv_py = venv_bin / "python"
                venv_py.write_text("#!/bin/sh\nexit 0\n")
                venv_py.chmod(0o755)
                (root / "SheepShaver/e2e/.venv/.installed").write_text("installed\n")
            for doc in ("check_doc_links.py", "check_no_conflict_markers.py", "check_claim_references.py",
             "check_recipes.py"):
                (root / "tools" / doc).write_text("pass\n")
            calls = root / "calls"
            rebuilds = root / "rebuilds"
            if machine_ci == "unreadable":
                wf = root / ".github/workflows/machine-tests.yml"
                wf.parent.mkdir(parents=True, exist_ok=True)
                wf.write_text("name: unreadable\non:\n  workflow_dispatch:\n")
            elif machine_ci:
                # The real workflow is part of the base, so its path filter decides.
                wf = root / ".github/workflows/machine-tests.yml"
                wf.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(ROOT / ".github/workflows/machine-tests.yml", wf)
            init_fixture_repo(root)
            (root / ".git/info/exclude").write_text("logs/\ncalls\n")
            subprocess.run(["git", "update-ref", "refs/remotes/origin/main", "HEAD"],
                           cwd=root, check=True, timeout=60)
            if machine_ci_path and (machine_ci or machine_ci_path != "SheepShaver/src/machine/ci_trigger_note.txt"):
                # A branch change deciding whether machine-tests.yml triggers on this branch.
                trigger = root / machine_ci_path
                trigger.parent.mkdir(parents=True, exist_ok=True)
                trigger.write_text("changed\n")
                subprocess.run(["git", "add", str(trigger.relative_to(root))], cwd=root, check=True, timeout=60)
                subprocess.run(["git", "commit", "-qm", "branch change"], cwd=root, check=True, timeout=60)
            env = {**os.environ, "PATH": str(bindir) + os.pathsep + os.environ["PATH"],
                   # Most fixtures here exercise the portable route's scoring, so they opt
                   # back in to the CI-certified steps; ci_steps=False is the default tier.
                   "NS_GATES_RUN_CI_STEPS": "1" if ci_steps else "0",
                   "REAL_MAKE": real_make, "CALLS": str(calls), "REBUILD_LOG": str(rebuilds),
                   "GATES_TMPDIR": str(root / "logs"),
                   "E2E_TEST_STATUS": str(e2e_test_status),
                   "E2E_TEST_OUTPUT": e2e_test_output,
                   "E2E_HOST_STATUS": str(e2e_host_status),
                   "E2E_HOST_OUTPUT": e2e_host_output,
                   "GOLDEN_DOCTOR_RC": str(golden_doctor_rc),
                   "GOLDEN_DOCTOR_UNMEASURED": "1" if golden_doctor_unmeasured else "0",
                   "GOLDEN_MAKE_STATUS": str(golden_make_status),
                   "GOLDEN_MAKE_OUTPUT": golden_make_output,
                   "NS_BOOT_LOCK_ROOT": str(root / "boot-lock"),
                   "NS_BOOT_FLOCK_ROOT": str(root / "boot-flock"),
                   "NS_BOOT_SHARED_ROOT": str(root / "boot-flock"),
                   "NS_GUI_LOCK_ROOT": str(root / "gui-lock"),
                   "NS_HOST_WAIT": "1",
                   "TASKPOLICY_CALLS": str(taskpolicy_log)}
            if oldworld_assets is not None:
                # #2527: the full tier asks the e2e harness's own resolver whether the
                # OldWorld slots exist, so the fixture carries the real modules.
                shutil.copytree(ROOT / "SheepShaver/tools/sheeplib", sheep_tools / "sheeplib")
                shutil.copytree(ROOT / "SheepShaver/e2e/sse2e", root / "SheepShaver/e2e/sse2e")
                env["FULL_GUEST_OK"] = "1"
                for var, name in (("NS_E2E_ROM", "rom.rom"), ("NS_E2E_ISO", "smoke.iso")):
                    image = root / "media" / name
                    if oldworld_assets == "present":
                        image.parent.mkdir(exist_ok=True)
                        image.write_bytes(b"\0" * (128 * 1024))
                    env[var] = str(image)
                env.pop("NS_E2E_MEDIUM", None)
            if golden_lock_busy:
                # A LIVE, unrelated holder: a dead one would be reclaimed, not refused.
                busy = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(120)"])
                self.addCleanup(lambda: (busy.kill(), busy.wait(timeout=30)))
                (root / "boot-lock").mkdir()
                (root / "boot-lock/owner").write_text(f"pid={busy.pid}\npurpose=fixture owner\nmode=exclusive\n")
            if force_stale_source and not build_failure:
                subprocess.run([real_make, "-C", str(machine), "test_legacy", "test_late"],
                               env=env, check=True, timeout=120)
                # Linux filesystems can expose one-second mtimes, so cross a
                # tick before making the source newer than both binaries.
                time.sleep(1.1)
                # The source is now newer than the two prebuilt fixture binaries.
                # check-portable must delete and rebuild them through real recipes.
                (machine / "tests/test_nk_dr_boundary_state.cpp").parent.mkdir(parents=True, exist_ok=True)
                (machine / "tests/test_nk_dr_boundary_state.cpp").touch()
            env.pop("GATES_LIB_ONLY", None)
            env.update(extra_env or {})
            result = subprocess.run(["bash", str(root / "tools/gates.sh"), tier],
                                    env=env, text=True, capture_output=True, timeout=300)
            receipt = root / "logs" / "invocation.json"
            result.gate_receipt = json.loads(receipt.read_text()) if receipt.exists() else None
            result.fixture_rebuilds = rebuilds.read_text().splitlines() if rebuilds.exists() else []
            auxiliary_calls = machine / "tests/test_ata_production_memory_join.calls"
            result.fixture_auxiliary_calls = (auxiliary_calls.read_text().splitlines()
                                              if auxiliary_calls.exists() else [])
            boot_lock = root / "boot-lock"
            result.boot_lock_exists = boot_lock.exists()
            result.boot_lock_owner = ((boot_lock / "owner").read_text()
                                      if (boot_lock / "owner").is_file() else None)
            e2e_env_path = Path(str(calls) + ".e2e_env")
            result.e2e_env = e2e_env_path.read_text() if e2e_env_path.exists() else ""
            gui_env_path = Path(str(calls) + ".gui_env")
            result.gui_env = gui_env_path.read_text() if gui_env_path.exists() else ""
            result.taskpolicy_calls = (taskpolicy_log.read_text().splitlines()
                                       if taskpolicy_log.exists() else [])
            return result, calls.read_text() if calls.exists() else ""

    def test_product_smoke_runs_only_e2e_smoke(self):
        # #2087: the tier exists so product smoke sits in a gate; it must not build the
        # emulator or run test-jit, and must run e2e-smoke-offline then e2e-smoke-tour.
        result, calls = self.run_tier(tier="product-smoke", node_modules=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("GATE product smoke prerequisites: PASS", result.stdout)
        self.assertIn("GATE e2e-smoke-offline (SheepStation check + build): PASS", result.stdout)
        self.assertIn("GATE e2e-smoke-tour (SheepStation surface tour): PASS", result.stdout)
        self.assertIn("GATES product-smoke: PASS", result.stdout)
        self.assertEqual([line.split()[-1] for line in calls.splitlines()],
                         ["e2e-smoke-offline", "e2e-smoke-tour"])
        self.assertNotIn("build-ss", result.stdout)
        self.assertNotIn("test-jit", result.stdout)

    def test_product_smoke_without_install_is_unmeasured(self):
        # A missing `pnpm install` is an unmet prerequisite, not a product failure,
        # and must refuse before touching the host gate lock.
        with tempfile.TemporaryDirectory() as lock_dir:
            lock_root = Path(lock_dir) / "ns-gates-lock"
            result, calls = self.run_tier(tier="product-smoke",
                                          extra_env={"NS_GATES_LOCK_ROOT": str(lock_root)})
            self.assertFalse(lock_root.exists(), "prerequisites refusal must not touch host gate lock")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("GATE product smoke prerequisites: UNMEASURED", result.stdout)
        self.assertNotIn("e2e-smoke", calls)

    def test_product_smoke_splits_shared_offline_and_gui_tour_locks(self):
        with tempfile.TemporaryDirectory() as lock_dir:
            lock_root = Path(lock_dir) / "ns-gates-lock"
            gui_root = Path(lock_dir) / "ns-gui-lock"
            result, calls = self.run_tier(tier="product-smoke", node_modules=True,
                                          extra_env={"NS_GATES_LOCK_ROOT": str(lock_root),
                                                     "NS_GUI_LOCK_ROOT": str(gui_root)})
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            rows = [dict(kv.split("=", 1) for kv in line.split())
                    for line in (lock_root / "history.log").read_text().splitlines()]
            self.assertEqual(
                [(r["event"], r["mode"], r.get("name")) for r in rows],
                [
                    ("acquire", "shared", None),
                    ("gate", "shared", "e2e-smoke-offline%20(SheepStation%20check%20+%20build)"),
                    ("release", "shared", None),
                ],
                rows,
            )
            self.assertEqual([line.split()[-1] for line in calls.splitlines()],
                             ["e2e-smoke-offline", "e2e-smoke-tour"])

        # #39: With a concurrent shared gate holder alive on /tmp/ns-gates-lock, BOTH
        # e2e-smoke-offline (shared gate pool) AND e2e-smoke-tour (/tmp/ns-gui-lock) succeed!
        with tempfile.TemporaryDirectory() as lock_dir:
            lock_root = Path(lock_dir) / "ns-gates-lock"
            gui_root = Path(lock_dir) / "ns-gui-lock"
            holder = subprocess.Popen(
                ["bash", "-c", ACQUIRE + "sleep 60", "fixture", str(GATES), "task", "concurrent shared"],
                env=lock_env(lock_root, NS_GATES_SHARED_MAX="2"),
                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            )
            try:
                line = holder.stdout.readline()
                while line.startswith("gates.sh: "):
                    line = holder.stdout.readline()
                self.assertEqual(line.strip(), "rc=0")
                result, calls = self.run_tier(
                    tier="product-smoke", node_modules=True,
                    extra_env={"NS_GATES_LOCK_ROOT": str(lock_root),
                               "NS_GUI_LOCK_ROOT": str(gui_root),
                               "NS_GATES_SHARED_MAX": "2",
                               "NS_GATES_LOCK_WAIT": "5"},
                )
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual([line.split()[-1] for line in calls.splitlines()],
                                 ["e2e-smoke-offline", "e2e-smoke-tour"])
            finally:
                if holder.poll() is None:
                    holder.kill()
                holder.wait(timeout=30)
                holder.stdout.close()

        # With a concurrent holder on /tmp/ns-gui-lock, e2e-smoke-offline still runs, while
        # e2e-smoke-tour blocks on /tmp/ns-gui-lock and reports UNMEASURED on timeout.
        with tempfile.TemporaryDirectory() as lock_dir:
            lock_root = Path(lock_dir) / "ns-gates-lock"
            gui_root = Path(lock_dir) / "ns-gui-lock"
            gui_ready = Path(lock_dir) / "gui-ready"
            gui_holder = subprocess.Popen(
                [sys.executable, str(ROOT / "SheepShaver/tools/ns_flock.py"), "run",
                 "--root", str(gui_root), "--mode", "exclusive", "--cap", "1", "--",
                 sys.executable, "-c",
                 "import pathlib, sys, time; pathlib.Path(sys.argv[1]).write_text('1'); time.sleep(60)",
                 str(gui_ready)],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            )
            try:
                deadline = time.monotonic() + 15
                while not gui_ready.exists() and time.monotonic() < deadline:
                    time.sleep(0.05)
                self.assertTrue(gui_ready.exists(), "gui holder did not start")
                result, calls = self.run_tier(
                    tier="product-smoke", node_modules=True,
                    extra_env={"NS_GATES_LOCK_ROOT": str(lock_root),
                               "NS_GUI_LOCK_ROOT": str(gui_root),
                               "NS_HOST_WAIT": "1"},
                )
                self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                self.assertIn("GATE e2e-smoke-offline (SheepStation check + build): PASS", result.stdout)
                self.assertIn("GATE gui focus lock: UNMEASURED", result.stdout)
                self.assertEqual([line.split()[-1] for line in calls.splitlines()],
                                 ["e2e-smoke-offline"])
            finally:
                if gui_holder.poll() is None:
                    gui_holder.kill()
                gui_holder.wait(timeout=30)

        # NS_GATES_LOCK_MODE=exclusive overrides the shared offline phase to exclusive.
        with tempfile.TemporaryDirectory() as lock_dir:
            lock_root = Path(lock_dir) / "ns-gates-lock"
            gui_root = Path(lock_dir) / "ns-gui-lock"
            forced_ex, _ = self.run_tier(
                tier="product-smoke", node_modules=True,
                extra_env={"NS_GATES_LOCK_ROOT": str(lock_root),
                           "NS_GUI_LOCK_ROOT": str(gui_root),
                           "NS_GATES_LOCK_MODE": "exclusive"},
            )
            self.assertEqual(forced_ex.returncode, 0, forced_ex.stdout + forced_ex.stderr)
            rows = [dict(kv.split("=", 1) for kv in line.split())
                    for line in (lock_root / "history.log").read_text().splitlines()]
            self.assertEqual(
                [(r["event"], r["mode"]) for r in rows if r["event"] == "acquire"],
                [("acquire", "exclusive")],
                rows,
            )

        # When e2e-smoke-offline fails, its shared lock is released and e2e-smoke-tour never runs.
        with tempfile.TemporaryDirectory() as lock_dir:
            lock_root = Path(lock_dir) / "ns-gates-lock"
            gui_root = Path(lock_dir) / "ns-gui-lock"
            failed, calls = self.run_tier(
                tier="product-smoke", node_modules=True,
                extra_env={"NS_GATES_LOCK_ROOT": str(lock_root),
                           "NS_GUI_LOCK_ROOT": str(gui_root),
                           "E2E_SMOKE_OFFLINE_STATUS": "1"},
            )
            self.assertEqual(failed.returncode, 1, failed.stdout + failed.stderr)
            self.assertEqual([line.split()[-1] for line in calls.splitlines()], ["e2e-smoke-offline"])
            self.assertEqual(list((lock_root / "holders").iterdir()), [])
            rows = [dict(kv.split("=", 1) for kv in line.split())
                    for line in (lock_root / "history.log").read_text().splitlines()]
            self.assertEqual(
                [(r["event"], r["mode"], r.get("status")) for r in rows],
                [("acquire", "shared", None), ("gate", "shared", "FAIL"), ("release", "shared", None)],
                rows,
            )

    def test_product_smoke_and_full_handle_locked_console_tour_as_unmeasured(self):
        # Verified host-lock marker on nonzero tour exit scores UNMEASURED (exit 2),
        # matching golden-journey, and exports NS_GUI_ADMITTED=1 during the tour.
        for tier in ("product-smoke", "full"):
            with self.subTest(tier=tier):
                res, _calls = self.run_tier(
                    tier=tier,
                    node_modules=True,
                    e2e_venv=True,
                    oldworld_assets="missing",
                    extra_env={
                        "E2E_SMOKE_TOUR_STATUS": "2",
                        "E2E_SMOKE_TOUR_OUTPUT": "TOUR-HOST-LOCKED: UNMEASURED (current-user console is locked)\n",
                    },
                )
                self.assertEqual(res.returncode, 2, res.stdout + res.stderr)
                self.assertIn("GATE e2e-smoke-tour (SheepStation surface tour): UNMEASURED", res.stdout)
                self.assertIn(f"GATES {tier}: UNMEASURED", res.stdout)
                self.assertEqual(res.gui_env.strip(), "GUI_ADMITTED=1")
                self.assertEqual(res.gate_receipt["status"], "UNMEASURED")
                self.assertEqual(res.gate_receipt["exit_status"], 2)

        # Negative controls: missing marker, indented marker, or subsequent FAIL stay FAIL (exit 1).
        for bad_out in (
            "tour crashed without lock refusal\n",
            "  TOUR-HOST-LOCKED: UNMEASURED (indented)\n",
            "TOUR-HOST-LOCKED: UNMEASURED (x)\nTOUR-HOST-LOCKED: FAIL (prior state failed)\n",
        ):
            with self.subTest(bad_out=bad_out):
                res, _ = self.run_tier(
                    tier="product-smoke",
                    node_modules=True,
                    extra_env={"E2E_SMOKE_TOUR_STATUS": "2", "E2E_SMOKE_TOUR_OUTPUT": bad_out},
                )
                self.assertEqual(res.returncode, 1, res.stdout + res.stderr)
                self.assertIn("GATE e2e-smoke-tour (SheepStation surface tour): FAIL", res.stdout)

        # A zero exit never becomes UNMEASURED even if the line appears in output.
        ok_res, _ = self.run_tier(
            tier="product-smoke",
            node_modules=True,
            extra_env={
                "E2E_SMOKE_TOUR_STATUS": "0",
                "E2E_SMOKE_TOUR_OUTPUT": "TOUR-HOST-LOCKED: UNMEASURED (stray)\n",
            },
        )
        self.assertEqual(ok_res.returncode, 0, ok_res.stdout + ok_res.stderr)
        self.assertIn("GATE e2e-smoke-tour (SheepStation surface tour): PASS", ok_res.stdout)

    def test_gui_lock_exports_admitted_and_bypasses_nested_gui_lease(self):
        with tempfile.TemporaryDirectory() as tmp:
            gui_root = Path(tmp) / "ns-gui-lock"
            lease = ROOT / "SheepShaver/tools/core/ns-host-lease"
            script = (
                'source "$1"; '
                'GATES_GUI_LOCK_ROOT="$2"; NS_GUI_LOCK_ROOT="$2"; '
                'gates_gui_lock_acquire || exit 9; '
                'echo "inside=$NS_GUI_ADMITTED"; '
                '"$3" gui --wait 0 --purpose nested -- python3 -c "import os; print(\\"nested=\\" + os.environ.get(\\"NS_GUI_ADMITTED\\", \\"\\"))" || exit 10; '
                'env -u NS_GUI_ADMITTED "$3" gui --wait 0 --purpose ancestor -- python3 -c "import os; print(\\"ancestor=\\" + os.environ.get(\\"NS_GUI_ADMITTED\\", \\"\\"))" || exit 11; '
                'gates_gui_lock_release; '
                'echo "after=${NS_GUI_ADMITTED:-unset}"'
            )
            env = {
                **os.environ,
                "GATES_LIB_ONLY": "1",
                "NS_DIR": str(ROOT / "SheepShaver"),
                "NS_GUI_LOCK_ROOT": str(gui_root),
            }
            env.pop("NS_GUI_ADMITTED", None)
            res = subprocess.run(
                ["bash", "-c", script, "fixture", str(GATES), str(gui_root), str(lease)],
                env=env, text=True, capture_output=True, timeout=30,
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            self.assertIn("inside=1", res.stdout)
            self.assertIn("nested=exclusive", res.stdout)
            self.assertIn("ancestor=exclusive", res.stdout)
            self.assertIn("after=unset", res.stdout)

    def test_run_tour_clones_app_bundle_and_verifies_host_lock_refusal(self):
        run_tour = ROOT / "SheepStation/test/webview/run-tour.sh"
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            app_bundle = tmp_path / "build/SheepStation.app"
            exe = app_bundle / "Contents/MacOS/SheepStation"
            exe.parent.mkdir(parents=True)
            exe.write_text("#!/bin/sh\nexit 0\n")
            exe.chmod(0o755)
            (app_bundle / "Contents/Info.plist").write_text("plist\n")

            bindir = tmp_path / "bin"
            bindir.mkdir()
            recorded_env = tmp_path / "recorded.env"
            pnpm = bindir / "pnpm"
            pnpm.write_text(
                "#!/usr/bin/env python3\n"
                "import json, os, sys\n"
                "from pathlib import Path\n"
                "Path(os.environ['RECORD_ENV']).write_text(\n"
                "    json.dumps({\n"
                "        'binary': os.environ['NS_SILICONSHEEP_UI_TEST_BINARY'],\n"
                "        'refusal_file': os.environ.get('NS_GOLDEN_HOST_REFUSAL_FILE', ''),\n"
                "        'nonce': os.environ.get('NS_GOLDEN_HOST_REFUSAL_NONCE', ''),\n"
                "        'gui_admitted': os.environ.get('NS_GUI_ADMITTED', ''),\n"
                "    })\n"
                ")\n"
                "mode = os.environ.get('FAKE_WDIO_MODE', 'pass')\n"
                "if mode == 'locked':\n"
                "    Path(os.environ['NS_GOLDEN_HOST_REFUSAL_FILE']).write_text(\n"
                "        json.dumps({'nonce': os.environ['NS_GOLDEN_HOST_REFUSAL_NONCE'],\n"
                "                    'state': 'locked', 'detail': 'console locked fixture', 'boundary': 'tour'})\n"
                "    )\n"
                "    sys.exit(1)\n"
                "if mode == 'bad-nonce':\n"
                "    Path(os.environ['NS_GOLDEN_HOST_REFUSAL_FILE']).write_text(\n"
                "        json.dumps({'nonce': 'wrong', 'state': 'locked', 'detail': 'forged', 'boundary': 'tour'})\n"
                "    )\n"
                "    sys.exit(1)\n"
                "sys.exit(0)\n"
            )
            pnpm.chmod(0o755)
            # Provide a minimal python3 shim for `python -m sse2e.ports` if e2e/.venv is absent,
            # or let real sse2e.ports run with a temp webdriver port root.
            base_env = {
                **os.environ,
                "PATH": f"{bindir}:{os.environ['PATH']}",
                "TMPDIR": str(tmp_path),
                "RECORD_ENV": str(recorded_env),
                "NS_GUI_LOCK_ROOT": str(tmp_path / "gui-lock"),
                "NS_E2E_WEBDRIVER_PORT_ROOT": str(tmp_path / "wd-ports"),
            }
            base_env.pop("NS_GUI_ADMITTED", None)

            # 1. APFS-cloned bundle binary isolates tour from the original build path.
            res = subprocess.run(
                ["bash", str(run_tour), "--binary", str(exe), "--fixture-state", "empty"],
                env={**base_env, "FAKE_WDIO_MODE": "pass"},
                text=True, capture_output=True, timeout=60,
            )
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
            rec = json.loads(recorded_env.read_text())
            cloned_bin = Path(rec["binary"])
            self.assertNotEqual(cloned_bin, exe.resolve())
            self.assertIn("siliconsheep-tour.", str(cloned_bin))
            self.assertTrue(str(cloned_bin).endswith("/SheepStation.app/Contents/MacOS/SheepStation"))
            self.assertTrue(cloned_bin.is_file())
            self.assertEqual(rec["gui_admitted"], "exclusive")

            # 2. Verified locked refusal emits TOUR-HOST-LOCKED: UNMEASURED and exits 3.
            locked = subprocess.run(
                ["bash", str(run_tour), "--binary", str(exe), "--all-states"],
                env={**base_env, "FAKE_WDIO_MODE": "locked"},
                text=True, capture_output=True, timeout=60,
            )
            self.assertEqual(locked.returncode, 3, locked.stdout + locked.stderr)
            self.assertIn("TOUR-HOST-LOCKED: UNMEASURED", locked.stdout)
            # Stopped after first locked state instead of running populated/unreadable.
            self.assertNotIn("SheepStation surface tour: populated", locked.stdout)

            # 3. Mismatched nonce is refused as FAIL (exit 1), never UNMEASURED.
            forged = subprocess.run(
                ["bash", str(run_tour), "--binary", str(exe), "--fixture-state", "empty"],
                env={**base_env, "FAKE_WDIO_MODE": "bad-nonce"},
                text=True, capture_output=True, timeout=60,
            )
            self.assertEqual(forged.returncode, 1, forged.stdout + forged.stderr)
            self.assertNotIn("TOUR-HOST-LOCKED: UNMEASURED", forged.stdout)

    def test_e2e_offline_runs_docs_and_e2e_test_without_building(self):
        result, calls = self.run_tier(tier="e2e-offline", configured=False, e2e_venv=True,
                                      platform="Darwin")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("GATE e2e-test prerequisites: PASS", result.stdout)
        self.assertIn("GATE doc gates (links + conflicts + claim references): PASS", result.stdout)
        self.assertIn("GATE e2e-test (offline): PASS (10 passed in 0.10s", result.stdout)
        self.assertIn("GATE e2e-test (host integration): PASS (3 passed in 0.05s", result.stdout)
        self.assertIn("GATES e2e-offline: PASS (4/4 gates", result.stdout)
        self.assertEqual([line.split()[-1] for line in calls.splitlines()],
                         ["e2e-test", "e2e-test-host-integration"])
        self.assertNotIn("build-ss", result.stdout)
        self.assertNotIn("test-jit", result.stdout)

    def test_e2e_offline_linux_uses_one_full_collection(self):
        result, calls = self.run_tier(tier="e2e-offline", configured=False, e2e_venv=True,
                                      platform="Linux")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("GATES e2e-offline: PASS (3/3 gates", result.stdout)
        self.assertEqual([line.split()[-1] for line in calls.splitlines()], ["e2e-test"])

    def test_e2e_offline_requires_host_verdict_on_darwin(self):
        for verdict, output in (
            ("UNMEASURED", "E2E-HOST: UNMEASURED (required host fixtures skipped)\n"),
            ("FAIL", "1 failed in 0.03s\n"),
        ):
            with self.subTest(verdict=verdict):
                result, _ = self.run_tier(tier="e2e-offline", configured=False, e2e_venv=True,
                                          platform="Darwin", e2e_host_status=2,
                                          e2e_host_output=output)
                self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn(f"GATE e2e-test (host integration): {verdict}", result.stdout)
                self.assertIn(f"GATES e2e-offline: {verdict}", result.stdout)

    def test_e2e_offline_without_venv_is_unmeasured(self):
        result, calls = self.run_tier(tier="e2e-offline", configured=False, e2e_venv=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("GATE e2e-test prerequisites: UNMEASURED", result.stdout)
        self.assertIn("GATES e2e-offline: UNMEASURED", result.stdout)
        self.assertNotIn("e2e-test", calls)

    def test_e2e_offline_prerequisites_need_cargo(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            venv = root / "e2e/.venv"
            (venv / "bin").mkdir(parents=True)
            (venv / ".installed").write_text("installed\n")
            bindir = root / "bin"
            bindir.mkdir()
            for tool in (venv / "bin/python", bindir / "cargo"):
                tool.write_text("#!/bin/sh\nexit 0\n")
                tool.chmod(0o755)
            # Run the shipped function alone: GATES_LIB_ONLY stops before it is defined, and a
            # full tier run would inherit PATH, where a host cargo would hide the refusal.
            body = re.search(r"^gates_e2e_offline_prereqs\(\) \{\n.*?^\}\n", GATES.read_text(), re.M | re.S)
            self.assertIsNotNone(body)
            script = body.group(0) + 'NS_DIR="$1"; PATH="$2"; gates_e2e_offline_prereqs'
            for path, status in ((bindir, 0), (root / "empty", 1)):
                with self.subTest(status=status):
                    result = subprocess.run(
                        ["bash", "-c", script, "fixture", str(root), str(path)],
                        text=True, capture_output=True, timeout=60)
                    self.assertEqual(result.returncode, status, result.stdout + result.stderr)
                    self.assertEqual("cargo missing" in result.stdout, status == 1)

    def test_e2e_offline_pytest_failure_is_fail(self):
        result, _ = self.run_tier(
            tier="e2e-offline", configured=False, e2e_venv=True,
            e2e_test_status=1, e2e_test_output="1 failed, 9 passed in 0.12s\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("GATE e2e-test (offline): FAIL", result.stdout)
        self.assertIn("GATES e2e-offline: FAIL", result.stdout)

    def test_golden_runs_real_target_after_doctor_and_forwards_work_args(self):
        result, calls = self.run_tier(tier="golden")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("GATE golden path readiness: PASS", result.stdout)
        self.assertIn("GATE e2e-golden-path (SheepStation golden journey): PASS", result.stdout)
        self.assertLess(calls.index("sheep doctor"), calls.index("e2e-golden-path"))
        self.assertIn("GOLDEN_ARGS=", calls)
        self.assertFalse(result.boot_lock_exists)

    def test_golden_readiness_refusal_is_unmeasured_and_stops_before_boot(self):
        result, calls = self.run_tier(tier="golden", golden_doctor_rc=1,
                                      golden_doctor_unmeasured=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("GATE golden path readiness: UNMEASURED", result.stdout)
        self.assertNotIn("e2e-golden-path", calls)

    def test_golden_doctor_unexpected_failure_is_fail_not_unmeasured(self):
        result, calls = self.run_tier(tier="golden", golden_doctor_rc=2)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("GATE golden path readiness: FAIL", result.stdout)
        self.assertIn("doctor failed unexpectedly (rc=2)", result.stdout)
        self.assertNotIn("e2e-golden-path", calls)

    def test_golden_existing_boot_lock_is_unmeasured_and_preserved(self):
        result, calls = self.run_tier(tier="golden", golden_lock_busy=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("GATE e2e-golden-path (SheepStation golden journey): UNMEASURED",
                      result.stdout)
        self.assertNotIn("e2e-golden-path", calls)
        self.assertTrue(result.boot_lock_exists)
        self.assertRegex(result.boot_lock_owner, r"\Apid=\d+\npurpose=fixture owner\nmode=exclusive\n\Z")

    def test_golden_locked_desktop_verdict_is_unmeasured(self):
        # #2501: make exits 2 for any recipe failure; the driver's last verdict line names a
        # measured desktop lock, which is a host condition rather than a product FAIL.
        result, _ = self.run_tier(
            tier="golden", golden_make_status=2,
            golden_make_output="Error: Console is hidden\n"
                               "GOLDEN-PATH: UNMEASURED host-desktop-locked stage=console-interaction\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("GATE e2e-golden-path (SheepStation golden journey): UNMEASURED "
                      "(host desktop locked (current-user console) at stage=console-interaction",
                      result.stdout)

    def test_golden_load_confounded_shutdown_verdict_is_unmeasured(self):
        # #2502: the install stage's shutdown wait reached its cap while the guest was still
        # progressing on a loaded host; the driver's last verdict line names that reason.
        result, _ = self.run_tier(
            tier="golden", golden_make_status=2,
            golden_make_output="UNMEASURED: mutated-target: UNMEASURED: load-confounded\n"
                               "GOLDEN-PATH: UNMEASURED load-confounded-shutdown stage=install\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("GATE e2e-golden-path (SheepStation golden journey): UNMEASURED "
                      "(load-confounded shutdown at stage=install", result.stdout)
        # A later FAIL line still wins, and the line cannot turn a PASS into UNMEASURED.
        result, _ = self.run_tier(
            tier="golden", golden_make_status=2,
            golden_make_output="GOLDEN-PATH: UNMEASURED load-confounded-shutdown stage=install\n"
                               "GOLDEN-PATH: FAIL stage=install\n")
        self.assertIn("GATE e2e-golden-path (SheepStation golden journey): FAIL", result.stdout)
        result, _ = self.run_tier(
            tier="golden",
            golden_make_output="GOLDEN-PATH: UNMEASURED load-confounded-shutdown stage=install\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_golden_failure_and_stray_verdict_lines_stay_fail(self):
        # A real FAIL, an UNMEASURED line superseded by a later FAIL line, and no verdict at
        # all (unknown lock state, crashed driver) must all remain FAIL.
        for output in ("GOLDEN-PATH: FAIL stage=console-interaction\n",
                       "GOLDEN-PATH: UNMEASURED host-desktop-locked stage=create\n"
                       "GOLDEN-PATH: FAIL stage=console-interaction\n",
                       "Console is hidden; host desktop lock state UNKNOWN\n",
                       "  GOLDEN-PATH: UNMEASURED host-desktop-locked stage=create\n"):
            with self.subTest(output=output):
                result, _ = self.run_tier(tier="golden", golden_make_status=2,
                                          golden_make_output=output)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("GATE e2e-golden-path (SheepStation golden journey): FAIL",
                              result.stdout)

    def test_golden_verdict_line_cannot_turn_a_pass_unmeasured(self):
        result, _ = self.run_tier(
            tier="golden", golden_make_output="GOLDEN-PATH: UNMEASURED host-desktop-locked stage=x\n")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("GATE e2e-golden-path (SheepStation golden journey): PASS", result.stdout)

    def test_task_runs_ci_target_and_reports_complete_count(self):
        result, calls = self.run_tier()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(sum(line.endswith(" check-portable") for line in calls.splitlines()), 1)
        self.assertIn("GATE portable machine suite (CI check-portable): PASS (2/2", result.stdout)
        self.assertEqual(result.fixture_auxiliary_calls, ["called"])
        self.assertIn("GATE observer coverage scope: UNMEASURED", result.stdout)
        scope = next(gate for gate in result.gate_receipt["gates"]
                     if gate["name"] == "observer coverage scope")
        self.assertEqual(scope["status"], "UNMEASURED")
        self.assertEqual(result.gate_receipt["status"], "PASS")
        self.assertEqual(result.gate_receipt["gate_status"], "PASS")
        self.assertIn("GATES task: PASS", result.stdout)
        workflow = (ROOT / ".github/workflows/machine-tests.yml").read_text()
        self.assertIn("run: make -C SheepShaver/src/machine check-portable", workflow)
        # The scorer lives outside SheepShaver/: its consumed input must itself
        # trigger the automatic test route on both pull_request and push.
        tool_workflow = (ROOT / ".github/workflows/tool-tests.yml").read_text()
        self.assertEqual(tool_workflow.count('      - "tools/gates.sh"'), 2)

    def test_default_task_leaves_ci_certified_steps_and_batch_to_ci_and_inner(self):
        # Ken, 2026-11-07: CI certifies check-portable and test-rom-compat-plan; plain
        # test-jit replaces the batch run outside `inner`. The verdict must say so.
        result, calls = self.run_tier(ci_steps=False, machine_ci=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("check-portable", calls)
        self.assertNotIn("test-rom-compat-plan", calls)
        self.assertNotIn("GATE test-jit (batch)", result.stdout)
        self.assertIn("GATE test-jit (plain, authoritative): PASS", result.stdout)
        task_lines = calls.splitlines()
        build_idx = next(i for i, l in enumerate(task_lines) if l.endswith(" build-ss"))
        jit_idx = next(i for i, l in enumerate(task_lines) if l.endswith(" -j 2 test-jit"))
        self.assertLess(build_idx, jit_idx, task_lines)
        self.assertRegex(result.stdout, r"GATES task: PASS \(.*CI-certified: check-portable, test-rom-compat-plan")
        inner, inner_calls = self.run_tier(tier="inner", ci_steps=False, machine_ci=True)
        self.assertEqual(inner.returncode, 0, inner.stdout + inner.stderr)
        self.assertIn("GATE test-jit (batch): PASS", inner.stdout)
        inner_lines = inner_calls.splitlines()
        ibuild_idx = next(i for i, l in enumerate(inner_lines) if l.endswith(" build-ss"))
        ijit_idx = next(i for i, l in enumerate(inner_lines) if l.endswith(" -j 2 test-jit"))
        self.assertLess(ibuild_idx, ijit_idx, inner_lines)
        self.assertNotIn("CI-certified", inner.stdout)

    def test_ci_certified_steps_run_locally_when_ci_would_not(self):
        # No changed path matches machine-tests.yml's filter (and here the workflow is
        # absent too), so CI would not run them: the task tier must, as before.
        result, calls = self.run_tier(ci_steps=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("GATE portable machine suite (CI check-portable): PASS", result.stdout)
        self.assertIn("GATE test-rom-compat-plan: PASS", result.stdout)
        self.assertIn("running check-portable and test-rom-compat-plan locally", result.stdout)
        self.assertNotIn("CI-certified", result.stdout)

    def test_machine_ci_trigger_follows_the_workflow_filter(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            shutil.copy2(GATES, root / "tools/gates.sh")
            wf = root / ".github/workflows/machine-tests.yml"
            wf.parent.mkdir(parents=True)
            shutil.copy2(ROOT / ".github/workflows/machine-tests.yml", wf)
            init_fixture_repo(root)
            subprocess.run(["git", "update-ref", "refs/remotes/origin/main", "HEAD"], cwd=root, check=True, timeout=60)

            def run_trigger():
                return subprocess.run(["bash", "-c", 'source "$1"; gates_machine_ci_triggered',
                                       "f", str(root / "tools/gates.sh")], cwd=root,
                                      env={**os.environ, "GATES_LIB_ONLY": "1"},
                                      text=True, capture_output=True, timeout=120)

            def probe(rel):
                path = root / rel
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("x\n")
                try:
                    return run_trigger()
                finally:
                    path.unlink()

            # Empty baseline diff (HEAD == origin/main) fails safe to local run (rc=1).
            baseline = run_trigger()
            self.assertEqual(baseline.returncode, 1, baseline.stdout + baseline.stderr)

            for rel, want in (("SheepShaver/src/machine/dev.cpp", 0),
                              ("SheepShaver/src/kpx_cpu/src/x.cpp", 0),
                              ("SheepShaver/src/Unix/nvram_native_wire.cpp", 0),
                              ("SheepShaver/src/Unix/main_unix.cpp", 0),
                              ("SheepShaver/src/Unix/sysdeps.h", 0),
                              ("SheepShaver/src/Unix/serial_unix.cpp", 0),
                              ("SheepShaver/src/dummy/ati_pm4_host_platform_dummy.cpp", 0),
                              ("SheepShaver/src/ns_bootstack_resource_runtime.cpp", 0),
                              ("SheepShaver/src/macos_util.cpp", 0),
                              ("SheepShaver/src/EthernetDriverFull.i", 0),
                              ("SheepShaver/src/VideoDriverNativeStub.i", 0),
                              ("SheepShaver/src/disk.cpp", 0),
                              ("SheepShaver/src/CrossPlatform/vm_alloc.cpp", 0),
                              ("SheepShaver/src/SDL/video_sdl3.cpp", 0),
                              ("docs/newworld-boot/fixtures/nvram-recovery-plan-v1.bin", 0),
                              ("docs/newworld-boot/fixtures/nvram-recovery-resume-v1.bin", 0),
                              ("SheepShaver/src/machine/NOTES.md", 3),       # !**/*.md
                              ("SheepShaver/src/sheepssl/bridge.cpp", 3),    # non-machine change
                              ("SheepStation/src/App.tsx", 3)):              # non-machine change
                with self.subTest(path=rel):
                    got = probe(rel)
                    self.assertEqual(got.returncode, want, f"{rel}: {got.stdout}{got.stderr}")
            wf.unlink()
            self.assertEqual(probe("SheepShaver/src/machine/dev.cpp").returncode, 1)   # fail safe

    def test_non_machine_change_skips_ci_steps_locally_unless_forced_or_unreadable(self):
        # A clean branch diff touching zero machine-tests.yml inputs skips both
        # check-portable and test-rom-compat-plan without claiming CI certification.
        result, calls = self.run_tier(
            ci_steps=False, machine_ci=True,
            machine_ci_path="SheepShaver/src/sheepssl/bridge.cpp",
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("check-portable", calls)
        self.assertNotIn("test-rom-compat-plan", calls)
        self.assertNotIn("CI-certified", result.stdout)
        self.assertIn("check-portable and test-rom-compat-plan skipped: no machine-tests.yml inputs changed",
                      result.stdout)

        # NS_GATES_RUN_CI_STEPS=1 still forces both locally.
        forced, forced_calls = self.run_tier(
            ci_steps=True, machine_ci=True,
            machine_ci_path="SheepShaver/src/sheepssl/bridge.cpp",
        )
        self.assertEqual(forced.returncode, 0, forced.stdout + forced.stderr)
        self.assertIn("GATE portable machine suite (CI check-portable): PASS", forced.stdout)
        self.assertIn("GATE test-rom-compat-plan: PASS", forced.stdout)
        self.assertNotIn("CI-certified", forced.stdout)
        self.assertIn("check-portable", forced_calls)
        self.assertIn("test-rom-compat-plan", forced_calls)

        # An empty baseline diff (rc=1) still fails safe by running both locally.
        empty_diff, empty_calls = self.run_tier(
            ci_steps=False, machine_ci=True, machine_ci_path=None,
        )
        self.assertEqual(empty_diff.returncode, 0, empty_diff.stdout + empty_diff.stderr)
        self.assertIn("GATE portable machine suite (CI check-portable): PASS", empty_diff.stdout)
        self.assertIn("GATE test-rom-compat-plan: PASS", empty_diff.stdout)
        self.assertIn("running check-portable and test-rom-compat-plan locally", empty_diff.stdout)
        self.assertNotIn("CI-certified", empty_diff.stdout)
        self.assertIn("check-portable", empty_calls)
        self.assertIn("test-rom-compat-plan", empty_calls)

        # An unreadable/unparseable workflow on a non-machine change still fails safe (rc=1).
        for unreadable_wf in (False, "unreadable"):
            with self.subTest(machine_ci=unreadable_wf):
                unreadable, unreadable_calls = self.run_tier(
                    ci_steps=False, machine_ci=unreadable_wf,
                    machine_ci_path="SheepShaver/src/sheepssl/bridge.cpp",
                )
                self.assertEqual(unreadable.returncode, 0, unreadable.stdout + unreadable.stderr)
                self.assertIn("GATE portable machine suite (CI check-portable): PASS", unreadable.stdout)
                self.assertIn("GATE test-rom-compat-plan: PASS", unreadable.stdout)
                self.assertIn("running check-portable and test-rom-compat-plan locally", unreadable.stdout)
                self.assertNotIn("CI-certified", unreadable.stdout)
                self.assertIn("check-portable", unreadable_calls)
                self.assertIn("test-rom-compat-plan", unreadable_calls)

    def test_opt_in_runs_ci_certified_steps_locally(self):
        result, calls = self.run_tier(ci_steps=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("GATE portable machine suite (CI check-portable): PASS", result.stdout)
        self.assertIn("GATE test-rom-compat-plan: PASS", result.stdout)
        self.assertNotIn("CI-certified", result.stdout)

    def test_task_refuses_registered_observer_surface_before_build(self):
        # A compiled observer driver is a registry input. Plain task must not
        # begin ordinary gates and make a missing observer receipt look green.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            shutil.copy2(GATES, root / "tools/gates.sh")
            shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
            shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt",
                         root / "tools/observer-tier-surfaces.txt")
            selected = root / "SheepShaver/tools/tests/test_nk_dr_stack_transition_observer.py"
            selected.parent.mkdir(parents=True)
            selected.write_text("baseline\n")
            materialize_observer_registry(root)
            # A configured tree, so the pre-lock build-configuration preflight passes and
            # this test reaches the observer selection it is about.
            (root / "SheepShaver/src/Unix").mkdir(parents=True, exist_ok=True)
            (root / "SheepShaver/src/Unix/Makefile").write_text("all:\n\ttrue\n")
            init_fixture_repo(root)
            subprocess.run(["git", "update-ref", "refs/remotes/origin/main", "HEAD"],
                           cwd=root, check=True, timeout=60)
            selected.write_text("changed observer driver\n")
            subprocess.run(["git", "add", str(selected.relative_to(root))], cwd=root, check=True, timeout=60)
            subprocess.run(["git", "commit", "-qm", "observer driver change"], cwd=root, check=True, timeout=60)
            for tier, composite in (("task", "task-observer"),
                                    ("full", "full-observer")):
                with self.subTest(tier=tier):
                    result = subprocess.run(["bash", str(root / "tools/gates.sh"), tier],
                                            env={**os.environ, "GATES_TMPDIR": str(root / f"logs-{tier}")},
                                            text=True, capture_output=True, timeout=120)
                    self.assertEqual(result.returncode, 1)
                    self.assertIn("GATE observer coverage selection: UNMEASURED", result.stdout)
                    self.assertIn("test_nk_dr_stack_transition_observer.py", result.stdout)
                    self.assertIn(f"tools/gates.sh {composite}", result.stdout)
                    self.assertNotIn("GATE build-ss", result.stdout)

    def test_full_without_oldworld_assets_is_unmeasured_not_fail(self):
        """#2527: a contributor with only the 9.2.2 media completes `full`; the OldWorld boot
        is named UNMEASURED (never PASS, never FAIL) and is not attempted."""
        result, calls = self.run_tier(tier="full", node_modules=True, oldworld_assets="missing")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("GATE e2e (Mac OS 9.2.2 NewWorld lifecycle): PASS", result.stdout)
        self.assertIn("GATE e2e-oldworld (paravirtual OldWorld smoke): UNMEASURED", result.stdout)
        self.assertIn("rom iso", result.stdout)
        self.assertNotIn("e2e-oldworld", calls)
        self.assertIn("GATE e2e-smoke-offline (SheepStation check + build): PASS", result.stdout)
        self.assertIn("GATE e2e-smoke-tour (SheepStation surface tour): PASS", result.stdout)
        self.assertRegex(result.stdout, r"GATES full: PASS \(.*optional UNMEASURED: e2e-oldworld")
        gate = next(g for g in result.gate_receipt["gates"]
                    if g["name"] == "e2e-oldworld (paravirtual OldWorld smoke)")
        self.assertEqual(gate["status"], "UNMEASURED")

    def test_full_strips_gates_runner_env_before_e2e_and_keeps_admission(self):
        result, _ = self.run_tier(
            tier="full",
            node_modules=True,
            oldworld_assets="missing",
            extra_env={
                "NS_GATES_RUN_CI_STEPS": "1",
                "NS_GATES_LOCK_MODE": "shared",
                "NS_GATES_LOCK_WAIT": "120",
                "NS_GATES_TOOL_JOBS": "2",
                "NS_BOOT_ADMITTED": "shared",
            },
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        env_lines = set(result.e2e_env.splitlines())
        for leaked in (
            "NS_GATES_RUN_CI_STEPS=1",
            "NS_GATES_LOCK_MODE=shared",
            "NS_GATES_LOCK_WAIT=120",
            "NS_GATES_TOOL_JOBS=2",
        ):
            self.assertNotIn(leaked, env_lines)
        self.assertIn("NS_BOOT_ADMITTED=shared", env_lines)

    def test_missing_auxiliary_runner_is_not_a_portable_pass(self):
        result, _ = self.run_tier(omit_auxiliary_runner=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(result.fixture_auxiliary_calls, [])
        self.assertIn("test_ata_production_memory_join.py", result.stdout)
        self.assertIn("portable machine suite (CI check-portable): UNMEASURED", result.stdout)
        self.assertNotIn("GATES task: PASS", result.stdout)

    def test_auxiliary_runner_nonzero_stops_portable_route(self):
        result, _ = self.run_tier(auxiliary_status=1)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(result.fixture_auxiliary_calls, ["called"])
        self.assertNotIn("PASS test_legacy", result.stdout)
        self.assertNotIn("GATES task: PASS", result.stdout)

    def test_full_with_oldworld_assets_runs_the_boot_as_before(self):
        result, calls = self.run_tier(tier="full", node_modules=True, oldworld_assets="present")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("GATE e2e-oldworld (paravirtual OldWorld smoke): PASS", result.stdout)
        self.assertIn("e2e-oldworld", calls)
        self.assertNotIn("optional UNMEASURED", result.stdout)

    def test_portable_fixture_rebuilds_after_newer_source(self):
        result, calls = self.run_tier(force_stale_source=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("GATE portable machine suite (CI check-portable): PASS (2/2", result.stdout)
        # Initial setup builds both binaries, then check-portable's stale retry
        # must run their real recipes again after removing them.
        self.assertEqual(result.fixture_rebuilds.count("test_legacy"), 2)
        self.assertEqual(result.fixture_rebuilds.count("test_late"), 2)

    def test_failure_outside_legacy_recipe_is_not_hidden(self):
        old, old_calls = self.run_tier(late_status=1, tier="inner")
        self.assertEqual(old.returncode, 0, old.stdout)
        self.assertNotIn("check-portable", old_calls)
        new, new_calls = self.run_tier(late_status=1)
        self.assertNotEqual(new.returncode, 0)
        self.assertIn("FAIL test_late", new.stdout)
        self.assertIn("GATES task: FAIL", new.stdout)
        self.assertNotIn("GATES task: PASS", new.stdout)

    def test_build_failure_is_unmeasured_not_pass_or_test_failure(self):
        result, calls = self.run_tier(build_failure=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("NOT A TEST RESULT", result.stdout)
        self.assertIn("GATES task: UNMEASURED", result.stdout)
        self.assertNotIn("GATES task: PASS", result.stdout)

    def test_unconfigured_tree_is_unmeasured_before_the_lock(self):
        with tempfile.TemporaryDirectory() as lock:
            result, calls = self.run_tier(configured=False, extra_env={"NS_GATES_LOCK_ROOT": lock})
            self.assertFalse(os.path.exists(os.path.join(lock, "history.log")),
                             "the preflight must refuse before the host gate lock is queued")
        self.assertEqual(result.returncode, 2)
        self.assertIn("GATE build configuration (pre-lock): UNMEASURED (tree not configured", result.stdout)
        self.assertIn("GATES task: UNMEASURED", result.stdout)
        self.assertEqual(calls, "")

    def test_unconfigured_tree_old_order_is_build_ss_unmeasured(self):
        # Fallback: NS_GATES_PRELOCK_PREFLIGHT=0 restores the pre-2026-11-12 order.
        result, calls = self.run_tier(configured=False, extra_env={"NS_GATES_PRELOCK_PREFLIGHT": "0"})
        self.assertNotEqual(result.returncode, 0)
        self.assertNotIn("build configuration (pre-lock)", result.stdout)
        self.assertIn("GATE build-ss: UNMEASURED", result.stdout)
        self.assertIn("tree not configured", result.stdout)
        self.assertIn("GATES task: UNMEASURED", result.stdout)
        self.assertEqual(calls, "")

    def test_stale_configure_refuses_before_lock_and_observer_route(self):
        # 2026-11-12 (/tmp/gates.PyuCyH): task-observer ran 9 min of tool units, then
        # build-ss hit the #1197 FATAL in 1 s. Both the lock and the route now wait.
        with tempfile.TemporaryDirectory() as lock:
            result, calls = self.run_tier(tier="task-observer", stale_configure=True,
                                          extra_env={"NS_GATES_LOCK_ROOT": lock})
            self.assertFalse(os.path.exists(os.path.join(lock, "history.log")))
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertIn("GATE build configuration (pre-lock): UNMEASURED (stale configure: m4/ax.m4 newer",
                      result.stdout)
        self.assertIn("NO_CONFIGURE=1 ./autogen.sh", result.stdout)
        self.assertNotIn("observer coverage mode", result.stdout)
        self.assertIn("GATES task-observer: UNMEASURED", result.stdout)
        self.assertEqual(calls, "")
        names = [g["name"] for g in result.gate_receipt["gates"]]
        self.assertEqual(names, ["build configuration (pre-lock)"])
        # The receipt's recorded exit agrees with the process exit.
        self.assertEqual(result.gate_receipt["exit_status"], 2)

    def test_current_configure_passes_the_preflight_silently(self):
        result, _ = self.run_tier()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("build configuration (pre-lock)", result.stdout)

    def test_preflight_fails_open_on_a_makefile_without_the_rule(self):
        # The make rule stays the authority; an unreadable rule never blocks a run.
        with tempfile.TemporaryDirectory() as tmp:
            unix = Path(tmp) / "SheepShaver/src/Unix"
            unix.mkdir(parents=True)
            (unix / "Makefile").write_text("all:\n\ttrue\n")
            out = subprocess.run(["bash", "-c", 'source "$0"; NS_DIR="$1/SheepShaver"; gates_build_config_preflight',
                                  str(GATES), tmp],
                                 env={**os.environ, "GATES_LIB_ONLY": "1"}, text=True, capture_output=True, timeout=120)
            self.assertEqual((out.returncode, out.stdout), (0, ""), out.stderr)

    def preflight_with_input_offset(self, offset_ns, newer="Makefile.in"):
        # Makefile at a whole second; `newer` offset_ns later (negative = older).
        with tempfile.TemporaryDirectory() as tmp:
            unix = Path(tmp) / "SheepShaver/src/Unix"
            (unix / "m4").mkdir(parents=True)
            (unix / "Makefile").write_text("Makefile: Makefile.in configure.ac $(wildcard m4/*.m4)\n")
            for name in ("Makefile.in", "configure.ac", "m4/a.m4"):
                (unix / name).write_text("input\n")
            base = 2_000_000_000 * 10**9
            for name in ("Makefile", "Makefile.in", "configure.ac", "m4/a.m4"):
                os.utime(unix / name, ns=(base, base))
            os.utime(unix / newer, ns=(base + offset_ns, base + offset_ns))
            # cwd holds a decoy m4/ so an unanchored glob would be caught.
            (Path(tmp) / "m4").mkdir()
            (Path(tmp) / "m4/decoy.m4").write_text("x\n")
            return subprocess.run(["bash", "-c", 'source "$0"; NS_DIR="$1/SheepShaver"; gates_build_config_preflight',
                                   str(GATES), tmp], cwd=tmp,
                                  env={**os.environ, "GATES_LIB_ONLY": "1"}, text=True, capture_output=True, timeout=120)

    def test_preflight_timestamp_rule_matches_make_381(self):
        # /usr/bin/make 3.81 compares whole seconds: equal or sub-second newer inputs are
        # "up to date", a whole second newer FATALs. The preflight must agree under ANY
        # bash (bash 5's -nt is sub-second; the Linux CI runner has bash 5), and above
        # all must never refuse a tree make would build. Under ANY `stat` too: see
        # test_preflight_ignores_a_rounding_stat (uutils rounds, #2946).
        for offset, rc in ((-10**9, 0), (0, 0), (999_999_999, 0), (10**9, 2)):
            with self.subTest(offset_ns=offset):
                out = self.preflight_with_input_offset(offset)
                self.assertEqual(out.returncode, rc, out.stdout + out.stderr)
                if rc:
                    self.assertIn("stale configure: Makefile.in newer", out.stdout)
        # The m4 glob is anchored at src/Unix even when the caller's cwd has an m4/ dir.
        out = self.preflight_with_input_offset(10**9, newer="m4/a.m4")
        self.assertEqual(out.returncode, 2, out.stdout + out.stderr)
        self.assertIn("stale configure: m4/a.m4 newer", out.stdout)

    def with_fake_tool(self, name, script, offset_ns):
        # Put a fake `name` first on the PATH the preflight subprocess inherits.
        with tempfile.TemporaryDirectory() as bindir:
            fake = Path(bindir) / name
            fake.write_text(script)
            fake.chmod(0o755)
            old = os.environ["PATH"]
            os.environ["PATH"] = f"{bindir}:{old}"
            try:
                return self.preflight_with_input_offset(offset_ns)
            finally:
                os.environ["PATH"] = old

    def test_preflight_ignores_a_rounding_stat(self):
        # CI tool-units 2026-11-12 (#2946): uutils coreutils `stat -c %Y` ROUNDS to the
        # nearest second (2000000000.999999999 -> 2000000001; GNU floors), so a stat-based
        # check refused an input 0.999999999 s newer, which make 3.81 accepts. This shim
        # reproduces that stat on any host (GNU, BSD, uutils alike), so the verdict is
        # pinned without uutils installed: the preflight must not consult `stat` at all.
        rounding = ('#!/bin/sh\nfor a; do f=$a; done\n'
                    'case "$f" in */Makefile) echo 2000000000 ;; *) echo 2000000001 ;; esac\n')
        out = self.with_fake_tool("stat", rounding, 999_999_999)
        self.assertEqual((out.returncode, out.stdout), (0, ""), out.stderr)

    def test_preflight_fails_open_when_mtime_is_unreadable(self):
        # The mtime reader failing must not refuse: the make rule decides.
        out = self.with_fake_tool("python3", "#!/bin/sh\nexit 1\n", 10**9)
        self.assertEqual((out.returncode, out.stdout), (0, ""), out.stderr)

    def test_only_exit_2_from_the_preflight_refuses(self):
        # An unexpected error inside the check (set -u, a missing tool) fails open.
        text = GATES.read_text()
        block = text[text.index("# ---- build configuration: refuse BEFORE queueing"):]
        block = block[:block.index("esac")]
        self.assertIn("if [[ $? -eq 2 ]]; then", block)
        self.assertIn("VERDICT_EXIT=2", block)

    def test_non_building_tiers_skip_the_build_preflight(self):
        # docs/tools/observer/product tiers build nothing in gates.sh, so an unconfigured
        # tree must not refuse them here. Pin the tier list rather than run each tier.
        text = GATES.read_text()
        block = text[text.index("# ---- build configuration: refuse BEFORE queueing"):]
        block = block[:block.index("esac")]
        self.assertIn("    inner|task|task-observer|full|full-observer)\n", block)
        for tier in ("docs", "tools", "host-cpp", "e2e-offline", "observer", "observer-fast",
                     "observer-full", "product-smoke", "golden", "nvram"):
            self.assertNotRegex(block, rf"[|( ]{tier}[|)]")


class NewestSourcePick(unittest.TestCase):
    """#1989: check-portable's newest-source pick must not depend on ls order.

    The old `ls -t *.cpp *.h ../include/*.h | head -1` misordered on BSD ls:
    this directory has no *.h, so ls received a literal "*.h" operand. With a
    missing operand in the list, BSD ls returned an older ../include header
    ahead of a newer .cpp. The binaries then counted as fresh and were not
    rebuilt. These fixtures set explicit mtimes, so the verdict does not depend
    on filesystem timestamp resolution or on which ls is installed.
    """

    BASE = 1_700_000_000

    def check_portable(self, sources):
        with tempfile.TemporaryDirectory() as tmp:
            machine = Path(tmp) / "SheepShaver/src/machine"
            include = machine.parent / "include"
            machine.mkdir(parents=True)
            include.mkdir()
            rebuilds = Path(tmp) / "rebuilds"
            recipes = ""
            for name in ("test_legacy", "test_late"):
                recipes += (f"{name}:\n"
                            f"\t@printf '%s\\n' '#!/bin/sh' 'exit 0' > $@; chmod +x $@; echo $@ >> $(REBUILD_LOG)\n")
            (machine / "Makefile").write_text(MACHINE.read_text() +
                "\nTESTS_PORTABLE := test_legacy test_late\n"
                "AUTH_ADAPTER_VARIANTS :=\n"
                "AUTH_ADAPTER_VARIANT_COUNT := 0\n" + recipes)
            materialize_auxiliary_machine_fixture(machine)
            env = {**os.environ, "REBUILD_LOG": str(rebuilds)}
            subprocess.run(["make", "-C", str(machine), "test_legacy", "test_late"],
                           env=env, check=True, capture_output=True, timeout=120)
            for binary in ("test_legacy", "test_late"):
                os.utime(machine / binary, (self.BASE + 10, self.BASE + 10))
            for rel, offset in sources.items():
                path = machine / rel
                path.touch()
                os.utime(path, (self.BASE + offset, self.BASE + offset))
            result = subprocess.run(["make", "--no-print-directory", "-C", str(machine), "check-portable"],
                                    env=env, text=True, capture_output=True, timeout=120)
            result.rebuilds = rebuilds.read_text().splitlines()
            return result

    def test_newer_cpp_beats_older_include_headers_without_local_headers(self):
        # The layout PR #1988 produced: include headers older than the
        # binaries, one newer .cpp, and no *.h in the machine directory.
        result = self.check_portable({
            "test_x.cpp": 20,
            "../include/fmc_lanes_core.h": 5,
            "../include/fmc_lanes_hooks.h": 6,
        })
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("STALE BINARY test_legacy (older than test_x.cpp)", result.stdout)
        self.assertEqual(result.rebuilds.count("test_legacy"), 2)
        self.assertEqual(result.rebuilds.count("test_late"), 2)

    def test_newer_include_header_is_picked(self):
        result = self.check_portable({"test_x.cpp": 5, "../include/b.h": 20, "../include/a.h": 6})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("STALE BINARY test_legacy (older than ../include/b.h)", result.stdout)

    def test_mtime_tie_picks_first_in_documented_order(self):
        # Tie-break: *.cpp, then *.h, then ../include/*.h, each in C-locale order.
        result = self.check_portable({"b.cpp": 20, "a.cpp": 20, "../include/a.h": 20})
        self.assertIn("STALE BINARY test_legacy (older than a.cpp)", result.stdout)
        result = self.check_portable({"test_x.cpp": 1, "../include/b.h": 20, "../include/a.h": 20})
        self.assertIn("STALE BINARY test_legacy (older than ../include/a.h)", result.stdout)

    def test_all_sources_older_means_no_rebuild(self):
        result = self.check_portable({"test_x.cpp": 5, "../include/a.h": 6})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("STALE", result.stdout)
        self.assertEqual(result.rebuilds, ["test_legacy", "test_late"])


class ObserverComposition(unittest.TestCase):
    def run_sequence(self, route, fail_name=""):
        # Call the production sequences with a run_gate substitute. This proves
        # the fast route has only its declared cheap checks, full adds the tool
        # aggregate, and a failed prerequisite cannot fall through to either.
        script = '''
source "$1"
run_gate() {
    printf '%s\\n' "$1"
    [[ "$1" != "${FAIL_NAME:-}" ]]
}
gates_run_observer_''' + route + '''_gates
'''
        return subprocess.run(["bash", "-c", script, "fixture", str(GATES)],
                              env={**os.environ, "GATES_LIB_ONLY": "1", "FAIL_NAME": fail_name},
                              text=True, capture_output=True, timeout=120)

    def test_fast_and_full_sequences_have_declared_boundaries(self):
        passed = self.run_sequence("fast")
        self.assertEqual(passed.returncode, 0, passed.stderr)
        names = passed.stdout.splitlines()
        for name in ("observer prerequisites", "lane audit mutation controls",
                     "lane audit unit tests", "lane declarations",
                     "observer runner inventory"):
            self.assertIn(name, names)
        self.assertNotIn("observer tool units (CI test-tools-ci)", names)
        full = self.run_sequence("full")
        self.assertEqual(full.returncode, 0, full.stderr)
        self.assertIn("observer tool units (CI test-tools-ci)", full.stdout.splitlines())
        failed = self.run_sequence("fast", "lane audit unit tests")
        self.assertNotEqual(failed.returncode, 0)
        self.assertNotIn("lane declarations", failed.stdout.splitlines())
        self.assertNotIn("build-ss", failed.stdout)


class TaskObserverCompositeRoute(unittest.TestCase):
    def run_route(self, *, fail_observer=False, remove_helper=False, policy_change=False):
        # This is an actual task-observer invocation with synthetic external
        # gates. It proves CLI composition and receipt order without building
        # or booting an emulator.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            shutil.copy2(GATES, root / "tools/gates.sh")
            shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
            shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt",
                         root / "tools/observer-tier-surfaces.txt")
            (root / "SheepShaver/tools/core").mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / "SheepShaver/tools/core/ns_flock.py",
                         root / "SheepShaver/tools/core/ns_flock.py")
            materialize_observer_registry(root)
            gates = root / "tools/gates.sh"
            if remove_helper:
                text = gates.read_text()
                block = ('if [[ "$TIER" == "task-observer" ]]; then\n'
                         '    gates_run_observer_route fast || { verdict FAIL; exit 1; }\n'
                         'fi\n')
                self.assertIn(block, text)
                text = text.replace(block,
                                    'if [[ "$TIER" == "task-observer" ]]; then\n    :\nfi\n',
                                    1)
                gates.write_text(text)
            ns = root / "SheepShaver"
            (ns / "src/Unix").mkdir(parents=True, exist_ok=True)
            (ns / "src/Unix/Makefile").touch()
            (ns / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").parent.mkdir(parents=True, exist_ok=True)
            (ns / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").touch()
            (ns / "Makefile").write_text("test-tools-ci:\n\ttest_observer\n")
            for name, output in {
                "tests/lane-visibility-audit-test.py": "mutation harness: 1 cases against ppc-cpu.cpp\n  SURVIVED OK control-no-mutation\nall 1 mutation cases behaved as declared\n",
                "tests/test_lane_visibility_audit.py": ObserverScoring.unit(),
                "diagnostics/lane-visibility-audit.py": "lane-visibility-audit: all 1 declared instruments match their derived call sites, hosts and gating\n",
            }.items():
                body = "import os, sys\n"
                if name.endswith("lane-visibility-audit-test.py"):
                    body += "if os.environ.get('FAIL_OBSERVER') == '1': print('1 MUTATION TEST FAILURE'); sys.exit(1)\n"
                body += "print(" + repr(output) + ", end='')\n"
                (ns / "tools" / name).parent.mkdir(parents=True, exist_ok=True)
                (ns / "tools" / name).write_text(body)
            for doc in ("check_doc_links.py", "check_no_conflict_markers.py", "check_claim_references.py",
             "check_recipes.py"):
                (root / "tools" / doc).write_text("pass\n")
            bindir = root / "bin"; bindir.mkdir()
            shim = bindir / "make"
            shim.write_text('''#!/bin/bash
printf '%s\\n' "$*" >> "$CALLS"
case " $* " in
  *' -n test-tools-ci '*) echo 'python3 -m unittest test_observer' ;;
  *' test-tools-ci '*) printf 'test_one (test_observer.Fixture.test_one) ... ok\\n\\nRan 1 test in 0.001s\\n\\nOK\\n' ;;
  *' -n test-tool-runner-inventory '*) echo 'inventory plan' ;;
  *' test-tool-runner-inventory '*) printf 'RUNNER-INVENTORY automatic=1 manual_only=0 (CI gap) other_only=0\\nRan 1 test in 0.001s\\n\\nOK\\n' ;;
  *' check-portable '*) printf '  PASS test_portable\\ncheck-portable: all 1/1 portable tests built, ran and passed\\n' ;;
  *' test-jit '*) printf 'METRIC pass=1\\nMETRIC fail=0\\nMETRIC total=1\\nMETRIC score=100\\n' ;;
  *' test '*) echo 'ALL PASS synthetic machine suite' ;;
  *' build-ss '*) if [[ "${EXPECT_FULL_OBSERVER:-0}" == 1 ]] && ! grep -q 'test-tools-ci' "$CALLS"; then exit 91; fi; if [[ "${EXPECT_FAST_OBSERVER:-0}" == 1 ]] && ! grep -q 'test-tool-runner-inventory' "$CALLS"; then exit 92; fi ;;
  *' e2e-test-host-integration '*) echo '1 passed in 0.01s' ;;
  *' gate-poke-lint '*|*' test-rom-compat-plan '*|*' build-rom-harness '*|*' e2e-test '*) : ;;
esac
''')
            shim.chmod(0o755)
            init_fixture_repo(root)
            subprocess.run(["git", "update-ref", "refs/remotes/origin/main", "HEAD"], cwd=root, check=True, timeout=60)
            if policy_change:
                with (ns / "Makefile").open("a") as stream:
                    stream.write("# observer policy change\\n")
                subprocess.run(["git", "add", "SheepShaver/Makefile"], cwd=root, check=True, timeout=60)
                subprocess.run(["git", "commit", "-qm", "observer policy change"], cwd=root, check=True, timeout=60)
            logs = root / "logs"
            env = {**os.environ, "PATH": str(bindir) + os.pathsep + os.environ["PATH"],
                   "CALLS": str(root / "calls"), "GATES_TMPDIR": str(logs),
                   "EXPECT_FULL_OBSERVER": "1" if policy_change else "0",
                   "EXPECT_FAST_OBSERVER": "1",
                   "FAIL_OBSERVER": "1" if fail_observer else "0"}
            result = subprocess.run(["bash", str(gates), "task-observer"], cwd=root,
                                    env=env, text=True, capture_output=True, timeout=120)
            receipt = json.loads((logs / "invocation.json").read_text())
            calls = (root / "calls").read_text().splitlines() if (root / "calls").exists() else []
            return result, receipt, calls

    def test_cli_runs_fast_observer_then_task_and_retains_one_receipt(self):
        result, receipt, calls = self.run_route()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        names = [gate["name"] for gate in receipt["gates"]]
        self.assertIn("observer coverage mode", names)
        self.assertIn("build-ss", names)
        self.assertNotIn("observer tool units (CI test-tools-ci)", names)
        self.assertEqual(receipt["status"], "PASS")
        self.assertTrue(receipt["source_endpoint_equal"])
        self.assertLess(next(i for i, call in enumerate(calls) if "test-tool-runner-inventory" in call),
                        next(i for i, call in enumerate(calls) if "build-ss" in call))

    def test_policy_change_escalates_task_composite_to_full(self):
        result, receipt, calls = self.run_route(policy_change=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        names = [gate["name"] for gate in receipt["gates"]]
        self.assertIn("observer tool units (CI test-tools-ci)", names)
        self.assertLess(names.index("observer tool units (CI test-tools-ci)"), names.index("build-ss"))
        self.assertIn("observer mode: FULL (policy surface changed: SheepShaver/Makefile)", result.stdout)
        self.assertLess(next(i for i, call in enumerate(calls) if "test-tools-ci" in call),
                        next(i for i, call in enumerate(calls) if "build-ss" in call))

    def test_observer_failure_and_removed_helper_cannot_reach_build(self):
        failed, receipt, calls = self.run_route(fail_observer=True)
        self.assertNotEqual(failed.returncode, 0)
        self.assertEqual(receipt["status"], "FAIL")
        self.assertFalse(any("build-ss" in call for call in calls))
        mutant, receipt, calls = self.run_route(remove_helper=True)
        self.assertNotEqual(mutant.returncode, 0)
        self.assertIn("GATE build-ss: FAIL", mutant.stdout,
                      mutant.stdout + mutant.stderr + repr(calls) + repr(receipt))
        self.assertEqual(receipt["status"], "FAIL")

    def test_full_composite_route_is_declared_without_running_e2e(self):
        source = GATES.read_text()
        self.assertIn('"full-observer"', source)
        self.assertIn('if [[ "$TIER" == "full" || "$TIER" == "full-observer" ]]', source)


class ObserverCoverageSelection(unittest.TestCase):
    def policy_rename_mode(self, committed):
        """Return selector output after a protected path is renamed.

        diff.renames=true reproduces the user configuration that would hide
        the old policy path unless the selector explicitly disables renames.
        """
        temporary = tempfile.TemporaryDirectory()
        root = Path(temporary.name)
        (root / "tools").mkdir()
        shutil.copy2(GATES, root / "tools/gates.sh")
        shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt",
                     root / "tools/observer-tier-surfaces.txt")
        materialize_observer_registry(root)
        policy = root / "SheepShaver/Makefile"
        policy.write_text("protected observer policy\n")
        init_fixture_repo(root)
        subprocess.run(["git", "config", "diff.renames", "true"], cwd=root, check=True, timeout=60)
        subprocess.run(["git", "mv", "SheepShaver/Makefile", "SheepShaver/Makefile.moved"],
                       cwd=root, check=True, timeout=60)
        if committed:
            subprocess.run(["git", "commit", "-qm", "rename policy"], cwd=root, check=True, timeout=60)
        nested = root / "nested"; nested.mkdir()
        result = subprocess.run(
            ["bash", "-c", 'source "$1"; gates_observer_select_mode fast',
             "fixture", str(root / "tools/gates.sh")],
            cwd=nested, env={**os.environ, "GATES_LIB_ONLY": "1"},
            text=True, capture_output=True, timeout=120)
        return temporary, result

    def test_committed_policy_rename_escalates_to_full(self):
        temporary, result = self.policy_rename_mode(committed=True)
        try:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("FULL (policy surface changed: SheepShaver/Makefile)", result.stdout)
        finally:
            temporary.cleanup()

    def test_staged_policy_rename_escalates_to_full(self):
        temporary, result = self.policy_rename_mode(committed=False)
        try:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("FULL (policy surface changed: SheepShaver/Makefile)", result.stdout)
        finally:
            temporary.cleanup()

    def test_policy_deletion_escalates_from_a_subdirectory(self):
        # The selector must see a removed policy input from the repository root,
        # even when the caller is elsewhere. In particular it must not consult
        # the registry to decide whether the registry's own deletion is cheap.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            shutil.copy2(GATES, root / "tools/gates.sh")
            registry = root / "tools/observer-tier-surfaces.txt"
            shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt", registry)
            materialize_observer_registry(root)
            init_fixture_repo(root)
            registry.unlink()
            subprocess.run(["git", "rm", "tools/observer-tier-surfaces.txt"], cwd=root, check=True, timeout=60)
            nested = root / "nested"; nested.mkdir()
            result = subprocess.run(
                ["bash", "-c", 'source "$1"; gates_observer_select_mode fast',
                 "fixture", str(root / "tools/gates.sh")],
                cwd=nested, env={**os.environ, "GATES_LIB_ONLY": "1"},
                text=True, capture_output=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("FULL (policy surface changed: tools/observer-tier-surfaces.txt)", result.stdout)

    def test_selected_path_does_not_depend_on_external_match_or_dedup_tools(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            shutil.copy2(GATES, root / "tools/gates.sh")
            shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt",
                         root / "tools/observer-tier-surfaces.txt")
            (root / "SheepShaver/tools/core").mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / "SheepShaver/tools/core/ns_flock.py",
                         root / "SheepShaver/tools/core/ns_flock.py")
            materialize_observer_registry(root)
            selected = root / "SheepShaver/tools/tests/test_nk_dr_stack_transition_observer.py"
            selected.parent.mkdir(parents=True, exist_ok=True)
            init_fixture_repo(root)
            subprocess.run(["git", "update-ref", "refs/remotes/origin/main", "HEAD"], cwd=root, check=True, timeout=60)
            selected.write_text("selected\n")
            subprocess.run(["git", "add", str(selected.relative_to(root))], cwd=root, check=True, timeout=60)
            subprocess.run(["git", "commit", "-qm", "selected"], cwd=root, check=True, timeout=60)
            bindir = root / "bin"; bindir.mkdir()
            # A former grep-based selection could turn this execution failure
            # into no-match through `|| true`. The literal Bash comparison has
            # no matcher subprocess to fail.
            for program in ("grep", "awk"):
                tool = bindir / program
                tool.write_text("#!/bin/sh\nexit 2\n")
                tool.chmod(0o755)
            command = 'source "$1"; gates_task_observer_scope'
            result = subprocess.run(["bash", "-c", command, "fixture", str(root / "tools/gates.sh")],
                                    cwd=root,
                                    env={**os.environ, "GATES_LIB_ONLY": "1",
                                         "PATH": str(bindir) + os.pathsep + os.environ["PATH"]},
                                    text=True, capture_output=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(result.stdout, "SheepShaver/tools/tests/test_nk_dr_stack_transition_observer.py\n")

    def test_registry_validation_rejects_missing_empty_truncated_and_unreadable(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            shutil.copy2(GATES, root / "tools/gates.sh")
            registry = root / "tools/observer-tier-surfaces.txt"
            shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt", registry)
            materialize_observer_registry(root)
            (root / "README.md").write_text("ordinary change\n")
            init_fixture_repo(root)
            command = 'source "$1"; gates_task_observer_scope'
            def scope():
                return subprocess.run(["bash", "-c", command, "fixture", str(root / "tools/gates.sh")],
                                      cwd=root, env={**os.environ, "GATES_LIB_ONLY": "1"},
                                      text=True, capture_output=True, timeout=120)
            original = registry.read_text()
            for label, contents, expected in (
                    ("empty", "", "has no policy entries"),
                    ("truncated", "tools/observer-tier-surfaces.txt\n", "omits required policy entry")):
                with self.subTest(case=label):
                    registry.write_text(contents)
                    result = scope()
                    self.assertEqual(result.returncode, 2)
                    self.assertIn(expected, result.stdout)
            registry.write_text(original)
            registry.unlink()
            missing = scope()
            self.assertEqual(missing.returncode, 2)
            self.assertIn("missing or unreadable", missing.stdout)
            registry.write_text(original)
            registry.chmod(0)
            try:
                unreadable = scope()
                self.assertEqual(unreadable.returncode, 2)
                self.assertIn("missing or unreadable", unreadable.stdout)
            finally:
                registry.chmod(0o644)

    def test_missing_merge_base_is_unmeasured_and_unregistered_is_not_cleared(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            shutil.copy2(GATES, root / "tools/gates.sh")
            shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt",
                         root / "tools/observer-tier-surfaces.txt")
            (root / "README.md").write_text("ordinary change\n")
            materialize_observer_registry(root)
            init_fixture_repo(root)
            # init_fixture_repo creates refs/remotes/origin/main; this case is
            # specifically the checkout that has no such ref, so drop it here
            # rather than depending on a shared helper's default. #1584 and
            # #1589 merged cleanly and still broke this test because the helper
            # gained that ref in one PR while this case assumed its absence in
            # the other.
            subprocess.run(["git", "update-ref", "-d", "refs/remotes/origin/main"],
                           cwd=root, check=True, timeout=60)
            command = 'source "$1"; gates_task_observer_scope'
            missing = subprocess.run(["bash", "-c", command, "fixture", str(root / "tools/gates.sh")],
                                     cwd=root, env={**os.environ, "GATES_LIB_ONLY": "1"},
                                     text=True, capture_output=True, timeout=120)
            self.assertEqual(missing.returncode, 2)
            self.assertIn("origin/main is unavailable", missing.stdout)
            subprocess.run(["git", "update-ref", "refs/remotes/origin/main", "HEAD"], cwd=root, check=True, timeout=60)
            (root / "README.md").write_text("ordinary change, revised\n")
            subprocess.run(["git", "add", "README.md"], cwd=root, check=True, timeout=60)
            subprocess.run(["git", "commit", "-qm", "unregistered change"], cwd=root, check=True, timeout=60)
            unregistered = subprocess.run(["bash", "-c", command, "fixture", str(root / "tools/gates.sh")],
                                          cwd=root, env={**os.environ, "GATES_LIB_ONLY": "1"},
                                          text=True, capture_output=True, timeout=120)
            self.assertEqual(unregistered.returncode, 1)
            self.assertEqual(unregistered.stdout, "")


class ReceiptCoverage(unittest.TestCase):
    def call(self, *args, cwd=None):
        return subprocess.run(["python3", str(RECEIPT), *args], cwd=cwd,
                              text=True, capture_output=True, timeout=120)

    def test_source_identity_is_bounded_and_dirty_is_observed(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            subprocess.run(["git", "init", "-q"], cwd=root, check=True, timeout=60)
            subprocess.run(["git", "config", "user.email", "fixture@example.invalid"], cwd=root, check=True, timeout=60)
            subprocess.run(["git", "config", "user.name", "Fixture"], cwd=root, check=True, timeout=60)
            (root / "tracked").write_text("one\n")
            subprocess.run(["git", "add", "tracked"], cwd=root, check=True, timeout=60)
            subprocess.run(["git", "commit", "-qm", "fixture"], cwd=root, check=True, timeout=60)
            (root / "tracked").write_text("two\n")
            receipt = root / "invocation.json"
            self.assertEqual(self.call("start", str(receipt), "--tier", "docs", cwd=root).returncode, 0)
            data = json.loads(receipt.read_text())
            self.assertFalse(data["complete"])
            self.assertEqual(data["source"]["head"]["status"], "MEASURED")
            self.assertIn("tracked", data["source"]["dirty"]["value"])
            self.assertIn("untracked/ignored", data["source"]["scope"])

    def finish_case(self, mutate=None, dirty_start=None, requested="PASS"):
        temporary = tempfile.TemporaryDirectory()
        root = Path(temporary.name)
        (root / "tracked").write_text("base\n")
        init_fixture_repo(root)
        if dirty_start is not None:
            (root / "tracked").write_text(dirty_start)
        receipt = root / "invocation.json"
        self.assertEqual(self.call("start", str(receipt), "--tier", "docs", cwd=root).returncode, 0)
        if mutate:
            mutate(root)
        gate_exit = "0" if requested == "PASS" else "1"
        result = self.call("finish", str(receipt), "--exit", gate_exit,
                           "--status", requested, cwd=root)
        return temporary, root, receipt, result, json.loads(receipt.read_text())

    def test_finish_accepts_clean_and_unchanged_dirty_endpoints(self):
        for dirty in (None, "dirty-a\n"):
            with self.subTest(dirty=dirty):
                temporary, root, receipt, result, data = self.finish_case(dirty_start=dirty)
                try:
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(data["status"], "PASS")
                    self.assertTrue(data["source_endpoint_equal"])
                    if dirty is not None:
                        self.assertIn("tracked", data["source"]["dirty"]["value"])
                finally:
                    temporary.cleanup()

    def test_finish_rejects_same_path_bytes_staged_and_head_drift(self):
        def same_path(root):
            (root / "tracked").write_text("dirty-b\n")
        def staged(root):
            (root / "tracked").write_text("staged\n")
            subprocess.run(["git", "add", "tracked"], cwd=root, check=True, timeout=60)
        def head(root):
            (root / "tracked").write_text("committed\n")
            subprocess.run(["git", "add", "tracked"], cwd=root, check=True, timeout=60)
            subprocess.run(["git", "commit", "-qm", "drift"], cwd=root, check=True, timeout=60)
        for name, dirty_start, mutate in (("same-path-bytes", "dirty-a\n", same_path),
                                          ("staged", None, staged),
                                          ("head", None, head)):
            with self.subTest(case=name):
                temporary, root, receipt, result, data = self.finish_case(
                    mutate=mutate, dirty_start=dirty_start)
                try:
                    self.assertEqual(result.returncode, 2)
                    self.assertEqual(data["gate_status"], "PASS")
                    self.assertEqual(data["status"], "UNMEASURED")
                    self.assertFalse(data["source_endpoint_equal"])
                finally:
                    temporary.cleanup()

    def test_finish_identity_failure_is_unmeasured(self):
        temporary, root, receipt, _, _ = self.finish_case()
        try:
            # Reopen the completed fixture as an invocation, then make only its
            # checkout identity unreadable while leaving the receipt writable.
            self.assertEqual(self.call("start", str(receipt), "--tier", "docs", cwd=root).returncode, 0)
            shutil.move(root / ".git", root / "git-hidden")
            result = self.call("finish", str(receipt), "--exit", "0", "--status", "PASS", cwd=root)
            data = json.loads(receipt.read_text())
            self.assertEqual(result.returncode, 2)
            self.assertEqual(data["status"], "UNMEASURED")
            self.assertFalse(data["source_valid"])
        finally:
            temporary.cleanup()

    def test_gate_failure_is_preserved_when_source_drifts(self):
        temporary, root, receipt, result, data = self.finish_case(
            mutate=lambda path: (path / "tracked").write_text("changed\n"), requested="FAIL")
        try:
            self.assertEqual(result.returncode, 0)
            self.assertEqual(data["gate_status"], "FAIL")
            self.assertEqual(data["status"], "FAIL")
            self.assertFalse(data["source_endpoint_equal"])
        finally:
            temporary.cleanup()

    def test_failed_git_and_binary_states_are_unmeasured_not_clean(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); receipt = root / "invocation.json"
            self.assertEqual(self.call("start", str(receipt), "--tier", "docs", cwd=root).returncode, 0)
            data = json.loads(receipt.read_text())
            self.assertEqual(data["source"]["head"]["status"], "UNMEASURED")
            self.assertNotIn("clean", str(data["source"]).lower())
            self.assertEqual(self.call("binary", str(receipt), "--stage", "before", str(root / "missing"), cwd=root).returncode, 0)
            data = json.loads(receipt.read_text())
            self.assertEqual(data["binary_observations"][-1]["status"], "UNMEASURED")

    def test_replaced_binary_and_incomplete_receipt_are_distinguishable(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); receipt = root / "invocation.json"; binary = root / "binary"
            self.call("start", str(receipt), "--tier", "inner", cwd=root)
            binary.write_bytes(b"old")
            self.call("binary", str(receipt), "--stage", "before", str(binary), cwd=root)
            binary.write_bytes(b"new")
            self.call("binary", str(receipt), "--stage", "after", str(binary), cwd=root)
            data = json.loads(receipt.read_text())
            self.assertFalse(data["complete"])
            self.assertNotEqual(data["binary_observations"][0]["sha256"], data["binary_observations"][1]["sha256"])

    def test_gate_artifact_dispositions_are_explicit(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); receipt = root / "invocation.json"
            self.call("start", str(receipt), "--tier", "task", cwd=root)
            for name, expected in (("doc gates (links + conflict markers)", "N/A"),
                                   ("machine suite", "UNMEASURED")):
                self.call("gate-start", str(receipt), "--name", name, "--extractor", "none",
                          "--start", "now", "--log", "log", "--kind", "external-argv", "--", "true", cwd=root)
                self.call("gate", str(receipt), "--name", name, "--extractor", "none", "--start", "now", "--end", "later", "--exit", "0", "--status", "PASS", "--log", "log", "--kind", "external-argv", "--", "true", cwd=root)
                data = json.loads(receipt.read_text())
                self.assertEqual(data["gates"][-1]["artifact"]["status"], expected)
            self.assertIn("not enumerated", data["gates"][-1]["artifact"]["reason"])
            binary = root / "emulator"; binary.write_bytes(b"fixture")
            batch = "test-jit (batch)"; plain = "test-jit (plain, authoritative)"
            self.call("binary", str(receipt), "--stage", "after:" + batch, str(binary), cwd=root)
            self.call("gate-start", str(receipt), "--name", plain, "--extractor", "metric", "--start", "now", "--log", "log", "--kind", "external-argv", "--", "true", cwd=root)
            self.assertEqual(json.loads(receipt.read_text())["gates"][-1]["artifact"]["status"], "PENDING")
            self.call("gate", str(receipt), "--name", plain, "--extractor", "metric", "--start", "now", "--end", "later", "--exit", "0", "--status", "PASS", "--log", "log", "--kind", "external-argv", "--", "true", cwd=root)
            self.assertEqual(json.loads(receipt.read_text())["gates"][-1]["artifact"]["status"], "UNMEASURED")

    def test_receipt_write_failure_is_nonzero(self):
        result = self.call("start", "/dev/null/invocation.json", "--tier", "docs")
        self.assertNotEqual(result.returncode, 0)

    def test_shell_runner_propagates_endpoint_drift_and_receipt_failure(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            shutil.copy2(GATES, root / "tools/gates.sh")
            shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
            (root / "tracked").write_text("base\n")
            # The real tier starts its receipt before this real checker edits a
            # tracked file, then both checkers succeed. Provenance must control
            # the final shell status even though the child gate passed.
            (root / "tools/check_doc_links.py").write_text(
                "from pathlib import Path\n"
                "p=Path(__file__).parents[1]/'tracked'\n"
                "p.write_text('changed\\n')\n")
            (root / "tools/check_no_conflict_markers.py").write_text("pass\n")
            (root / "tools/check_claim_references.py").write_text("pass\n")
            (root / "tools/check_recipes.py").write_text("pass\n")
            init_fixture_repo(root)
            logs = root / "logs"
            result = subprocess.run(["bash", str(root / "tools/gates.sh"), "docs", "--reason", "focused fixture"],
                                    cwd=root, env={**os.environ, "GATES_TMPDIR": str(logs),
                                                   "GATES_DOCS_ALLOW_CODE": "1"},
                                    text=True, capture_output=True, timeout=120)
            data = json.loads((logs / "invocation.json").read_text())
            self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
            self.assertIn("GATES docs: UNMEASURED", result.stdout)
            rows = {row["name"]: row for row in data["gates"]}
            self.assertEqual(rows["docs scope"]["status"], "UNMEASURED")
            self.assertEqual(rows["doc gates (links + conflicts + claim references)"]["status"], "PASS")
            self.assertEqual(data["status"], "UNMEASURED")
            self.assertFalse(data["source_endpoint_equal"])

            failed_logs = root / "receipt-cannot-be-directory"
            failed_logs.write_text("not a directory\n")
            write_failure = subprocess.run(
                ["bash", str(root / "tools/gates.sh"), "docs", "--reason", "focused fixture"], cwd=root,
                env={**os.environ, "GATES_TMPDIR": str(failed_logs),
                     "GATES_DOCS_ALLOW_CODE": "1"}, text=True, capture_output=True, timeout=120)
            self.assertNotEqual(write_failure.returncode, 0)
            self.assertNotIn("GATES docs: PASS", write_failure.stdout)

    def test_shell_labels_a_receipt_when_finish_write_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            (root / "bin").mkdir()
            shutil.copy2(GATES, root / "tools/gates.sh")
            shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
            for name in ("check_doc_links.py", "check_no_conflict_markers.py", "check_claim_references.py",
             "check_recipes.py"):
                (root / "tools" / name).write_text("pass\n")
            shim = root / "bin/python3"
            shim.write_text(
                "#!/bin/sh\n"
                "case \"$1:$2\" in *gate_receipt.py:finish) exit 1;; esac\n"
                "exec " + repr(sys.executable) + " \"$@\"\n")
            shim.chmod(0o755)
            init_fixture_repo(root)
            logs = root / "logs"
            result = subprocess.run(
                ["bash", str(root / "tools/gates.sh"), "docs", "--reason", "focused fixture"], cwd=root,
                env={**os.environ, "PATH": str(root / "bin") + os.pathsep + os.environ["PATH"],
                     "GATES_TMPDIR": str(logs), "GATES_DOCS_ALLOW_CODE": "1"},
                text=True, capture_output=True, timeout=120)
            data = json.loads((logs / "invocation.json").read_text())
            self.assertEqual(result.returncode, 2)
            self.assertIn("INCOMPLETE/UNVERIFIED: " + str(logs / "invocation.json"), result.stdout)
            self.assertFalse(data["complete"])

    def test_interrupted_runner_leaves_receipt_incomplete(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); (root / "tools").mkdir(); (root / "bin").mkdir()
            shutil.copy2(GATES, root / "tools/gates.sh")
            shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
            for name in ("check_doc_links.py", "check_no_conflict_markers.py", "check_claim_references.py",
             "check_recipes.py"):
                (root / "tools" / name).write_text("pass\n")
            init_fixture_repo(root)
            sleeper = root / "bin/python3"
            marker = root / "child-started"
            # Deliberately cross the former one-second polling budget. The
            # receipt exists first; readiness is the receipt+child handshake.
            sleeper.write_text("#!/bin/sh\ncase \"$1\" in *gate_receipt.py) exec " +
                               repr(sys.executable) + " \"$@\";; esac\nsleep 1.5\necho $$ > " + repr(str(marker)) + "\nexec sleep 30\n")
            sleeper.chmod(0o755)
            logs = root / "logs"
            env = {**os.environ, "PATH": str(root / "bin") + os.pathsep + os.environ["PATH"],
                   "GATES_TMPDIR": str(logs), "GATES_DOCS_ALLOW_CODE": "1"}
            proc = subprocess.Popen(["bash", str(root / "tools/gates.sh"), "docs", "--reason", "focused fixture"], cwd=root, env=env,
                                    text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                    start_new_session=True)
            receipt = logs / "invocation.json"
            # Receipt startup hashes the tracked tree before launching the
            # child. On a loaded observer host that can legitimately take more
            # than one second; wait for the actual receipt+child handshake.
            # On startup failure request group shutdown before reporting it; the
            # bounded communicate below keeps an unresponsive cleanup visible.
            ready = False
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline and proc.poll() is None:
                if receipt.exists() and json.loads(receipt.read_text())["gates"] and marker.exists():
                    ready = True
                    break
                time.sleep(.02)
            if not ready:
                if proc.poll() is None:
                    os.killpg(proc.pid, signal.SIGTERM)
                stdout, stderr = proc.communicate(timeout=5)
                self.fail("runner did not publish receipt+child handshake: " + stdout + stderr)
            os.killpg(proc.pid, signal.SIGTERM); proc.wait(timeout=5)
            proc.stdout.close(); proc.stderr.close()
            data = json.loads(receipt.read_text())
            self.assertFalse(data["complete"])
            self.assertEqual(data["status"], "INTERRUPTED")
            self.assertEqual(data["exit_status"], 143)
            self.assertEqual(data["gates"][-1]["status"], "UNMEASURED")
            self.assertIn("child outcome unavailable", data["gates"][-1]["outcome"])


class DocsScopeCoverage(unittest.TestCase):
    def fixture(self, *, with_origin=True):
        tmp = tempfile.TemporaryDirectory()
        root = Path(tmp.name)
        (root / "tools").mkdir()
        shutil.copy2(GATES, root / "tools/gates.sh")
        shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
        for name in ("check_doc_links.py", "check_no_conflict_markers.py", "check_claim_references.py",
             "check_recipes.py"):
            (root / "tools" / name).write_text("")
        (root / "README.md").write_text("baseline\n")
        workflow = root / ".github/workflows/existing.yml"
        workflow.parent.mkdir(parents=True)
        workflow.write_text("name: existing\n")
        catalogue = root / "docs/newworld-boot/addresses.tsv"
        catalogue.parent.mkdir(parents=True)
        catalogue.write_text("baseline address catalogue\n")
        (root / "docs/guide.md").write_text("baseline documentation\n")
        (root / ".gitignore").write_text("build-output\n")
        subprocess.run(["git", "init", "-q"], cwd=root, check=True, timeout=60)
        subprocess.run(["git", "config", "user.email", "fixture@example.invalid"], cwd=root, check=True, timeout=60)
        subprocess.run(["git", "config", "user.name", "Fixture"], cwd=root, check=True, timeout=60)
        subprocess.run(["git", "add", "."], cwd=root, check=True, timeout=60)
        subprocess.run(["git", "commit", "-qm", "baseline"], cwd=root, check=True, timeout=60)
        if with_origin:
            subprocess.run(["git", "update-ref", "refs/remotes/origin/main", "HEAD"], cwd=root, check=True, timeout=60)
        return tmp, root

    def run_docs(self, root, *, cwd=None, reason=None, **extra_env):
        logs = root / ".git/gate-logs"
        env = {**os.environ, "GATES_TMPDIR": str(logs), **extra_env}
        env.pop("GATES_LIB_ONLY", None)
        command = ["bash", str(root / "tools/gates.sh"), "docs"]
        if reason is not None:
            command += ["--reason", reason]
        return subprocess.run(command, cwd=cwd or root,
                              env=env, text=True, capture_output=True, timeout=120)

    def test_non_documentation_refuses_in_each_independent_source_set(self):
        for state in ("unstaged", "staged", "committed", "untracked"):
            with self.subTest(state=state):
                tmp, root = self.fixture()
                try:
                    path = root / ("source.c" if state == "untracked" else "tracked.c")
                    if state != "untracked":
                        path.write_text("base\n")
                        subprocess.run(["git", "add", path.name], cwd=root, check=True, timeout=60)
                        subprocess.run(["git", "commit", "-qm", "add tracked source"], cwd=root, check=True, timeout=60)
                        subprocess.run(["git", "update-ref", "refs/remotes/origin/main", "HEAD"], cwd=root, check=True, timeout=60)
                        path.write_text("changed\n")
                    else:
                        path.write_text("untracked\n")
                    if state == "staged":
                        subprocess.run(["git", "add", path.name], cwd=root, check=True, timeout=60)
                    elif state == "committed":
                        subprocess.run(["git", "add", path.name], cwd=root, check=True, timeout=60)
                        subprocess.run(["git", "commit", "-qm", "change source"], cwd=root, check=True, timeout=60)
                    got = self.run_docs(root)
                    self.assertEqual(got.returncode, 2, got.stdout + got.stderr)
                    self.assertIn(path.name, got.stderr)
                finally:
                    tmp.cleanup()

    def test_unstaged_revert_cannot_cancel_committed_branch_change(self):
        tmp, root = self.fixture()
        try:
            path = root / "source.c"
            path.write_text("branch\n")
            subprocess.run(["git", "add", path.name], cwd=root, check=True, timeout=60)
            subprocess.run(["git", "commit", "-qm", "branch source"], cwd=root, check=True, timeout=60)
            path.unlink()
            got = self.run_docs(root)
            self.assertEqual(got.returncode, 2, got.stdout + got.stderr)
            self.assertIn(path.name, got.stderr)
        finally:
            tmp.cleanup()

    def test_workflow_changes_refuse_in_each_independent_source_set(self):
        # These are real Git states, deliberately distinct from the source-file
        # coverage above.  A workflow is executable CI configuration even though
        # it lives below .github, while issue-form prose/config remains docs-only.
        cases = (
            ("committed", "edit", ".github/workflows/existing.yml"),
            ("staged", "delete", ".github/workflows/existing.yml"),
            ("unstaged", "edit", ".github/workflows/existing.yml"),
            ("untracked", "add", ".github/workflows/new.yml"),
        )
        for state, operation, relative in cases:
            with self.subTest(state=state, operation=operation):
                tmp, root = self.fixture()
                try:
                    path = root / relative
                    if operation == "delete":
                        path.unlink()
                    else:
                        path.write_text("name: changed\n")
                    if state == "committed":
                        subprocess.run(["git", "add", relative], cwd=root, check=True, timeout=60)
                        subprocess.run(["git", "commit", "-qm", "workflow edit"], cwd=root, check=True, timeout=60)
                    elif state == "staged":
                        subprocess.run(["git", "add", relative], cwd=root, check=True, timeout=60)
                    got = self.run_docs(root)
                    self.assertEqual(got.returncode, 2, got.stdout + got.stderr)
                    self.assertIn(relative, got.stderr)
                finally:
                    tmp.cleanup()

    def test_address_catalogue_refuses_with_its_semantic_validator(self):
        tmp, root = self.fixture()
        try:
            relative = "docs/newworld-boot/addresses.tsv"
            (root / relative).write_text("valid catalogue edit is still active data\n")
            got = self.run_docs(root)
            self.assertEqual(got.returncode, 2, got.stdout + got.stderr)
            self.assertIn(relative, got.stderr)
            self.assertIn("make -C SheepShaver check-addresses-tsv", got.stderr)
        finally:
            tmp.cleanup()

    def rename(self, root, source, destination, state):
        """Create one real Git rename in the requested tracked source set."""
        subprocess.run(["git", "mv", source, destination], cwd=root, check=True, timeout=60)
        if state == "committed":
            subprocess.run(["git", "commit", "-qm", "rename fixture"], cwd=root, check=True, timeout=60)
        elif state == "unstaged":
            subprocess.run(["git", "reset", "--quiet"], cwd=root, check=True, timeout=60)
        else:
            self.assertEqual(state, "staged")

    def test_rename_sources_remain_in_docs_scope_with_rename_detection_enabled(self):
        # --no-renames is required in each independent set: with the user's
        # diff.renames=true, Git otherwise reports only the Markdown destination.
        cases = (
            ("source.c", "docs/code-moved.md", "non-documentation files"),
            (".github/workflows/existing.yml", "docs/workflow-moved.md", "non-documentation files"),
            ("docs/newworld-boot/addresses.tsv", "docs/catalogue-moved.md", "active address catalogue"),
        )
        for source, destination, expected in cases:
            for state in ("committed", "staged", "unstaged"):
                with self.subTest(source=source, state=state):
                    tmp, root = self.fixture()
                    try:
                        if source == "source.c":
                            (root / source).write_text("baseline source\n")
                            subprocess.run(["git", "add", source], cwd=root, check=True, timeout=60)
                            subprocess.run(["git", "commit", "-qm", "add source"], cwd=root, check=True, timeout=60)
                            subprocess.run(["git", "update-ref", "refs/remotes/origin/main", "HEAD"],
                                           cwd=root, check=True, timeout=60)
                        subprocess.run(["git", "config", "diff.renames", "true"], cwd=root, check=True, timeout=60)
                        self.rename(root, source, destination, state)
                        got = self.run_docs(root)
                        self.assertEqual(got.returncode, 2, got.stdout + got.stderr)
                        self.assertIn(source, got.stderr)
                        self.assertIn(expected, got.stderr)
                    finally:
                        tmp.cleanup()

    def test_docs_only_renames_remain_allowed_with_rename_detection_enabled(self):
        for state in ("committed", "staged", "unstaged"):
            with self.subTest(state=state):
                tmp, root = self.fixture()
                try:
                    subprocess.run(["git", "config", "diff.renames", "true"], cwd=root, check=True, timeout=60)
                    self.rename(root, "docs/guide.md", "docs/renamed-guide.md", state)
                    got = self.run_docs(root)
                    self.assertEqual(got.returncode, 0, got.stdout + got.stderr)
                    self.assertIn("GATES docs: PASS", got.stdout)
                finally:
                    tmp.cleanup()

    def test_rename_aware_collection_mutant_fails_scope_controls(self):
        # This mutant reinstates the reported bypass. The controls must reject
        # it rather than merely asserting that the production spelling changed.
        for source, expected in ((".github/workflows/existing.yml", "non-documentation files"),
                                 ("docs/newworld-boot/addresses.tsv", "active address catalogue")):
            with self.subTest(source=source):
                tmp, root = self.fixture()
                try:
                    subprocess.run(["git", "config", "diff.renames", "true"], cwd=root, check=True, timeout=60)
                    self.rename(root, source, "docs/moved.md", "staged")
                    text = (root / "tools/gates.sh").read_text()
                    before_docs, docs_and_inner = text.split("# ---- docs tier", 1)
                    docs_text, inner_text = docs_and_inner.split("# ---- inner tier", 1)
                    self.assertEqual(docs_text.count("diff --no-renames --name-only"), 2)
                    self.assertIn("diff --no-renames --cached --name-only", docs_text)
                    mutant = root / "tools/gates-rename-aware-mutant.sh"
                    (root / ".git/info/exclude").write_text("tools/gates-rename-aware-mutant.sh\n")
                    mutant.write_text(before_docs + "# ---- docs tier" +
                                      docs_text.replace(" --no-renames", "") +
                                      "# ---- inner tier" + inner_text)
                    mutant.chmod(0o755)
                    got = subprocess.run(["bash", str(mutant), "docs"], cwd=root,
                                         env={**os.environ, "GATES_TMPDIR": str(root / ".git/mutant-logs")},
                                         text=True, capture_output=True, timeout=120)
                    self.assertEqual(got.returncode, 0, got.stdout + got.stderr)
                    self.assertNotIn(expected, got.stderr)
                    self.assertIn("GATES docs: PASS", got.stdout)
                finally:
                    tmp.cleanup()

    def test_scope_is_rooted_at_checkout_from_subdirectory_or_foreign_cwd(self):
        for location in ("subdirectory", "foreign"):
            with self.subTest(location=location):
                tmp, root = self.fixture()
                foreign = tempfile.TemporaryDirectory()
                try:
                    (root / "source.c").write_text("untracked source\n")
                    subdir = root / "nested"; subdir.mkdir()
                    cwd = subdir if location == "subdirectory" else Path(foreign.name)
                    got = self.run_docs(root, cwd=cwd)
                    self.assertEqual(got.returncode, 2, got.stdout + got.stderr)
                    self.assertIn("source.c", got.stderr)
                finally:
                    foreign.cleanup()
                    tmp.cleanup()

    def test_docs_only_ignored_files_and_explicit_override_remain_supported(self):
        tmp, root = self.fixture()
        try:
            (root / "docs").mkdir(exist_ok=True)
            (root / "docs/note.txt").write_text("owned documentation data\n")
            (root / "README.md").write_text("changed docs\n")
            issue_config = root / ".github/ISSUE_TEMPLATE/config.yml"
            issue_config.parent.mkdir(parents=True)
            issue_config.write_text("blank_issues_enabled: false\n")
            subprocess.run(["git", "add", "README.md"], cwd=root, check=True, timeout=60)
            (root / "build-output").write_text("ignored\n")
            got = self.run_docs(root)
            self.assertEqual(got.returncode, 0, got.stdout + got.stderr)
            (root / "source.c").write_text("override\n")
            got = self.run_docs(root, GATES_DOCS_ALLOW_CODE="1", reason="focused fixture")
            self.assertEqual(got.returncode, 2, got.stdout + got.stderr)
            self.assertIn("GATE docs scope: UNMEASURED", got.stdout)
            self.assertIn("GATE doc gates (links + conflicts + claim references): PASS", got.stdout)
        finally:
            tmp.cleanup()

    def test_override_requires_reason_and_records_unmeasured_scope(self):
        for reason in (None, "", "   \t"):
            with self.subTest(reason=reason):
                tmp, root = self.fixture()
                try:
                    (root / "catalogue.yaml").write_text("semantic: change\n")
                    got = self.run_docs(root, GATES_DOCS_ALLOW_CODE="1", reason=reason)
                    self.assertEqual(got.returncode, 2, got.stdout + got.stderr)
                    self.assertIn("nonblank --reason", got.stderr)
                finally:
                    tmp.cleanup()

        tmp, root = self.fixture()
        try:
            (root / "catalogue.yaml").write_text("semantic: change\n")
            got = self.run_docs(root, GATES_DOCS_ALLOW_CODE="1",
                                reason="catalogue prose; code gates separate")
            self.assertEqual(got.returncode, 2, got.stdout + got.stderr)
            self.assertIn("GATE docs scope: UNMEASURED", got.stdout)
            self.assertIn("GATE doc gates (links + conflicts + claim references): PASS", got.stdout)
            self.assertIn("GATES docs: UNMEASURED", got.stdout)
            receipt = json.loads((root / ".git/gate-logs/invocation.json").read_text())
            rows = {row["name"]: row for row in receipt["gates"]}
            self.assertEqual(rows["docs scope"]["status"], "UNMEASURED")
            self.assertEqual(rows["doc gates (links + conflicts + claim references)"]["status"], "PASS")
            self.assertEqual(receipt["status"], "UNMEASURED")
            self.assertEqual(receipt["reason"], "catalogue prose; code gates separate")
        finally:
            tmp.cleanup()

    def test_address_catalogue_refusal_survives_override_and_outer_guard_mutant_does_not(self):
        tmp, root = self.fixture()
        try:
            relative = "docs/newworld-boot/addresses.tsv"
            (root / relative).write_text("changed active catalogue\n")
            bindir = root / ".git/bin"
            bindir.mkdir()
            hostile_grep = bindir / "grep"
            hostile_grep.write_text("#!/bin/sh\nexit 1\n")
            hostile_grep.chmod(0o755)
            env = {"GATES_DOCS_ALLOW_CODE": "1",
                   "PATH": str(bindir) + os.pathsep + os.environ["PATH"]}
            got = self.run_docs(root, reason="catalogue validator ran separately", **env)
            self.assertEqual(got.returncode, 2, got.stdout + got.stderr)
            self.assertIn("active address catalogue", got.stderr)

            mutant = root / "tools/gates-outer-guard-mutant.sh"
            text = (root / "tools/gates.sh").read_text()
            old = 'if [[ "$address_changed" == "1" ]]; then'
            new = ('if [[ "${GATES_DOCS_ALLOW_CODE:-0}" != "1" ]] '
                   '&& [[ "$address_changed" == "1" ]]; then')
            self.assertIn(old, text)
            mutant.write_text(text.replace(old, new, 1))
            mutant.chmod(0o755)
            logs = root / ".git/mutant-gate-logs"
            mutated = subprocess.run(
                ["bash", str(mutant), "docs", "--reason", "catalogue validator ran separately"],
                cwd=root, env={**os.environ, "GATES_TMPDIR": str(logs), **env},
                text=True, capture_output=True, timeout=120)
            self.assertNotIn("active address catalogue", mutated.stderr)
            self.assertIn("GATE doc gates (links + conflicts + claim references): PASS",
                          mutated.stdout)
        finally:
            tmp.cleanup()

    def test_failed_changed_path_assembly_is_unmeasured(self):
        tmp, root = self.fixture()
        try:
            runner = root / "tools/gates-assembly-failure.sh"
            text = (root / "tools/gates.sh").read_text()
            old = """assemble_changed_paths() {
        printf '%s\\n' "$committed" "$staged" "$unstaged" "$untracked"
    }"""
            new = """assemble_changed_paths() {
        return 9
    }"""
            self.assertIn(old, text)
            runner.write_text(text.replace(old, new, 1))
            runner.chmod(0o755)
            logs = root / ".git/assembly-failure-logs"
            got = subprocess.run(["bash", str(runner), "docs"], cwd=root,
                                 env={**os.environ, "GATES_TMPDIR": str(logs)},
                                 text=True, capture_output=True, timeout=120)
            self.assertEqual(got.returncode, 2, got.stdout + got.stderr)
            self.assertIn("changed paths could not be assembled", got.stderr)
            self.assertNotIn("GATES docs: PASS", got.stdout)
        finally:
            tmp.cleanup()

    def test_missing_unrelated_and_failed_source_inspection_are_unmeasured(self):
        tmp, root = self.fixture(with_origin=False)
        try:
            got = self.run_docs(root)
            self.assertEqual(got.returncode, 2)
            self.assertIn("origin/main is unavailable", got.stderr)
            tree = subprocess.check_output(["git", "write-tree"], cwd=root, text=True, timeout=60).strip()
            other = subprocess.check_output(["git", "commit-tree", tree], cwd=root,
                                            input="unrelated\n", text=True, timeout=60).strip()
            subprocess.run(["git", "update-ref", "refs/remotes/origin/main", other], cwd=root, check=True, timeout=60)
            got = self.run_docs(root)
            self.assertEqual(got.returncode, 2)
            self.assertIn("no merge base", got.stderr)
        finally:
            tmp.cleanup()

        for failed_op in ("diff", "ls-files"):
            with self.subTest(failed_op=failed_op):
                tmp, root = self.fixture()
                try:
                    bindir = root / ".git/bin"; bindir.mkdir()
                    shim = bindir / "git"
                    shim.write_text("#!/bin/sh\ncase \" $* \" in *\" $FAIL_GIT_OP \"*) exit 9;; esac\nexec \"$REAL_GIT\" \"$@\"\n")
                    shim.chmod(0o755)
                    got = self.run_docs(root, PATH=str(bindir) + os.pathsep + os.environ["PATH"],
                                        REAL_GIT=shutil.which("git"), FAIL_GIT_OP=failed_op)
                    self.assertEqual(got.returncode, 2)
                    self.assertIn("could not be inspected", got.stderr)
                finally:
                    tmp.cleanup()


class AddressCatalogueControls(unittest.TestCase):
    def test_real_catalogue_parser_accepts_live_data_and_rejects_malformed_input(self):
        # Exercise the validator that the docs-tier refusal names. This is not
        # a synthetic classifier string: the same parser reads the active TSV.
        _, rows = address_catalogue.load_records()
        self.assertGreater(len(rows), 0)
        with tempfile.TemporaryDirectory() as tmp:
            valid = Path(tmp) / "valid-addresses.tsv"
            text = address_catalogue.TSV.read_text(encoding="utf-8")
            changed = text.replace("DR shared-handler dispatch tail",
                                   "DR shared-handler dispatch tail (fixture)", 1)
            self.assertNotEqual(changed, text, "fixture did not change active catalogue data")
            valid.write_text(changed, encoding="utf-8")
            _, changed_rows = address_catalogue.load_records(valid)
            address_catalogue.require_pinned_coverage(changed_rows)
            address_catalogue.require_semantics(changed_rows)
            malformed = Path(tmp) / "addresses.tsv"
            malformed.write_text("not the exact TSV header\n", encoding="utf-8")
            with self.assertRaises(address_catalogue.Failure) as error:
                address_catalogue.load_records(malformed)
        self.assertIn("exact TSV header required", str(error.exception))


class ObserverScoring(unittest.TestCase):
    @staticmethod
    def unit(module="test_fixture", skipped=False):
        return (f"test_one ({module}.Fixture.test_one) ... " +
                ("skipped 'platform'" if skipped else "ok") +
                "\n\n----------------------------------------------------------------------\nRan 1 test in 0.001s\n\n" +
                ("OK (skipped=1)\n" if skipped else "OK\n"))

    def score(self, kind, log, rc=0, plan="python3 -m unittest -v test_fixture"):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "log").write_text(log)
            (root / "plan").write_text(plan)
            return subprocess.run(
                ["bash", "-c", 'source "$1"; gates_score_observer "$2" "$3" "$4" "$5"',
                 "fixture", str(GATES), kind, str(root / "log"), str(rc), str(root / "plan")],
                env={**os.environ, "GATES_LIB_ONLY": "1", "GATES_TMPDIR": tmp},
                text=True, capture_output=True, timeout=120)

    def test_no_generic_ok_or_missing_aggregate_can_pass(self):
        good = self.unit()
        self.assertEqual(self.score("observer-tools", good).returncode, 0)
        for bad in ("", "OK\n", good.replace("test_one (test_fixture.Fixture.test_one) ... ok\n", ""),
                    good + "test_unfinished (test_fixture.Fixture.test_unfinished) ... "):
            self.assertEqual(self.score("observer-tools", bad).returncode, 2)
        dependency = self.unit("test_dependency")
        plan = "python3 -m unittest -v test_dependency test_fixture"
        self.assertEqual(self.score("observer-tools", dependency, plan=plan).returncode, 2)
        self.assertEqual(self.score("observer-tools", dependency + good, plan=plan).returncode, 0)

    def test_packaged_prerequisite_matches_its_make_module_name(self):
        # `test-claim-references` invokes unittest from the repository root,
        # so its result header is package-qualified. The observer scorer must
        # match the plan's test_claim_references token, rather than treating
        # the package name `tools` as the completed module. A test-named
        # package is deliberately present too: only the module component may
        # satisfy the planned token.
        completed = self.unit("tools.test_claim_references")
        plan = "python3 -m unittest -v tools/test_claim_references.py"
        self.assertEqual(self.score("observer-tools", completed, plan=plan).returncode, 0)
        packaged = self.unit("test_support.test_claim_references")
        self.assertEqual(self.score("observer-tools", packaged, plan=plan).returncode, 0)
        method_named_like_a_module = (
            "test_one (tools.fixture.Fixture.test_claim_references) ... ok\n"
            "\n----------------------------------------------------------------------\n"
            "Ran 1 test in 0.001s\n\nOK\n")
        self.assertEqual(self.score("observer-tools", method_named_like_a_module,
                                    plan=plan).returncode, 2)

    def test_unavailable_and_real_compile_assertion_are_distinct(self):
        self.assertEqual(self.score("observer-tools", "c++: command not found\n", 127).returncode, 2)
        self.assertEqual(self.score("observer-tools", "AssertionError: helper undeclared\nFAILED (failures=1)\n", 2).returncode, 1)
        self.assertEqual(self.score("observer-unit", self.unit(), 1).returncode, 2)

    def test_skips_are_visible_and_no_execution_is_unmeasured(self):
        skipped = self.unit("test_skip", skipped=True)
        self.assertEqual(self.score("observer-unit", skipped).returncode, 2)
        result = self.score("observer-unit", self.unit() + skipped)
        self.assertEqual(result.returncode, 0)
        self.assertIn("1 executed tests; 1 skipped subcases NOT MEASURED", result.stdout)

    def test_runner_inventory_requires_one_complete_classification(self):
        receipt = ("...............\n----------------------------------------------------------------------\n"
                   "Ran 15 tests in 0.009s\n\nOK\n"
                   "RUNNER-INVENTORY automatic=104 manual_only=0 (CI gap) other_only=0\n")
        self.assertEqual(self.score("runner-inventory", receipt).returncode, 0)
        for incomplete in ("", "OK\n", receipt.replace("RUNNER-INVENTORY", "INVENTORY", 1),
                           receipt.replace("Ran 15 tests in 0.009s\n", "", 1),
                           receipt + "RUNNER-INVENTORY automatic=1 manual_only=0 (CI gap) other_only=0\n"):
            self.assertEqual(self.score("runner-inventory", incomplete).returncode, 2)
        self.assertEqual(self.score("runner-inventory", receipt, 1).returncode, 2)
        failed = receipt.replace("OK\n", "FAILED (failures=1)\n", 1)
        self.assertEqual(self.score("runner-inventory", failed, 1).returncode, 1)

    def test_lane_receipts_require_a_surviving_baseline(self):
        log = ("mutation harness: 2 cases against ppc-cpu.cpp\n"
               "  SURVIVED OK   control-no-mutation\n  KILLED   OK   deliberate defect\n"
               "all 2 mutation cases behaved as declared\n")
        self.assertEqual(self.score("lane-mutations", log).returncode, 0)
        self.assertEqual(self.score("lane-mutations", log.replace("SURVIVED", "KILLED")).returncode, 2)
        self.assertEqual(self.score("lane-mutations", log.replace("cases behaved", "cases skipped")).returncode, 2)
        self.assertEqual(self.score("lane-mutations", "1 MUTATION TEST FAILURE(S)\n", 1).returncode, 1)
        audit = "lane-visibility-audit: all 3 declared instruments match their derived call sites, hosts and gating\n"
        self.assertEqual(self.score("lane-audit", audit).returncode, 0)
        self.assertEqual(self.score("lane-audit", "OK\n").returncode, 2)
        self.assertEqual(self.score("lane-audit", audit + "lane-visibility-audit: 1 DECLARATION DRIFT(S)\n").returncode, 1)


class ObserverRoute(unittest.TestCase):
    def run_route(self, *, failure=False, missing=False, inventory_failure=False):
        # Orchestration control: lane producers emit synthetic receipts, while the
        # inventory/coverage ratchet runs real private inputs. Preserve the copied
        # lane source graph for AST discovery without paying mutation-harness cost
        # repeatedly in these routing controls (#1573). No guest assets are used.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            (root / ".github/workflows").mkdir(parents=True)
            shutil.copy2(GATES, root / "tools/gates.sh")
            shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
            ns = root / "SheepShaver"
            td = ns / "tools"
            td.mkdir(parents=True)
            from test_observer_registry import CPP_CONTROLS, lane_inputs
            for name in lane_inputs(ROOT) | set(CPP_CONTROLS) | {
                "tools/test_observer_registry.py", "tools/observer-tier-surfaces.txt",
                "SheepShaver/tools/core/ns_flock.py",
                "SheepShaver/tools/ns_flock.py",
                # #200: test_tool_test_runner_inventory imports check_format_versions from core/.
                "SheepShaver/tools/core/check_format_versions.py",
            }:
                target = root / name
                target.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(ROOT / name, target, follow_symlinks=False)
            receipts = {
                "tests/lane-visibility-audit-test.py": ("lane-visibility-audit-test.py", "mutation harness: 1 cases against ppc-cpu.cpp\n  SURVIVED OK control-no-mutation\nall 1 mutation cases behaved as declared\n"),
                "tests/test_lane_visibility_audit.py": ("test_lane_visibility_audit.py", ObserverScoring.unit()),
                "diagnostics/lane-visibility-audit.py": ("lane-visibility-audit.py", "lane-visibility-audit: all 1 declared instruments match their derived call sites, hosts and gating\n"),
            }
            for name, (call_label, receipt) in receipts.items():
                path = td / name
                text = path.read_text()
                # Only replace executable __main__ behavior in this private
                # copy. Imports and path assignments remain available to the
                # actual AST coverage check; no checker or scorer is skipped.
                synthetic = ('if __name__ == "__main__":\n'
                             '    from pathlib import Path\n'
                             "    with Path(__file__).resolve().parents[1].joinpath('calls').open('a') as f: f.write(" +
                             repr(call_label + "\n") + ")\n" +
                             "    print(" + repr(receipt) + ", end='')\n" +
                             "    raise SystemExit(0)\n\n")
                self.assertIn('if __name__ == "__main__":', text)
                path.write_text(text.replace('if __name__ == "__main__":',
                                             synthetic + 'if __name__ == "__main__":'))
            (td / "tests").mkdir(exist_ok=True)
            (td / "tests" / "__init__.py").write_text("")
            (td / "tests" / "test_observer_fixture.py").write_text(
                "import unittest\nfrom pathlib import Path\n"
                "from tests.test_ss_screen_verdict import Fixture as ScreenFixture\n"
                "from tests.test_ss_visual_capture_region import Fixture as VisualFixture\n"
                "class Fixture(unittest.TestCase):\n"
                "    def test_real_unit(self):\n"
                "        with Path(__file__).resolve().parents[1].joinpath('calls').open('a') as f: f.write('tool-unit\\n')\n"
                "        self.assertTrue(" + repr(not failure) + ")\n"
                "def load_tests(loader, tests, pattern):\n"
                "    tests.addTests(loader.loadTestsFromTestCase(ScreenFixture))\n"
                "    tests.addTests(loader.loadTestsFromTestCase(VisualFixture))\n"
                "    return tests\n")
            # Run the actual inventory scanner. The negative adds a locally
            # named test that lacks a runner/backlog classification; it must
            # stop this route before the expensive tool aggregate starts.
            shutil.copy2(ROOT / "SheepShaver/tools/tests/test_tool_test_runner_inventory.py",
                         td / "tests/test_tool_test_runner_inventory.py")
            inert = [f"test_inventory_fixture_{index}" for index in range(100)]
            for name in inert:
                (td / "tests" / (name + ".py")).write_text("# inventory population control\n")
            # The inventory's own positive control requires an automatic route
            # for more than twenty discovered modules.  This synthetic workflow
            # grants that route to the inert population only. The copied
            # tool-tests workflow supplies the real aggregate route for the
            # observer fixture and the inventory scanner itself.
            (root / ".github/workflows/inventory-fixture.yml").write_text(
                "on: pull_request\njobs:\n  inventory:\n    steps:\n"
                "      - run: python3 -m unittest " + " ".join(inert) + "\n")
            # Keep the inventory's repository-owned route controls meaningful
            # in this isolated fixture too.
            shutil.copy2(ROOT / ".github/workflows/tool-tests.yml",
                         root / ".github/workflows/tool-tests.yml")
            for name in ("test_ss_screen_verdict", "test_ss_visual_capture_region"):
                (td / "tests" / (name + ".py")).write_text(
                    "import unittest\nclass Fixture(unittest.TestCase):\n"
                    "    def test_route(self): self.assertTrue(True)\n")
            (td / "tool-test-runner-backlog.json").write_text(json.dumps({
                "no_runner": ["test_lane_visibility_audit"],
                "no_ci_runner": [],
            }))
            if inventory_failure:
                (td / "tests" / "test_unclassified_observer.py").write_text("# intentionally unclassified\n")
            (ns / "Makefile").write_text(
                "test-tools-ci:\n"
                "\t@true \\\n"
                "\t    test_ss_screen_verdict test_ss_visual_capture_region \\\n"
                "\t    ; true\n"
                "\t@cd tools && PYTHONPATH=\"$$PWD:$$PWD/tests\" python3 -m unittest -v tests/test_observer_fixture.py\n"
                "test-tool-runner-inventory:\n\t@echo runner-inventory >> tools/calls; cd tools && python3 tests/test_tool_test_runner_inventory.py\n")
            if missing:
                (td / "diagnostics/lane-visibility-audit.py").unlink()
            init_fixture_repo(root)
            env = {**os.environ, "GATES_TMPDIR": str(root / "logs")}
            env.pop("GATES_LIB_ONLY", None)
            result = subprocess.run(["bash", str(root / "tools/gates.sh"), "observer"],
                                    env=env, text=True, capture_output=True, timeout=300)
            return result, (td / "calls").read_text() if (td / "calls").exists() else ""

    def test_observer_route_runs_all_checks_without_emulator(self):
        result, calls = self.run_route()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(calls.splitlines(), ["lane-visibility-audit-test.py", "test_lane_visibility_audit.py", "lane-visibility-audit.py", "runner-inventory", "tool-unit"])
        self.assertRegex(result.stdout, r"GATES observer: PASS \(([1-9][0-9]*)/\1 gates")
        self.assertLess(result.stdout.index("GATE observer runner inventory"),
                        result.stdout.index("GATE observer tool units"))
        self.assertNotIn("build-ss", result.stdout)

    def test_real_tool_failure_and_missing_input_cannot_pass(self):
        failed, calls = self.run_route(failure=True)
        self.assertNotEqual(failed.returncode, 0)
        self.assertIn("GATES observer: FAIL", failed.stdout)
        unavailable, calls = self.run_route(missing=True)
        self.assertNotEqual(unavailable.returncode, 0)
        self.assertIn("GATES observer: UNMEASURED", unavailable.stdout)
        self.assertEqual(calls, "")

    def test_runner_inventory_failure_cannot_pass_observer_tier(self):
        failed, calls = self.run_route(inventory_failure=True)
        self.assertNotEqual(failed.returncode, 0)
        self.assertIn("GATES observer: FAIL", failed.stdout)
        self.assertEqual(calls.splitlines(), ["lane-visibility-audit-test.py", "test_lane_visibility_audit.py", "lane-visibility-audit.py", "runner-inventory"])
        self.assertNotIn("GATE observer tool units", failed.stdout)
        self.assertNotIn("tool-unit", calls)


class ObserverToolsHostLeaseWitness(unittest.TestCase):
    """#1675: name the contention confound without ever excusing a failure.

    A foreign --exclusive boot holds the machine-wide lease; a tool unit that
    shells out to ss-slot-boot.sh then waits behind it and times out. Six cases
    did, and the tier said FAIL -- a positive claim about code that was never
    exercised. The fix removes the dependency: those units now run a fake
    emulator under a private lease root, so they are measured even during a boot.

    The witness exists only to annotate. An earlier draft let it downgrade FAIL
    to UNMEASURED, and on its own first real gate run it excused two genuine
    failures that had nothing to do with the lease. A step-global witness cannot
    say WHICH case was blocked, so it must not decide a verdict for one. These
    cases pin that: the mechanism is real, the isolation holds, and the verdict
    is never softened.
    """

    SLOT_BOOT = Path(__file__).resolve().parents[1] / "core/ss-slot-boot.sh"

    def held_lease(self, root):
        """A boot-flock root held exclusively by a LIVE foreign owner (#39)."""
        root = Path(root)
        ready = root.parent / f"held-ready-{os.getpid()}-{time.monotonic_ns()}"
        owner = subprocess.Popen(
            [sys.executable, str(ROOT / "SheepShaver/tools/ns_flock.py"), "run",
             "--root", str(root), "--mode", "exclusive", "--cap", "1", "--",
             sys.executable, "-c",
             "import pathlib, sys, time; pathlib.Path(sys.argv[1]).write_text('1'); time.sleep(120)",
             str(ready)],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        self.addCleanup(lambda: owner.wait(timeout=30))
        self.addCleanup(owner.kill)
        deadline = time.monotonic() + 15
        while not ready.exists() and time.monotonic() < deadline:
            time.sleep(0.05)
        self.assertTrue(ready.exists(), "foreign exclusive holder did not start")
        return owner.pid

    # ---- scorer: only a published witness may downgrade a FAIL ----------

    def score_observer(self, text, status=0, kind="observer-tools"):
        with tempfile.TemporaryDirectory() as tmp:
            log = Path(tmp) / "run.log"
            log.write_text(text)
            plan = Path(tmp) / "plan.log"
            plan.write_text("python3 -m unittest -v test_only_module\n")
            return subprocess.run(
                ["bash", "-c", 'source "$1"; gates_score_observer "$2" "$3" "$4" "$5"',
                 "fixture", str(GATES), kind, str(log), str(status), str(plan)],
                env={**os.environ, "GATES_LIB_ONLY": "1", "GATES_TMPDIR": tmp},
                text=True, capture_output=True, timeout=120)

    FAILING_RUN = ("Ran 6 tests in 78.043s\n\nFAILED (errors=5)\n"
                   "Ran 11 tests in 14.624s\n\nFAILED (failures=1)\n")
    WITNESS = "OBSERVER-HOST-LEASE held owner_pid=4242\n"

    def test_a_witness_annotates_the_failure_and_never_softens_it(self):
        """THE load-bearing case. A held lease must not change the verdict.

        Regression guard for the draft that scored this UNMEASURED and, on its
        first real run, excused two unrelated genuine failures.
        """
        scored = self.score_observer(self.FAILING_RUN + self.WITNESS, status=1)
        # 1 == FAIL. Never 2 (UNMEASURED) and never 0: the lease explains
        # nothing about which case failed.
        self.assertEqual(scored.returncode, 1, scored.stdout)
        self.assertIn("observed audit/test failure", scored.stdout)
        self.assertIn("CAUTION", scored.stdout)
        self.assertIn("pid 4242", scored.stdout)
        self.assertNotIn("NOT MEASURED", scored.stdout)

    def test_the_same_failure_without_a_witness_is_the_same_verdict(self):
        """Only the annotation may differ between the two, never the verdict."""
        scored = self.score_observer(self.FAILING_RUN, status=1)
        self.assertEqual(scored.returncode, 1, scored.stdout)
        self.assertIn("observed audit/test failure", scored.stdout)
        self.assertNotIn("CAUTION", scored.stdout)

    def test_the_annotation_is_scoped_and_leaves_a_pass_alone(self):
        # Only the tool-unit step shells out to the wrapper, so only it carries
        # the note; a lane audit failing during a boot was not blocked by it.
        for kind in ("lane-audit", "lane-mutations", "observer-unit",
                     "runner-inventory"):
            with self.subTest(kind=kind):
                scored = self.score_observer(self.FAILING_RUN + self.WITNESS,
                                             status=1, kind=kind)
                self.assertEqual(scored.returncode, 1, scored.stdout)
                self.assertNotIn("CAUTION", scored.stdout)
        # And a clean run is scored on its own evidence, witness or not.
        clean = ("test_a (test_only_module.T.test_a) ... ok\n"
                 "Ran 1 test in 0.1s\n\nOK\n")
        self.assertEqual(self.score_observer(clean).returncode, 0)
        self.assertEqual(self.score_observer(clean + self.WITNESS).returncode, 0)

    # ---- witness: only a LIVE foreign owner counts ----------------------

    def lease_owner(self, root):
        env = {**os.environ, "GATES_LIB_ONLY": "1",
               "NS_HOST_EXCLUSIVE_ROOT": str(root)}
        env.pop("NS_BOOT_FLOCK_ROOT", None)
        env.pop("NS_BOOT_SHARED_ROOT", None)
        return subprocess.run(
            ["bash", "-c", 'source "$1"; gates_host_lease_owner',
             "fixture", str(GATES)],
            env=env,
            text=True, capture_output=True, timeout=120)

    def test_witness_fires_only_for_a_live_owner(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "hostx"
            # Absent lease root: nothing is held.
            self.assertEqual(self.lease_owner(root).returncode, 1)
            pid = self.held_lease(root)
            held = self.lease_owner(root)
            self.assertEqual(held.returncode, 0, held.stderr)
            self.assertEqual(held.stdout.strip(), str(pid))

    def test_a_stale_or_unpublished_lock_publishes_no_witness(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "hostx"
            lock = root / "lock"
            lock.mkdir(parents=True)
            # No owner published yet: blocks a waiter for at most 5s, which no
            # gate timeout can be blamed on. Must not count.
            self.assertEqual(self.lease_owner(root).returncode, 1)
            dead = subprocess.Popen([sys.executable, "-c", "pass"])
            dead.wait(timeout=30)
            (lock / "owner_pid").write_text(f"{dead.pid}\n")
            self.assertEqual(self.lease_owner(root).returncode, 1)
            (lock / "owner_pid").write_text("not-a-pid\n")
            self.assertEqual(self.lease_owner(root).returncode, 1)

    # ---- mechanism + the isolation that removes it ---------------------

    def slot_boot_fixture(self, root):
        root = Path(root)
        (root / "fake.rom").write_text("rom\n")
        (root / "disk.dsk").write_text("disk\n")
        prefs = root / "owned.prefs"
        prefs.write_text(f"rom {root / 'fake.rom'}\nramsize 268435456\n"
                         f"machine newworld\ndisk {root / 'disk.dsk'}\n")
        emulator = root / "fake-emulator"
        emulator.write_text("#!/bin/sh\necho 'PowerPC CPU emulator by fixture'\nexit 0\n")
        emulator.chmod(0o755)
        # The stub exits by itself at once, so the timeout is only a backstop and a
        # longer one costs nothing when the host is quiet. At 1 s a loaded shared host
        # timed the stub out (rc 124) in a `tools` gate on 2026-09-30.
        return [str(self.SLOT_BOOT), "--prefs", str(prefs), "--binary",
                str(emulator), "--timeout", "15", "--label", "hostlease-test"]

    def test_a_held_lease_blocks_the_wrapper_and_a_private_root_does_not(self):
        """Positive control first: prove the lease really is what stalls a unit.

        Without it, the hermetic arm below would pass for any reason at all.
        """
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            argv = self.slot_boot_fixture(root)
            pid = self.held_lease(root / "foreign")
            env = {**os.environ,
                   "NS_SLOTS_ROOT": str(root / "slots"),
                   "NS_HOST_EXCLUSIVE_TOKEN": "",
                   "NS_HOST_EXCLUSIVE_WAIT_SECONDS": "2"}
            env.pop("NS_BOOT_FLOCK_ROOT", None)
            env.pop("NS_BOOT_SHARED_ROOT", None)
            env.pop("NS_BOOT_ADMITTED", None)
            blocked = subprocess.run(
                argv, text=True, capture_output=True, timeout=60,
                env={**env, "NS_HOST_EXCLUSIVE_ROOT": str(root / "foreign")})
            self.assertNotEqual(blocked.returncode, 0)
            self.assertIn("timed out waiting for shared boot pool", blocked.stderr + blocked.stdout)
            self.assertFalse(list((root / "slots").glob("slot*/runs/*")),
                             "a blocked wrapper must not have reached a run")
            # Same foreign boot still held; only the lease root changes.
            freed = subprocess.run(
                argv, text=True, capture_output=True, timeout=60,
                env={**env, "NS_SLOTS_ROOT": str(root / "slots2"),
                     "NS_HOST_EXCLUSIVE_ROOT": str(root / "private")})
            self.assertEqual(freed.returncode, 0, freed.stderr)
            self.assertEqual(len(list((root / "slots2").glob("slot*/runs/*"))), 1)

    def test_the_two_units_from_1675_run_while_a_foreign_boot_holds_the_lease(self):
        """In-band regression detector for the isolation itself.

        These exact cases are the six #1675 reports. If anyone drops the private
        NS_HOST_EXCLUSIVE_ROOT from either module, they stall here instead of
        stalling inside somebody's gate run a week later.
        """
        with tempfile.TemporaryDirectory() as tmp:
            self.held_lease(Path(tmp) / "hostx")
            ran = subprocess.run(
                # One launching case per module is enough: the isolation each
                # module gained is module-wide (one helper, one env dict), so
                # removing it breaks every case, and running them all here would
                # pay their full cost twice in one gate.
                [sys.executable, "-m", "unittest",
                 "test_chrp_transition_preexec.ChrpTransitionPreexecTest"
                 ".test_default_launches_child_without_identity",
                 "test_cfm_contract_launch_owner.CfmContractLaunchOwnerTest"
                 ".test_slot_prefs_contract_copies_disk_to_the_run"],
                cwd=str(Path(__file__).resolve().parents[1]),
                text=True, capture_output=True, timeout=300,
                env={**os.environ,
                     "NS_HOST_EXCLUSIVE_ROOT": str(Path(tmp) / "hostx"),
                     "NS_HOST_EXCLUSIVE_TOKEN": "",
                     # Keep a regression loud and quick rather than letting it
                     # inherit the 30-minute production wait.
                     "NS_HOST_EXCLUSIVE_WAIT_SECONDS": "20"})
            self.assertEqual(ran.returncode, 0, ran.stderr[-4000:])
            self.assertIn("OK", ran.stderr)



def lock_env(root, **extra):
    env = {**os.environ, "GATES_LIB_ONLY": "1", "NS_GATES_LOCK_ROOT": str(root)}
    env.pop("NS_GATES_SHARED_MAX", None)
    env.update(extra)
    return env


ACQUIRE = 'source "$1"; TIER="$2"; REASON="$3"; gates_host_lock_acquire; rc=$?; echo "rc=$rc"; '


class HostGateLock(unittest.TestCase):
    """One heavy gates.sh at a time: acquire, queue, crash recovery, bound, override."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name) / "lock-root"
        self.holders = []

    def tearDown(self):
        for proc in self.holders:
            if proc.stdin is not None:
                # Let the fixture shell wait for its lock helper to exit before
                # removing the root. Killing the shell first races helper cleanup.
                if not proc.stdin.closed:
                    proc.stdin.close()
            elif proc.poll() is None:
                proc.kill()
            proc.wait(timeout=30)
            proc.stdout.close()
        self.tmp.cleanup()

    def hold(self, seconds=60, tier="holder-tier", reason="holding for a unit", **extra):
        """Start a runner that takes the lock and keeps it; return once it is held."""
        script = ACQUIRE + 'read -r -t "$4" _ || true; gates_host_lock_release'
        proc = subprocess.Popen(["bash", "-c", script, "fixture", str(GATES), tier, reason, str(seconds)],
                                env=lock_env(self.root, **extra), text=True, stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.holders.append(proc)
        line = proc.stdout.readline()
        while line.startswith("gates.sh: "):   # e.g. the shared-mode notice
            line = proc.stdout.readline()
        self.assertEqual(line.strip(), "rc=0")
        return proc

    def acquire(self, tier="queued-tier", **extra):
        return subprocess.run(["bash", "-c", ACQUIRE + 'cat "$NS_GATES_LOCK_ROOT/owner"; gates_host_lock_release',
                               "fixture", str(GATES), tier, "queued reason"],
                              env=lock_env(self.root, **extra), text=True, capture_output=True, timeout=120)

    def test_acquire_publishes_owner_and_release_withdraws_it(self):
        result = self.acquire()
        self.assertIn("rc=0", result.stdout, result.stdout + result.stderr)
        self.assertIn("tier=queued-tier\nreason=queued reason\n", result.stdout)
        self.assertNotIn("QUEUED", result.stdout)
        self.assertFalse((self.root / "owner").exists())

    @staticmethod
    def read_until(proc, buf, done, end):
        """Unbuffered read of proc.stdout into buf (a list of str chunks) until done(text) or the
        monotonic deadline `end` or EOF; returns the text so far. Raw os.read, not readline():
        a TextIO buffer can hold a line select() no longer reports, and communicate() would
        then drop it."""
        fd = proc.stdout.fileno()
        while not done("".join(buf)):
            left = end - time.monotonic()
            if left <= 0:
                break
            ready, _, _ = select.select([fd], [], [], left)
            if not ready:
                break
            chunk = os.read(fd, 65536)
            if not chunk:
                break
            buf.append(chunk.decode(errors="replace"))
        return "".join(buf)

    # Seconds the test watches a QUEUED waiter while the holder demonstrably still holds. The
    # waiter polls once a second, so this spans at least three of its grant checks. It is an
    # observation length, not a pass/fail timer: on a correct lock nothing can be granted in it
    # however slow the runner is; load can only shorten how much of an early-grant bug it sees.
    EXCLUSIVE_WATCH_S = 3

    def test_second_runner_queues_naming_the_holder_then_proceeds(self):
        # The holder keeps the lock until this test releases it via stdin, then touches
        # `released` and exits. Technical: the waiter's first report comes >= 2 s after its own
        # start, and the old fixed 4 s holder could already be in finish() (holders/<pid>
        # unlinked, flock not yet dropped) when a loaded runner reached that report, so it named
        # no holder (CI runs 46690473031 and 46693850016 attempt 1; reproduced by stretching the
        # waiter's 1 s poll to 4 s, #3597). Plain terms: the test raced its own fixture's timer.
        # Exclusivity witness: after QUEUED, the test watches EXCLUSIVE_WATCH_S with the holder
        # alive and requires no grant (`rc=`) in that window; then the waiter must report the
        # marker, which the holder writes only after release was requested. What this does NOT
        # cover: an early grant after the watch window closes but before the holder's flock child
        # exits; other HostGateLock tests cover that release boundary.
        released = Path(self.tmp.name) / "released"
        release = 'read -r _; touch "$4"; gates_host_lock_release'
        holder = subprocess.Popen(["bash", "-c", ACQUIRE + release, "fixture", str(GATES),
                                   "holder-tier", "first in line", str(released)],
                                  env=lock_env(self.root), text=True, stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.holders.append(holder)
        line = holder.stdout.readline()
        while line.startswith("gates.sh: "):   # e.g. the shared-mode notice
            line = holder.stdout.readline()
        self.assertEqual(line.strip(), "rc=0")
        waiter = subprocess.Popen(["bash", "-c", ACQUIRE + '[ -e "$4" ] && echo "granted after the holder released"; '
                                   'cat "$NS_GATES_LOCK_ROOT/owner"; gates_host_lock_release',
                                   "fixture", str(GATES), "queued-tier", "queued reason", str(released)],
                                  env=lock_env(self.root, NS_GATES_LOCK_WAIT="120"),
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.holders.append(waiter)
        buf = []
        out = self.read_until(waiter, buf, lambda t: "QUEUED for the host gate lock" in t and t.endswith("\n"),
                              time.monotonic() + 120)
        queued = [ln for ln in out.splitlines() if "QUEUED for the host gate lock" in ln]
        self.assertTrue(queued, out)
        self.assertNotIn("rc=", out, "granted before it ever queued")
        self.assertIn(f"pid={holder.pid} tier=holder-tier reason=first in line", queued[0])
        out = self.read_until(waiter, buf, lambda t: "rc=" in t, time.monotonic() + self.EXCLUSIVE_WATCH_S)
        self.assertNotIn("rc=", out, "the waiter was granted while the holder still held the lock")
        self.assertIsNone(holder.poll(), "the holder left before the exclusivity watch ended")
        holder.stdin.write("\n")
        holder.stdin.close()
        self.assertEqual(holder.wait(120), 0)
        self.assertEqual(waiter.wait(180), 0)
        out = self.read_until(waiter, buf, lambda t: False, time.monotonic() + 10)
        self.assertIn("rc=0", out)
        self.assertIn("host gate lock acquired after", out)
        # Granted only after release was requested (the marker predates the holder's release).
        self.assertIn("granted after the holder released", out)

    def test_sigkilled_holder_never_wedges_the_queue(self):
        holder = self.hold(seconds=600)
        holder.kill()
        holder.wait(timeout=30)
        # Its stale owner record may remain; the kernel-released flock is what counts.
        # Wait bound 300 s versus a 60 s ceiling: a wedged queue pays the whole wait, so
        # the two cannot be confused even when a loaded host stretches a healthy grant.
        start = time.monotonic()
        result = self.acquire(NS_GATES_LOCK_WAIT="300")
        self.assertIn("rc=0", result.stdout, result.stdout + result.stderr)
        self.assertLess(time.monotonic() - start, 60)
        self.assertIn("tier=queued-tier", result.stdout)

    def test_bound_reached_returns_3_and_releases_its_place(self):
        self.hold()
        result = self.acquire(NS_GATES_LOCK_WAIT="3")
        self.assertIn("rc=3", result.stdout, result.stdout + result.stderr)
        self.assertIn("gave up after", result.stdout)
        self.assertIn("tier=holder-tier", result.stdout)
        # The bounded waiter's own holder process must not linger in the queue.
        leftovers = subprocess.run(["pgrep", "-f", str(self.root)], text=True, capture_output=True, timeout=60).stdout.split()
        self.assertEqual(len(leftovers), 1, leftovers)
        # ...and its FIFO ticket (#2133) must not stay behind to confuse later probes.
        self.assertEqual(sorted(os.listdir(self.root / "queue")), [])

    # ---- FIFO admission (#2133) ------------------------------------------------
    def foreign_ticket(self, name, seconds):
        """An older waiter's ticket, flock-held by a live process for `seconds` (a live queue slot)."""
        (self.root / "queue").mkdir(parents=True, exist_ok=True)
        code = ("import fcntl,os,sys,time; fd=os.open(sys.argv[1], os.O_RDWR|os.O_CREAT, 0o666); "
                "fcntl.flock(fd, fcntl.LOCK_EX); print('held', flush=True); time.sleep(float(sys.argv[2]))")
        proc = subprocess.Popen([sys.executable, "-c", code, str(self.root / "queue" / name), str(seconds)],
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.holders.append(proc)
        self.assertEqual(proc.stdout.readline().strip(), "held")
        return proc

    def test_an_older_live_ticket_goes_first_even_when_the_lock_is_free(self):
        # Nobody holds the main lock, so the pre-#2133 poller would take it at once.
        ticket = self.foreign_ticket("00000000000000000001.1", 4)
        start = time.monotonic()
        result = self.acquire(NS_GATES_LOCK_WAIT="30")
        self.assertIn("rc=0", result.stdout, result.stdout + result.stderr)
        self.assertGreaterEqual(time.monotonic() - start, 3.0, "jumped a live older ticket")
        self.assertIsNotNone(ticket.poll())

    def test_a_dead_ticket_never_blocks_the_queue(self):
        queue = self.root / "queue"
        queue.mkdir(parents=True)
        (queue / "00000000000000000001.1").write_text("")   # no process holds its flock
        # Wait bound 300 s versus a 60 s ceiling (see the SIGKILLed-holder case).
        start = time.monotonic()
        result = self.acquire(NS_GATES_LOCK_WAIT="300")
        self.assertIn("rc=0", result.stdout, result.stdout + result.stderr)
        self.assertLess(time.monotonic() - start, 60)
        self.assertEqual(sorted(os.listdir(queue)), [])   # probed, found dead, tidied

    def test_three_waiters_are_admitted_in_arrival_order(self):
        self.hold(seconds=4)
        stamp = 'python3 -c "import time; print(\\"t=%.3f\\" % time.time())"; sleep 2; gates_host_lock_release'
        procs = []
        for tier in ("first-waiter", "second-waiter"):
            procs.append(subprocess.Popen(["bash", "-c", ACQUIRE + stamp, "fixture", str(GATES), tier, "fifo"],
                                          env=lock_env(self.root, NS_GATES_LOCK_WAIT="60"), text=True,
                                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT))
            time.sleep(1.2)
        outs = [p.communicate(timeout=60)[0] for p in procs]
        times = [float(re.search(r"t=([0-9.]+)", out).group(1)) for out in outs]
        self.assertLess(times[0], times[1], outs)
        self.assertGreaterEqual(times[1] - times[0], 1.5, "the second waiter overlapped the first")

    def test_queue_history_records_wait_hold_and_abandon(self):
        # #2133: the wait distribution needs retained data; each event is one line.
        holder = self.hold(seconds=3, tier="history-holder")
        result = self.acquire(NS_GATES_LOCK_WAIT="30")
        self.assertIn("rc=0", result.stdout, result.stdout + result.stderr)
        holder.wait(timeout=60)
        self.hold(seconds=30)
        gave_up = self.acquire(tier="history-quitter", NS_GATES_LOCK_WAIT="2")
        self.assertIn("rc=3", gave_up.stdout, gave_up.stdout + gave_up.stderr)
        rows = [dict(kv.split("=", 1) for kv in line.split())
                for line in (self.root / "history.log").read_text().splitlines()]
        queued = [r for r in rows if r["tier"] == "queued-tier"]
        self.assertEqual([r["event"] for r in queued], ["acquire", "release"], rows)
        self.assertGreaterEqual(int(queued[0]["waited_s"]), 1, queued)
        self.assertNotEqual(queued[1]["held_s"], "-")
        held = [r for r in rows if r["tier"] == "history-holder"]
        self.assertEqual([r["event"] for r in held], ["acquire", "release"], rows)
        quitter = [r for r in rows if r["tier"] == "history-quitter"]
        self.assertEqual([r["event"] for r in quitter], ["abandon"], rows)
        self.assertEqual(quitter[0]["held_s"], "-")

    def test_override_skips_the_lock_loudly(self):
        self.hold()
        result = self.acquire(NS_GATES_SKIP_HOST_LOCK="1", NS_GATES_LOCK_WAIT="2")
        self.assertIn("rc=0", result.stdout)
        self.assertIn("NS_GATES_SKIP_HOST_LOCK=1 -- NOT taking the host gate lock", result.stderr)
        self.assertIn("contaminated", result.stderr)
        self.assertIn("tier=holder-tier", result.stdout)   # the owner is still the holder

    # ---- shared/exclusive classes (2026-11-07) ----------------------------------
    def old_style_exclusive(self, seconds):
        """A pre-2026-11-07 gates.sh holder: plain LOCK_EX on the main lock file."""
        self.root.mkdir(parents=True, exist_ok=True)
        code = ("import fcntl,os,sys,time; fd=os.open(sys.argv[1], os.O_RDWR|os.O_CREAT, 0o666); "
                "fcntl.flock(fd, fcntl.LOCK_EX); print('held', flush=True); time.sleep(float(sys.argv[2]))")
        proc = subprocess.Popen([sys.executable, "-c", code, str(self.root / "lock"), str(seconds)],
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.holders.append(proc)
        self.assertEqual(proc.stdout.readline().strip(), "held")
        return proc

    def test_tier_classes(self):
        def mode(tier, **extra):
            return subprocess.run(["bash", "-c", 'source "$1"; gates_host_lock_mode "$2"', "f", str(GATES), tier],
                                  env=lock_env(self.root, **extra), text=True, capture_output=True, timeout=120).stdout.strip()
        def needs_lock(tier):
            return subprocess.run(["bash", "-c", 'source "$1"; gates_tier_needs_host_lock "$2"', "f", str(GATES), tier],
                                  env=lock_env(self.root), text=True, capture_output=True, timeout=120).returncode == 0
        for tier in ("tools", "host-cpp", "e2e-offline", "observer", "observer-fast", "observer-full",
                     "inner", "task", "task-observer", "nvram", "full", "full-observer", "product-smoke"):
            self.assertEqual(mode(tier), "shared", tier)
        for tier in ("golden", "docs", "holder-tier", ""):
            self.assertEqual(mode(tier), "exclusive", tier)
        for tier in ("docs", "observer-fast", "host-cpp", "tools", "golden"):
            self.assertFalse(needs_lock(tier), f"{tier} should be lock-free on /tmp/ns-gates-lock")
        for tier in ("e2e-offline", "observer", "observer-full", "inner", "task", "task-observer", "nvram", "full", "full-observer"):
            self.assertTrue(needs_lock(tier), f"{tier} should use /tmp/ns-gates-lock")
        self.assertEqual(mode("task", NS_GATES_LOCK_MODE="exclusive"), "exclusive")
        # The override can only ask for MORE isolation, never less.
        self.assertEqual(mode("golden", NS_GATES_LOCK_MODE="shared"), "exclusive")

    def test_shared_tiers_overlap_up_to_the_cap(self):
        self.hold(tier="tools", reason="first shared")
        start = time.monotonic()
        result = self.acquire(tier="task", NS_GATES_LOCK_WAIT="300", NS_GATES_SHARED_MAX="2")
        self.assertIn("rc=0", result.stdout, result.stdout + result.stderr)
        # The ORDER evidence is the first assertion: it never queued. The elapsed ceiling
        # (60 s against a 300 s wait) only backstops it.
        self.assertNotIn("QUEUED", result.stdout)
        self.assertIn("held SHARED", result.stdout)
        self.assertLess(time.monotonic() - start, 60)

    def test_shared_cap_is_enforced(self):
        self.hold(tier="tools", seconds=600)
        result = self.acquire(tier="task", NS_GATES_LOCK_WAIT="3", NS_GATES_SHARED_MAX="1")
        self.assertIn("rc=3", result.stdout, result.stdout + result.stderr)
        self.assertIn("mode=shared", result.stdout)

    def test_default_shared_cap_is_two_and_env_override_admits_three(self):
        self.hold(tier="tools", seconds=600, reason="slot-0")
        self.hold(tier="task", seconds=600, reason="slot-1")
        blocked = self.acquire(tier="e2e-offline", NS_GATES_LOCK_WAIT="2")
        self.assertIn("rc=3", blocked.stdout, blocked.stdout + blocked.stderr)
        self.assertIn("mode=shared", blocked.stdout)

        admitted = self.acquire(tier="e2e-offline", NS_GATES_LOCK_WAIT="30", NS_GATES_SHARED_MAX="3")
        self.assertIn("rc=0", admitted.stdout, admitted.stdout + admitted.stderr)
        self.assertNotIn("QUEUED", admitted.stdout)
        self.assertIn("held SHARED (tier e2e-offline; up to 3 shared gate runs overlap)", admitted.stdout)

    def test_exclusive_tier_waits_for_a_shared_holder(self):
        self.hold(tier="tools", seconds=600)
        result = self.acquire(tier="golden", NS_GATES_LOCK_WAIT="3", NS_GATES_SHARED_MAX="3")
        self.assertIn("rc=3", result.stdout, result.stdout + result.stderr)

    def test_shared_tier_waits_for_an_exclusive_holder(self):
        self.hold(tier="golden", seconds=600)
        result = self.acquire(tier="tools", NS_GATES_LOCK_WAIT="3", NS_GATES_SHARED_MAX="3")
        self.assertIn("rc=3", result.stdout, result.stdout + result.stderr)
        self.assertIn("tier=golden", result.stdout)

    def test_an_older_gates_sh_holder_still_excludes_shared_runs(self):
        # Backward compatibility: an older checkout's runner holds plain LOCK_EX.
        old = self.old_style_exclusive(4)
        start = time.monotonic()
        result = self.acquire(tier="tools", NS_GATES_LOCK_WAIT="30", NS_GATES_SHARED_MAX="3")
        self.assertIn("rc=0", result.stdout, result.stdout + result.stderr)
        self.assertGreaterEqual(time.monotonic() - start, 3.0, "a shared run overlapped an old exclusive holder")
        self.assertIsNotNone(old.poll())

    def test_a_shared_holder_blocks_an_older_gates_sh(self):
        # The older runner polls LOCK_EX|LOCK_NB on the same file; it must fail while shared is held.
        self.hold(tier="tools", seconds=600)
        code = ("import fcntl,os,sys; fd=os.open(sys.argv[1], os.O_RDWR)\n"
                "try:\n fcntl.flock(fd, fcntl.LOCK_EX|fcntl.LOCK_NB); print('GOT')\n"
                "except BlockingIOError:\n print('BLOCKED')")
        out = subprocess.run([sys.executable, "-c", code, str(self.root / "lock")], text=True,
                             capture_output=True, timeout=120).stdout.strip()
        self.assertEqual(out, "BLOCKED")

    def test_a_queued_exclusive_is_not_overtaken_by_later_shared_runs(self):
        # FIFO across classes: once an exclusive waiter is in line, a later shared
        # arrival waits behind it even though a shared slot is free.
        self.hold(tier="tools", seconds=4)
        stamp = 'python3 -c "import time; print(\\"t=%.3f\\" % time.time())"; sleep 2; gates_host_lock_release'
        procs = []
        for tier in ("golden", "tools"):
            procs.append(subprocess.Popen(["bash", "-c", ACQUIRE + stamp, "fixture", str(GATES), tier, "fifo"],
                                          env=lock_env(self.root, NS_GATES_LOCK_WAIT="60", NS_GATES_SHARED_MAX="3"),
                                          text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT))
            time.sleep(1.2)
        outs = [p.communicate(timeout=60)[0] for p in procs]
        times = [float(re.search(r"t=([0-9.]+)", out).group(1)) for out in outs]
        self.assertGreaterEqual(times[1] - times[0], 1.5, outs)

    def test_owner_names_a_remaining_shared_holder_after_one_leaves(self):
        second = self.hold(tier="task", seconds=600, reason="stays")
        result = self.acquire(tier="tools", NS_GATES_LOCK_WAIT="30", NS_GATES_SHARED_MAX="3")
        self.assertIn("rc=0", result.stdout, result.stdout + result.stderr)
        owner = (self.root / "owner").read_text()
        self.assertIn(f"pid={second.pid}\n", owner)
        self.assertIn("mode=shared\n", owner)

    def test_history_records_mode_and_gate_durations(self):
        script = ACQUIRE + 'gates_history_gate "machine suite" PASS 73; gates_host_lock_release'
        result = subprocess.run(["bash", "-c", script, "fixture", str(GATES), "tools", "r"],
                                env=lock_env(self.root), text=True, capture_output=True, timeout=60)
        self.assertIn("rc=0", result.stdout, result.stdout + result.stderr)
        rows = [dict(kv.split("=", 1) for kv in line.split())
                for line in (self.root / "history.log").read_text().splitlines()]
        self.assertEqual([r["event"] for r in rows], ["acquire", "gate", "release"], rows)
        self.assertEqual({r["mode"] for r in rows}, {"shared"})
        self.assertEqual((rows[1]["name"], rows[1]["status"], rows[1]["secs"]), ("machine%20suite", "PASS", "73"))
        self.assertRegex(rows[1]["load5"], r"^[0-9]+(\.[0-9]+)?$")

    def test_load_note_appears_only_on_an_overloaded_host(self):
        def note(load):
            return subprocess.run(
                ["bash", "-c", 'source "$1"; gates_load5() { echo "$LOAD"; }; getconf() { echo 10; }; gates_load_note',
                 "fixture", str(GATES)], env=lock_env(self.root, LOAD=load), text=True, capture_output=True, timeout=60)
        for load, expected in (("50.00", True), ("72.31", True), ("49.99", False), ("2.35", False), ("?", False)):
            with self.subTest(load=load):
                result = note(load)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual("host load is " + load in result.stdout, expected, result.stdout)

    def test_cli_still_queued_is_unmeasured_and_runs_no_gate(self):
        self.hold()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            (root / "SheepShaver/tools/core").mkdir(parents=True)
            shutil.copy2(GATES, root / "tools/gates.sh")
            shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
            shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt", root / "tools/observer-tier-surfaces.txt")
            shutil.copy2(ROOT / "SheepShaver/tools/core/ns_flock.py", root / "SheepShaver/tools/core/ns_flock.py")
            venv_bin = root / "SheepShaver/e2e/.venv/bin"
            venv_bin.mkdir(parents=True)
            (venv_bin / "python").write_text("#!/bin/sh\nexit 0\n")
            (venv_bin / "python").chmod(0o755)
            (root / "SheepShaver/e2e/.venv/.installed").write_text("installed\n")
            materialize_observer_registry(root)
            init_fixture_repo(root)
            env = {**os.environ, "NS_GATES_LOCK_ROOT": str(self.root), "NS_GATES_LOCK_WAIT": "2",
                   "GATES_TMPDIR": str(root / ".git/gate-logs")}
            env.pop("GATES_LIB_ONLY", None)
            result = subprocess.run(["bash", str(root / "tools/gates.sh"), "e2e-offline", "--reason", "queued unit"],
                                    cwd=root, env=env, text=True, capture_output=True, timeout=60)
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        gates = [line for line in result.stdout.splitlines() if line.startswith("GATE ")]
        self.assertEqual(len(gates), 1, result.stdout)
        self.assertTrue(gates[0].startswith("GATE host gate lock: UNMEASURED"), gates[0])
        self.assertIn("GATES e2e-offline: UNMEASURED (0/1 gates, failed: host gate lock", result.stdout)

    def test_docs_tier_does_not_queue(self):
        self.hold()
        docs = DocsScopeCoverage()
        tmp, root = docs.fixture()
        try:
            result = docs.run_docs(root, NS_GATES_LOCK_ROOT=str(self.root), NS_GATES_LOCK_WAIT="2")
        finally:
            tmp.cleanup()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("host gate lock", result.stdout)

    def test_task_refuses_registered_observer_surface_before_lock(self):
        self.hold()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            shutil.copy2(GATES, root / "tools/gates.sh")
            shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
            shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt",
                         root / "tools/observer-tier-surfaces.txt")
            selected = root / "SheepShaver/tools/tests/test_nk_dr_stack_transition_observer.py"
            selected.parent.mkdir(parents=True)
            selected.write_text("baseline\n")
            materialize_observer_registry(root)
            (root / "SheepShaver/src/Unix").mkdir(parents=True, exist_ok=True)
            (root / "SheepShaver/src/Unix/Makefile").write_text("all:\n\ttrue\n")
            init_fixture_repo(root)
            selected.write_text("changed observer driver\n")
            subprocess.run(["git", "add", str(selected.relative_to(root))],
                           cwd=root, check=True, timeout=60)
            subprocess.run(["git", "commit", "-qm", "observer driver change"],
                           cwd=root, check=True, timeout=60)
            logs_dir = root / ".git/gate-logs"
            env = {**os.environ, "NS_GATES_LOCK_ROOT": str(self.root), "NS_GATES_LOCK_WAIT": "2",
                   "GATES_TMPDIR": str(logs_dir)}
            env.pop("GATES_LIB_ONLY", None)
            result = subprocess.run(["bash", str(root / "tools/gates.sh"), "task"],
                                    cwd=root, env=env, text=True, capture_output=True, timeout=60)
            receipt = json.loads((logs_dir / "invocation.json").read_text())
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("GATE observer coverage selection: UNMEASURED", result.stdout)
        self.assertIn("test_nk_dr_stack_transition_observer.py", result.stdout)
        self.assertIn("tools/gates.sh task-observer", result.stdout)
        self.assertNotIn("host gate lock", result.stdout)
        self.assertNotIn("QUEUED", result.stdout)
        history = (self.root / "history.log").read_text() if (self.root / "history.log").exists() else ""
        self.assertNotIn("tier=task", history,
                         "observer scope refusal must happen before queuing on the host gate lock")
        self.assertEqual(receipt["exit_status"], 1)
        self.assertEqual(receipt["status"], "UNMEASURED")
        self.assertEqual([g["name"] for g in receipt["gates"]], ["observer coverage selection"])
        self.assertEqual(receipt["gates"][0]["status"], "UNMEASURED")


class ToolsTierScope(unittest.TestCase):
    """`tools` runs no emulator build, so it must refuse anything that could need one."""

    def fixture(self):
        tmp = tempfile.TemporaryDirectory()
        root = Path(tmp.name)
        (root / "tools").mkdir()
        shutil.copy2(GATES, root / "tools/gates.sh")
        shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
        shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt", root / "tools/observer-tier-surfaces.txt")
        materialize_observer_registry(root)
        for rel in ("SheepShaver/src/Unix/about_window_unix.cpp", "SheepShaver/tools/core/ss-slot-boot.sh",
                    "SheepShaver/tools/core/gen_video_ndrv.py", "tools/check_doc_links.py", "docs/guide.md"):
            path = root / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("baseline\n")
        init_fixture_repo(root)
        return tmp, root

    def scope(self, root):
        return subprocess.run(["bash", "-c", 'source "$1"; gates_tools_scope', "fixture", str(root / "tools/gates.sh")],
                              cwd=root, env={**os.environ, "GATES_LIB_ONLY": "1"}, text=True, capture_output=True, timeout=120)

    def edit(self, root, rel, commit=False):
        path = root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("changed\n")
        if commit:
            subprocess.run(["git", "add", rel], cwd=root, check=True, timeout=60)
            subprocess.run(["git", "commit", "-qm", "edit"], cwd=root, check=True, timeout=60)

    def test_classification(self):
        cases = [
            ((), 4, ""),
            (("tools/check_doc_links.py", "SheepShaver/tools/core/ss-slot-boot.sh", "docs/guide.md",
              "SheepShaver/tools/new_tool.py", "SheepShaver/mk/test-tools-ci.txt",
              "SheepShaver/mk/test-sheep.txt"), 0, ""),
            (("tools/check_doc_links.py", "SheepShaver/src/Unix/about_window_unix.cpp"), 1,
             "SheepShaver/src/Unix/about_window_unix.cpp\n"),
            # The publisher is a registered observer owner. Preserve a
            # general-source negative and explicitly test its stronger route.
            (("tools/check_doc_links.py", "SheepShaver/src/Unix/main_unix.cpp"), 3,
             "SheepShaver/src/Unix/main_unix.cpp\n"),
            (("SheepShaver/mk/microtests.mk",), 3,
             "SheepShaver/mk/microtests.mk\n"),
            (("SheepShaver/tools/core/gen_video_ndrv.py",), 1,
             "SheepShaver/tools/core/gen_video_ndrv.py (executed by build-ss/test-jit)\n"),
            (("SheepShaver/tools/diagnostics/check_jit_codegen.py",), 1,
             "SheepShaver/tools/diagnostics/check_jit_codegen.py (executed by build-ss/test-jit)\n"),
            (("SheepShaver/tools/tests/test_xlate_leaf_nosimd.py",), 1,
             "SheepShaver/tools/tests/test_xlate_leaf_nosimd.py (executed by build-ss/test-jit)\n"),
            (("SheepShaver/tools/tests/test_nk_dr_stack_transition_observer.py", "SheepShaver/src/Unix/about_window_unix.cpp"), 3,
             "SheepShaver/tools/tests/test_nk_dr_stack_transition_observer.py\n"),
            ((".github/workflows/e2e-harness.yml", ".github/workflows/tool-tests.yml",
              ".github/workflows/custom.yaml"), 0, ""),
            ((".github/workflows/helper.sh",), 1, ".github/workflows/helper.sh\n"),
            ((".github/CODEOWNERS",), 1, ".github/CODEOWNERS\n"),
        ]
        for paths, want_rc, want_out in cases:
            for commit in (False, True):
                with self.subTest(paths=paths, commit=commit):
                    tmp, root = self.fixture()
                    try:
                        for rel in paths:
                            self.edit(root, rel, commit=commit)
                        result = self.scope(root)
                    finally:
                        tmp.cleanup()
                    self.assertEqual(result.returncode, want_rc, result.stdout + result.stderr)
                    self.assertEqual(result.stdout, want_out)

    def test_missing_origin_main_is_never_eligible(self):
        tmp, root = self.fixture()
        try:
            subprocess.run(["git", "update-ref", "-d", "refs/remotes/origin/main"], cwd=root, check=True, timeout=60)
            result = self.scope(root)
        finally:
            tmp.cleanup()
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)

    def test_cli_refuses_source_change_before_queueing_or_running_a_gate(self):
        tmp, root = self.fixture()
        try:
            self.edit(root, "SheepShaver/src/Unix/about_window_unix.cpp")
            env = {**os.environ, "GATES_TMPDIR": str(root / ".git/gate-logs")}
            env.pop("GATES_LIB_ONLY", None)
            result = subprocess.run(["bash", str(root / "tools/gates.sh"), "tools"], cwd=root, env=env,
                                    text=True, capture_output=True, timeout=60)
        finally:
            tmp.cleanup()
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertIn("REFUSING the tools tier", result.stderr)
        self.assertIn("Run 'tools/gates.sh task'", result.stderr)
        self.assertNotIn("GATE ", result.stdout)
        self.assertNotIn("host gate lock", result.stdout)

    def test_cli_sends_observer_surface_to_task_observer(self):
        tmp, root = self.fixture()
        try:
            self.edit(root, "SheepShaver/tools/tests/test_nk_dr_stack_transition_observer.py")
            env = {**os.environ, "GATES_TMPDIR": str(root / ".git/gate-logs")}
            env.pop("GATES_LIB_ONLY", None)
            result = subprocess.run(["bash", str(root / "tools/gates.sh"), "tools"], cwd=root, env=env,
                                    text=True, capture_output=True, timeout=60)
        finally:
            tmp.cleanup()
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
        self.assertIn("tools/gates.sh task-observer", result.stderr)

    def makefile_fixture(self):
        """A fixture whose test manifests live in SheepShaver/mk/*.txt (#98 5B)."""
        tmp, root = self.fixture()
        (root / "SheepShaver/mk").mkdir(parents=True, exist_ok=True)
        (root / "SheepShaver/mk/test-tools-ci.txt").write_text("test_a\ntest_b\n")
        (root / "SheepShaver/mk/test-sheep.txt").write_text("test_a\n")
        (root / "SheepShaver/mk/microtests.mk").write_text("test-heartbeat:\n\t@true\n")
        (root / "SheepShaver/Makefile").write_text(
            "TEST_TOOLS_CI_MODULES = $(shell cat mk/test-tools-ci.txt)\n"
            "test-tools-ci: test-addresses-tsv\n"
            "\t@cd tools && python3 -m unittest $(TEST_TOOLS_CI_MODULES)\n"
        )
        subprocess.run(["git", "add", "-A"], cwd=root, check=True, timeout=60)
        subprocess.run(["git", "commit", "-qm", "manifest makefile"], cwd=root, check=True, timeout=60)
        subprocess.run(["git", "update-ref", "refs/remotes/origin/main", "HEAD"], cwd=root, check=True, timeout=60)
        return tmp, root

    def select_mode(self, root):
        return subprocess.run(["bash", "-c", 'source "$1"; gates_observer_select_mode fast', "fixture",
                               str(root / "tools/gates.sh")],
                              cwd=root, env={**os.environ, "GATES_LIB_ONLY": "1"}, text=True, capture_output=True, timeout=120)

    def test_manifest_test_list_edit_takes_tools_tier_and_fast_route(self):
        # #98 5B: registering a new tool test in mk/*.txt is admitted to tools tier and stays FAST.
        for commit in (False, True):
            with self.subTest(commit=commit):
                tmp, root = self.makefile_fixture()
                try:
                    manifest = root / "SheepShaver/mk/test-tools-ci.txt"
                    manifest.write_text("test_a\ntest_b\ntest_new\n")
                    if commit:
                        subprocess.run(["git", "commit", "-qam", "add test"], cwd=root, check=True, timeout=60)
                    scope, mode = self.scope(root), self.select_mode(root)
                finally:
                    tmp.cleanup()
                self.assertEqual(scope.returncode, 0, scope.stdout + scope.stderr)
                self.assertEqual(scope.stdout, "")
                self.assertIn("FAST (ordinary observer surface", mode.stdout, mode.stdout + mode.stderr)

    def test_makefile_and_microtests_edits_refuse_tools_and_select_full(self):
        for rel in ("SheepShaver/Makefile", "SheepShaver/mk/microtests.mk"):
            with self.subTest(rel=rel):
                tmp, root = self.makefile_fixture()
                try:
                    with (root / rel).open("a") as fh:
                        fh.write("\n# policy/microtest edit\n")
                    scope, mode = self.scope(root), self.select_mode(root)
                finally:
                    tmp.cleanup()
                self.assertEqual(scope.returncode, 3, scope.stdout + scope.stderr)
                self.assertEqual(scope.stdout, f"{rel}\n")
                self.assertIn(f"FULL (policy surface changed: {rel})", mode.stdout)

    def test_gate_test_edit_takes_fast_route_and_runs_its_module(self):
        # Ken, 2026-11-07 (#4): editing the gate's own test module is a test edit.
        tmp, root = self.makefile_fixture()
        try:
            rel = "SheepShaver/tools/tests/test_gates_task_portable.py"
            with (root / rel).open("a") as fh:
                fh.write("# new case\n")
            mode = self.select_mode(root)
            with (root / "tools/gates.sh").open("a") as fh:
                fh.write("\n# policy edit\n")
            both = self.select_mode(root)
        finally:
            tmp.cleanup()
        self.assertIn("observer mode: FAST", mode.stdout, mode.stdout + mode.stderr)
        self.assertIn("gate selector tests (test_gates_task_portable.py changed", mode.stdout)
        # Any other policy path in the same diff still escalates.
        self.assertIn("FULL (policy surface changed: tools/gates.sh)", both.stdout)
        self.assertNotIn("gate selector tests", both.stdout)

    def test_workflow_yaml_admitted_unless_registered_observer(self):
        # Non-observer workflow YAML edits run the tools tier (includes
        # test_workflow_runner_safety and tool-tests inventory), while any
        # workflow listed in tools/observer-tier-surfaces.txt still escalates.
        for commit in (False, True):
            with self.subTest(case="non-observer", commit=commit):
                tmp, root = self.fixture()
                try:
                    for rel in (".github/workflows/e2e-harness.yml", ".github/workflows/custom.yaml"):
                        self.edit(root, rel, commit=commit)
                    scope = self.scope(root)
                    env = {**os.environ}
                    env.pop("GATES_LIB_ONLY", None)
                    auto = subprocess.run(
                        ["bash", str(root / "tools/gates.sh"), "auto", "--print-only"],
                        cwd=root, env=env, text=True, capture_output=True, timeout=120,
                    )
                finally:
                    tmp.cleanup()
                self.assertEqual((scope.returncode, scope.stdout), (0, ""), scope.stderr)
                self.assertEqual(auto.returncode, 0, auto.stderr)
                self.assertEqual(auto.stdout.strip(), "tools", auto.stderr)

        registered_workflows = [
            line for line in (ROOT / "tools/observer-tier-surfaces.txt").read_text().splitlines()
            if line.startswith(".github/workflows/")
        ]
        obs_workflow = registered_workflows[0] if registered_workflows else ".github/workflows/e2e-harness.yml"
        for commit in (False, True):
            with self.subTest(case="observer-workflow", commit=commit):
                tmp, root = self.fixture()
                try:
                    if not registered_workflows:
                        registry = root / "tools/observer-tier-surfaces.txt"
                        registry.write_text(registry.read_text() + obs_workflow + "\n")
                        wf = root / obs_workflow
                        wf.parent.mkdir(parents=True, exist_ok=True)
                        wf.write_text("baseline\n")
                        subprocess.run(["git", "add", "tools/observer-tier-surfaces.txt", obs_workflow],
                                       cwd=root, check=True, timeout=60)
                        subprocess.run(["git", "commit", "-qm", "register workflow observer"],
                                       cwd=root, check=True, timeout=60)
                        subprocess.run(["git", "update-ref", "refs/remotes/origin/main", "HEAD"],
                                       cwd=root, check=True, timeout=60)
                    self.edit(root, obs_workflow, commit=commit)
                    scope = self.scope(root)
                    env = {**os.environ, "GATES_TMPDIR": str(root / ".git/gate-logs")}
                    env.pop("GATES_LIB_ONLY", None)
                    cli = subprocess.run(
                        ["bash", str(root / "tools/gates.sh"), "tools"],
                        cwd=root, env=env, text=True, capture_output=True, timeout=60,
                    )
                    auto = subprocess.run(
                        ["bash", str(root / "tools/gates.sh"), "auto", "--print-only"],
                        cwd=root, env=env, text=True, capture_output=True, timeout=120,
                    )
                finally:
                    tmp.cleanup()
                self.assertEqual((scope.returncode, scope.stdout), (3, f"{obs_workflow}\n"), scope.stderr)
                self.assertEqual(cli.returncode, 2, cli.stdout + cli.stderr)
                self.assertIn("tools/gates.sh task-observer", cli.stderr)
                self.assertEqual(auto.returncode, 0, auto.stderr)
                self.assertEqual(auto.stdout.strip(), "task-observer", auto.stderr)

    def test_build_inputs_list_covers_every_tool_the_build_executes(self):
        # The allow-list trusts that no SheepShaver/tools file feeds build-ss or
        # test-jit except GATES_TOOLS_BUILD_INPUTS. Ask make what those recipes run.
        # An unconfigured tree (CI) expands fewer recipes than a configured one; the
        # list must cover the configured expansion, and this checks whichever it gets.
        declared = subprocess.run(["bash", "-c", 'source "$1"; printf "%s" "$GATES_TOOLS_BUILD_INPUTS"',
                                   "fixture", str(GATES)], env={**os.environ, "GATES_LIB_ONLY": "1"},
                                  text=True, capture_output=True, check=True, timeout=120).stdout.split()
        plan = subprocess.run(["make", "-n", "-C", str(ROOT / "SheepShaver"), "build-ss", "test-jit"],
                              env={**os.environ, "NS_MEASUREMENT_LEASE_WAITED": "1"},
                              text=True, capture_output=True, timeout=120)
        import re
        used = {"SheepShaver/" + m for m in re.findall(r"\btools/[A-Za-z0-9_./-]+", plan.stdout)}
        self.assertTrue(used, "make -n printed no SheepShaver/tools path; the probe itself is broken:\n"
                        + plan.stdout[-2000:] + plan.stderr[-2000:])
        self.assertLessEqual(used, set(declared), f"build executes undeclared tools: {sorted(used - set(declared))}")


class E2eOfflineTierScope(unittest.TestCase):
    """`e2e-offline` runs no emulator build or observer checks, so it must refuse non-e2e/non-doc and observer paths."""

    def fixture(self):
        tmp = tempfile.TemporaryDirectory()
        root = Path(tmp.name)
        (root / "tools").mkdir()
        shutil.copy2(GATES, root / "tools/gates.sh")
        shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
        shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt", root / "tools/observer-tier-surfaces.txt")
        materialize_observer_registry(root)
        for rel in (
            "SheepShaver/src/Unix/about_window_unix.cpp",
            "SheepShaver/e2e/sse2e/helper.py",
            "SheepShaver/e2e/tests/test_sample.py",
            "tools/check_doc_links.py",
            "docs/guide.md",
            "docs/newworld-boot/addresses.tsv",
            "README.md",
            ".github/ISSUE_TEMPLATE/config.yml",
            ".github/workflows/e2e-harness.yml",
        ):
            path = root / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("baseline\n")
        init_fixture_repo(root)
        return tmp, root

    def scope(self, root):
        return subprocess.run(
            ["bash", "-c", 'source "$1"; gates_e2e_offline_scope', "fixture", str(root / "tools/gates.sh")],
            cwd=root, env={**os.environ, "GATES_LIB_ONLY": "1"}, text=True, capture_output=True, timeout=120)

    def edit(self, root, rel, commit=False):
        path = root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        if rel == "tools/gates.sh":
            with path.open("a") as fh:
                fh.write("\n# edit\n")
        else:
            path.write_text("changed\n")
        if commit:
            subprocess.run(["git", "add", rel], cwd=root, check=True, timeout=60)
            subprocess.run(["git", "commit", "-qm", "edit"], cwd=root, check=True, timeout=60)

    def test_classification(self):
        cases = [
            ((), 4, ""),
            (("SheepShaver/e2e/sse2e/helper.py", "SheepShaver/e2e/tests/test_new.py",
              "docs/guide.md", "README.md", ".github/ISSUE_TEMPLATE/config.yml"), 0, ""),
            (("SheepShaver/e2e/tests/test_new.py", "SheepShaver/src/Unix/about_window_unix.cpp"), 1,
             "SheepShaver/src/Unix/about_window_unix.cpp\n"),
            (("SheepShaver/e2e/tests/test_new.py", "tools/check_doc_links.py"), 1,
             "tools/check_doc_links.py\n"),
            (("SheepShaver/e2e/tests/test_new.py", ".github/workflows/e2e-harness.yml"), 1,
             ".github/workflows/e2e-harness.yml\n"),
            (("SheepShaver/e2e/tests/test_new.py", "tools/gates.sh"), 3,
             "tools/gates.sh\n"),
            (("SheepShaver/e2e/tests/test_uidump_dialog_text.py",), 3,
             "SheepShaver/e2e/tests/test_uidump_dialog_text.py\n"),
            (("SheepShaver/e2e/tests/fixtures/ui-dialog-text-schema.json",), 3,
             "SheepShaver/e2e/tests/fixtures/ui-dialog-text-schema.json\n"),
            (("docs/newworld-boot/addresses.tsv",), 5,
             "docs/newworld-boot/addresses.tsv\n"),
        ]
        for paths, want_rc, want_out in cases:
            for commit in (False, True):
                with self.subTest(paths=paths, commit=commit):
                    tmp, root = self.fixture()
                    try:
                        for rel in paths:
                            self.edit(root, rel, commit=commit)
                        result = self.scope(root)
                    finally:
                        tmp.cleanup()
                    self.assertEqual(result.returncode, want_rc, result.stdout + result.stderr)
                    self.assertEqual(result.stdout, want_out)

    def test_independent_source_sets_and_no_renames(self):
        # Unstaged revert cannot conceal a committed non-e2e source edit.
        tmp, root = self.fixture()
        try:
            src = root / "SheepShaver/src/new_source.cpp"
            src.write_text("branch\n")
            subprocess.run(["git", "add", "SheepShaver/src/new_source.cpp"], cwd=root, check=True, timeout=60)
            subprocess.run(["git", "commit", "-qm", "branch source"], cwd=root, check=True, timeout=60)
            src.unlink()
            result = self.scope(root)
        finally:
            tmp.cleanup()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertEqual(result.stdout, "SheepShaver/src/new_source.cpp\n")

        # --no-renames keeps source renames visible even with diff.renames=true;
        # renaming a registered observer surface fails closed in registry validation (rc 2).
        for src_rel, dst_rel, want_rc in (
            ("SheepShaver/src/Unix/about_window_unix.cpp", "SheepShaver/e2e/moved.py", 1),
            ("SheepShaver/e2e/tests/test_uidump_dialog_text.py", "SheepShaver/e2e/tests/test_moved.py", 2),
        ):
            for state in ("committed", "staged", "unstaged"):
                with self.subTest(src=src_rel, state=state):
                    tmp, root = self.fixture()
                    try:
                        subprocess.run(["git", "config", "diff.renames", "true"], cwd=root, check=True, timeout=60)
                        subprocess.run(["git", "mv", src_rel, dst_rel], cwd=root, check=True, timeout=60)
                        if state == "committed":
                            subprocess.run(["git", "commit", "-qm", "rename"], cwd=root, check=True, timeout=60)
                        elif state == "unstaged":
                            subprocess.run(["git", "reset", "--quiet"], cwd=root, check=True, timeout=60)
                        result = self.scope(root)
                    finally:
                        tmp.cleanup()
                    self.assertEqual(result.returncode, want_rc, result.stdout + result.stderr)
                    self.assertIn(src_rel, result.stdout)

    def test_missing_origin_main_is_never_eligible(self):
        tmp, root = self.fixture()
        try:
            subprocess.run(["git", "update-ref", "-d", "refs/remotes/origin/main"], cwd=root, check=True, timeout=60)
            result = self.scope(root)
        finally:
            tmp.cleanup()
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)

    def test_cli_refuses_disallowed_changes_before_queueing(self):
        cases = (
            ("SheepShaver/src/Unix/about_window_unix.cpp",
             "REFUSING the e2e-offline tier", "Run 'tools/gates.sh task'"),
            ("tools/gates.sh",
             "REFUSING the e2e-offline tier", "tools/gates.sh task-observer"),
            ("SheepShaver/e2e/tests/test_uidump_dialog_text.py",
             "REFUSING the e2e-offline tier", "tools/gates.sh task-observer"),
            ("SheepShaver/e2e/tests/fixtures/ui-dialog-text-schema.json",
             "REFUSING the e2e-offline tier", "tools/gates.sh task-observer"),
            ("docs/newworld-boot/addresses.tsv",
             "REFUSING the e2e-offline tier", "make -C SheepShaver check-addresses-tsv"),
        )
        for rel, want_hdr, want_remedy in cases:
            with self.subTest(rel=rel):
                tmp, root = self.fixture()
                try:
                    self.edit(root, rel)
                    env = {**os.environ, "GATES_TMPDIR": str(root / ".git/gate-logs")}
                    env.pop("GATES_LIB_ONLY", None)
                    result = subprocess.run(
                        ["bash", str(root / "tools/gates.sh"), "e2e-offline"],
                        cwd=root, env=env, text=True, capture_output=True, timeout=60)
                finally:
                    tmp.cleanup()
                self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                self.assertIn(want_hdr, result.stderr)
                self.assertIn(want_remedy, result.stderr)
                self.assertIn(rel, result.stderr)
                self.assertNotIn("GATE ", result.stdout)
                self.assertNotIn("host gate lock", result.stdout)


class HostCppTierScope(unittest.TestCase):
    """`host-cpp` runs standalone host C++/tooling checks only on strictly admitted host-cpp/doc paths."""

    def fixture(self):
        tmp = tempfile.TemporaryDirectory()
        root = Path(tmp.name)
        (root / "tools").mkdir()
        shutil.copy2(GATES, root / "tools/gates.sh")
        shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
        shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt", root / "tools/observer-tier-surfaces.txt")
        materialize_observer_registry(root)
        for rel in (
            "SheepShaver/src/sheepssl/sheepssl_policy.cpp",
            "SheepShaver/src/Unix/vde_reconnect_test.cpp",
            "SheepShaver/src/Unix/vde_reconnect.h",
            "SheepShaver/tools/core/vde-guest-peer.cpp",
            "SheepShaver/tools/tests/test-vde-reconnect.sh",
            "SheepShaver/tools/guest-tools-launcher/main.c",
            "SheepShaver/tools/core/make-guest-tools-disc.py",
            "SheepShaver/tools/core/guest_apps.py",
            "SheepShaver/tools/guest-tools/guest-apps.lock.json",
            "SheepShaver/mk/host-tools.mk",
            "SheepShaver/mk/e2e.mk",
            "SheepShaver/Makefile",
            "SheepShaver/src/kpx_cpu/ppc/ppc-jit.cpp",
            "SheepShaver/src/machine/newworld_machine.cpp",
            "SheepShaver/src/emul_op.cpp",
            "SheepShaver/src/rom_patches.cpp",
            "SheepStation/src/main.ts",
            "tools/check_doc_links.py",
            "docs/guide.md",
            "docs/newworld-boot/addresses.tsv",
            "README.md",
            ".github/ISSUE_TEMPLATE/config.yml",
        ):
            path = root / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("baseline\n")
        init_fixture_repo(root)
        return tmp, root

    def scope(self, root):
        return subprocess.run(
            ["bash", "-c", 'source "$1"; gates_host_cpp_scope', "fixture", str(root / "tools/gates.sh")],
            cwd=root, env={**os.environ, "GATES_LIB_ONLY": "1"}, text=True, capture_output=True, timeout=120)

    def edit(self, root, rel, commit=False):
        path = root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        if rel == "tools/gates.sh":
            with path.open("a") as fh:
                fh.write("\n# edit\n")
        else:
            path.write_text("changed\n")
        if commit:
            subprocess.run(["git", "add", rel], cwd=root, check=True, timeout=60)
            subprocess.run(["git", "commit", "-qm", "edit"], cwd=root, check=True, timeout=60)

    def test_classification(self):
        cases = [
            ((), 4, ""),
            (("SheepShaver/src/sheepssl/sheepssl_test.cpp",
              "SheepShaver/src/sheepssl/sheepssl_css_test.cpp",
              "SheepShaver/src/sheepssl/sheepssl-unit-test.sh",
              "SheepShaver/src/sheepssl/fixtures/html/forms.html",
              "SheepShaver/src/Unix/vde_reconnect_test.cpp",
              "SheepShaver/tools/core/vde-guest-peer.cpp",
              "SheepShaver/tools/tests/test-vde-reconnect.sh",
              "SheepShaver/tools/tests/test-vde-guest-recovery.sh",
              "SheepShaver/tools/guest-tools-launcher/CMakeLists.txt",
              "SheepShaver/tools/core/guest_apps.py",
              "SheepShaver/tools/guest-tools/guest-apps.lock.json",
              "SheepShaver/tools/core/make-guest-tools-disc.py",
              "SheepShaver/mk/host-tools.mk",
              "docs/guide.md", "README.md", ".github/ISSUE_TEMPLATE/config.yml"), 0, ""),
            (("SheepShaver/src/sheepssl/build-gnutls.sh",), 1,
             "SheepShaver/src/sheepssl/build-gnutls.sh\n"),
            (("SheepShaver/src/sheepssl/sheepssl_policy.cpp",), 1,
             "SheepShaver/src/sheepssl/sheepssl_policy.cpp\n"),
            (("SheepShaver/src/sheepssl/sheepssl.h", "SheepShaver/src/sheepssl/sheepssl_test.cpp"), 1,
             "SheepShaver/src/sheepssl/sheepssl.h\n"),
            (("SheepShaver/src/Unix/vde_reconnect.h",), 1,
             "SheepShaver/src/Unix/vde_reconnect.h\n"),
            (("SheepShaver/src/kpx_cpu/ppc/ppc-jit.cpp",), 1,
             "SheepShaver/src/kpx_cpu/ppc/ppc-jit.cpp\n"),
            (("SheepShaver/src/machine/newworld_machine.cpp",), 1,
             "SheepShaver/src/machine/newworld_machine.cpp\n"),
            (("SheepShaver/src/emul_op.cpp",), 3,
             "SheepShaver/src/emul_op.cpp\n"),
            (("SheepShaver/src/rom_patches.cpp",), 1,
             "SheepShaver/src/rom_patches.cpp\n"),
            (("SheepStation/src/main.ts",), 1,
             "SheepStation/src/main.ts\n"),
            (("SheepShaver/mk/e2e.mk",), 1,
             "SheepShaver/mk/e2e.mk\n"),
            (("SheepShaver/tools/test-vde-sub/bad.sh",), 1,
             "SheepShaver/tools/test-vde-sub/bad.sh\n"),
            (("tools/check_doc_links.py",), 1,
             "tools/check_doc_links.py\n"),
            (("SheepShaver/Makefile",), 3,
             "SheepShaver/Makefile\n"),
            (("tools/gates.sh",), 3,
             "tools/gates.sh\n"),
            (("SheepShaver/e2e/tests/test_uidump_dialog_text.py",), 3,
             "SheepShaver/e2e/tests/test_uidump_dialog_text.py\n"),
            (("docs/newworld-boot/addresses.tsv",), 5,
             "docs/newworld-boot/addresses.tsv\n"),
        ]
        for paths, want_rc, want_out in cases:
            for commit in (False, True):
                with self.subTest(paths=paths, commit=commit):
                    tmp, root = self.fixture()
                    try:
                        for rel in paths:
                            self.edit(root, rel, commit=commit)
                        result = self.scope(root)
                    finally:
                        tmp.cleanup()
                    self.assertEqual(result.returncode, want_rc, result.stdout + result.stderr)
                    self.assertEqual(result.stdout, want_out)

    def test_independent_source_sets_and_no_renames(self):
        # Unstaged revert cannot conceal a committed disallowed edit.
        tmp, root = self.fixture()
        try:
            src = root / "SheepShaver/src/kpx_cpu/new_jit.cpp"
            src.write_text("branch\n")
            subprocess.run(["git", "add", "SheepShaver/src/kpx_cpu/new_jit.cpp"], cwd=root, check=True, timeout=60)
            subprocess.run(["git", "commit", "-qm", "branch source"], cwd=root, check=True, timeout=60)
            src.unlink()
            result = self.scope(root)
        finally:
            tmp.cleanup()
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertEqual(result.stdout, "SheepShaver/src/kpx_cpu/new_jit.cpp\n")

        # --no-renames catches source/observer renames even with diff.renames=true.
        for src_rel, dst_rel, want_rc in (
            ("SheepShaver/src/rom_patches.cpp", "SheepShaver/src/sheepssl/sheepssl_html_test.cpp", 1),
            ("SheepShaver/Makefile", "SheepShaver/mk/renamed-tools.mk", 2),
        ):
            for state in ("committed", "staged", "unstaged"):
                with self.subTest(src=src_rel, state=state):
                    tmp, root = self.fixture()
                    try:
                        subprocess.run(["git", "config", "diff.renames", "true"], cwd=root, check=True, timeout=60)
                        subprocess.run(["git", "mv", src_rel, dst_rel], cwd=root, check=True, timeout=60)
                        if state == "committed":
                            subprocess.run(["git", "commit", "-qm", "rename"], cwd=root, check=True, timeout=60)
                        elif state == "unstaged":
                            subprocess.run(["git", "reset", "--quiet"], cwd=root, check=True, timeout=60)
                        result = self.scope(root)
                    finally:
                        tmp.cleanup()
                    self.assertEqual(result.returncode, want_rc, result.stdout + result.stderr)
                    self.assertIn(src_rel, result.stdout)

    def test_missing_origin_main_is_never_eligible(self):
        tmp, root = self.fixture()
        try:
            subprocess.run(["git", "update-ref", "-d", "refs/remotes/origin/main"], cwd=root, check=True, timeout=60)
            result = self.scope(root)
        finally:
            tmp.cleanup()
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)

    def test_cli_refuses_disallowed_changes_before_queueing(self):
        cases = (
            ("SheepShaver/src/sheepssl/sheepssl_policy.h",
             "REFUSING the host-cpp tier", "Run 'tools/gates.sh task'"),
            ("SheepShaver/src/kpx_cpu/ppc/ppc-jit.cpp",
             "REFUSING the host-cpp tier", "Run 'tools/gates.sh task'"),
            ("SheepShaver/src/machine/newworld_machine.cpp",
             "REFUSING the host-cpp tier", "Run 'tools/gates.sh task'"),
            ("SheepShaver/src/rom_patches.cpp",
             "REFUSING the host-cpp tier", "Run 'tools/gates.sh task'"),
            ("SheepShaver/src/emul_op.cpp",
             "REFUSING the host-cpp tier", "tools/gates.sh task-observer"),
            ("SheepStation/src/main.ts",
             "REFUSING the host-cpp tier", "Run 'tools/gates.sh task'"),
            ("SheepShaver/Makefile",
             "REFUSING the host-cpp tier", "tools/gates.sh task-observer"),
            ("tools/gates.sh",
             "REFUSING the host-cpp tier", "tools/gates.sh task-observer"),
            ("docs/newworld-boot/addresses.tsv",
             "REFUSING the host-cpp tier", "make -C SheepShaver check-addresses-tsv"),
        )
        for rel, want_hdr, want_remedy in cases:
            with self.subTest(rel=rel):
                tmp, root = self.fixture()
                try:
                    self.edit(root, rel)
                    env = {**os.environ, "GATES_TMPDIR": str(root / ".git/gate-logs")}
                    env.pop("GATES_LIB_ONLY", None)
                    result = subprocess.run(
                        ["bash", str(root / "tools/gates.sh"), "host-cpp"],
                        cwd=root, env=env, text=True, capture_output=True, timeout=60)
                finally:
                    tmp.cleanup()
                self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                self.assertIn(want_hdr, result.stderr)
                self.assertIn(want_remedy, result.stderr)
                self.assertIn(rel, result.stderr)
                self.assertNotIn("GATE ", result.stdout)
                self.assertNotIn("host gate lock", result.stdout)

    def test_cli_executes_host_checks_without_emulator_build(self):
        tmp, root = self.fixture()
        try:
            for name in ("check_doc_links.py", "check_no_conflict_markers.py",
                         "check_claim_references.py",
                         "check_recipes.py", "check_test_references.py"):
                (root / "tools" / name).write_text("import sys\nprint('ran:' + sys.argv[0])\n")
            (root / "SheepShaver/tools/tests").mkdir(parents=True, exist_ok=True)
            (root / "SheepShaver/tools/tests/test_env_catalogue_parity.py").write_text(
                "import unittest\n"
                "class T(unittest.TestCase):\n"
                "    def test_parity(self):\n"
                "        self.assertTrue(True)\n"
                "if __name__ == '__main__':\n"
                "    unittest.main()\n"
            )
            marker_dir = root / ".git/markers"
            marker_dir.mkdir(parents=True, exist_ok=True)
            for module in ("test_make_guest_tools_disc", "test_guest_tools_host_guard",
                           "test_guest_shared_headers", "test_guest_apps"):
                (root / "SheepShaver/tools/tests" / (module + ".py")).write_text(
                    "import unittest\nfrom pathlib import Path\n"
                    "class GuestTools(unittest.TestCase):\n"
                    "    def test_marker(self):\n"
                    f"        Path({str(marker_dir / module)!r}).touch()\n")
            (root / "SheepShaver/Makefile").write_text(
                f"MARKER := {marker_dir}\n"
                "gate-poke-lint:\n\t@touch $(MARKER)/poke\n"
                "sheepssl-unit-test:\n\t@touch $(MARKER)/sheepssl\n"
                "vde-reconnect-policy-test:\n\t@touch $(MARKER)/vde\n"
                "printer-unit-test guest-settings-unit-test guest-agent-unit-test station-disk-unit-test build-vde-guest-peer:\n\t@touch $(MARKER)/$@\n"
                "build-ss test-jit test-tools-ci:\n\t@echo unexpected >&2; exit 99\n"
            )
            init_fixture_repo(root)
            self.edit(root, "SheepShaver/mk/host-tools.mk")
            logs = root / ".git/gate-logs"
            env = {
                **os.environ,
                "GATES_TMPDIR": str(logs),
                "NS_GATES_LOCK_ROOT": str(root / ".git/gates-lock"),
                "NS_MEASUREMENT_LEASE_ROOT": str(root / ".git/lease"),
                "NS_BOOT_LOCK_ROOT": str(root / ".git/boot-lock"),
                "NS_HOST_EXCLUSIVE_ROOT": str(root / ".git/host-exclusive"),
            }
            # The outer test runner can expose its own checkout's parity module,
            # masking a broken import in the standalone tier.
            env.pop("PYTHONPATH", None)
            env.pop("GATES_LIB_ONLY", None)
            result = subprocess.run(
                ["bash", str(root / "tools/gates.sh"), "host-cpp"],
                cwd=root, env=env, text=True, capture_output=True, timeout=120)
        finally:
            if result_logs := (locals().get("logs")):
                receipt = json.loads((result_logs / "invocation.json").read_text()) if (result_logs / "invocation.json").exists() else {}
            else:
                receipt = {}
            markers_present = sorted(p.name for p in marker_dir.iterdir()) if marker_dir.exists() else []
            doc_log = (logs / "doc_gates_(links_+_conflicts_+_claim_references).log").read_text() if (logs / "doc_gates_(links_+_conflicts_+_claim_references).log").exists() else ""
            tmp.cleanup()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(markers_present, [
            "build-vde-guest-peer", "guest-agent-unit-test", "guest-settings-unit-test", "poke",
            "printer-unit-test", "sheepssl", "station-disk-unit-test", "test_guest_apps",
            "test_guest_shared_headers", "test_guest_tools_host_guard",
            "test_make_guest_tools_disc", "vde",
        ])
        self.assertIn("check_test_references.py", doc_log)
        for gate_name in (
            "doc gates (links + conflicts + claim references)",
            "gate-poke-lint",
            "env catalogue parity",
            "sheepssl-unit-test",
            "vde-reconnect-policy-test",
        ):
            self.assertIn(f"GATE {gate_name}: PASS", result.stdout)
        self.assertIn("GATES host-cpp: PASS (7/7 gates)", result.stdout)
        self.assertEqual(receipt.get("status"), "PASS")


class AutoTierSelection(unittest.TestCase):
    """#98 5D: `tools/gates.sh auto` deterministically picks the narrowest sound tier."""

    def fixture(self):
        tmp = tempfile.TemporaryDirectory()
        root = Path(tmp.name)
        (root / "tools").mkdir()
        shutil.copy2(GATES, root / "tools/gates.sh")
        shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
        shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt", root / "tools/observer-tier-surfaces.txt")
        materialize_observer_registry(root)
        for rel in (
            "README.md",
            "docs/guide.md",
            "docs/newworld-boot/addresses.tsv",
            ".github/ISSUE_TEMPLATE/config.yml",
            "tools/check_doc_links.py",
            "SheepShaver/tools/core/ss-slot-boot.sh",
            "SheepShaver/tools/core/gen_video_ndrv.py",
            "SheepShaver/mk/test-tools-ci.txt",
            "SheepShaver/mk/test-sheep.txt",
            "SheepShaver/mk/host-tools.mk",
            "SheepShaver/mk/e2e.mk",
            "SheepShaver/src/sheepssl/sheepssl_policy.cpp",
            "SheepShaver/src/Unix/vde_reconnect_test.cpp",
            "SheepShaver/src/Unix/vde_reconnect.h",
            "SheepShaver/tools/core/vde-guest-peer.cpp",
            "SheepShaver/tools/guest-tools-launcher/main.c",
            "SheepShaver/e2e/sse2e/helper.py",
            "SheepShaver/e2e/tests/test_sample.py",
            "SheepStation/src/main.ts",
            "SheepStation/src-tauri/src/lib.rs",
            "SheepShaver/src/Unix/about_window_unix.cpp",
        ):
            p = root / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text("baseline\n")
        init_fixture_repo(root)
        return tmp, root

    def edit(self, root, rel, *, state="unstaged"):
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        if rel == "tools/gates.sh":
            with p.open("a") as fh:
                fh.write("\n# edit\n")
        else:
            p.write_text("changed\n")
        if state in ("staged", "committed"):
            subprocess.run(["git", "add", rel], cwd=root, check=True, timeout=60)
        if state == "committed":
            subprocess.run(["git", "commit", "-qm", f"edit {rel}"], cwd=root, check=True, timeout=60)

    def select(self, root, *extra):
        env = {**os.environ}
        env.pop("GATES_LIB_ONLY", None)
        return subprocess.run(
            ["bash", str(root / "tools/gates.sh"), "auto", "--print-only", *extra],
            cwd=root, env=env, text=True, capture_output=True, timeout=120,
        )

    def test_every_tier_boundary(self):
        cases = [
            # Empty diff -> docs
            ((), "docs"),
            # Pure docs -> docs
            (("README.md", "docs/guide.md", ".github/ISSUE_TEMPLATE/config.yml"), "docs"),
            # addresses.tsv is refused by docs, admitted by tools (runs test-addresses-tsv)
            (("docs/newworld-boot/addresses.tsv",), "tools"),
            # Tools + manifests + workflow YAML + docs -> tools
            (("tools/check_doc_links.py", "SheepShaver/tools/core/ss-slot-boot.sh",
              "SheepShaver/mk/test-tools-ci.txt", "SheepShaver/mk/test-sheep.txt",
              ".github/workflows/e2e-harness.yml", ".github/workflows/custom.yaml",
              "docs/guide.md"), "tools"),
            ((".github/workflows/helper.sh",), "task"),
            (("SheepShaver/tools/core/vde-guest-peer.cpp",), "host-cpp"),
            # host-cpp + docs -> host-cpp
            (("SheepShaver/src/sheepssl/sheepssl_test.cpp", "SheepShaver/mk/host-tools.mk",
              "SheepShaver/src/Unix/vde_reconnect_test.cpp", "SheepShaver/tools/guest-tools-launcher/main.c",
              "docs/guide.md"), "host-cpp"),
            # Emulator inputs still require task when mixed with standalone tests.
            (("SheepShaver/src/sheepssl/sheepssl_policy.cpp",), "task"),
            (("SheepShaver/src/sheepssl/sheepssl_runtime.h", "SheepShaver/src/sheepssl/sheepssl_test.cpp"), "task"),
            (("SheepShaver/src/Unix/vde_reconnect.h",), "task"),
            # e2e-offline + docs -> e2e-offline
            (("SheepShaver/e2e/sse2e/helper.py", "SheepShaver/e2e/tests/test_sample.py",
              "docs/guide.md"), "e2e-offline"),
            # Mixed addresses.tsv + e2e-offline or host-cpp falls back to task
            # (matching gates_allowlist_scope refusal of addresses.tsv).
            (("docs/newworld-boot/addresses.tsv", "SheepShaver/e2e/sse2e/helper.py"), "task"),
            (("docs/newworld-boot/addresses.tsv", "SheepShaver/src/sheepssl/sheepssl_test.cpp"), "task"),
            # SheepStation + docs -> product-smoke
            (("SheepStation/src/main.ts", "SheepStation/src-tauri/src/lib.rs", "README.md"),
             "product-smoke"),
            # Emulator C++ / build inputs / mk/e2e.mk / cross-subsystem mixes -> task
            (("SheepShaver/src/Unix/about_window_unix.cpp",), "task"),
            (("SheepShaver/tools/core/gen_video_ndrv.py",), "task"),
            (("SheepShaver/mk/e2e.mk",), "task"),
            (("SheepShaver/tools/core/ss-slot-boot.sh", "SheepShaver/e2e/tests/test_sample.py"), "task"),
            (("SheepStation/src/main.ts", "SheepShaver/src/Unix/about_window_unix.cpp"), "task"),
            # Any registered observer surface -> task-observer (overrides docs/tools/host-cpp/e2e)
            (("README.md", "SheepShaver/Makefile"), "task-observer"),
            (("SheepShaver/mk/microtests.mk",), "task-observer"),
            (("SheepShaver/tools/tests/test_nk_dr_stack_transition_observer.py",), "task-observer"),
            (("SheepShaver/e2e/tests/test_uidump_dialog_text.py",), "task-observer"),
            (("SheepShaver/src/Unix/main_unix.cpp",), "task-observer"),
        ]
        for paths, want_tier in cases:
            for state in ("unstaged", "committed"):
                if not paths and state == "committed":
                    continue
                with self.subTest(paths=paths, state=state):
                    tmp, root = self.fixture()
                    try:
                        for rel in paths:
                            self.edit(root, rel, state=state)
                        got = self.select(root)
                    finally:
                        tmp.cleanup()
                    self.assertEqual(got.returncode, 0, got.stdout + got.stderr)
                    self.assertEqual(got.stdout.strip(), want_tier, got.stderr)

    def test_base_ref_and_help_and_fail_closed(self):
        tmp, root = self.fixture()
        try:
            # Commit a docs change and an emulator change in separate commits.
            self.edit(root, "docs/guide.md", state="committed")
            subprocess.run(["git", "branch", "docs-only-base"], cwd=root, check=True, timeout=60)
            self.edit(root, "SheepShaver/e2e/tests/test_sample.py", state="committed")
            # Relative to origin/main (before both commits): e2e-offline.
            self.assertEqual(self.select(root).stdout.strip(), "e2e-offline")
            # Relative to docs-only-base: still e2e-offline.
            self.assertEqual(self.select(root, "--base", "docs-only-base").stdout.strip(), "e2e-offline")
            # Missing base ref fails closed with exit 2.
            bad = self.select(root, "--base", "nonexistent-ref")
            self.assertEqual(bad.returncode, 2)
            # --help mentions auto and exits 0.
            hlp = subprocess.run(["bash", str(root / "tools/gates.sh"), "--help"],
                                 cwd=root, text=True, capture_output=True, timeout=60)
            self.assertEqual(hlp.returncode, 0)
            self.assertIn("auto", hlp.stdout)
            # --print-only on a non-auto tier is refused.
            bad_flag = subprocess.run(["bash", str(root / "tools/gates.sh"), "docs", "--print-only"],
                                      cwd=root, text=True, capture_output=True, timeout=60)
            self.assertEqual(bad_flag.returncode, 2)
        finally:
            tmp.cleanup()

    def test_auto_executes_selected_tier(self):
        tmp, root = self.fixture()
        try:
            for doc in ("check_doc_links.py", "check_no_conflict_markers.py",
                        "check_claim_references.py", "check_recipes.py"):
                (root / "tools" / doc).write_text("pass\n")
            init_fixture_repo(root)
            self.edit(root, "docs/guide.md", state="committed")
            logs = root / ".git/auto-logs"
            env = {**os.environ, "GATES_TMPDIR": str(logs)}
            env.pop("GATES_LIB_ONLY", None)
            got = subprocess.run(["bash", str(root / "tools/gates.sh"), "auto"],
                                 cwd=root, env=env, text=True, capture_output=True, timeout=120)
            self.assertEqual(got.returncode, 0, got.stdout + got.stderr)
            self.assertIn("auto selected tier 'docs'", got.stderr)
            self.assertIn("GATES docs: PASS", got.stdout)
        finally:
            tmp.cleanup()


class LeafQosClampTests(unittest.TestCase):
    """PR B1 (#219): clamp leaf offline steps to utility, never whole gates.sh or live boots."""

    def run_tier(self, **kwargs):
        return TaskCoverage("run_tier").run_tier(**kwargs)

    def test_background_and_invalid_qos_values_refused_before_running_gates(self):
        for bad in ("background", "-b", "realtime", "bogus"):
            with self.subTest(qos=bad):
                res, calls = self.run_tier(
                    tier="docs",
                    platform="Darwin",
                    capture_taskpolicy=True,
                    extra_env={"NS_GATES_QOS": bad},
                )
                self.assertEqual(res.returncode, 2, res.stdout + res.stderr)
                self.assertEqual(calls, "")
                self.assertEqual(res.taskpolicy_calls, [])

    def test_leaf_utility_default_and_opt_out_on_task_and_inner(self):
        for tier in ("inner", "task"):
            with self.subTest(tier=tier, mode="default"):
                res, _calls = self.run_tier(
                    tier=tier,
                    e2e_venv=True,
                    platform="Darwin",
                    capture_taskpolicy=True,
                )
                self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
                tp = res.taskpolicy_calls
                self.assertTrue(tp, "expected leaf offline commands to run under taskpolicy")
                self.assertTrue(all(line.startswith("-c utility ") for line in tp), tp)
                self.assertFalse(any("gates.sh" in line for line in tp), tp)
                self.assertTrue(any(" build-ss" in line for line in tp), tp)
                self.assertTrue(any("src/machine test" in line for line in tp), tp)
                self.assertTrue(any(" test-jit" in line for line in tp), tp)
                if tier == "task":
                    self.assertTrue(any("check-portable" in line for line in tp), tp)
                    self.assertTrue(any("test-rom-compat-plan" in line for line in tp), tp)
                    self.assertTrue(any("build-rom-harness" in line for line in tp), tp)
                    self.assertTrue(any("e2e-test" in line for line in tp), tp)
                    self.assertTrue(any("check_doc_links.py" in line for line in tp), tp)

        for opt_out in ("off", "0", "none"):
            with self.subTest(opt_out=opt_out):
                res, _calls = self.run_tier(
                    tier="inner",
                    platform="Darwin",
                    capture_taskpolicy=True,
                    extra_env={"NS_GATES_QOS": opt_out},
                )
                self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
                self.assertEqual(res.taskpolicy_calls, [])

    def test_live_boots_are_never_clamped_while_offline_leaves_are(self):
        # product-smoke: e2e-smoke-offline is clamped, e2e-smoke-tour is NOT.
        smoke, _ = self.run_tier(
            tier="product-smoke",
            node_modules=True,
            platform="Darwin",
            capture_taskpolicy=True,
        )
        self.assertEqual(smoke.returncode, 0, smoke.stdout + smoke.stderr)
        self.assertTrue(any("e2e-smoke-offline" in line for line in smoke.taskpolicy_calls),
                        smoke.taskpolicy_calls)
        self.assertFalse(any("e2e-smoke-tour" in line for line in smoke.taskpolicy_calls),
                         smoke.taskpolicy_calls)

        # full: offline build/machine/test-jit/e2e-test/e2e-smoke-offline are clamped,
        # while live guest boots (e2e, e2e-oldworld) and e2e-smoke-tour are NEVER clamped.
        full, calls = self.run_tier(
            tier="full",
            node_modules=True,
            e2e_venv=True,
            oldworld_assets="present",
            platform="Darwin",
            capture_taskpolicy=True,
        )
        self.assertEqual(full.returncode, 0, full.stdout + full.stderr)
        self.assertIn(" e2e\n", calls)
        self.assertIn(" e2e-oldworld\n", calls)
        self.assertIn(" e2e-smoke-tour\n", calls)
        for live in ("e2e-oldworld", "e2e-smoke-tour", "e2e-golden-path", "e2e-nvram"):
            self.assertFalse(any(live in line for line in full.taskpolicy_calls),
                             f"{live} must not be clamped: {full.taskpolicy_calls}")
        self.assertFalse(any(line.endswith(" e2e") or " e2e " in line for line in full.taskpolicy_calls),
                         full.taskpolicy_calls)
        self.assertTrue(any("e2e-smoke-offline" in line for line in full.taskpolicy_calls),
                        full.taskpolicy_calls)

        # golden: live guest journey is never clamped.
        golden, _ = self.run_tier(
            tier="golden",
            platform="Darwin",
            capture_taskpolicy=True,
        )
        self.assertEqual(golden.returncode, 0, golden.stdout + golden.stderr)
        self.assertEqual(golden.taskpolicy_calls, [])

    def test_non_darwin_skips_taskpolicy_even_when_utility_default_active(self):
        res, _ = self.run_tier(
            tier="inner",
            platform="Linux",
            capture_taskpolicy=True,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        self.assertEqual(res.taskpolicy_calls, [])

    def test_tools_host_cpp_and_observer_leaves_are_clamped(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "tools").mkdir()
            shutil.copy2(GATES, root / "tools/gates.sh")
            shutil.copy2(RECEIPT, root / "tools/gate_receipt.py")
            shutil.copy2(ROOT / "tools/observer-tier-surfaces.txt",
                         root / "tools/observer-tier-surfaces.txt")
            materialize_observer_registry(root)
            for doc in ("check_doc_links.py", "check_no_conflict_markers.py",
                        "check_claim_references.py",
                        "check_recipes.py", "check_test_references.py"):
                (root / "tools" / doc).write_text("print('ok')\n")
            (root / "tools/test_root_dummy.py").write_text(
                "import unittest\n"
                "class T(unittest.TestCase):\n"
                "    def test_ok(self): pass\n"
            )
            ns_tools = root / "SheepShaver/tools"
            (ns_tools / "tests").mkdir(parents=True, exist_ok=True)
            (ns_tools / "diagnostics").mkdir(parents=True, exist_ok=True)
            (ns_tools / "tests/lane-visibility-audit-test.py").write_text(
                "print('mutation harness: 1 cases against ppc-cpu.cpp')\n"
                "print('  SURVIVED OK control-no-mutation')\n"
                "print('all 1 mutation cases behaved as declared')\n"
            )
            (ns_tools / "tests/test_lane_visibility_audit.py").write_text(
                "print('test_dummy (test_lane_visibility_audit.T) ... ok\\nRan 1 test in 0.001s\\nOK')\n"
            )
            (ns_tools / "diagnostics/lane-visibility-audit.py").write_text(
                "print('lane-visibility-audit: all 1 declared instruments match their derived call sites, hosts and gating')\n"
            )
            for mod in ("test_env_catalogue_parity.py", "test_make_guest_tools_disc.py",
                        "test_guest_tools_host_guard.py", "test_guest_shared_headers.py",
                        "test_guest_apps.py"):
                (ns_tools / "tests" / mod).write_text(
                    "import unittest\n"
                    "class T(unittest.TestCase):\n"
                    "    def test_ok(self): pass\n"
                )
            bindir = root / "bin"
            bindir.mkdir()
            tp_log = root / ".git/tp_calls"
            (bindir / "taskpolicy").write_text(
                '#!/bin/sh\n'
                'printf "%s\\n" "$*" >> "$TASKPOLICY_CALLS"\n'
                'if [ "$1" = "-c" ]; then shift 2; fi\n'
                'exec "$@"\n'
            )
            (bindir / "taskpolicy").chmod(0o755)
            (bindir / "uname").write_text(
                '#!/bin/sh\nif [ "$*" = "-s" ]; then echo Darwin; else exec /usr/bin/uname "$@"; fi\n'
            )
            (bindir / "uname").chmod(0o755)
            (bindir / "make").write_text('''#!/bin/bash
case " $* " in
  *' -n test-tool-runner-inventory '*) echo "test_tool_test_runner_inventory" ;;
  *' test-tool-runner-inventory '*)
    echo "test_ok (test_tool_test_runner_inventory.T.test_ok) ... ok"
    echo "Ran 1 test in 0.001s"
    echo "OK"
    echo "RUNNER-INVENTORY automatic=1 manual_only=0 (CI gap) other_only=0" ;;
  *' -n test-tools-ci '*) echo "test_dummy_ci" ;;
  *' test-tools-ci '*)
    echo "test_ok (test_dummy_ci.T.test_ok) ... ok"
    echo "Ran 1 test in 0.001s"
    echo "OK" ;;
  *) echo "ok $*" ;;
esac
''')
            (bindir / "make").chmod(0o755)
            init_fixture_repo(root)
            (root / ".git/info/exclude").write_text("**/__pycache__/\n*.pyc\n")
            for tier, expected_markers in (
                ("observer-fast", ("lane-visibility-audit-test.py", "test_lane_visibility_audit.py",
                                   "lane-visibility-audit.py", "test-tool-runner-inventory")),
                ("tools", ("check_doc_links.py", "unittest discover", "gate-poke-lint",
                           "test-tool-runner-inventory", "test-tools-ci")),
                ("host-cpp", ("check_test_references.py", "gate-poke-lint",
                              "test_env_catalogue_parity", "sheepssl-unit-test",
                              "vde-reconnect-policy-test", "build-vde-guest-peer",
                              "test_make_guest_tools_disc")),
            ):
                tp_log.unlink(missing_ok=True)
                env = {**os.environ,
                       "PATH": f"{bindir}:{os.environ['PATH']}",
                       "TASKPOLICY_CALLS": str(tp_log),
                       "GATES_TMPDIR": str(root / f".git/logs-{tier}"),
                       "NS_GATES_TOOL_JOBS": "1"}
                env.pop("GATES_LIB_ONLY", None)
                env.pop("NS_GATES_QOS", None)
                res = subprocess.run(["bash", str(root / "tools/gates.sh"), tier],
                                     cwd=root, env=env, text=True, capture_output=True, timeout=120)
                self.assertEqual(res.returncode, 0, f"{tier}:\n{res.stdout}\n{res.stderr}")
                tp = tp_log.read_text().splitlines() if tp_log.exists() else []
                self.assertTrue(all(line.startswith("-c utility ") for line in tp), tp)
                for marker in expected_markers:
                    self.assertTrue(any(marker in line for line in tp),
                                    f"{tier} missing clamped {marker}: {tp}")


if __name__ == "__main__":
    unittest.main()
