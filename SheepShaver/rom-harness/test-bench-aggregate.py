#!/usr/bin/env python3
"""Replay the real run_bench aggregate with deterministic host-only observations."""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent


class BenchAggregateTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix='bench-aggregate-')
        cls.directory = pathlib.Path(cls.temporary.name)
        cls.binary = cls.directory / 'control'
        cls.source = (ROOT / 'rom-harness.cpp').read_text()
        begin = cls.source.index('/* Median + coefficient')
        end = cls.source.index('/* ---------- Main ---------- */', begin)
        cls.actual = cls.source[begin:end]
        cls.compile_fixture(cls.actual, cls.binary)

    @classmethod
    def compile_fixture(cls, actual, binary):
        (cls.directory / 'bench-guard.h').write_bytes((ROOT / 'bench-guard.h').read_bytes())
        (cls.directory / 'bench-aggregate-under-test.h').write_text(actual)
        (cls.directory / 'fixture.cpp').write_bytes((ROOT / 'test-bench-aggregate.cpp').read_bytes())
        subprocess.run(['c++', '-std=c++11', '-O2', '-Wall', '-Wextra',
                        str(cls.directory / 'fixture.cpp'), '-o', str(binary)],
                       check=True, capture_output=True, text=True, timeout=30)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def replay(self, mode, binary=None, existing=True, compare=True, baseline_text=None):
        with tempfile.TemporaryDirectory(prefix='bench-publication-') as temp:
            directory = pathlib.Path(temp)
            baseline = directory / 'baseline.txt'
            sentinel = baseline_text if baseline_text is not None else b'one 2 1\ntwo 2 1\n'
            if existing:
                baseline.write_bytes(sentinel)
            command = [str(binary or self.binary), mode, f'--save-baseline={baseline}']
            if compare:
                command.append(f'--compare={baseline}')
            result = subprocess.run(command, capture_output=True, text=True, timeout=5)
            content = baseline.read_bytes() if baseline.exists() else None
            siblings = list(directory.iterdir())
            return result, content, sentinel, [p.name for p in siblings if p != baseline]

    def test_full_native_success_preserves_legacy_format(self):
        result, content, sentinel, leftovers = self.replay('positive')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(content, b'one 0.78125 1\ntwo 0.78125 1\n')
        self.assertNotEqual(content, sentinel)
        self.assertIn('scope=full requested=2 native=2 unsupported=0 invalid=0 unrun=0', result.stdout)
        self.assertIn('qualified=2 invalid=0 noisy=0', result.stdout)
        self.assertIn('-60.9%', result.stdout)
        self.assertFalse(leftovers)

    def test_nonpositive_nonfinite_and_noisy_timing_refuse(self):
        for mode in ('negative', 'zero', 'nan', 'infinity', 'noisy'):
            for existing in (False, True):
                with self.subTest(mode=mode, existing=existing):
                    result, content, sentinel, leftovers = self.replay(mode, existing=existing)
                    self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                    self.assertEqual(content, sentinel if existing else None)
                    self.assertIn('scope=full requested=2 native=2', result.stdout)
                    self.assertIn('status=NOISY' if mode == 'noisy' else 'status=INVALID', result.stdout)
                    self.assertIn('comparison REFUSED', result.stdout)
                    self.assertIn('baseline REFUSED', result.stdout)
                    self.assertNotIn('baseline written:', result.stdout)
                    self.assertFalse(leftovers)

    def test_invalid_baseline_inputs_are_not_compared(self):
        for value in ('nan', 'inf', '0', '-1'):
            with self.subTest(value=value):
                baseline = f'one {value} 1\ntwo 2 1\n'.encode()
                result, content, _, leftovers = self.replay('positive', baseline_text=baseline)
                self.assertEqual(result.returncode, 0, result.stdout)
                self.assertIn('baseline row REFUSED kernel=one reason=invalid-numeric-input', result.stdout)
                self.assertNotIn('nan%', result.stdout)
                self.assertNotIn('inf%', result.stdout)
                self.assertEqual(content, b'one 0.78125 1\ntwo 0.78125 1\n')
                self.assertFalse(leftovers)

    def test_incomplete_coverage_and_signal_stop(self):
        for mode in ('fallback', 'compile', 'short', 'signal'):
            with self.subTest(mode=mode):
                result, content, sentinel, leftovers = self.replay(mode)
                self.assertEqual(result.returncode, 2 if mode == 'signal' else 1, result.stdout)
                self.assertEqual(content, sentinel)
                self.assertIn('baseline REFUSED', result.stdout)
                self.assertIn('comparison REFUSED', result.stdout)
                if mode == 'signal':
                    self.assertNotIn('fixture-observation kernel=two', result.stdout)
                    self.assertEqual(result.stdout.count('fixture-observation'), 1)
                    self.assertIn('invalid=1 unrun=1', result.stdout)
                elif mode == 'fallback':
                    self.assertIn('native=1 unsupported=1 invalid=0 unrun=0', result.stdout)
                else:
                    self.assertIn('native=1 unsupported=0 invalid=1 unrun=0', result.stdout)
                self.assertFalse(leftovers)

    def test_atomic_failure_preserves_existing_baseline(self):
        for mode in ('mkstemp', 'fdopen', 'write', 'flush', 'sync', 'close', 'rename'):
            with self.subTest(mode=mode):
                result, content, sentinel, leftovers = self.replay(mode)
                self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                self.assertEqual(content, sentinel)
                self.assertIn('baseline write failed', result.stdout)
                self.assertNotIn('baseline written:', result.stdout)
                self.assertFalse(leftovers)

    def test_noise_admission_mutant_is_detected(self):
        before = 'bool timing_ok = valid_timing && cv <= BENCH_CV_NOISE_PCT;'
        self.assertEqual(self.actual.count(before), 1)
        mutant = self.directory / 'noise-mutant'
        self.compile_fixture(self.actual.replace(before, 'bool timing_ok = valid_timing;'), mutant)
        result, content, sentinel, _ = self.replay('noisy', binary=mutant)
        self.assertEqual(result.returncode, 0)
        self.assertNotEqual(content, sentinel, 'mutant must violate publication assertion')

    def test_nonpositive_admission_mutant_is_detected(self):
        # Disable metric checks at both the round and aggregate boundaries; the
        # sentinel assertion must detect the original negative-publication bug.
        actual = self.actual.replace('bool timing_ok = valid_timing && cv <= BENCH_CV_NOISE_PCT;',
                                     'bool timing_ok = true;')
        mutant = self.directory / 'negative-mutant'
        self.compile_fixture(actual, mutant)
        result, content, sentinel, _ = self.replay('negative', binary=mutant)
        self.assertEqual(result.returncode, 0)
        self.assertNotEqual(content, sentinel)


if __name__ == '__main__':
    unittest.main(verbosity=2)
