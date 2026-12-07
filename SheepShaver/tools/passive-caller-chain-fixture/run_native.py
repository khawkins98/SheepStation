#!/usr/bin/env python3
"""Isolated HOST ONLY native transfer experiment; nonzero refusal is never a skip."""
import argparse
import copy
import difflib
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import platform
import shlex
import shutil
import subprocess
import sys
import time
import uuid
sys.dont_write_bytecode=True

ROOT=Path(__file__).resolve().parents[3]
HERE=Path(__file__).resolve().parent
JIT=Path('SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp')
CPU=Path('SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp')
EXEC=Path('SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp')
LEASE=Path('SheepShaver/tools/ns-measurement-lease.sh')
INC=['SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64','SheepShaver/src/kpx_cpu/src','SheepShaver/src/kpx_cpu','SheepShaver/src/include','SheepShaver/src/Unix','shared/include','shared/CrossPlatform']
def sha(p):return hashlib.sha256(Path(p).read_bytes()).hexdigest()
def save(p,obj):Path(p).write_text(json.dumps(obj,indent=2,sort_keys=True)+'\n')
def load_module(path,name):
    s=importlib.util.spec_from_file_location(name,path);m=importlib.util.module_from_spec(s);s.loader.exec_module(m);return m

def verify_inputs(identities,snap,compiler,compiler_hash):
    if any(sha(s)!=v['sha256'] or sha(snap/v['path'])!=v['sha256'] for s,v in identities.items()):raise ValueError('FATAL_HARNESS_IDENTITY source drift')
    if sha(compiler)!=compiler_hash:raise ValueError('FATAL_HARNESS_IDENTITY compiler drift')
def verify_binary(path,expected):
    if sha(path)!=expected:raise ValueError('FATAL_HARNESS_IDENTITY binary drift')

def extract(out):
    cpu=(ROOT/CPU).read_text();execute=(ROOT/EXEC).read_text();jit=(ROOT/JIT).read_text()
    start=cpu.index('struct GuestDataMmuCpuExecutionTls {');end=cpu.index('} // anonymous namespace',start)
    start2=cpu.index('bool guest_data_mmu_live_matches_registers(',end);end2=cpu.index('\n} // namespace internal',start2)
    (out/'production-scope.inc').write_text('namespace {\n'+cpu[start:end]+'}\nnamespace newsheep {namespace nkdr {namespace internal {\n'+cpu[start2:end2]+'}}}\n')
    start=cpu.index('extern "C" void ns_passive_caller_native_record',cpu.index('/* Passive branch hooks'));end=cpu.index('\n#endif',start)
    (out/'production-bridge.inc').write_text(cpu[start:end]+'\n')
    start=execute.index('// This adapter samples named initialized registers');end=execute.index('\n#endif\n\n/**\n *\tIllegal',start)
    adapter=execute[start:end]
    # Original Reader and record bytes; immortal recorder storage is replaced
    # solely by explicitly fixture-owned per-cell Core storage.
    reader=adapter[:adapter.index('static ns_passive_caller::Core &ns_passive_caller_core();')]
    record=adapter[adapter.index('extern \"C\" void ns_passive_caller_native_record'): ]
    (out/'production-adapter-full.inc').write_text(adapter+'\n')
    (out/'production-adapter.inc').write_text(reader+record+'\n')
    start=execute.index('static ns_native_transition::Core &ns_native_transition_core();');end=execute.index('\n#endif\n\nvoid powerpc_cpu::set_msr_architectural',start)
    (out/'production-transition.inc').write_text(execute[start:end]+'\n')
    start=execute.index('case powerpc_registers::SPR_SDR1: {',execute.index('void powerpc_cpu::execute_mtspr'));end=execute.index('caller_writer.notified(caller_notify);',start)+len('caller_writer.notified(caller_notify);')
    (out/'production-writer.inc').write_text(execute[start:end]+'\n')
    # Reuse the production full scratch/NZCV/FP preserving wrapper verbatim;
    # change only its name and callback address in this isolated copy.
    start=jit.index('static void emit_passive_native_call(');end=jit.index('\nstatic void emit_passive_native_complete',start)
    hook=jit[start:end].replace('emit_passive_native_call(', 'emit_chain_fixture_arrival_call(',1)
    hook=hook.replace('const uintptr_t callback=begin ? (uintptr_t)&ns_passive_caller_native_begin :\n        (uintptr_t)&ns_passive_caller_native_complete;', 'const uintptr_t callback=(uintptr_t)&ns_chain_fixture_arrive;')
    declaration='extern "C" void ns_chain_fixture_arrive(uint32_t,uint32_t);\n'
    transformed=jit[:end]+'\n'+declaration+hook+jit[end:]
    anchor='\temit_chrp_relocated_entry_observer(pc);'
    if transformed.count(anchor)!=1:raise ValueError('arrival anchor not unique')
    transformed=transformed.replace(anchor,anchor+'\n\t// ISOLATED FIXTURE: actual common post-poll/pre-body arrival.\n\temit_chain_fixture_arrival_call(pc,0,true);')
    (out/'instrumented-jit.cpp').write_text(transformed)
    (out/'emitter.patch').write_text(''.join(difflib.unified_diff(jit.splitlines(True),transformed.splitlines(True),fromfile=str(JIT),tofile='instrumented-jit.cpp')))

