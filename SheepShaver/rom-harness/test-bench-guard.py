#!/usr/bin/env python3
"""Compile the actual invocation helper and kill unsafe-classification mutants.

These are host-only fixtures: no JIT, guest, ROM or intentional native fault.
"""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent


class BenchGuardTests(unittest.TestCase):
    def compile_run(self, mutation=None, caller=False):
        source = (ROOT / 'bench-guard.h').read_text()
        if mutation:
            before, after = mutation
            self.assertEqual(source.count(before), 1)
            source = source.replace(before, after)
        with tempfile.TemporaryDirectory(prefix='bench-guard-test-') as temp:
            path = pathlib.Path(temp)
            (path / 'bench-guard.h').write_text(source)
            fixture = 'test-bench-time-one.cpp' if caller else 'test-bench-guard.cpp'
            (path / 'test.cpp').write_bytes((ROOT / fixture).read_bytes())
            if caller:
                harness = (ROOT / 'rom-harness.cpp').read_text()
                start = harness.index('static double bench_time_one(')
                end = harness.index('/* Median + coefficient', start)
                (path / 'bench-time-one-under-test.h').write_text(harness[start:end])
            subprocess.run(['c++', '-std=c++11', '-O2', '-Wall', '-Wextra',
                            str(path / 'test.cpp'), '-o', str(path / 'control')],
                           check=True, capture_output=True, text=True, timeout=30)
            return subprocess.run([str(path / 'control')], capture_output=True,
                                  text=True, timeout=5)

    def test_native_and_fallback_in_both_phases(self):
        result = self.compile_run()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('phase=warmup native=PASS fallback=PASS recovery=PASS', result.stdout)
        self.assertIn('phase=sample native=PASS fallback=PASS recovery=PASS', result.stdout)
        self.assertIn('PASS checks=7', result.stdout)

    def test_real_warmup_and_sample_caller(self):
        result = self.compile_run(caller=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('phase=warmup opcode=fc21102a pc=12345678', result.stdout)
        self.assertIn('phase=sample opcode=fc21102a pc=12345678', result.stdout)
        self.assertIn('bench-time-one-control PASS', result.stdout)

    def test_missing_guard_is_detected_without_unsafe_jump(self):
        result = self.compile_run(('bench_guard_active = 1;', 'bench_guard_active = 0;'))
        self.assertGreater(result.returncode, 0, result.stdout + result.stderr)

    def test_accepting_fallback_as_native_is_detected(self):
        result = self.compile_run(('bench_guard_signal ? BENCH_INVALID : BENCH_UNSUPPORTED',
                                   'bench_guard_signal ? BENCH_INVALID : BENCH_NATIVE'))
        self.assertGreater(result.returncode, 0, result.stdout + result.stderr)

    def test_stale_guard_is_detected(self):
        result = self.compile_run(('    bench_guard_active = 0;\n    if (clock_gettime(clock, &end))',
                                   '    /* mutant: guard left armed */\n    if (clock_gettime(clock, &end))'))
        self.assertGreater(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main(verbosity=2)
