"""Host-only checker controls. Compile outputs must be explicitly external."""
import copy
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile
import shutil
import unittest

ROOT = Path(__file__).resolve().parents[3]
SPEC = importlib.util.spec_from_file_location('passive_check', Path(__file__).resolve().parents[1] / 'passive-caller-observer' / 'check_packet.py')
CHECK = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(CHECK)

class PassiveCallerCheckerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.binary = os.environ.get('NS_PASSIVE_CALLER_FIXTURE_BINARY')
        if not cls.binary:
            compiler = shutil.which(os.environ.get('CXX', 'c++'))
            if not compiler:
                raise RuntimeError('UNMEASURED: no C++ compiler')
            artifacts = Path(tempfile.mkdtemp(prefix='passive-caller-', dir=os.environ.get('NS_PASSIVE_CALLER_ARTIFACT_ROOT')))
            cls.binary = str(artifacts / 'fixture')
            command = [compiler, '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pthread', '-I', str(ROOT / 'SheepShaver/src/include'), str(ROOT / 'SheepShaver/src/machine/tests/test_ns_passive_caller_observer.cpp'), '-o', cls.binary]
            result = subprocess.run(command, capture_output=True, text=True, timeout=120)
            (artifacts / 'compile.json').write_text(json.dumps({'argv': command, 'exit': result.returncode, 'stdout': result.stdout, 'stderr': result.stderr}, indent=2) + '\n')
            if result.returncode:
                raise RuntimeError('fixture compile failed: ' + result.stderr)
        cls.artifacts = Path(tempfile.mkdtemp(prefix='passive-adapter-', dir=os.environ.get('NS_PASSIVE_CALLER_ARTIFACT_ROOT')))
        adapter_spec = importlib.util.spec_from_file_location('adapter_fixture', Path(__file__).resolve().parents[1] / 'passive-caller-observer' / 'adapter_fixture.py')
        adapter = importlib.util.module_from_spec(adapter_spec)
        adapter_spec.loader.exec_module(adapter)
        cpp = cls.artifacts / 'adapter.cpp'
        cpp.write_text(adapter.source((ROOT / 'SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp').read_text()))
        cls.adapter_binary = cls.artifacts / 'adapter'
        command = [shutil.which(os.environ.get('CXX', 'c++')), '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pthread', '-I', str(ROOT / 'SheepShaver/src/include'), str(cpp), '-o', str(cls.adapter_binary)]
        result = subprocess.run(command, capture_output=True, text=True, timeout=120)
        (cls.artifacts / 'compile.json').write_text(json.dumps({'argv': command, 'exit': result.returncode, 'stdout': result.stdout, 'stderr': result.stderr}, indent=2) + '\n')
        if result.returncode:
            raise RuntimeError('production adapter compile failed: ' + result.stderr)
        cls.rows = [json.loads(line) for line in subprocess.check_output([cls.binary, 'packet'], text=True, timeout=30).splitlines()]

    def check(self, rows, **kw):
        return CHECK.check(rows, 'host_fixture_20261016', 0xf10604, **kw)

    def test_compiled_production_seam(self):
        self.assertEqual(self.check(self.rows)['verdict'], 'HOST_STRUCTURE_ONLY')
        subprocess.run([self.binary], check=True, timeout=30)

    def test_missing_wrong_fields_refuse(self):
        changes = [('opcode', 0x60000000), ('pc', 0xf10608), ('lr', 9), ('scope', 8), ('cpu', '2'), ('thread', 'foreign'), ('depth', 2), ('source', 0), ('available', False)]
        for field, value in changes:
            with self.subTest(field=field):
                rows = copy.deepcopy(self.rows)
                next(r for r in rows if r['kind'] == 'POST_ASSIGN')[field] = value
                with self.assertRaises(ValueError):
                    self.check(rows)

    def test_notification_refuses(self):
        for field in ('notified', 'pml_available', 'pml_equal'):
            rows = copy.deepcopy(self.rows)
            next(r for r in rows if r['kind'] == 'POST_NOTIFY')[field] = False
            with self.assertRaises(ValueError):
                self.check(rows)
        with self.assertRaises(ValueError):
            self.check([r for r in self.rows if r['kind'] != 'POST_NOTIFY'])

    def test_nonce_order_drop_and_caller_refuse(self):
        for mutate in (lambda r: r[2].update(nonce='wrong'), lambda r: r[2].update(ordinal=7), lambda r: r[-1].update(dropped=1), lambda r: r[-1].update(reason='ring-overflow'), lambda r: r[-1].update(io_failed=True), lambda r: r[0].update(caller_ready=True)):
            rows = copy.deepcopy(self.rows)
            mutate(rows)
            with self.assertRaises(ValueError):
                self.check(rows)
        with self.assertRaises(ValueError):
            self.check(self.rows, require_caller=True)

    def test_branch_decision_target_link_and_provenance(self):
        for field, value in [('taken', False), ('target', 0xf10004), ('lr', 1), ('opcode', 0), ('opcode_provenance', 'fetched-word')]:
            rows = copy.deepcopy(self.rows)
            branch = rows[2]
            branch[field] = value
            with self.subTest(field=field), self.assertRaises(ValueError):
                self.check(rows)
        rows = copy.deepcopy(self.rows)
        rows[2]['opcode'] = 0x4e800021  # bclrl targets the OLD LR, before LK.
        rows[2]['lr_before'] = rows[2]['target']
        self.assertEqual(self.check(rows)['verdict'], 'HOST_STRUCTURE_ONLY')
        rows[2]['lr_before'] += 4
        with self.assertRaises(ValueError):
            self.check(rows)
        rows = copy.deepcopy(self.rows)
        rows[1].update(lane='native-a64', opcode_provenance='compiled-word', execution_pc_valid=False, pc=0)
        self.assertEqual(self.check(rows)['verdict'], 'HOST_STRUCTURE_ONLY')
        rows[1]['lane'] = 'architectural-helper'
        rows[1]['opcode_provenance'] = 'already-fetched-helper-word'
        with self.assertRaises(ValueError):
            self.check(rows)

    def test_actual_production_adapter_writer_reader_native_export(self):
        for mode in range(7):
            result = subprocess.run([str(self.adapter_binary), str(mode)], capture_output=True, text=True, check=True, timeout=30)
            (self.artifacts / f'mode-{mode}.jsonl').write_text(result.stderr)
            rows = [json.loads(line) for line in result.stderr.splitlines()]
            if mode == 0:
                self.assertEqual(self.check(rows)['verdict'], 'HOST_STRUCTURE_ONLY')
                self.assertEqual(rows[-2]['lane'], 'native-a64')
                pre = next(r for r in rows if r['kind'] == 'PRE_ASSIGN')
                assigned = next(r for r in rows if r['kind'] == 'POST_ASSIGN')
                notified = next(r for r in rows if r['kind'] == 'POST_NOTIFY')
                self.assertEqual(pre['sdr1'], 0)
                self.assertEqual(assigned['sdr1'], pre['gpr'][12])
                self.assertFalse(assigned['pml_equal'])
                self.assertTrue(notified['pml_equal'])
                self.assertGreater(notified['pml_generation'], assigned['pml_generation'])
            elif mode == 5:
                self.assertEqual(rows, [])
            else:
                if mode == 6:
                    # There is deliberately no later native event in this mode:
                    # only the production Reader's final serial check can catch
                    # reentry inside the last POST_NOTIFY snapshot.
                    self.assertNotIn('POST_NOTIFY', [r['kind'] for r in rows])
                    self.assertEqual(rows[-1]['reason'], 'cpu-state-unavailable')
                with self.assertRaises(ValueError):
                    self.check(rows)

    def test_compiled_writer_wiring_mutants_refuse(self):
        source = (self.artifacts / 'adapter.cpp').read_text()
        mutations = {
            'pre-assignment-sampled-late': ('        NsPassiveCallerContext caller_context=', '        regs().sdr1 = s;\n        NsPassiveCallerContext caller_context='),
            'post-before-assignment': ('regs().sdr1 = s;\n#ifdef NS_PASSIVE_CALLER_OBSERVER_H\n        caller_writer.assigned();', 'caller_writer.assigned();\n        regs().sdr1 = s;\n#ifdef NS_PASSIVE_CALLER_OBSERVER_H'),
            'omitted-notify': ('if (caller_notify) pml_live_notify_sdr1(s);', 'if (caller_notify) { /* mutation: notification omitted */ }'),
            'omitted-notify-boundary': ('caller_writer.notified(caller_notify);', '/* mutation: boundary omitted */'),
        }
        for name, (before, after) in mutations.items():
            self.assertIn(before, source)
            directory = self.artifacts / name
            directory.mkdir()
            cpp, binary = directory / 'fixture.cpp', directory / 'fixture'
            cpp.write_text(source.replace(before, after, 1))
            command = [shutil.which(os.environ.get('CXX', 'c++')), '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pthread', '-I', str(ROOT / 'SheepShaver/src/include'), str(cpp), '-o', str(binary)]
            result = subprocess.run(command, capture_output=True, text=True, timeout=120)
            (directory / 'compile.json').write_text(json.dumps({'argv': command, 'exit': result.returncode, 'stdout': result.stdout, 'stderr': result.stderr}, indent=2) + '\n')
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([str(binary), '0'], capture_output=True, text=True, check=True, timeout=30)
            (directory / 'packet.jsonl').write_text(result.stderr)
            rows = [json.loads(line) for line in result.stderr.splitlines()]
            if name == 'pre-assignment-sampled-late':
                self.assertNotEqual(next(r for r in rows if r['kind'] == 'PRE_ASSIGN')['sdr1'], 0)
            else:
                with self.assertRaises(ValueError):
                    self.check(rows)

    def test_v1_is_insufficient(self):
        # The real v1 packet is additionally replayed explicitly by the report;
        # this unit exercises schema refusal without depending on private media.
        with self.assertRaises(ValueError):
            self.check([{'schema': 'ns-native-transition-v1', 'nonce': 'host_fixture_20261016'}])

if __name__ == '__main__':
    unittest.main()
