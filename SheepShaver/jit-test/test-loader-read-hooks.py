#!/usr/bin/env python3
"""Host-only actual native callback/barrier control; no ROM/guest boot.

The explicit private test program executes arithmetic around the production
emitter and real callback with an unqualified synthetic context. A test-only
wrapper then clobbers ABI-volatile GPR/SIMD/NZCV state. This checks native cache
neutrality, never authentic production lane admission or I/O completion.
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import argparse

p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--output',type=Path)
a=p.parse_args()
root=Path(__file__).resolve().parents[1]
binary=root/'src/Unix/SheepShaver'
out=a.output or Path(tempfile.mkdtemp(prefix='loader-read-native-'))
out.mkdir(parents=True,exist_ok=True)
hexwords='38630001 7063ffff fc201090 38830002 fc600850'
results=[]
for engine in ('legacy','canonical'):
 registers=None
 for gate in ('unset','0','typo','2','1'):
  cell=out/engine/gate;cell.mkdir(parents=True)
  prefs=cell/'prefs';prefs.write_text('screen win/640/480\nramsize 16777216\nnosound true\n'+('machine newworld\n' if engine=='canonical' else ''))
  env={k:os.environ[k] for k in ('PATH','TMPDIR','LANG') if k in os.environ}
  values=[0x1010101*i for i in range(32)];values[24]=0x500667a8;values[27]=0x6008;values[29]=0x680d0010
  env.update(HOME=str(cell),SDL_VIDEODRIVER='dummy',NS_TEST_HEX=hexwords,
   NS_TEST_JIT='1',NS_USE_JIT='1',NS_TEST_DUMP='1',NS_TEST_LOADER_READ_NATIVE='1',
   NS_TEST_INIT=' '.join(f'{v:08x}' for v in values))
  if engine=='canonical':
   env.pop('NS_TEST_INIT')
   env['NS_TEST_HEX']+=' 18000001'
   env.update(NS_MACHINE='newworld',NS_GUEST_INSTRUCTION_MMU='1',NS_GUEST_INSTRUCTION_A64='1',
    NS_GUEST_INSTRUCTION_A64_TRACE='1',NS_TEST_INSTRUCTION_MMU='authority-dispatch',
    NS_TEST_INSTRUCTION_MMU_OUT=str(cell/'authority.json'))
  if gate!='unset':env['NS_LOADER_READ_OBSERVE']=gate
  argv=[str(binary),'--config',str(prefs)]
  (cell/'recipe.json').write_text(json.dumps(dict(argv=argv,env=env),indent=2))
  timed_out=False
  with (cell/'log').open('w') as f:
   try:
    proc=subprocess.run(argv,cwd=binary.parent,env=env,stdout=f,stderr=subprocess.STDOUT,timeout=30)
    exit_status=proc.returncode
   except subprocess.TimeoutExpired:
    # subprocess.run kills/reaps only this exact child; retain the refusal.
    timed_out=True;exit_status=None
  lines=(cell/'log').read_text().splitlines()
  dump=[x for x in lines if x.startswith('REGDUMP:')]
  hooks=[x for x in lines if x.startswith('[LOADER-READ-NATIVE-FIXTURE]')]
  if registers is None:registers=dump
  passed=exit_status==0 and not timed_out and bool(dump) and dump==registers and len(hooks)==((2 if engine=='canonical' else 1) if gate=='1' else 0)
  if engine=='legacy':passed=passed and any('reached_sentinel=1' in x and 'native blocks executed=0 ' not in x for x in lines)
  if engine=='canonical':
   raw=(cell/'authority.json').read_text() if (cell/'authority.json').exists() else ''
   passed=passed and 'scope_entered=1' in raw and 'route_authorized=1' in raw and 'pc=10012134' in raw and 'handler_count=00000000' in raw
   passed=passed and any('[GUEST-IJIT] pc=10012120 status=Complete n=3' in x for x in lines)
  passed=passed and not any('REJECT' in x or 'FATAL' in x for x in lines)
  passed=passed and bool(dump) and 'FPR1=4004000000000000' in dump[0] and 'FPR3=c004000000000000' in dump[0]
  policy=[x for x in lines if x.startswith(('[JIT-RETRY-TAIL] requested=','[JIT-RETRY-SC] requested='))]
  expected_policy='effective=0 observer_refused=1' if gate=='1' else 'effective=1 observer_refused=0'
  passed=passed and len(policy)==2 and all(expected_policy in x for x in policy)
  if gate=='1':passed=passed and any(f'unsupported={2 if engine=="canonical" else 1}' in x and 'issued=0' in x for x in lines if '[LOADER-READ] SUMMARY' in x)
  results.append(dict(engine=engine,gate=gate,exit=exit_status,timed_out=timed_out,passed=passed,hooks=hooks,retry_policy=policy))
receipt=dict(scope='HOST-ONLY native dirty GPR/CR in both compilers; dirty FP cache legacy only; architectural FP/VR sentinels both; canonical dirty FP cache/chaining and runtime I/O UNMEASURED',
 binary_sha256=hashlib.sha256(binary.read_bytes()).hexdigest(),results=results)
(out/'results.json').write_text(json.dumps(receipt,indent=2)+'\n')
print(f'loader-read-native: {"PASS" if all(x["passed"] for x in results) else "FAIL"}; artifacts={out}')
raise SystemExit(0 if all(x['passed'] for x in results) else 1)