CELLS=('positive1','adversary1','positive2','adversary2')
E1,OUTER,E2,INNER,W=0xf0ff00,0xf10000,0xf10018,0xf104a8,0xf10604

def check_ledger(ledger,name,nonce,run,pid):
    def need(ok,why):
        if not ok:raise ValueError(why)
    identities=set()
    expected=[('ENTER_NATIVE',E1),('ARRIVAL',E1),('EDGE',E1),('ARRIVAL',OUTER),('EDGE',E2),('ARRIVAL',INNER),('EDGE',INNER),('ARRIVAL',W)]
    if name.startswith('adversary'):expected.append(('SYNTHETIC_TRANSFER_GAP',W))
    expected += [('FALLBACK_WRITER',W),('PRE_ASSIGN',W),('POST_ASSIGN',W),('PML_NOTIFY',W),('POST_NOTIFY',W),('DRAIN',W+4)]
    need([(r['kind'],r['pc']) for r in ledger]==expected,'REFUSED_COVERAGE independent execution order')
    for i,r in enumerate(ledger,1):
        need(r['ordinal']==i and r['nonce']==nonce and r['run']==run and r['cell']==name and r['pid']==pid,'FATAL_HARNESS_IDENTITY ledger binding')
        identities.add((r['scope'],r['cpu']))
        want=4 if r['pc']==E1 else 3 if r['pc'] in (OUTER,E2) else 2 if r['pc']==INNER else 1
        need(r['block_instance']==want,'REFUSED_COVERAGE wrong compiled block instance')
    edges=[r for r in ledger if r['kind']=='EDGE']
    need([(r['pc'],r['opcode'],r['target']) for r in edges]==[(E1,0x48000100,OUTER),(E2,0x48000490,INNER),(INNER,0x4800015c,W)],'REFUSED_COVERAGE compiled edge values')
    if name.startswith('adversary'):
        before=next(r for r in ledger if r['kind']=='ARRIVAL' and r['pc']==W)
        after=next(r for r in ledger if r['kind']=='PRE_ASSIGN')
        need(all(before[k]==after[k] for k in ('lr','sp','msr','scope','cpu','sdr1')),'REFUSED_COVERAGE injection failed restore')
    need(len(identities)==1,'REFUSED_COVERAGE actual scope/owner changed')
    return next(iter(identities))

