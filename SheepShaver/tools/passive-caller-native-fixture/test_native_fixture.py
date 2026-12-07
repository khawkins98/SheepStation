"""Real emitted native controls and artifact-admission refusal; zero guests."""
import json
import os
import platform
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[2]

class NativeFixtureTest(unittest.TestCase):
    @unittest.skipUnless(platform.system()=="Darwin" and platform.machine()=="arm64", "UNMEASURED: native execution requires Darwin arm64")
    def test_real_emitted_controls(self):
        # ppc-jit.cpp includes sysdeps.h -> config.h, which only ./configure writes. An
        # unconfigured checkout (the `tools` gate tier never builds) is a missing prerequisite,
        # not a compiler/runtime failure: report it as unmeasured instead of FAIL. This does not
        # check that config.h matches this source tree.
        if not (ROOT/'SheepShaver/src/Unix/config.h').is_file():
            self.skipTest("UNMEASURED: SheepShaver/src/Unix/config.h missing; this fixture compiles ppc-jit.cpp, which needs a configured checkout (README 'Build')")
        parent=Path(tempfile.mkdtemp(prefix='passive-native-tests-'))
        output=parent/'run'
        result=subprocess.run([sys.executable,str(HERE/'run.py'),'--output',str(output)],capture_output=True,text=True,timeout=180)
        self.assertEqual(result.returncode,0,result.stdout+result.stderr)
        receipt=json.loads((output/'receipt.json').read_text())
        self.assertEqual(receipt['outcome'],'PASS')
        self.assertEqual(receipt['owner'],'FIXTURE')
        rows=[json.loads(x) for x in (output/'execute.stdout').read_text().splitlines()]
        cells={x.get('cell') for x in rows}
        for name in ('BC-PCplus4-taken','BCLR-PCplus4-taken','FP-dirty-continue-reuse-reflush',
                     'chain-direct','chain-backpatched','arena-bclr-standard-exit',
                     'SYNTHETIC-compiler-forward-taken','SYNTHETIC-compiler-forward-untaken',
                     'SYNTHETIC-forward-range-rewind','arena-bclr-exactly-once',
                     'scope-loss-explicit-invalid'):
            self.assertIn(name,cells)
        reused=subprocess.run([sys.executable,str(HERE/'run.py'),'--output',str(output)],capture_output=True,text=True,timeout=10)
        self.assertNotEqual(reused.returncode,0)
        print('NATIVE-FIXTURE-ARTIFACTS='+str(output),flush=True)

    def test_checkout_output_refused(self):
        result=subprocess.run([sys.executable,str(HERE/'run.py'),'--output',str(ROOT/'forbidden-native-output')],capture_output=True,text=True,timeout=10)
        self.assertNotEqual(result.returncode,0)
        self.assertIn('external to checkout',result.stderr)
        self.assertFalse((ROOT/'forbidden-native-output').exists())

if __name__=='__main__':unittest.main()
