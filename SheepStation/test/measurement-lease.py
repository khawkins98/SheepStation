#!/usr/bin/env python3
"""Private lease admission fixtures; fake child tools never compile or boot.

Run by pnpm check/product-smoke. Real helper semantics are exercised, with a
WAITING witness before asserting absence, so slow child startup cannot pass.
"""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time
import unittest

APP = Path(__file__).resolve().parents[1]
LAUNCHER = APP / 'tools/measurement-command.sh'
SCRIPTS = json.loads((APP / 'package.json').read_text())['scripts']


class Admission(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='siliconsheep-lease-')
        self.root = Path(self.tmp.name)
        (self.root / 'bin').mkdir()
        (self.root / 'boot').mkdir()
        self.marker = self.root / 'child.json'
        self.env = dict(os.environ, NS_BOOT_LOCK_ROOT=str(self.root / 'boot'),
                        NS_MEASUREMENT_LEASE=str(self.root / 'matrix'),
                        NS_MEASUREMENT_RECEIPTS=str(self.root / 'receipts'),
                        NS_MEASUREMENT_WAIT='60', NS_MEASUREMENT_POLL='1',
                        NS_GATES_IGNORE_MEASUREMENT='0',
                        CHILD_MARKER=str(self.marker), CHILD_ENV='space and $literal',
                        PATH=str(self.root / 'bin') + os.pathsep + os.environ['PATH'])
        # A child-start record proves the actual exec boundary, arguments and env.
        for name in ('cargo', 'tauri', 'pnpm', 'vite', 'tsc'):
            stub = self.root / 'bin' / name
            stub.write_text('''#!/usr/bin/env python3
import json, os, sys
from pathlib import Path
Path(os.environ['CHILD_MARKER']).write_text(json.dumps(dict(
    argv=sys.argv[1:], cwd=os.getcwd(), env=os.environ['CHILD_ENV'],
    ui=os.environ.get('VITE_SILICONSHEEP_UI_TEST'))))
sys.exit(int(os.environ.get('CHILD_EXIT', '0')))
''')
            stub.chmod(0o755)
        self.processes = []
        self.logs = []

    def tearDown(self):
        for process in self.processes:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=30)
        for log in self.logs:
            log.close()
        self.tmp.cleanup()

    def lease(self, source='matrix', **values):
        path = self.root / ('boot/owner' if source == 'boot' else 'matrix')
        data = dict(measurement='1', pid=str(os.getpid()), purpose='private fixture')
        data.update(values)
        path.write_text(''.join(f'{k}={v}\n' for k, v in data.items()))
        return path

    def start(self, command, env=None):
        path = self.root / f'output-{len(self.logs)}'
        log = path.open('w')
        self.logs.append(log)
        process = subprocess.Popen(command, cwd=APP, env=env or self.env,
                                   stdout=log, stderr=subprocess.STDOUT)
        self.processes.append(process)
        return process, path

    def waiting(self, process, log):
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            if 'is WAITING' in log.read_text():
                self.assertIsNone(process.poll(), log.read_text())
                self.assertFalse(self.marker.exists(), log.read_text())
                return
            self.assertIsNone(process.poll(), log.read_text())
            time.sleep(0.02)
        self.fail('no in-band WAITING witness: ' + log.read_text())

    def routes(self):
        # Evaluate the repository's actual package commands, rather than copies.
        for key in ('dev', 'build', 'test', 'typecheck', 'vite:dev', 'vite:build'):
            yield key, ['bash', '-c', SCRIPTS[key]]
        yield 'ui-test direct', [str(APP / 'test/webview/build-ui-test.sh'), '--bundles', 'app']

    def test_live_lease_blocks_then_release_starts_every_route(self):
        for source in ('boot', 'matrix'):
            for name, command in self.routes():
                with self.subTest(source=source, route=name):
                    self.marker.unlink(missing_ok=True)
                    lease = self.lease(source)
                    process, log = self.start(command)
                    self.waiting(process, log)
                    lease.unlink()
                    self.assertEqual(process.wait(timeout=30), 0, log.read_text())
                    self.assertTrue(self.marker.exists())
                    self.assertIn('measurement lease released', log.read_text())

    def test_timeout_never_starts_child(self):
        self.lease()
        env = dict(self.env, NS_MEASUREMENT_WAIT='0')
        for name, command in self.routes():
            with self.subTest(route=name):
                process, log = self.start(command, env)
                self.assertEqual(process.wait(timeout=30), 3, log.read_text())
                # The diagnostic reports elapsed whole-second clock samples;
                # a zero wait can cross a second while checking the lease.
                # Its contract is refusal with the live lease, exit 3 and no child.
                self.assertRegex(log.read_text(), r'gave up after [0-9]+s; the measurement lease is still held:')
                self.assertFalse(self.marker.exists())

    def test_clear_dead_missing_pid_and_nonmeasurement_admit(self):
        dead = subprocess.Popen(['true'])
        dead.wait()
        for values in (None, dict(pid=str(dead.pid)), dict(pid=''),
                       dict(pid='malformed'), dict(measurement='0')):
            with self.subTest(values=values):
                self.marker.unlink(missing_ok=True)
                (self.root / 'matrix').unlink(missing_ok=True)
                if values is not None:
                    self.lease(**values)
                process, log = self.start([str(LAUNCHER), 'cargo', 'test'])
                self.assertEqual(process.wait(timeout=30), 0, log.read_text())
                self.assertTrue(self.marker.exists())
                self.assertNotIn('is WAITING', log.read_text())
                self.assertFalse((self.root / 'receipts').exists())

    def test_both_sources_must_release(self):
        boot = self.lease('boot')
        matrix = self.lease()
        process, log = self.start([str(LAUNCHER), 'cargo'])
        self.waiting(process, log)
        boot.unlink()
        # The second lease still blocks admission, even though the first is gone.
        time.sleep(1.2)
        self.assertIsNone(process.poll())
        self.assertFalse(self.marker.exists())
        matrix.unlink()
        self.assertEqual(process.wait(timeout=30), 0, log.read_text())
        self.assertTrue(self.marker.exists())

    def test_arguments_environment_cwd_and_exit_status_survive(self):
        process, log = self.start([str(LAUNCHER), 'cargo', 'test', 'space arg', '$literal', ''],
                                  dict(self.env, CHILD_EXIT='17'))
        self.assertEqual(process.wait(timeout=30), 17, log.read_text())
        child = json.loads(self.marker.read_text())
        self.assertEqual(child['argv'], ['test', 'space arg', '$literal', ''])
        self.assertEqual(child['cwd'], str(APP))
        self.assertEqual(child['env'], 'space and $literal')

    def test_ui_build_forwards_flags_and_env_without_schema_drift(self):
        schemas = APP / 'src-tauri/gen/schemas'
        before = {p: p.read_bytes() for p in schemas.glob('*.json')}
        process, log = self.start([str(APP / 'test/webview/build-ui-test.sh'), '--bundles', 'app'],
                                  dict(self.env, CHILD_EXIT='19'))
        self.assertEqual(process.wait(timeout=30), 19, log.read_text())
        child = json.loads(self.marker.read_text())
        self.assertEqual(child['argv'], ['exec', 'tauri', 'build', '--config',
                         'src-tauri/tauri.ui-test.conf.json', '--features', 'ui-test',
                         '--bundles', 'app'])
        self.assertEqual(child['ui'], '1')
        self.assertEqual(before, {p: p.read_bytes() for p in schemas.glob('*.json')})

    def test_private_override_keeps_existing_receipt_semantics(self):
        self.lease()
        process, log = self.start([str(LAUNCHER), 'cargo', 'test'],
                                  dict(self.env, NS_GATES_IGNORE_MEASUREMENT='1'))
        self.assertEqual(process.wait(timeout=30), 0, log.read_text())
        self.assertTrue(self.marker.exists())
        self.assertIn('NS_GATES_IGNORE_MEASUREMENT=1', log.read_text())
        receipt = (self.root / 'receipts').read_text()
        self.assertIn('who=SheepStation cargo test', receipt)
        self.assertIn('source=' + str(self.root / 'matrix'), receipt)

    def test_private_storage_and_aggregate_wiring(self):
        # Private-media preflight stays ahead of admission; never create or write
        # proprietary/shared assets just to exercise this assets-free fixture.
        script = (APP / 'test/private-storage.sh').read_text()
        self.assertIn('exec "$app_root/tools/measurement-command.sh" cargo test '
                      'private_media_ -- --ignored --test-threads=1', script)
        self.assertLess(script.index('for required in'), script.index('exec '))
        self.assertEqual(SCRIPTS['test:private-storage'], './test/private-storage.sh')
        self.assertTrue(SCRIPTS['check'].startswith('pnpm test:measurement-lease && '))
        self.assertEqual(SCRIPTS['build:ui-test'], './test/webview/build-ui-test.sh')
        self.assertEqual(SCRIPTS['build:ui-test:app'], './test/webview/build-ui-test.sh --bundles app')


if __name__ == '__main__':
    unittest.main(verbosity=2)
