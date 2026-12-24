#!/usr/bin/env python3
"""#1893: tools/test-rom.sh (behind `make test-rom`) refuses honestly and never prints silence.

Before #1893 the recipe hard-coded a Linux ROM path, piped the harness through
`grep` (so a missing ROM printed nothing and failures exited 0), left the path
unquoted, needed GNU `timeout`, and ran compressed NewWorld ROMs the harness
cannot decode.

These tests drive the REAL script with a fake harness and a fake `sheep`
resolver, so they need no ROM asset, no build and no guest. Every case asserts
the one `[test-rom] VERDICT=` line and the exit code, and each refusal case
also asserts that the harness was NOT invoked.

Deliberate limits: this proves the script's resolution, refusal, watchdog and
verdict wiring. It does not run the real rom-harness, and it says nothing
about the harness's own pass/fail oracle (#1892 owns that).
"""

from __future__ import annotations

import os
from pathlib import Path
import stat
import subprocess
import tempfile
import time
import unittest


HERE = Path(__file__).resolve().parents[1]
SCRIPT = HERE / "tests/test-rom.sh"
RAW_ROM_BYTES = 4 * 1024 * 1024

FAKE_HARNESS = r"""#!/usr/bin/env bash
# Records its argv (one per line) and behaves per FAKE_MODE.
printf '%s\n' "$@" > "$FAKE_ARGV"
case "$FAKE_MODE" in
  pass)     echo "Passed:              10"; echo "Failed:              0"; echo "Score: 10/10"; exit 0 ;;
  fail)     echo "Passed:              8";  echo "Failed:              2"; echo "Score: 8/10";  exit 1 ;;
  short)    echo "Scanned ROM+0x000000..ROM+0x36fe08 of 0x400000 (STOPPED SHORT)"
            echo "Passed:              10"; echo "Failed:              0"; echo "Score: 10/10"; exit 0 ;;
  shortfail) echo "Scanned ROM+0x000000..ROM+0x36fe08 of 0x400000 (STOPPED SHORT)"
            echo "Passed:              8";  echo "Failed:              2"; echo "Score: 8/10";  exit 1 ;;
  noscore)  echo "something went wrong before the summary"; exit 0 ;;
  hang)     exec sleep 300 ;;
esac
"""