def audit_native(out,receipt,commands):
    """Independent fixed execution oracle; never asks candidate core for order."""
    def need(ok,why):
        if not ok:raise ValueError(why)
    nonce,run=receipt['nonce'],receipt['run']
    process=json.loads((out/'process-identity.json').read_text())
    execution=[r for r in commands if r.get('name')=='execute']
    need(len(execution)==1,'FATAL_HARNESS_IDENTITY execution count')
    need(process['nonce']==nonce and process['run']==run and process['output']==str(out)
      and process['pid']==execution[0]['pid'] and process['executable']==str(out/'fixture'), 'FATAL_HARNESS_IDENTITY process binding')
    start=process['start_sec']*1_000_000_000+process['start_usec']*1000
    need(execution[0]['start_ns']-1_000_000_000<=start<=execution[0]['end_ns'], 'FATAL_HARNESS_IDENTITY process start')
    instances=[json.loads(x) for x in (out/'compiled-instances.jsonl').read_text().splitlines()]
    need([r['pc'] for r in instances]==[W,INNER,OUTER,E1], 'REFUSED_COVERAGE compiled instance selectors')
    for index,r in enumerate(instances,1):
        need(r['instance']==index and r['nonce']==nonce and r['run']==run and r['code']<=r['chain_code']<r['code']+r['size'],'FATAL_HARNESS_IDENTITY compiled instance')
        blob=out/('block-'+str(r['pc'])+'.bin')
        need(blob.stat().st_size==r['size'],'REFUSED_COVERAGE emitted code extent')
        r['emitted_sha256']=sha(blob)
    save(out/'compiled-instance-manifest.json',instances)
    old=load_module(out/'sources/SheepShaver/tools/passive-caller-observer/check_packet.py','old_check')
    projections=[];results=[];ledgers={}
    identities=set()
    for name in CELLS:
        ledger=[json.loads(x) for x in (out/name/'ledger.jsonl').read_text().splitlines()];ledgers[name]=ledger
        identities.add(check_ledger(ledger,name,nonce,run,process['pid']))
        packet=(out/name/'old-packet.jsonl').read_bytes();projections.append(packet)
        rows=[json.loads(x) for x in packet.splitlines()]
        structural=old.check(rows,nonce,W)
        try:old.check(rows,nonce,W,True)
        except ValueError:pass
        else:raise ValueError('old caller unexpectedly accepted')
        need(len(rows)==8,'REFUSED_COVERAGE old production packet count')
        results.append(dict(cell=name,old=structural,ledger_rows=len(ledger),invocation_id=run+':'+name))
    need(len(identities)==1,'REFUSED_COVERAGE actual scope/owner changed')
    need(all(v==projections[0] for v in projections),'old projections differ; no normalization permitted')
    control=[json.loads(x) for x in (out/'poll-refused-target/ledger.jsonl').read_text().splitlines()]
    need([(r['kind'],r['pc']) for r in control]==[('ENTER_NATIVE',E1),('ARRIVAL',E1),('EDGE',E1),('POLL_REFUSED_DRAIN',OUTER)],'REFUSED_COVERAGE native poll control')
    save(out/'independent-native-audit.json',dict(cells=results,old_projection_sha256=hashlib.sha256(projections[0]).hexdigest(),old_projection_byte_equal=True,
      genuine_scope=list(identities)[0],poll_refused_target=True,arrival='fixture-instrumented native',runtime='UNMEASURED',caller_ready=False))
    return ledgers

