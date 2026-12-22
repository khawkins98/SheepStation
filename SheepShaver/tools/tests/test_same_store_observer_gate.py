#!/usr/bin/env python3
"""Actual-TU cold/initialized gate controls, each in a fresh owned host process."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import tempfile

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--implementation-root',type=Path,required=True)
    args=parser.parse_args();src=args.implementation_root.resolve()/'SheepShaver/src'
    fixture=Path(__file__).resolve().with_name('same_store_gate_fixture.cpp')
    sources=[fixture,src/'machine/paged_mmu.cpp',src/'kpx_cpu/ns_m18_same_store_query.cpp',src/'machine/vm_data_realm.cpp']
    pins=sources+[src/'machine/paged_mmu_live.cpp',src/'include/paged_mmu_live.h',
                  src/'include/paged_mmu.h',src/'kpx_cpu/ns_m18_same_store_observer.h']
    before={p:hashlib.sha256(p.read_bytes()).hexdigest() for p in pins}
    for p,d in before.items():print(d,p,flush=True)
    with tempfile.TemporaryDirectory(prefix='same-store-gate-') as temp:
        binary=Path(temp)/'gate'
        command=['c++','-std=c++11','-Wall','-Wextra','-Werror','-Wno-missing-field-initializers',
                 '-I'+str(src/'include'),'-I'+str(src/'machine'),'-I'+str(src/'kpx_cpu'),
                 *map(str,sources),'-o',str(binary)]
        print('compile',command,flush=True);subprocess.run(command,check=True,timeout=60)
        print('binary-sha256',hashlib.sha256(binary.read_bytes()).hexdigest(),flush=True)
        for mode in ('unresolved','0','1','2','3','4'):
            result=subprocess.run([str(binary),mode],text=True,capture_output=True,check=True,timeout=10)
            assert result.stdout=='same-store cached gate PASS; cold PML/cache preserved\n'
            if mode in ('unresolved','0'):assert result.stderr==''
            else:
                assert result.stderr.count('[HTAB-FAULT] ARMED level='+mode+':')==1
                assert result.stderr.count('[HTAB-FAULT] armed='+mode+' consulted=0')==1
            print('mode',mode,'terminal',result.returncode,'stderr',repr(result.stderr),flush=True)
    assert before=={p:hashlib.sha256(p.read_bytes()).hexdigest() for p in pins},'source drift'
    print('six fresh-process gate controls PASS; source pins unchanged',flush=True)

if __name__=='__main__':main()
