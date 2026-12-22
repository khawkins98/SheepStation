#!/usr/bin/env python3
"""Compile production runtime seams and kill coordinate-observer mutations."""
from pathlib import Path
import subprocess,tempfile
ROOT=Path(__file__).resolve().parents[2]
TEST=(ROOT/'src/machine/tests/test_bootstack_resource_runtime.cpp').read_text()
RUNTIME=(ROOT/'src/ns_bootstack_resource_runtime.cpp').read_text()
def replace_once(text,old,new,name):
 if text.count(old)!=1: raise SystemExit(f'FAIL {name}: mutation anchor count={text.count(old)}')
 return text.replace(old,new)
def run(name,test,required,expect_marker=True):
 with tempfile.TemporaryDirectory(prefix='ns-bootstack-runtime-') as td:
  t=Path(td);(t/'test.cpp').write_text(test);(t/'runtime.cpp').write_text(RUNTIME);b=t/'test'
  c=subprocess.run(['clang++','-std=c++11','-Wall','-I'+str(ROOT/'src/include'),'-DMACHINE_PROFILE_STANDALONE_TEST','-o',str(b),str(t/'test.cpp'),str(t/'runtime.cpp')],capture_output=True,text=True, timeout=120)
  if c.returncode: raise SystemExit(f'FAIL {name}: compile\n{c.stderr}')
  x=subprocess.run([str(b),'1','positive'],capture_output=True,text=True, timeout=120)
  if x.returncode: raise SystemExit(f'FAIL {name}: guest sentinel exit={x.returncode}\n{x.stderr}')
  present=all(s in x.stderr for s in required)
  if present!=expect_marker: raise SystemExit(f'FAIL {name}: expected_marker={expect_marker}\n{x.stderr}')
run('baseline',TEST,['ea_join=SAME','backing=UNMEASURED','first_failure=BACKING_UNMEASURED'])
wrong_ea=replace_once(TEST,'0x07e11b66u, 0x00123400u, 4u, 6u',
                      '0x07e11b64u, 0x00123400u, 4u, 6u',
                      'delete-original-ea-capture')
run('delete-original-ea-capture',wrong_ea,['ea_join=SAME'],False)
# A byte match must never manufacture backing authority.
run('no-byte-authority',TEST,['backing=UNMEASURED','custody=INCOMPLETE'])
print('PASS bootstack-resource-runtime-mutations baseline=1 killed=1 authority_negative=1')
