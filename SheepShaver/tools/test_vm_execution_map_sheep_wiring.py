"""Execute the actual bounded Sheep map binding with clocks/RAM/exit sinks supplied."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp'

class SheepExecutionMapWiring(unittest.TestCase):
    def run_binding(self, mutation=None):
        source = SOURCE.read_text()
        begin = source.index('/* #1416 SHEEP EXECUTION MAP BEGIN')
        end = source.index('/* #1416 SHEEP EXECUTION MAP END */', begin)
        body = source[begin:end]
        if mutation:
            old, new = mutation
            self.assertEqual(body.count(old), 1)
            body = body.replace(old, new)
        prelude = (ROOT / 'tools/vm-execution-map-sheep-test.cpp').read_text()
        with tempfile.TemporaryDirectory() as tmp:
            cpp, exe = Path(tmp) / 'test.cpp', Path(tmp) / 'test'
            cpp.write_text(prelude.replace('/* ACTUAL_BINDING */', body))
            built = subprocess.run(['c++', '-std=c++11', '-pthread', '-I', str(ROOT / 'src/kpx_cpu/src/cpu/ppc'),
                                    str(cpp), '-o', str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(built.returncode, 0, built.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=5)
            if mutation:
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn('Assertion', result.stderr)
            else:
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn('sheep-execution-map-wiring: PASS', result.stdout)

    def test_actual_binding(self):
        self.run_binding()

    def test_claim_breaking_mutations(self):
        for mutation in [
            (' && ns_m18_natmem_emu_base && ns_boot3_tx_ram(pc-8,16)', ' && ns_boot3_tx_ram(pc-8,16)'),
            (' && ns_boot3_tx_ram(pc-8,16)', ''),
            ('s_vm_exec.countdown[lane]=4096;', 's_vm_exec.countdown[lane]=1;'),
            ('s_vm_exec.pending=candidate && ns_cont_anchor(e);', 's_vm_exec.pending=candidate;'),
            ('s_vm_exec.pending=0;++s_vm_exec.abandoned;', '++s_vm_exec.abandoned;'),
            ('ns_exec_witness(&s_vm_exec.map,lane);', 'if(!ns_cont_collecting(&s_vm_cont))return; ns_exec_witness(&s_vm_exec.map,lane);'),
            ('const NsSheepExecData *d=&s_vm_exec_snapshot.value;', 'const NsSheepExecData *d=&s_vm_exec;'),
        ]:
            with self.subTest(mutation=mutation[0]):
                self.run_binding(mutation)

if __name__ == '__main__':
    unittest.main()