def audit_candidate(out,receipt,ledgers):
    checker=load_module(out/'sources/SheepShaver/tools/passive-caller-chain-fixture/check_chain.py','candidate_check')
    source=sha(out/'source-receipt-before.json')
    codes=[dict(instance=r['instance'],decode=1000+r['instance'],begin=r['pc'],end=r['end_pc']) for r in json.loads((out/'compiled-instance-manifest.json').read_text())]
    results=[];invocations=set()
    for index,name in enumerate(CELLS,1):
        meta=json.loads((out/name/'candidate-meta.json').read_text())
        rows=[json.loads(x) for x in (out/name/'candidate-events.jsonl').read_text().splitlines()]
        ledger=ledgers[name]
        helper=[r for r in ledger if r['kind']=='FALLBACK_WRITER']
        if len(helper)!=1 or (helper[0]['pc'],helper[0]['opcode'],helper[0]['block_instance'])!=(W,0x7d9903a6,1):raise ValueError('REFUSED_COVERAGE unqualified writer fallback')
        old=[json.loads(x) for x in (out/name/'old-packet.jsonl').read_text().splitlines()]
        raw_owner=old[1]
        owner=dict(cpu=int(raw_owner['cpu'],16),thread=int(raw_owner['thread'],16),scope=raw_owner['scope'],depth=raw_owner['depth'])
        if meta['owner']!=owner or meta['invocation']!=index or meta['codes']!=codes:raise ValueError('FATAL_HARNESS_IDENTITY candidate owner/invocation/codes')
        invocations.add(meta['invocation'])
        # Join raw candidate rows to actual executed ledger boundaries, without
        # asking either reducer whether the order was favorable.
        native=[r for r in ledger if r['kind'] in ('EDGE','ARRIVAL','SYNTHETIC_TRANSFER_GAP','PRE_ASSIGN','POST_ASSIGN','POST_NOTIFY') and not(r['kind']=='ARRIVAL' and r['pc']==E1)]
        if len(native)!=len(rows):raise ValueError('REFUSED_LOSS candidate/ledger length')
        epoch=0
        for r,e in zip(native,rows):
            kind={'SYNTHETIC_TRANSFER_GAP':'GAP','PRE_ASSIGN':'PRE'}.get(r['kind'],r['kind'])
            if kind=='GAP':epoch+=1
            op=r['opcode'] if kind=='EDGE' else helper[0]['opcode'] if kind in ('PRE','POST_ASSIGN','POST_NOTIFY') else 0
            want=dict(kind=kind,owner=owner,invocation=index,instance=r['block_instance'],decode=1000+r['block_instance'],epoch=epoch,pc=r['pc'],opcode=op,target=r['target'] if kind=='EDGE' else 0,taken=kind=='EDGE')
            if e!=want:raise ValueError('REFUSED_COVERAGE candidate execution join')
        expected=dict(nonce=receipt['nonce'],run=receipt['run'],cell=name,source_sha256=source,binary_sha256=receipt['binary_sha256'])
        packet=dict(schema='ns-host-chain-v1',provenance='synthetic-host-modeled-boundaries',**expected,owner=owner,invocation=index,codes=codes,events=rows,loss=0,normal_drain=True,modeled_boundaries=True,caller_ready=False,writer_helper='synthetic-extracted-sdr1-prefix-7d9903a6')
        answer=checker.check(packet,expected)
        want='REFUSED_TRANSFER_GAP' if name.startswith('adversary') else 'HOST_CHAIN_ONLY'
        if answer['verdict']!=want or meta['cpp_verdict']!=want:raise ValueError('FALSIFIED_FALSE_CHAIN' if name.startswith('adversary') else 'POSITIVE_ADEQUACY_FAILED')
        mutant=copy.deepcopy(packet);mutant['events']=[e for e in mutant['events'] if e['kind']!='GAP']
        for event in mutant['events']:event['epoch']=0
        mutant_result=checker.check(mutant,expected)
        if mutant_result['verdict']!='HOST_CHAIN_ONLY' or meta['gap_omission_mutant_verdict']!='HOST_CHAIN_ONLY':raise ValueError('gap-omission opposing control failed')
        controls={}
        for binding in checker.BINDINGS:
            bad=copy.deepcopy(packet);bad[binding]='0'*len(packet[binding]) if binding.endswith('sha256') or binding=='nonce' else 'foreign'
            try:checker.check(bad,expected)
            except ValueError as error:
                if not str(error).startswith('FATAL_HARNESS_IDENTITY'):raise
                controls['wrong-'+binding]='FATAL_HARNESS_IDENTITY'
            else:raise ValueError('identity mismatch accepted')
        for key,value,wanted in [('loss',1,'REFUSED_LOSS'),('normal_drain',False,'REFUSED_COVERAGE'),('modeled_boundaries',False,'REFUSED_COVERAGE')]:
            # Use continuous positive data so an earlier gap cannot mask the
            # missing coverage boundary under test.
            bad=copy.deepcopy(mutant);bad[key]=value
            result=checker.check(bad,expected)
            if result['verdict']!=wanted:raise ValueError('coverage/loss control accepted')
            controls[key]=wanted
        save(out/name/'candidate-packet.json',packet);save(out/name/'gap-omission-mutant.json',mutant)
        save(out/name/'candidate-controls.json',controls)
        results.append(dict(cell=name,invocation=index,cpp=meta['cpp_verdict'],python=answer['verdict'],gap_omission_mutant='HOST_CHAIN_ONLY',runtime='UNMEASURED',caller_ready=False))
    if len(invocations)!=4:raise ValueError('FATAL_HARNESS_IDENTITY reused invocation')
    control=json.loads((out/'poll-refused-target/candidate-meta.json').read_text())
    if control['cpp_verdict']!='REFUSED_COVERAGE':raise ValueError('native no-arrival control accepted')
    save(out/'experiment-result.json',dict(verdict='HOST_FALSIFICATION_CONTROL_PASS',cells=results,caller_ready=False,runtime='UNMEASURED',provenance='synthetic-host-modeled-boundaries',writer_helper='synthetic-extracted-sdr1-prefix-7d9903a6'))

