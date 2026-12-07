#!/usr/bin/env python3
"""Unit tests for single-arg perl-exec jit-test shell harnesses.

Covers SheepShaver/jit-test/run-guest-fetch-fault.sh,
SheepShaver/jit-test/run-jit-fatal-map.sh, and
SheepShaver/jit-test/run-past-ram-unassigned.sh:
- Executes SS_BIN directly via execvp even when SS_BIN and TMPDIR contain
  spaces (such as macOS "Application Support") or trailing slashes.
- Rejects failing fake-binary outputs rather than passing vacuously.
- Fails loudly (exit 2) when mktemp cannot create the private work dir.
"""

from pathlib import Path
import os
import stat
import subprocess
import tempfile
import unittest


REPO_ROOT = Path(__file__).resolve().parent.parent
JIT_TEST_DIR = REPO_ROOT / "SheepShaver" / "jit-test"
FETCH_FAULT_SCRIPT = JIT_TEST_DIR / "run-guest-fetch-fault.sh"
FATAL_MAP_SCRIPT = JIT_TEST_DIR / "run-jit-fatal-map.sh"
PAST_RAM_SCRIPT = JIT_TEST_DIR / "run-past-ram-unassigned.sh"

WILD_HEX = "3C602919 606328F8 7C6903A6 4E800420"
DATA_HEX = "3C802919 806428F8"
BENIGN_HEX = "38600001"

FATAL_MAP_HEX = "3C809421 6084FFC0 A0840014"

PAST_RAM_LHZ_HEX = "3C809421 6084FFC0 A0840014 38A00007"
PAST_RAM_LBZ_HEX = "3C809421 6084FFC0 88840014 38A00007"
PAST_RAM_STW_HEX = "3C809421 6084FFC0 3860002A 90640014 38A00007"


