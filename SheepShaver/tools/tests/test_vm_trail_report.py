"""Actual VM-trail serializer under deterministic competing stdio output."""
from pathlib import Path
import os
import json
import shutil
import signal
import subprocess
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
PPC = TOOLS.parent/'src/kpx_cpu/src/cpu/ppc'


class VmTrailReportTest(unittest.TestCase):
    def test_actual_serializer_and_lock_omission(self):
        cpu = (PPC/'ppc-cpu-observers.cpp').read_text()
        start = cpu.index('static void ns_vm_trail_report(')
        report = cpu[start:cpu.index('\nstatic void ns_vm_selector_census_summary', start)]
        template = (TOOLS/'tests/vm-trail-report-test.cpp').read_text()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for mutant in (False, True):
                actual = report
                if mutant:
                    actual = actual.replace('flockfile(stderr);', '').replace('funlockfile(stderr);', '')
                    self.assertNotEqual(actual, report)
                source = root/('omitted.cpp' if mutant else 'actual.cpp')
                source.write_text(template.replace('// ACTUAL_REPORT', actual))
                binary = source.with_suffix('')
                compile_result = subprocess.run([os.environ.get('CXX','c++'), '-std=c++11', '-Wall', '-Wextra',
                    '-Werror', '-pthread', '-I',str(PPC),str(source),'-o',str(binary)],capture_output=True,text=True, timeout=120)
                retained = os.environ.get('NS_TRAIL_TEST_RECEIPTS')
                if retained:
                    dest = Path(retained);dest.mkdir(parents=True,exist_ok=True)
                    shutil.copyfile(source,dest/source.name)
                    (dest/(source.stem+'-compile.json')).write_text(json.dumps(dict(returncode=compile_result.returncode,stdout=compile_result.stdout,stderr=compile_result.stderr),indent=2))
                self.assertEqual(compile_result.returncode,0,compile_result.stderr)
                if not mutant:
                    control = subprocess.run([str(binary),'controls','8'],capture_output=True,text=True,timeout=15)
                    self.assertEqual(control.returncode,0,control.stdout+control.stderr)
                for record in (' LANDING ', ' CALLER ', ' OCC[', ' DIFF '):
                    for cap in (0,8,4096):
                        result = subprocess.run([str(binary),record,str(cap)],capture_output=True,text=True,timeout=15)
                        if retained:
                            (dest/(source.stem+'-'+record.strip().replace('[','')+'-'+str(cap)+'.json')).write_text(json.dumps(dict(returncode=result.returncode,stdout=result.stdout,stderr=result.stderr),indent=2))
                        if mutant:
                            self.assertEqual(result.returncode,-signal.SIGABRT,result.stdout+result.stderr)
                            self.assertIn("output[marker-1]",result.stderr)
                        else:
                            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
                            self.assertIn('attempted=1 completed=1 lock_busy=1',result.stdout)


if __name__ == '__main__':
    unittest.main()
