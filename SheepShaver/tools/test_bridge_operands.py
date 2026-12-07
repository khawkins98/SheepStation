"""Execute actual #1444 capture, classifier, walker and pre-guard seam."""
from pathlib import Path
import os
import hashlib
import json
import signal
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[1]
PPC = ROOT / 'src/kpx_cpu/src/cpu/ppc'


def function(source, name):
    start = source.index('static ', source.rfind('\n', 0, source.index(name)) + 1)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


class BridgeOperandsTest(unittest.TestCase):
    def compile_run(self, binding=False, mutation=None, nonapple=False):
        expected = {
            'omit_seam': 's_bridge_operand.n==1',
            'inside_depth_guard': 's_bridge_operand.n==1',
            'endpoint_only': 'NS_UI_CROSSING',
            'omit_code': 'field[6].data.status==NS_UI_OK',
            'mix_code_domain': 'field[6].data.bytes[0]==0xfe',
            'omit_pte_recheck': 'c.pte_changed && !c.metadata_ok',
            'mix_master_domain': '0xbb',
            'omit_walk_report': '[BRIDGE-OPERAND] WALK',
            'omit_pte_report': '[BRIDGE-OPERAND] PTE',
            'omit_context_report': '[BRIDGE-OPERAND] CONTEXT',
        }
        edits = {
            'omit_code': ('bridge_operand_capture.h', 'o.field[6]=ns_operand_read(r,d,code_ea,2,true);', '(void)code_ea;'),
            'mix_code_domain': ('bridge_operand_capture.h', 'o.field[6]=ns_operand_read(r,d,code_ea,2,true);', 'o.field[6]=ns_operand_read(r,1,code_ea,2,true);'),
            'endpoint_only': ('bridge_operand_capture.h', 'for(unsigned i=1;i<n;++i)', 'for(unsigned i=n-1;i<n;++i)'),
            'omit_pte_recheck': ('bridge_operand_capture.h', 'if(p.again!=p.value)', 'if(false)'),
            'mix_master_domain': ('bridge_operand_capture.h', 'o.field[4]=ns_operand_read(r,d,mp,64);', 'o.field[4]=ns_operand_read(r,1,mp,64);'),
            'omit_walk_report': ('bridge_operand_binding.h', '[BRIDGE-OPERAND] WALK', '[OMITTED] WALK'),
            'omit_pte_report': ('bridge_operand_binding.h', '[BRIDGE-OPERAND] PTE', '[OMITTED] PTE'),
            'omit_context_report': ('bridge_operand_binding.h', '[BRIDGE-OPERAND] CONTEXT', '[OMITTED] CONTEXT'),
        }
        input_paths = [PPC / name for name in ('bridge_operand_capture.h', 'bridge_operand_binding.h',
                       'ppc-cpu.cpp', 'selection_auth.h', 'ui_auth.h',
                       'vm_caller_continuation.h')]
        input_paths += [ROOT / name for name in ('src/machine/paged_mmu.cpp', 'src/machine/paged_mmu_live.cpp',
                        'src/include/paged_mmu_live.h', 'src/include/paged_mmu.h', 'src/include/vm_shadow_map.h',
                        'tools/bridge-operand-test.cpp', 'tools/bridge-operand-binding-test.cpp')]
        input_paths.append(Path(__file__))
        input_hashes = {str(path): hashlib.sha256(path.read_bytes()).hexdigest() for path in input_paths}
        source = (ROOT / 'tools' / ('bridge-operand-binding-test.cpp' if binding else 'bridge-operand-test.cpp')).read_text()
        if binding:
            selection = (PPC / 'selection_auth.h').read_text()
            deps = selection[selection.index('struct NsSelectionRegs'):selection.index('struct NsSelectionCell')]
            for name in ('ns_source_earlier_pin', 'ns_source_target_pin'):
                start = selection.index('static const uint8_t ' + name)
                deps += selection[start:selection.index(';', start) + 1] + '\n'
            for name in ('ns_source_rom_window', 'ns_source_second_return', 'ns_selection_regs'):
                deps += function(selection, name) + '\n'
            source = source.replace('/* EXTRACTED_SELECTION_DEPENDENCIES */', deps)
            cpu = (PPC / 'ppc-cpu.cpp').read_text()
            start = cpu.index('if(s_bridge_operand_state==1)ns_bridge_operand_before(')
            end = cpu.index('/* NS_M18_COLDINIT_KDP_TRACE', start)
            seam = cpu[start:end]
            if mutation == 'omit_seam':
                seam = seam[seam.index('\n') + 1:]
            if mutation == 'inside_depth_guard':
                seam = 'if(execute_depth>1)' + seam
            source = source.replace('/* ACTUAL_PRE_GUARD_SEAM */', seam)
            # #1451: the seam now calls the depth-1 admit chain; splice the ACTUAL chain (counters,
            # histogram, gate, page probe, resolver, admit) so the fixture tests real code, not a stub.
            chain_start = cpu.index('static int s_interp_emulop_depth1_state')
            chain_end = cpu.index('\n}\n', cpu.index('static inline bool ns_m18_interp_emulop_admit')) + 3
            source = source.replace('/* EXTRACTED_DEPTH1_ADMIT_CHAIN */', cpu[chain_start:chain_end])
        with tempfile.TemporaryDirectory(prefix='ns1444-') as temp:
            directory = Path(temp)
            cpp, binary = directory / 'test.cpp', directory / 'test'
            cpp.write_text(source)
            for name in ('bridge_operand_capture.h', 'bridge_operand_binding.h'):
                content = (PPC / name).read_text()
                if mutation in edits and edits[mutation][0] == name:
                    _, old, new = edits[mutation]
                    self.assertEqual(content.count(old), 1, mutation)
                    content = content.replace(old, new)
                (directory / name).write_text(content)
            cmd = [os.environ.get('CXX', 'c++'), '-std=c++17', '-Wall', '-Wextra', '-Werror']
            if nonapple:
                cmd.append('-DNS_BRIDGE_TEST_FORCE_NONAPPLE=1')
            cmd += ['-I', str(directory), '-I', str(ROOT / 'src/include'), '-I', str(PPC), str(cpp),
                    str(ROOT / 'src/machine/paged_mmu.cpp'), str(ROOT / 'src/machine/paged_mmu_live.cpp'), '-o', str(binary)]
            compiled = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            label = mutation or ('binding-nonapple-baseline' if binding and nonapple
                                 else 'binding-baseline' if binding else 'helper-baseline')
            retained = os.environ.get('NS_BRIDGE_TEST_ARTIFACTS')
            record = {'compile_returncode': compiled.returncode, 'argv': cmd,
                      'source_sha256': hashlib.sha256(source.encode()).hexdigest(),
                      'inputs': input_hashes,
                      'inputs_after_compile': {str(path): hashlib.sha256(path.read_bytes()).hexdigest() for path in input_paths}}
            if retained:
                dest = Path(retained); dest.mkdir(parents=True, exist_ok=True)
                (dest / (label + '.compile.log')).write_text(compiled.stdout + compiled.stderr)
                (dest / (label + '.cpp')).write_text(source)
                record['copied_headers'] = {}
                for name in ('bridge_operand_capture.h', 'bridge_operand_binding.h'):
                    data = (directory / name).read_bytes()
                    (dest / (label + '.' + name)).write_bytes(data)
                    record['copied_headers'][name] = hashlib.sha256(data).hexdigest()
                (dest / (label + '.json')).write_text(json.dumps(record, indent=2))
            self.assertEqual(record['inputs'], record['inputs_after_compile'], 'source changed while compiling')
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
            if retained:
                record.update(returncode=run.returncode, expected_assertion=expected.get(mutation))
                (dest / (label + '.runtime.log')).write_text(run.stdout + run.stderr)
                (dest / (label + '.json')).write_text(json.dumps(record, indent=2))
            if mutation:
                self.assertEqual(run.returncode, -signal.SIGABRT, run.stdout + run.stderr)
                self.assertIn(expected[mutation], run.stderr)
            else:
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            return run

    def test_actual_reader_and_walker(self):
        self.compile_run()

    def test_actual_pre_guard_binding(self):
        run = self.compile_run(binding=True)
        # The fixture's non-Apple Mach ABI double makes this a portable exercise
        # of the production helper's mapped/unreadable handling.  Its synthetic
        # low address is NOT in the ROM image, so the receipt must not mislabel
        # arbitrary non-ROM memory as RAM.
        self.assertIn('origin=NOT-ROM', run.stderr)
        self.assertIn('kernel copy refused; opcode unknown, not dereferenced', run.stderr)

    def test_actual_nonapple_refusal(self):
        # This is deliberately separate from the Mach test-double binding: it
        # compiles the production helper's real non-Apple #else and proves it
        # refuses without resolving the gate or calling the bridge.
        run = self.compile_run(binding=True, nonapple=True)
        self.assertIn('[BRIDGE-OPERAND] TEST-NONAPPLE-BRANCH', run.stderr)
        self.assertIn('Gate is UNRESOLVED', run.stderr)

    def test_helper_mutations(self):
        for mutation in ('endpoint_only', 'omit_pte_recheck', 'mix_master_domain', 'omit_code', 'mix_code_domain'):
            with self.subTest(mutation=mutation):
                self.compile_run(mutation=mutation)

    def test_report_mutations(self):
        for mutation in ('omit_walk_report', 'omit_pte_report', 'omit_context_report'):
            with self.subTest(mutation=mutation):
                self.compile_run(binding=True, mutation=mutation)

    def test_pre_guard_mutations(self):
        for mutation in ('omit_seam', 'inside_depth_guard'):
            with self.subTest(mutation=mutation):
                self.compile_run(binding=True, mutation=mutation)

if __name__ == '__main__':
    unittest.main()