def _write_fake_binary(path: Path, body: str) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("#!/bin/sh\n" + body, encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    return path


def _run_harness(script: Path, ss_bin: Path, tmpdir: str, extra_env=None):
    env = os.environ.copy()
    env["SS_BIN"] = str(ss_bin)
    env["TMPDIR"] = tmpdir
    if extra_env:
        env.update(extra_env)
    return subprocess.run(
        ["bash", str(script)],
        env=env,
        capture_output=True,
        text=True,
        timeout=30,
    )


FAKE_FETCH_PASS_BODY = f"""\
if [ "${{NS_TEST_FAULT_HANDLER:-}}" = "1" ]; then
    echo "[FAULT-HANDLER-TEST] production SIGSEGV handler installed"
fi
if [ -n "${{RECORD_HOME_FILE:-}}" ]; then
    printf '%s\\n' "$HOME" >> "$RECORD_HOME_FILE"
fi
case "${{NS_TEST_HEX:-}}" in
    "{WILD_HEX}")
        echo "[GUEST-FETCH-FAULT] FATAL interpreter instruction fetch of guest pc=0x291928f8 hit an unreadable host page: region=outside-RAM-DRcache-arena addr=0x291928f8 vm_shadow=0 end"
        echo "SIGSEGV"
        exit 70
        ;;
    "{DATA_HEX}")
        echo "SIGSEGV"
        exit 70
        ;;
    "{BENIGN_HEX}")
        echo "REGDUMP: GPR3=00000001"
        exit 0
        ;;
    *)
        echo "UNEXPECTED NS_TEST_HEX=${{NS_TEST_HEX:-}}"
        exit 99
        ;;
esac
"""


FAKE_FETCH_SPURIOUS_DATA_BODY = f"""\
echo "[FAULT-HANDLER-TEST] production SIGSEGV handler installed"
case "${{NS_TEST_HEX:-}}" in
    "{WILD_HEX}")
        echo "[GUEST-FETCH-FAULT] FATAL interpreter instruction fetch of guest pc=0x291928f8 hit an unreadable host page: region=outside-RAM-DRcache-arena addr=0x291928f8 vm_shadow=0 end"
        echo "SIGSEGV"
        exit 70
        ;;
    "{DATA_HEX}")
        echo "[GUEST-FETCH-FAULT] FATAL interpreter instruction fetch of guest pc=0xdeadbeef hit an unreadable host page: region=outside-RAM-DRcache-arena vm_shadow=0 "
        echo "SIGSEGV"
        exit 70
        ;;
    "{BENIGN_HEX}")
        echo "REGDUMP: GPR3=00000001"
        exit 0
        ;;
    *)
        exit 99
        ;;
esac
"""


FAKE_FETCH_UNARMED_BODY = f"""\
case "${{NS_TEST_HEX:-}}" in
    "{WILD_HEX}")
        echo "[GUEST-FETCH-FAULT] FATAL interpreter instruction fetch of guest pc=0x291928f8 hit an unreadable host page: region=outside-RAM-DRcache-arena addr=0x291928f8 vm_shadow=0 end"
        echo "SIGSEGV"
        exit 70
        ;;
    "{DATA_HEX}")
        echo "SIGSEGV"
        exit 70
        ;;
    "{BENIGN_HEX}")
        echo "REGDUMP: GPR3=00000001"
        exit 0
        ;;
    *)
        exit 99
        ;;
esac
"""


FAKE_FATAL_MAP_PASS_BODY = f"""\
if [ "${{NS_TEST_HEX:-}}" != "{FATAL_MAP_HEX}" ]; then
    exit 99
fi
echo "SIGSEGV"
echo "  a64-insn 0x78604941"
if [ "${{NS_JIT_FATAL_MAP:-}}" = "1" ]; then
    echo "[JIT-FATAL-MAP] ARMED ok"
    echo "[JIT-FATAL-MAP] MAPPED block=1000 native=+0x10 source=10000008 op=a0840014 interval=10..14"
fi
exit 70
"""


FAKE_FATAL_MAP_FAIL_BODY = f"""\
if [ "${{NS_TEST_HEX:-}}" != "{FATAL_MAP_HEX}" ]; then
    exit 99
fi
echo "SIGSEGV"
echo "  a64-insn 0x78604941"
if [ "${{NS_JIT_FATAL_MAP:-}}" = "1" ]; then
    echo "[JIT-FATAL-MAP] ARMED ok"
    echo "[JIT-FATAL-MAP] UNMEASURED miss"
fi
exit 70
"""


FAKE_PAST_RAM_PASS_BODY = f"""\
echo "[FAULT-HANDLER-TEST] production SIGSEGV handler installed"
if [ "${{NS_PAST_RAM_UNASSIGNED:-}}" = "on" ]; then
    echo "[PAST-RAM] REFUSED NS_PAST_RAM_UNASSIGNED='on'"
fi
case "${{NS_TEST_HEX:-}}" in
    "{PAST_RAM_LHZ_HEX}")
        if [ "${{NS_PAST_RAM_UNASSIGNED:-}}" = "0" ]; then
            echo "[PAST-RAM] NOT CLAIMED reason=off(NS_PAST_RAM_UNASSIGNED=0) load size=2 ea=0x9421ffd4"
            echo "SIGSEGV"
            exit 70
        fi
        echo "[PAST-RAM] unassigned load size=2 ea=0x9421ffd4 -> read 0 a64=0x78604941 total=1 ok"
        echo "REGDUMP: GPR0=00000000 GPR4=00000000 GPR5=00000007 end"
        exit 0
        ;;
    "{PAST_RAM_LBZ_HEX}")
        echo "[PAST-RAM] unassigned load size=1 ea=0x9421ffd4 -> read 0 a64=0x38604941 total=1 ok"
        echo "REGDUMP: GPR0=00000000 GPR4=00000000 GPR5=00000007 end"
        exit 0
        ;;
    "{PAST_RAM_STW_HEX}")
        echo "[PAST-RAM] unassigned store size=4 ea=0x9421ffd4 -> dropped a64=0xb8204941 total=1 ok"
        echo "REGDUMP: GPR0=00000000 GPR4=9421ffc0 GPR5=00000007 end"
        exit 0
        ;;
    *)
        exit 99
        ;;
esac
"""


FAKE_PAST_RAM_FAIL_BODY = f"""\
echo "[FAULT-HANDLER-TEST] production SIGSEGV handler installed"
case "${{NS_TEST_HEX:-}}" in
    "{PAST_RAM_LHZ_HEX}")
        if [ "${{NS_PAST_RAM_UNASSIGNED:-}}" = "0" ]; then
            echo "[PAST-RAM] NOT CLAIMED reason=off(NS_PAST_RAM_UNASSIGNED=0) load size=2 ea=0x9421ffd4"
            echo "SIGSEGV"
            exit 70
        fi
        echo "[PAST-RAM] unassigned load size=2 ea=0x9421ffd4 -> read 0 a64=0x78604941 total=1 ok"
        echo "REGDUMP: GPR0=00000000 GPR4=00000000 GPR5=00000007 end"
        exit 0
        ;;
    "{PAST_RAM_LBZ_HEX}")
        echo "[PAST-RAM] unassigned load size=1 ea=0x9421ffd4 -> read 0 a64=0x38604941 total=1 ok"
        echo "REGDUMP: GPR0=00000000 GPR4=00000000 GPR5=00000007 end"
        exit 0
        ;;
    "{PAST_RAM_STW_HEX}")
        echo "[PAST-RAM] unassigned store size=4 ea=0x9421ffd4 -> dropped a64=0xb8204941 total=1 ok"
        echo "REGDUMP: GPR0=00000000 GPR4=deadbeef GPR5=00000007 end"
        exit 0
        ;;
    *)
        exit 99
        ;;
esac
"""


class RunGuestFetchFaultTest(unittest.TestCase):
    def test_passes_with_spaces_in_binary_and_tmpdir_paths(self):
        with tempfile.TemporaryDirectory() as root:
            root_path = Path(root)
            fake_bin = _write_fake_binary(
                root_path / "dir with spaces" / "Application Support" / "fake-ss",
                FAKE_FETCH_PASS_BODY,
            )
            tmp_with_spaces = root_path / "tmp with spaces"
            tmp_with_spaces.mkdir()
            recorded_homes = root_path / "homes.txt"
            caller_home = str(root_path / "caller home")

            proc = _run_harness(
                FETCH_FAULT_SCRIPT,
                fake_bin,
                str(tmp_with_spaces),
                extra_env={
                    "HOME": caller_home,
                    "RECORD_HOME_FILE": str(recorded_homes),
                },
            )

            self.assertEqual(
                proc.returncode,
                0,
                f"expected PASS, got rc={proc.returncode}\nstdout:\n{proc.stdout}\nstderr:\n{proc.stderr}",
            )
            self.assertIn("PASS wild-interp exit=70 armed=1 named=1 any=1 sigsegv=1 regdump=0", proc.stdout)
            self.assertIn("PASS wild-jit exit=70 armed=1 named=1 any=1 sigsegv=1 regdump=0", proc.stdout)
            self.assertIn("PASS data-fault exit=70 armed=1 named=0 any=0 sigsegv=1 regdump=0", proc.stdout)
            self.assertIn("PASS benign exit=0 armed=1 named=0 any=0 sigsegv=0 regdump=1", proc.stdout)
            self.assertIn("guest-fetch-fault live: PASS (4/4 cases)", proc.stdout)

            homes = recorded_homes.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(homes), 4)
            for seen_home in homes:
                self.assertNotEqual(seen_home, caller_home)
                self.assertIn("tmp with spaces", seen_home)
            self.assertEqual(list(tmp_with_spaces.iterdir()), [])

    def test_passes_with_trailing_slash_tmpdir(self):
        with tempfile.TemporaryDirectory() as root:
            root_path = Path(root)
            fake_bin = _write_fake_binary(
                root_path / "dir with spaces" / "fake-ss",
                FAKE_FETCH_PASS_BODY,
            )
            tmp_with_spaces = root_path / "tmp trailing slash"
            tmp_with_spaces.mkdir()
            recorded_homes = root_path / "homes.txt"

            proc = _run_harness(
                FETCH_FAULT_SCRIPT,
                fake_bin,
                str(tmp_with_spaces) + "/",
                extra_env={"RECORD_HOME_FILE": str(recorded_homes)},
            )

            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertIn("guest-fetch-fault live: PASS (4/4 cases)", proc.stdout)
            homes = recorded_homes.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(homes), 4)
            for seen_home in homes:
                self.assertIn("tmp trailing slash", seen_home)
                self.assertNotIn("//", seen_home)
            self.assertEqual(list(tmp_with_spaces.iterdir()), [])

    def test_exits_two_when_tmpdir_unwritable(self):
        with tempfile.TemporaryDirectory() as root:
            root_path = Path(root)
            fake_bin = _write_fake_binary(
                root_path / "dir with spaces" / "fake-ss",
                FAKE_FETCH_PASS_BODY,
            )
            # A file (not a directory) makes mktemp -d fail reliably even if
            # tests execute as root in a container.
            bad_tmpdir = root_path / "not a dir"
            bad_tmpdir.write_text("file", encoding="utf-8")

            for script in (FETCH_FAULT_SCRIPT, FATAL_MAP_SCRIPT, PAST_RAM_SCRIPT):
                with self.subTest(script=script.name):
                    proc = _run_harness(script, fake_bin, str(bad_tmpdir))
                    self.assertEqual(
                        proc.returncode,
                        2,
                        f"{script.name} expected exit 2, got {proc.returncode}\n"
                        f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}",
                    )

    def test_fails_when_data_fault_prints_spurious_attribution(self):
        with tempfile.TemporaryDirectory() as root:
            root_path = Path(root)
            fake_bin = _write_fake_binary(
                root_path / "dir with spaces" / "fake-ss",
                FAKE_FETCH_SPURIOUS_DATA_BODY,
            )
            proc = _run_harness(FETCH_FAULT_SCRIPT, fake_bin, str(root_path))

            self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
            self.assertIn("PASS wild-interp ", proc.stdout)
            self.assertIn("PASS wild-jit ", proc.stdout)
            self.assertIn("FAIL data-fault exit=70 armed=1 named=0 any=1 sigsegv=1 regdump=0", proc.stdout)
            self.assertIn("PASS benign ", proc.stdout)
            self.assertIn("guest-fetch-fault live: FAIL", proc.stdout)

    def test_fails_when_handler_arming_receipt_is_missing(self):
        with tempfile.TemporaryDirectory() as root:
            root_path = Path(root)
            fake_bin = _write_fake_binary(
                root_path / "dir with spaces" / "fake-ss",
                FAKE_FETCH_UNARMED_BODY,
            )
            proc = _run_harness(FETCH_FAULT_SCRIPT, fake_bin, str(root_path))

            self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
            self.assertIn("FAIL benign exit=0 armed=0 named=0 any=0 sigsegv=0 regdump=1", proc.stdout)
            self.assertIn("guest-fetch-fault live: FAIL", proc.stdout)

    def test_exits_unmeasured_when_binary_missing(self):
        with tempfile.TemporaryDirectory() as root:
            root_path = Path(root)
            missing_bin = root_path / "dir with spaces" / "does-not-exist"
            proc = _run_harness(FETCH_FAULT_SCRIPT, missing_bin, str(root_path))

            self.assertEqual(proc.returncode, 2, proc.stdout + proc.stderr)
            self.assertIn("UNMEASURED: no emulator binary at ", proc.stdout)