class TestRomScript(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = Path(self._tmp.name)
        self.harness = self.tmp / "fake-harness"
        self.harness.write_text(FAKE_HARNESS)
        self.harness.chmod(0o755)
        self.argv_file = self.tmp / "argv.txt"
        self.sheep = self.tmp / "fake-sheep"
        self.set_resolver(None)

    def tearDown(self):
        for p in self.tmp.rglob("*"):
            try:
                p.chmod(0o700)
            except OSError:
                pass
        self._tmp.cleanup()

    # -- fixtures -----------------------------------------------------------------------

    def set_resolver(self, path):
        """A fake `sheep` that resolves rom-copland-tnt to `path`, or fails like NOT FOUND."""
        if path is None:
            body = "#!/usr/bin/env bash\necho 'rom-copland-tnt: NOT FOUND' >&2\nexit 1\n"
        else:
            body = f"#!/usr/bin/env bash\n[ \"$1 $2\" = 'resolve rom-copland-tnt' ] || exit 9\nprintf '%s\\n' '{path}'\n"
        self.sheep.write_text(body)
        self.sheep.chmod(0o755)

    def raw_rom(self, name="raw & spaced (copy).ROM", size=RAW_ROM_BYTES, head=b"\x00\x00\x00\x00"):
        path = self.tmp / "dir with & amp" / name
        path.parent.mkdir(exist_ok=True)
        with open(path, "wb") as f:
            f.write(head)
            f.truncate(size)
        return path

    # Wall-clock bound on one script run.  It must exceed every elapsed-time ceiling a test
    # asserts (WATCHDOG_CEILING_S), so a regression fails that ASSERTION, with its message,
    # instead of surfacing as subprocess.TimeoutExpired (#2988 review: it was 60 s while the
    # ceiling was 150 s, so the ceiling could never fire).
    WATCHDOG_CEILING_S = 150
    RUN_BOUND_S = WATCHDOG_CEILING_S + 30

    def run_script(self, rom=None, mode="pass", timeout="120", extra_env=None):
        env = {k: v for k, v in os.environ.items() if k != "ROM"}
        env.update(
            TEST_ROM_HARNESS=str(self.harness),
            TEST_ROM_SHEEP=str(self.sheep),
            TEST_ROM_FALLBACK=str(self.tmp / "no-such-fallback.rom"),
            TEST_ROM_TIMEOUT=timeout,
            FAKE_MODE=mode,
            FAKE_ARGV=str(self.argv_file),
        )
        if rom is not None:
            env["ROM"] = str(rom)  # exactly how `make test-rom ROM=...` delivers it
        if extra_env:
            env.update(extra_env)
        try:
            proc = subprocess.run(["bash", str(SCRIPT)], env=env, capture_output=True, text=True,
                                  timeout=self.RUN_BOUND_S)
        except subprocess.TimeoutExpired:
            self.fail(f"test-rom.sh did not finish within {self.RUN_BOUND_S} s (above the "
                      f"{self.WATCHDOG_CEILING_S} s watchdog ceiling): the watchdog never stopped "
                      "the child")
        verdicts = [ln for ln in proc.stdout.splitlines() if ln.startswith("[test-rom] VERDICT=")]
        self.assertEqual(len(verdicts), 1, f"exactly one verdict line expected:\n{proc.stdout}\n{proc.stderr}")
        return proc, verdicts[0]

    def assert_refused(self, proc, verdict, reason):
        self.assertEqual(proc.returncode, 2, verdict)
        self.assertIn("VERDICT=REFUSED", verdict)
        self.assertIn(f"reason={reason}", verdict)
        self.assertIn("NOT a pass", verdict)
        self.assertFalse(self.argv_file.exists(), "a refused input must not reach the harness")

    # -- refusals: nothing runs, nonzero, named -----------------------------------------

    def test_missing_override_is_refused_not_silent(self):
        proc, verdict = self.run_script(rom="/nonexistent")
        self.assert_refused(proc, verdict, "missing-rom")
        self.assertIn("source=override", verdict)

    def test_unresolvable_registry_falls_back_to_literal_and_refuses(self):
        proc, verdict = self.run_script()
        self.assert_refused(proc, verdict, "missing-rom")
        self.assertIn("source=fallback", verdict)

    def test_unresolvable_registry_without_fallback_refuses_and_names_the_asset(self):
        # #3646 D14: the default fallback is empty, so no host-specific literal is ever tried.
        proc, verdict = self.run_script(extra_env={"TEST_ROM_FALLBACK": ""})
        self.assert_refused(proc, verdict, "missing-rom")
        self.assertIn("source=unresolved", verdict)
        self.assertIn("assets.toml", proc.stderr)
        self.assertIn("docs/INSTALLER-MEDIA.md", proc.stderr)
        self.assertNotIn("/workspace/tmp", proc.stdout + proc.stderr)

    def test_compressed_chrp_rom_is_refused(self):
        rom = self.raw_rom(name="Mac OS ROM", size=2763530, head=b"<CHRP-BOOT>\n<COMPATIBLE>")
        proc, verdict = self.run_script(rom=rom)
        self.assert_refused(proc, verdict, "compressed-chrp-rom")

    def test_chrp_refusal_wins_even_at_raw_size(self):
        # The container check must not depend on the size check happening to reject it.
        rom = self.raw_rom(head=b"<CHRP-BOOT>")
        proc, verdict = self.run_script(rom=rom)
        self.assert_refused(proc, verdict, "compressed-chrp-rom")

    def test_wrong_size_is_refused(self):
        rom = self.raw_rom(size=RAW_ROM_BYTES - 1)
        proc, verdict = self.run_script(rom=rom)
        self.assert_refused(proc, verdict, "not-raw-rom")

    def test_directory_is_refused(self):
        proc, verdict = self.run_script(rom=self.tmp)
        self.assert_refused(proc, verdict, "not-a-file")

    @unittest.skipIf(hasattr(os, "geteuid") and os.geteuid() == 0, "root can read mode-000 files")
    def test_unreadable_rom_is_refused(self):
        rom = self.raw_rom()
        rom.chmod(0)
        proc, verdict = self.run_script(rom=rom)
        self.assert_refused(proc, verdict, "unreadable-rom")

    def test_missing_harness_is_refused(self):
        self.harness.unlink()
        proc, verdict = self.run_script(rom=self.raw_rom())
        self.assert_refused(proc, verdict, "missing-harness")

    # -- measured outcomes --------------------------------------------------------------

    def test_pass_passes_spaced_ampersand_path_as_one_argument(self):
        rom = self.raw_rom()
        proc, verdict = self.run_script(rom=rom, mode="pass")
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("VERDICT=PASS score=10/10", verdict)
        self.assertEqual(self.argv_file.read_text().splitlines()[0], str(rom))
        self.assertIn("Score: 10/10", proc.stdout)

    def test_registry_resolution_is_used_and_named(self):
        rom = self.raw_rom()
        self.set_resolver(rom)
        proc, verdict = self.run_script(mode="pass")
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("source=registry:rom-copland-tnt", verdict)
        self.assertEqual(self.argv_file.read_text().splitlines()[0], str(rom))

    def test_override_beats_registry(self):
        self.set_resolver(self.tmp / "registry.rom")
        rom = self.raw_rom()
        proc, verdict = self.run_script(rom=rom, mode="pass")
        self.assertIn("source=override", verdict)
        self.assertEqual(proc.returncode, 0)

    def test_harness_failures_fail_the_target(self):
        # The old `| grep` recipe exited 0 here.
        proc, verdict = self.run_script(rom=self.raw_rom(), mode="fail")
        self.assertEqual(proc.returncode, 1)
        self.assertIn("VERDICT=FAIL score=8/10 harness_exit=1", verdict)

    def test_default_scope_is_the_whole_rom(self):
        # #1948: --count=0 tests every scanned block; the old default was --count=10000.
        proc, verdict = self.run_script(rom=self.raw_rom(), mode="pass")
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("--count=0", self.argv_file.read_text().splitlines())

    def test_partial_scan_is_not_a_pass(self):
        # #1948: a clean score over part of the ROM must not print PASS.
        proc, verdict = self.run_script(rom=self.raw_rom(), mode="short")
        self.assertEqual(proc.returncode, 3)
        self.assertIn("VERDICT=UNMEASURED reason=partial-scan score=10/10", verdict)
        self.assertIn("STOPPED SHORT", proc.stdout)

    def test_partial_scan_with_failures_still_fails(self):
        # Failures inside the scanned part are real; a short scan must not hide them.
        proc, verdict = self.run_script(rom=self.raw_rom(), mode="shortfail")
        self.assertEqual(proc.returncode, 1)
        self.assertIn("VERDICT=FAIL score=8/10", verdict)

    def test_no_score_line_is_unmeasured_even_on_exit_zero(self):
        proc, verdict = self.run_script(rom=self.raw_rom(), mode="noscore")
        self.assertEqual(proc.returncode, 3)
        self.assertIn("VERDICT=UNMEASURED reason=no-score-line", verdict)

    def test_watchdog_stops_a_hung_harness_without_gnu_timeout(self):
        # PATH without coreutils `timeout` must still work: the watchdog is pure bash.
        start = time.monotonic()
        proc, verdict = self.run_script(rom=self.raw_rom(), mode="hang", timeout="1",
                                        extra_env={"PATH": "/usr/bin:/bin"})
        elapsed = time.monotonic() - start
        self.assertEqual(proc.returncode, 3)
        self.assertIn("VERDICT=UNMEASURED reason=watchdog", verdict)
        self.assertLess(elapsed, self.WATCHDOG_CEILING_S,
                        "the watchdog must stop the child long before its 300 s sleep")

    def test_bad_timeout_is_refused(self):
        proc, verdict = self.run_script(rom=self.raw_rom(), timeout="soon")
        self.assert_refused(proc, verdict, "bad-timeout")


class TestMakefileRecipe(unittest.TestCase):
    """The recipe must stay a thin call: no pipe to grep, no GNU `timeout`, no unquoted $(ROM)."""

    def test_recipe_delegates_to_script(self):
        lines = (HERE.parent / "Makefile").read_text().splitlines()
        start = next(i for i, ln in enumerate(lines) if ln.startswith("test-rom:"))
        recipe = []
        for ln in lines[start + 1:]:
            if not ln.startswith("\t"):
                break
            recipe.append(ln.strip())
        self.assertEqual(recipe, ["@tools/tests/test-rom.sh"])


if __name__ == "__main__":
    unittest.main()