def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--output',required=True,type=Path);p.add_argument('--api-contract',type=Path);a=p.parse_args();out=a.output.resolve()
    if out==ROOT or ROOT in out.parents:p.error('external output required')
    out.mkdir(parents=True,exist_ok=False)
    nonce=uuid.uuid4().hex;run=uuid.uuid4().hex
    save(out/'PREREGISTRATION.json',dict(nonce=nonce,run=run,owner='FIXTURE',deadline_seconds=30,
      measurement_admission='normal helper wait before compiler scans/build, bounded45 seconds; no override; nonzero refuses',
      order=['positive1','adversary1','positive2','adversary2'],expected=['HOST_CHAIN_ONLY','REFUSED_TRANSFER_GAP']*2,
      arrival='fixture-instrumented native post-poll/pre-body; normal ABI source00f0ff00 and direct-chain OUTER/INTERNAL/WRITER',
      dependencies='real registers/TLS/bridge/Reader/writer prefix; FIXTURE CPU owner/PML/fallback dispatch',
      gap='synthetic same-scope hidden transfer; actual exception/RFI UNMEASURED',runtime='UNMEASURED',caller_ready=False))
    if platform.system()!='Darwin' or platform.machine()!='arm64':
        save(out/'REFUSAL.json',dict(verdict='UNMEASURED',reason='Darwin arm64 native execution required'));return 3
    compiler=shutil.which('clang++')
    if not compiler:save(out/'REFUSAL.json',dict(verdict='UNMEASURED',reason='compiler unavailable'));return 3
    compiler=Path(compiler).resolve();compiler_hash=sha(compiler);python_path=Path(sys.executable).resolve();python_hash=sha(python_path)
    short=Path('/tmp')/('nschain-'+uuid.uuid4().hex[:12]);short.mkdir(mode=0o700)
    env={'PATH':os.defpath,'TMPDIR':str(short)};commands=[]
    def run_cmd(argv,name,timeout=120,expected_exit=0):
        args=list(map(str,argv));started=time.time_ns()
        with (out/(name+'.stdout')).open('wb') as stdout,(out/(name+'.stderr')).open('wb') as stderr:
            proc=subprocess.Popen(args,cwd=ROOT,env=env,stdout=stdout,stderr=stderr)
            row=dict(name=name,argv=args,pid=proc.pid,start_ns=started,output=str(out),stdout=str(stdout.name),stderr=str(stderr.name),deadline_seconds=timeout)
            commands.append(row);save(out/'commands.json',commands)
            try:code=proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:proc.kill();code=proc.wait();row['deadline_exceeded']=True
            row['exit']=code;row['end_ns']=time.time_ns();save(out/'commands.json',commands)
        if code!=expected_exit:raise RuntimeError(name+' exit '+str(code)+' expected '+str(expected_exit))
        return (out/(name+'.stdout')).read_text()
    # Hand-invoked compiler work must respect scored shared-host measurements.
    # Use the real helper with a finite bound; a held lease refuses this attempt
    # rather than silently compiling over another owner's timing window.
    lease_source_hash=sha(ROOT/LEASE)
    run_cmd(['/bin/bash',ROOT/LEASE,'wait','--who','passive-caller-chain-native','--max-wait','45'],'measurement-admission',55)
    if sha(ROOT/LEASE)!=lease_source_hash:raise ValueError('FATAL_HARNESS_IDENTITY measurement helper drift')
    run_cmd([compiler,'--version'],'toolchain',20)
    extract(out)
    (out/'fixture-identity.h').write_text('#define FIXTURE_NONCE "'+nonce+'"\n#define FIXTURE_RUN "'+run+'"\n')
    flags=[compiler,'-std=c++17','-O2','-g','-Wno-unused-function']
    includes=['-I'+str(ROOT/i) for i in INC]+['-I'+str(out)]
    src=[out/'instrumented-jit.cpp',HERE/'native_fixture.cpp',ROOT/'SheepShaver/src/machine/edp_redirect.cpp',ROOT/'SheepShaver/rom-harness/dispatch-model-aarch64.S']
    # Only the selected macOS SDK's exact metadata file may supplement the
    # existing source/generated/API input domains. Retain and verify it like
    # every other explicit input; do not broaden accepted dependency roots.
    sdk=Path(run_cmd(['/usr/bin/xcrun','--sdk','macosx','--show-sdk-path'],'selected-sdk',30).strip()).resolve()
    sdk_settings=(sdk/'SDKSettings.json').resolve()
    deps={ROOT/JIT,ROOT/CPU,ROOT/EXEC,ROOT/LEASE,HERE/'run_native.py',HERE/'test_native_chain.py',ROOT/'SheepShaver/tools/passive-caller-observer/check_packet.py',HERE/'check_chain.py',HERE/'README.md',*src,*out.glob('*.inc'),out/'emitter.patch',out/'PREREGISTRATION.json'}
    if a.api_contract:deps.add(a.api_contract.resolve())
    for i,s in enumerate(src):
        extra=['-DHAVE_CONFIG_H','-DPPC_JIT_STANDALONE_HARNESS'] if i==0 else ['-DHAVE_CONFIG_H'] if i==1 else []
        raw=run_cmd(flags+includes+extra+['-MM',s],f'dependencies-{i}',30)
        for word in shlex.split(raw.replace('\\\n',' ').split(':',1)[1]):deps.add(Path(word).resolve())
    snap=out/'sources';snap.mkdir();identities={}
    for s in sorted(deps):
        if ROOT in s.parents:rel=s.relative_to(ROOT)
        elif out in s.parents:rel=Path('_generated')/s.relative_to(out)
        elif a.api_contract and s==a.api_contract.resolve():rel=Path('_external/API-CONTRACT.md')
        elif s==sdk_settings and s.is_file():rel=Path('_sdk/SDKSettings.json')
        else:raise ValueError('unexpected non-system dependency '+str(s))
        dest=snap/rel;dest.parent.mkdir(parents=True,exist_ok=True);shutil.copyfile(s,dest);identities[str(s)]=dict(path=str(rel),sha256=sha(s))
    if identities[str(ROOT/LEASE)]['sha256']!=lease_source_hash:raise ValueError('FATAL_HARNESS_IDENTITY measurement helper drift')
    save(out/'source-receipt-before.json',dict(measurement_lease_helper_sha256=lease_source_hash,measurement_admission_command_index=0,nonce=nonce,run=run,compiler=str(compiler),compiler_sha256=compiler_hash,python=str(python_path),python_sha256=python_hash,inputs=identities,short_tmp=str(short)))
    def verify():
        verify_inputs(identities,snap,compiler,compiler_hash)
        if sha(python_path)!=python_hash:raise ValueError('FATAL_HARNESS_IDENTITY Python drift')
    verify()
    inc=['-I'+str(snap/i) for i in INC]+['-I'+str(snap/'_generated')]
    for i,s in enumerate(src):
        rel=identities[str(s)]['path'];extra=['-DHAVE_CONFIG_H','-DPPC_JIT_STANDALONE_HARNESS'] if i==0 else ['-DHAVE_CONFIG_H'] if i==1 else []
        run_cmd(flags+inc+extra+['-c',snap/rel,'-o',out/f'{i}.o'],f'compile-{i}')
    run_cmd([compiler,*[out/f'{i}.o' for i in range(4)],'-o',out/'fixture'],'link')
    binary=sha(out/'fixture');verify();save(out/'binary-receipt-before.json',dict(nonce=nonce,run=run,sha256=binary))
    run_cmd([out/'fixture',out,nonce],'execute',30)
    verify()
    verify_binary(out/'fixture',binary)
    receipt=dict(nonce=nonce,run=run,binary_sha256=binary,owner='FIXTURE',runtime='UNMEASURED',caller_ready=False,source_closure=True,commands=commands)
    save(out/'native-receipt.json',receipt)
    ledgers=audit_native(out,receipt,commands)
    audit_candidate(out,receipt,ledgers)
    expected=dict(nonce=nonce,run=run,cell='positive1',source_sha256=sha(out/'source-receipt-before.json'),binary_sha256=binary)
    checker_args=[python_path,out/'sources/SheepShaver/tools/passive-caller-chain-fixture/check_chain.py',out/'positive1/candidate-packet.json']
    for key,value in expected.items():checker_args += ['--'+key.replace('_','-'),value]
    run_cmd(checker_args+['--require-caller'],'runtime-caller-refusal',30,3)
    wrong_nonce=('0' if nonce[0]!='0' else '1')+nonce[1:]
    run_cmd([out/'fixture',out,wrong_nonce],'compiled-nonce-refusal',30,4)
    verify()
    verify_binary(out/'fixture',binary)
    save(out/'closure-after.json',dict(source_equal=True,compiler_equal=True,binary_equal=True,binary_sha256=binary,compiled_nonce_refusal_exit=4))
    print(json.dumps(dict(verdict='HOST_FALSIFICATION_CONTROL_PASS',output=str(out),runtime='UNMEASURED',caller_ready=False)));return 0
if __name__=='__main__':
    try:raise SystemExit(main())
    except Exception as e:print(str(e),file=sys.stderr);raise SystemExit(2)