class SiblingSingleArgExecHarnessesTest(unittest.TestCase):
    def test_jit_fatal_map_passes_and_fails_with_spaces_in_paths(self):
        with tempfile.TemporaryDirectory() as root:
            root_path = Path(root)
            tmp_with_spaces = root_path / "tmp with spaces"
            tmp_with_spaces.mkdir()

            pass_bin = _write_fake_binary(
                root_path / "dir with spaces" / "fake-ss-pass",
                FAKE_FATAL_MAP_PASS_BODY,
            )
            proc = _run_harness(FATAL_MAP_SCRIPT, pass_bin, str(tmp_with_spaces))
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertIn("PASS enabled exit=70", proc.stdout)
            self.assertIn("PASS disabled exit=70", proc.stdout)
            self.assertIn("jit-fatal-map live: PASS (2/2 cases)", proc.stdout)
            self.assertEqual(list(tmp_with_spaces.iterdir()), [])

            fail_bin = _write_fake_binary(
                root_path / "dir with spaces" / "fake-ss-fail",
                FAKE_FATAL_MAP_FAIL_BODY,
            )
            proc = _run_harness(FATAL_MAP_SCRIPT, fail_bin, str(tmp_with_spaces))
            self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
            self.assertIn("FAIL enabled exit=70", proc.stdout)

    def test_past_ram_unassigned_passes_and_fails_with_spaces_in_paths(self):
        with tempfile.TemporaryDirectory() as root:
            root_path = Path(root)
            tmp_with_spaces = root_path / "tmp with spaces"
            tmp_with_spaces.mkdir()

            pass_bin = _write_fake_binary(
                root_path / "dir with spaces" / "fake-ss-pass",
                FAKE_PAST_RAM_PASS_BODY,
            )
            proc = _run_harness(PAST_RAM_SCRIPT, pass_bin, str(tmp_with_spaces))
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertIn("PASS lhz-default exit=0", proc.stdout)
            self.assertIn("PASS lbz-default exit=0", proc.stdout)
            self.assertIn("PASS stw-default exit=0", proc.stdout)
            self.assertIn("PASS lhz-rollback exit=70", proc.stdout)
            self.assertIn("PASS lhz-refused exit=0", proc.stdout)
            self.assertIn("past-ram-unassigned live: PASS (5/5 cases)", proc.stdout)
            self.assertEqual(list(tmp_with_spaces.iterdir()), [])

            fail_bin = _write_fake_binary(
                root_path / "dir with spaces" / "fake-ss-fail",
                FAKE_PAST_RAM_FAIL_BODY,
            )
            proc = _run_harness(PAST_RAM_SCRIPT, fail_bin, str(tmp_with_spaces))
            self.assertEqual(proc.returncode, 1, proc.stdout + proc.stderr)
            self.assertIn("PASS lhz-default exit=0", proc.stdout)
            self.assertIn("FAIL stw-default exit=0", proc.stdout)


if __name__ == "__main__":
    unittest.main()
