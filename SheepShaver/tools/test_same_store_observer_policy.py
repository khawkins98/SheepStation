#!/usr/bin/env python3
"""Compile independent controls against explicitly selected actual source; no guest."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import tempfile

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--implementation-root',type=Path,required=True)
    args=parser.parse_args()
    src=args.implementation_root.resolve()/'SheepShaver/src'
    fixture=Path(__file__).resolve().with_name('same_store_policy_fixture.cpp')
    sources=[fixture,src/'kpx_cpu/ns_m18_same_store_query.cpp',src/'machine/vm_data_realm.cpp']
    pins=sources+[src/'kpx_cpu/ns_m18_same_store_observer.h',src/'include/vm_data_realm.h',
                  src/'include/vm_shadow_map.h',src/'include/vm_irp_aperture.h',src/'include/ppc_memory_realm.h']
    before={p:hashlib.sha256(p.read_bytes()).hexdigest() for p in pins}
    for p,digest in before.items(): print(digest,p,flush=True)
    with tempfile.TemporaryDirectory(prefix='same-store-policy-') as owned:
        binary=Path(owned)/'policy'
        command=['c++','-std=c++11','-Wall','-Wextra','-Werror',
                 '-Wno-missing-field-initializers','-I'+str(src/'include'),'-I'+str(src/'kpx_cpu'),
                 *map(str,sources),'-o',str(binary)]
        print('compile',command,flush=True)
        subprocess.run(command,check=True,timeout=60)
        print('binary-sha256',hashlib.sha256(binary.read_bytes()).hexdigest(),flush=True)
        subprocess.run([str(binary)],check=True,timeout=60)
    assert before=={p:hashlib.sha256(p.read_bytes()).hexdigest() for p in pins},'source drift'
    print('source pins unchanged; host fixture only',flush=True)

if __name__=='__main__': main()
