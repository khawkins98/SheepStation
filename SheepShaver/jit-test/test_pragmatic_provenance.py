#!/usr/bin/env python3
"""Focused controls; run with the pinned Unicorn venv, no emulator or media."""
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest

DRIVER = Path(__file__).with_name('pragmatic-differential.py').resolve()
CHILD = '''import json, runpy, sys
from unittest.mock import patch
m = runpy.run_path(sys.argv[1])
mode = sys.argv[2]
if mode == 'identity':
    print(json.dumps(m['oracle_identity'](), sort_keys=True))
else:
    import ctypes
    import unicorn
    from unicorn.unicorn_py3 import unicorn as binding
    if mode == 'hash':
        context = patch.dict(m['oracle_identity'].__globals__, sha=lambda p: '0'*64)
    elif mode == 'core':
        context = patch.object(unicorn, 'uc_version', return_value=(2, 1, 0))
    elif mode == 'package':
        context = patch.object(unicorn, '__version__', 'unknown')
    elif mode == 'unknown-loader':
        context = patch.object(binding, 'uclib', object())
    elif mode == 'unresolved-symbol':
        context = patch.object(binding.uclib, 'uc_version', ctypes.c_void_p())
    elif mode == 'path-disagreement':
        context = patch.object(binding.uclib, '_name', sys.argv[1])
    elif mode == 'unresolved-name':
        context = patch.object(binding.uclib, '_name', '/nonexistent/pragmatic-libunicorn')
    elif mode == 'unsupported-platform':
        context = patch.object(sys, 'platform', 'unsupported')
    with context:
        try:
            m['oracle_identity']()
        except RuntimeError as exc:
            assert str(exc).startswith('REFUSE'), str(exc)
            print(str(exc))
        else:
            raise AssertionError('identity corruption survived')
'''


class ProvenanceControls(unittest.TestCase):
    def child(self, mode='identity', **environment):
        env = dict(os.environ)
        env.pop('LIBUNICORN_PATH', None)
        env.pop('UNICORN_LIB_PATH', None)
        env.update(environment)
        argv = [sys.executable, '-c', CHILD, str(DRIVER), mode]
        result = subprocess.run(argv, env=env, capture_output=True, text=True, timeout=30)
        evidence = os.environ.get('PRAGMATIC_PROVENANCE_TEST_OUTPUT')
        if evidence:
            path = Path(evidence)
            path.mkdir(parents=True, exist_ok=True)
            (path / (self._testMethodName + '.json')).write_text(json.dumps(dict(
                argv=argv, loader_environment={key: env.get(key) for key in
                ('LIBUNICORN_PATH', 'UNICORN_LIB_PATH')}, returncode=result.returncode,
                stdout=result.stdout, stderr=result.stderr), indent=2) + '\n')
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.strip()

    def test_default_loaded_identity(self):
        identity = json.loads(self.child())
        self.assertTrue(Path(identity['oracle_library']).is_absolute())
        self.assertEqual(identity['oracle_sha256'], hashlib.sha256(
            Path(identity['oracle_library']).read_bytes()).hexdigest())
        self.assertIsNone(identity['oracle_LIBUNICORN_PATH'])

    def test_actual_override_path(self):
        baseline = json.loads(self.child())
        # Only copy bytes already admitted by the pinned identity check. No
        # synthetic or untrusted library is ever handed to the dynamic loader.
        with tempfile.TemporaryDirectory(prefix='pragmatic-trusted-oracle-') as directory:
            source = Path(baseline['oracle_library'])
            target = Path(directory) / source.name
            shutil.copyfile(source, target)
            self.assertEqual(hashlib.sha256(target.read_bytes()).hexdigest(), baseline['oracle_sha256'])
            selected = json.loads(self.child(LIBUNICORN_PATH=directory))
            self.assertEqual(selected['oracle_library'], str(target.resolve()))
            self.assertNotEqual(selected['oracle_library'], baseline['oracle_library'])
            self.assertEqual(selected['oracle_sha256'], baseline['oracle_sha256'])
            self.assertEqual(selected['oracle_LIBUNICORN_PATH'], directory)

    def test_wrong_environment_spelling_is_not_override(self):
        selected = json.loads(self.child(UNICORN_LIB_PATH='/nonexistent/ignored-spelling'))
        self.assertIsNone(selected['oracle_LIBUNICORN_PATH'])

    def test_unknown_loader_refused(self):
        self.assertIn('unsupported oracle loader', self.child('unknown-loader'))

    def test_unresolved_symbol_refused(self):
        self.assertIn('unresolved loaded oracle image', self.child('unresolved-symbol'))

    def test_unresolved_selected_path_refused(self):
        self.assertIn('unresolved oracle loader identity', self.child('unresolved-name'))

    def test_selected_path_disagreement_refused(self):
        self.assertIn('CDLL/image path disagreement', self.child('path-disagreement'))

    def test_unsupported_platform_refused(self):
        self.assertIn('unsupported oracle loader', self.child('unsupported-platform'))

    def test_hash_refused(self):
        self.assertIn('hash/core identity', self.child('hash'))

    def test_core_refused(self):
        self.assertIn('hash/core identity', self.child('core'))

    def test_package_refused(self):
        self.assertIn('unsupported oracle package', self.child('package'))


if __name__ == '__main__':
    unittest.main()
