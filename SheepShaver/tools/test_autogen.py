#!/usr/bin/env python3
"""Execute the real autogen script against controlled generator subprocesses.

No emulator or autotools installation is required. Each stage can fail with a
specific status; later calls, cache removal and configure must then stay absent.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / "src/Unix/autogen.sh"


class AutogenContract(unittest.TestCase):
    def run_script(self, *, fail="", no_configure=True, flags=None,
                   wrong_cwd=False, args=(), configure_status=0):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bindir = root / "bin"
            bindir.mkdir()
            trace = root / "calls"
            for name in ("aclocal", "autoheader", "autoconf"):
                tool = bindir / name
                tool.write_text("#!/bin/sh\n" + f'name={name}\n' + '''
if test "$1" = --version; then exit 0; fi
if test "$1" = --print-ac-dir; then
    echo discovery >> "$AUTOGEN_TRACE"
    if test "$AUTOGEN_FAIL" = discovery; then exit 37; fi
    echo /fixture/aclocal
    exit 0
fi
printf '%s\\n' "$name" >> "$AUTOGEN_TRACE"
if test "$name" = aclocal; then printf 'aclocal-arg=%s\\n' "$@" >&2; fi
if test "$AUTOGEN_FAIL" = "$name"; then exit 42; fi
exit 0
''')
                tool.chmod(0o755)
            if not wrong_cwd:
                (root / "configure.ac").write_text("fixture: generators are controlled\n")
            (root / "config.cache").write_text("existing cache\n")
            configure = root / "configure"
            configure.write_text('''#!/bin/sh
printf '%s\\n' configure "$@" >> "$AUTOGEN_TRACE"
exit "$AUTOGEN_CONFIGURE_STATUS"
''')
            configure.chmod(0o755)
            env = {**os.environ, "PATH": str(bindir) + os.pathsep + os.environ.get("PATH", ""),
                   "AUTOGEN_TRACE": str(trace), "AUTOGEN_FAIL": fail,
                   "AUTOGEN_CONFIGURE_STATUS": str(configure_status)}
            env.pop("ACLOCAL_FLAGS", None)
            env.pop("NO_CONFIGURE", None)
            if flags is not None:
                env["ACLOCAL_FLAGS"] = flags
            if no_configure:
                env["NO_CONFIGURE"] = "1"
            result = subprocess.run(["/bin/sh", str(SCRIPT), *args], cwd=root,
                                    env=env, capture_output=True, text=True, timeout=120)
            calls = trace.read_text().splitlines() if trace.exists() else []
            return result, calls, (root / "config.cache").exists()

    def test_successful_generation_without_configure(self):
        result, calls, cache = self.run_script()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(calls, ["discovery", "aclocal", "autoheader", "autoconf"])
        self.assertEqual(result.stdout.count("done."), 3)
        self.assertFalse(cache)

    def test_each_failed_stage_stops_without_success_or_later_work(self):
        stages = ["aclocal", "autoheader", "autoconf"]
        for index, stage in enumerate(stages):
            for no_configure in (False, True):
                with self.subTest(stage=stage, no_configure=no_configure):
                    result, calls, cache = self.run_script(fail=stage, no_configure=no_configure)
                    self.assertEqual(result.returncode, 42, result.stdout + result.stderr)
                    self.assertEqual(calls, ["discovery", *stages[:index + 1]])
                    self.assertEqual(result.stdout.count("done."), index)
                    self.assertIn(f"{stage} failed (exit 42)", result.stderr)
                    self.assertTrue(cache)

    def test_failed_directory_discovery_stops_before_generators(self):
        result, calls, cache = self.run_script(fail="discovery", no_configure=False)
        self.assertEqual(result.returncode, 37)
        self.assertEqual(calls, ["discovery"])
        self.assertNotIn("done.", result.stdout)
        self.assertTrue(cache)

    def test_explicit_aclocal_flags_do_not_require_directory_discovery(self):
        result, calls, cache = self.run_script(fail="discovery", flags="-I custom-m4")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(calls, ["aclocal", "autoheader", "autoconf"])
        self.assertEqual(result.stderr.splitlines(), ["aclocal-arg=-I", "aclocal-arg=custom-m4"])

    def test_wrong_cwd_fails_before_any_generator_or_configure(self):
        result, calls, cache = self.run_script(wrong_cwd=True, no_configure=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("configure.ac not found; run from SheepShaver/src/Unix", result.stderr)
        self.assertEqual(calls, [])
        self.assertNotIn("done.", result.stdout)
        self.assertTrue(cache)

    def test_configure_status_and_argument_boundaries_are_preserved(self):
        args = ("--with-label=two words", "", "--enable-jit")
        for status in (0, 23):
            with self.subTest(status=status):
                result, calls, cache = self.run_script(no_configure=False, args=args,
                                                       configure_status=status)
                self.assertEqual(result.returncode, status, result.stderr)
                self.assertEqual(calls, ["discovery", "aclocal", "autoheader", "autoconf",
                                         "configure", *args])
                self.assertFalse(cache)


if __name__ == "__main__":
    unittest.main()
