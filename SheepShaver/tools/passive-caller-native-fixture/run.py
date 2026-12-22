#!/usr/bin/env python3
"""Execute production A64 branch emitters with explicit host-only fixture owners."""
import argparse
import hashlib
import json
import os
import platform
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import struct
import uuid

ROOT=Path(__file__).resolve().parents[3]
HERE=Path(__file__).resolve().parent
JIT_SRCS=[
    Path('SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp'),
    Path('SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit-alu.cpp'),
    Path('SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit-branches.cpp'),
    Path('SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit-canonical.cpp'),
    Path('SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit-fp-vec.cpp'),
    Path('SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit-mem.cpp'),
    Path('SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit-ra.cpp'),
]
JIT=JIT_SRCS[0]
CPU=Path('SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp')
INC=['SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64','SheepShaver/src/kpx_cpu/src','SheepShaver/src/kpx_cpu','SheepShaver/src/include','SheepShaver/src/Unix','SheepShaver/src/CrossPlatform']

def sha(p): return hashlib.sha256(p.read_bytes()).hexdigest()

def normalize_helper(code,helper):
    """Relocate only MOVZ/MOVK sequences decoding to the named C helper."""
    words=list(struct.unpack('<'+'I'*(len(code)//4),code));relocations=[]
    for i,w in enumerate(words):
        if w&0xff80001f!=0xd2800010:continue
        value=((w>>5)&0xffff)<<(((w>>21)&3)*16);indices=[i]
        for j in range(i+1,min(i+4,len(words))):
            if words[j]&0xff80001f!=0xf2800010:break
            shift=((words[j]>>21)&3)*16
            value=(value&~(0xffff<<shift))|(((words[j]>>5)&0xffff)<<shift);indices.append(j)
        if value==helper:
            for j in indices:words[j]&=~(0xffff<<5)
            relocations.append([j*4 for j in indices])
    return struct.pack('<'+'I'*len(words),*words),relocations

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--output',type=Path,required=True)
    p.add_argument('--baseline-source',type=Path)
    a=p.parse_args();out=a.output.resolve()
    if out==ROOT or ROOT in out.parents: p.error('output must be external to checkout')
    if platform.system()!='Darwin' or platform.machine()!='arm64':
        p.error('UNMEASURED: native execution requires Darwin arm64')
    out.mkdir(parents=True,exist_ok=False);(out/'tmp').mkdir()
    env={'PATH':os.defpath,'TMPDIR':str(out/'tmp')}
    compiler=Path(shutil.which('clang++') or '/missing-clang++')
    compiler_sha=sha(compiler)
    nonce=uuid.uuid4().hex
    (out/'PREREGISTRATION.json').write_text(json.dumps(dict(nonce=nonce,owner='FIXTURE',
        runtime='UNMEASURED',required=['15 whole-block branch cells','direct and deferred chain',
        'arena bclr standard exit','synthetic actual forward emitter','arena bclr exactly-once completion','scope-loss refusal',
        'wrong-taken-at-PCplus4 Core refusal','gate-off no events/on architecture equality',
        'callback NZCV and SIMD caller-clobber preservation'],baseline_requested=bool(a.baseline_source)),indent=2)+'\n')
    commands=[]
    def run(argv,name,timeout=120):
        args=[str(v) for v in argv]
        r=subprocess.run(args,cwd=ROOT,env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=timeout)
        (out/(name+'.stdout')).write_bytes(r.stdout);(out/(name+'.stderr')).write_bytes(r.stderr)
        commands.append(dict(argv=args,exit=r.returncode))
        (out/'commands.json').write_text(json.dumps(commands,indent=2)+'\n')
        if r.returncode: raise RuntimeError(name+' exit '+str(r.returncode)+'; see '+str(out/(name+'.stderr')))
        return r.stdout
    run([compiler,'--version'],'toolchain',20)
    before_cpu=sha(ROOT/CPU)
    text=(ROOT/CPU).read_text()
    start=text.index('extern "C" void ns_passive_caller_native_record',text.index('/* Passive branch hooks'))
    end=text.index('\n#endif',start)
    bridge=text[start:end]+'\n';(out/'production-bridge.inc').write_text(bridge)
    scope_start=text.index('struct GuestDataMmuCpuExecutionTls {')
    scope_end=text.index('} // anonymous namespace',scope_start)
    match_start=text.index('bool guest_data_mmu_live_matches_registers(',scope_end)
    match_end=text.index('bool guest_data_mmu_live_capture_cpu_snapshot(',match_start)
    scope='namespace {\n'+text[scope_start:scope_end]+'}\nnamespace newsheep { namespace nkdr { namespace internal {\n'+text[match_start:match_end]+'}}}\n'
    (out/'production-scope.inc').write_text(scope)

    flags=[compiler,'-std=c++17','-O2','-g','-Wno-unused-function']
    includes=['-I'+str(ROOT/i) for i in INC]+['-I'+str(out)]
    src=[*JIT_SRCS,HERE.relative_to(ROOT)/'fixture.cpp',Path('SheepShaver/src/machine/edp_redirect.cpp'),Path('SheepShaver/rom-harness/dispatch-model-aarch64.S')]
    # Clang 27 includes selected-SDK metadata in -MM output. Authenticate that
    # ONE file through xcrun under the same clean environment, retain its hash,
    # and still refuse every other dependency outside the checkout.
    sdk=Path(run(['/usr/bin/xcrun','--sdk','macosx','--show-sdk-path'],'selected-sdk',30).decode().strip()).resolve()
    sdk_settings=(sdk/'SDKSettings.json').resolve()
    sdk_metadata={}
    deps=set(src)|{CPU,HERE.relative_to(ROOT)/'run.py'}
    # Let the compiler enumerate the transitive non-system include graph rather
    # than claiming a hand-maintained direct-header list is full provenance.
    for i,s in enumerate(src[:-1]):
        extra=['-DHAVE_CONFIG_H','-DPPC_JIT_STANDALONE_HARNESS'] if s in JIT_SRCS or s.name=='fixture.cpp' else ['-DHAVE_CONFIG_H']
        raw=run(flags+includes+extra+['-MM',ROOT/s],f'dependencies-{i}',30).decode()
        for word in shlex.split(raw.replace('\\\n',' ').split(':',1)[1]):
            path=Path(word).resolve()
            if path in (out/'production-bridge.inc',out/'production-scope.inc'):continue
            if path==sdk_settings and path.is_file():
                sdk_metadata[str(path)]=sha(path)
                continue
            if ROOT not in path.parents:raise RuntimeError('unexpected non-system dependency '+str(path))
            deps.add(path.relative_to(ROOT))
    identities={str(s):sha(ROOT/s) for s in sorted(deps)}
    if identities[str(CPU)]!=before_cpu:raise RuntimeError('CPU bridge source changed during extraction')
    snap=out/'sources';snap.mkdir()
    for s in deps:
        dest=snap/s;dest.parent.mkdir(parents=True,exist_ok=True);shutil.copyfile(ROOT/s,dest)
    if sdk_metadata:
        (snap/'_sdk').mkdir()
        shutil.copyfile(sdk_settings,snap/'_sdk/SDKSettings.json')
    receipt=dict(sdk_metadata_sha256=sdk_metadata,nonce=nonce,owner='FIXTURE',runtime='UNMEASURED',compiler=str(compiler),compiler_sha256=compiler_sha,
        source_sha256=identities,bridge_sha256=sha(out/'production-bridge.inc'),scope_sha256=sha(out/'production-scope.inc'),prereg_sha256=sha(out/'PREREGISTRATION.json'))
    (out/'source-receipt-before.json').write_text(json.dumps(receipt,indent=2)+'\n')
    includes=['-I'+str(snap/i) for i in INC]+['-I'+str(out)]
    for i,s in enumerate(src):
        extra=['-DHAVE_CONFIG_H','-DPPC_JIT_STANDALONE_HARNESS'] if s in JIT_SRCS else ['-DHAVE_CONFIG_H'] if s.name=='fixture.cpp' else []
        run(flags+includes+extra+['-c',snap/s,'-o',out/f'{i}.o'],f'compile-{i}')
    objects=[out/f'{i}.o' for i in range(len(src))]
    run([compiler,*objects,'-o',out/'fixture'],'link')
    binary_sha=sha(out/'fixture');(out/'binary-receipt-before.json').write_text(json.dumps(dict(nonce=nonce,sha256=binary_sha))+'\n')
    run([out/'fixture',out,nonce],'execute',30)
    rows=[json.loads(x) for x in (out/'execute.stdout').read_text().splitlines()]
    if rows[0]!=dict(schema=1,owner='FIXTURE',nonce=nonce,runtime='UNMEASURED'):raise RuntimeError('wrong execution nonce')
    if rows[-1]!=dict(end=True,verdict='PASS',runtime='UNMEASURED',owner='FIXTURE'):raise RuntimeError('missing final execution witness')
    if not all(x.get('owner')=='FIXTURE' for x in rows):raise RuntimeError('missing fixture labels')
    if a.baseline_source:
        baseline=a.baseline_source.resolve();baseline_sha=sha(baseline)
        shutil.copyfile(baseline,out/'baseline-jit.cpp')
        run(flags+includes+['-DHAVE_CONFIG_H','-DPPC_JIT_STANDALONE_HARNESS','-c',out/'baseline-jit.cpp','-o',out/'baseline-jit.o'],'compile-baseline')
        # Baseline has no fixture-state injection symbol; a standalone no-op
        # exists only for linking the unused normal-fixture test branches.
        (out/'baseline-stub.cpp').write_text('#include <stdint.h>\nextern "C" void ns_passive_caller_fixture_state(uint32_t,uint32_t*) {}\nextern "C" void ns_passive_caller_fixture_limits(int,int) {}\n')
        run([compiler,'-c',out/'baseline-stub.cpp','-o',out/'baseline-stub.o'],'compile-baseline-stub')
        run([compiler,out/'baseline-jit.o',*objects[1:],out/'baseline-stub.o','-o',out/'baseline-fixture'],'link-baseline')
        (out/'baseline').mkdir();run([out/'baseline-fixture',out/'baseline','off-only'],'execute-baseline',30)
        if (out/'off-native.bin').read_bytes()!=(out/'baseline/off-native.bin').read_bytes():raise RuntimeError('gate-off native bytes differ from baseline')
        comparisons=[]
        current={x['name']:x for x in map(json.loads,(out/'off-suite.jsonl').read_text().splitlines())}
        original={x['name']:x for x in map(json.loads,(out/'baseline/off-suite.jsonl').read_text().splitlines())}
        if current.keys()!=original.keys():raise RuntimeError('off baseline vector mismatch')
        for name,row in current.items():
            raw=(out/('off-'+name+'.bin')).read_bytes();old=(out/'baseline'/('off-'+name+'.bin')).read_bytes()
            normalized,relocs=normalize_helper(raw,row['interpreter_helper'])
            old_normalized,old_relocs=normalize_helper(old,original[name]['interpreter_helper'])
            (out/('off-'+name+'.normalized.bin')).write_bytes(normalized)
            if normalized!=old_normalized or relocs!=old_relocs:raise RuntimeError('gate-off baseline mismatch '+name)
            if 'fallback' not in name and (relocs or raw!=old):raise RuntimeError('unexpected native baseline relocation '+name)
            comparisons.append(dict(name=name,raw_bytes_equal=raw==old,known_helper_relocations=relocs,
                normalized_bytes_equal=True,raw_sha256=hashlib.sha256(raw).hexdigest(),baseline_raw_sha256=hashlib.sha256(old).hexdigest()))
        (out/'off-baseline-comparisons.json').write_text(json.dumps(comparisons,indent=2)+'\n')
        if sha(baseline)!=baseline_sha:raise RuntimeError('baseline changed')
        receipt.update(baseline_sha256=baseline_sha,gate_off_baseline_bytes_equal=True,off_baseline_vectors=len(comparisons))
    if identities!={str(s):sha(ROOT/s) for s in sorted(deps)}:raise RuntimeError('source drift during compile/run')
    if any(sha(Path(p))!=value or sha(snap/'_sdk/SDKSettings.json')!=value for p,value in sdk_metadata.items()):
        raise RuntimeError('selected SDK metadata drift')
    if compiler_sha!=sha(compiler) or binary_sha!=sha(out/'fixture'):raise RuntimeError('toolchain/binary drift')
    receipt.update(binary_sha256=binary_sha,commands=commands,edge_records=len(rows)-2,
        gate_off_sha256=sha(out/'off-native.bin'),gate_on_sha256=sha(out/'on-native.bin'),outcome='PASS')
    (out/'receipt.json').write_text(json.dumps(receipt,indent=2)+'\n')
    print(json.dumps(dict(outcome='PASS',owner='FIXTURE',runtime='UNMEASURED',nonce=nonce,output=str(out))))
if __name__=='__main__':main()
