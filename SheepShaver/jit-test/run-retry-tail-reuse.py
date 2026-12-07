#!/usr/bin/env python3
"""Bounded four-leader native lifecycle and interpreter differential, no boot."""
import argparse, hashlib, json, os, re, subprocess, tempfile
from pathlib import Path
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary',type=Path,required=True)
p.add_argument('--output',type=Path)
p.add_argument('--sc-policy',choices=('0','1'),help='Optional exact SC reuse and incoming policy for combined native qualification')
p.add_argument('--native-sysreg',choices=('0','1'),default='1',help='NS_JIT_NATIVE_SYSREG for every run: 1 (default) = native SPRG, 2 leaders; 0 = bridged SPRG, the original 4 leaders (#2927)')
a=p.parse_args();root=Path(__file__).resolve().parents[2];b=a.binary.resolve()
o=a.output or Path(tempfile.mkdtemp(prefix='retry-tail-reuse-'));o.mkdir(parents=True,exist_ok=True)
prefs=o/'private.prefs';prefs.write_text('ramsize 16777216\n')
base=dict(NS_TEST_HEX='60000000',NS_TEST_DUMP='1',NS_TEST_JIT='1',NS_TEST_JIT_RETRY_TAIL_REUSE='1',NS_MACHINE='newworld',NS_EXC_ENTRY='0x00f1c000,0x00f1c000,0x00f1c000',NS_EXC_BARE='1',NS_NW_DEC_PUBLISHED='0',NS_M18_NK_SUPERVISOR='0')
base['NS_JIT_NATIVE_SYSREG']=a.native_sysreg
# #2927: native SPRG moves merge 00f15928..00f1593c into one 6-word block, so the
# certificate table has 2 leaders; with the kill switch it keeps the original 4.
if a.sc_policy is not None:
    base.update(NS_JIT_RETRY_SC_REUSE=a.sc_policy,NS_JIT_RETRY_SC_INCOMING_DISPATCH=a.sc_policy)
clean={k:v for k,v in os.environ.items() if not k.startswith('NS_')};cases=[]
def run(name,extra,effective):
    leaders=4 if a.native_sysreg=='0' else 2
    env={**base,**extra};q=subprocess.run([str(b),'--config',str(prefs)],env={**clean,**env},capture_output=True,text=True,timeout=90)
    text=q.stdout+q.stderr;(o/(name+'.log')).write_text(text);(o/(name+'.env.json')).write_text(json.dumps(env,indent=2)+'\n')
    assert q.returncode==0,(name,q.returncode)
    assert '[JIT-RETRY-TAIL-SELFTEST] PASS\n' in text,(name,text[-1500:])
    assert len(re.findall(r'full-state=PASS',text))==2*leaders,name
    assert len(re.findall(r'lifecycle=PASS',text))==leaders,name
    assert '[JIT-RETRY-TAIL-OUTSIDE] PASS native-chain restored changed-target' in text,name
    assert len(re.findall(r'\[JIT-RETRY-TAIL-CALLER-ICOUNT\].*PASS',text))==leaders,name
    if effective:
        m=re.search(r'\[JIT-RETRY-TAIL\] captures=(\d+) dormant=(\d+) reused=(\d+) refused=(\d+)',text)
        assert m and int(m[3])==(10002 if extra.get('NS_JIT_PHASE_LEDGER')=='1' else 10000)*leaders,(name,'actual-reuse')
        assert text.count('caller=PASS')==leaders,name
        # #2927: the table must match the compiled shapes; a stale table shows as shape_miss.
        sm=re.search(r'\[JIT-RETRY-TAIL\] captures=\d+ dormant=\d+ reused=\d+ refused=\d+ shape_miss=(\d+)',text)
        # (the fixture prints one deliberate SHAPE-MISS line and then resets the count)
        assert sm and int(sm[1])==0 and text.count('SHAPE-MISS')==1,(name,'shape-miss')
        assert 'shape-miss=PASS' in text,(name,'shape-miss-fixture')
    else:
        assert 'effective=1' not in '\n'.join(l for l in text.splitlines() if l.startswith('[JIT-RETRY-TAIL]')) and 'reused=' not in '\n'.join(l for l in text.splitlines() if l.startswith('[JIT-RETRY-TAIL] captures=')),name
    if extra.get('NS_JIT_INVALIDATION_SHADOW_AUDIT')=='1':assert '[JIT-INVALIDATION-SHADOW] summary=PASS' in text,name
    cases.append(dict(name=name,status='PASS',effective=effective))
    return '\n'.join(l for l in text.splitlines() if l.startswith('REGDUMP'))
for mode in ('0','2'):
    for count in ('0','1'):
        common=dict(NS_JIT_INVALIDATION_INDEXED=mode,NS_ICOUNT_EXACT=count)
        if mode=='2':common['NS_JIT_INVALIDATION_SHADOW_AUDIT']='1'
        # Exact instruction count is independently asserted per actual native body.
        c=run(f'm{mode}-i{count}-off',{**common,'NS_JIT_RETRY_TAIL_REUSE':'0'},False)
        t=run(f'm{mode}-i{count}-on',{**common,'NS_JIT_RETRY_TAIL_REUSE':'1'},True)
        d=run(f'm{mode}-i{count}-default',common,True)
        assert len({re.sub(r' ICOUNT=\d+','',x) for x in (c,t,d)})==1,('fullREGDUMP',mode,count)
for spelling in ('','true','01',' 1','1 '):
    run('literal-'+str(spelling),{} if spelling is None else {'NS_JIT_RETRY_TAIL_REUSE':spelling},False)
for key in ('NS_JIT_PROFILE','NS_JIT_NATIVE_MAP','NS_JIT_FATAL_MAP','NS_JIT_TARGET_WORDS','NS_JIT_POINTER_CHASE_ONCE'):
    value=str(o/key) if key in ('NS_JIT_PROFILE','NS_JIT_NATIVE_MAP') else '1'
    extra={'NS_JIT_RETRY_TAIL_REUSE':'1',key:value}
    if key=='NS_JIT_TARGET_WORDS':extra['NS_JIT_TARGET_WORDS_FOLLOW']='8'
    run('refusal-'+key,extra,False)
    del extra['NS_JIT_RETRY_TAIL_REUSE']
    run('default-refusal-'+key,extra,False)
for arm in ('0','1'):
    run('ledger-'+arm,{'NS_JIT_RETRY_TAIL_REUSE':arm,'NS_JIT_PHASE_LEDGER':'1'},arm=='1')
    text=(o/('ledger-'+arm+'.log')).read_text()
    assert '[JIT-RETRY-TAIL-PHASE-SELFTEST] PASS ' in text
    phase=json.loads(re.search(r'\[JIT-RETRY-TAIL-PHASE\] (.+)',text)[1])
    assert phase['qualified'] and phase['epoch']==2 and phase['reuseEnabled']==(arm=='1')
    rpc=json.loads(re.search(r'\[JIT-RETRY-TAIL-PHASE-RPC\] (.+)',text)[1])
    assert rpc['state']=='frozen' and rpc['epoch']==2 and rpc['retryTail']==phase
    for row in phase['leaders']:
        assert (row['constructors'],row['revived'],row['refused'])==((1,1,1) if arm=='1' else (2,0,0))
(o/'result.json').write_text(json.dumps(dict(status='PASS',cases=cases,binary=str(b),sha256=hashlib.sha256(b.read_bytes()).hexdigest(),source=subprocess.check_output(['git','-C',str(root),'rev-parse','HEAD'],text=True, timeout=60).strip(),source_dirty=bool(subprocess.check_output(['git','-C',str(root),'status','--porcelain'],text=True, timeout=60).strip()),guest='UNRUN',speed='UNMEASURED'),indent=2)+'\n')
print('RETRY-TAIL PASS',len(cases),'native processes; no guest/speed claim')
