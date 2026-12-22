#!/usr/bin/env python3
"""Host CPU-provider controls; actual observer, live evaluator and RAM receipts."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import tempfile

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--implementation-root',type=Path,required=True)
    args=parser.parse_args(); src=args.implementation_root.resolve()/'SheepShaver/src'
    fixture=Path(__file__).resolve().with_name('same_store_runtime_fixture.cpp')
    sources=[fixture]+[src/p for p in (
        'kpx_cpu/ns_m18_same_store_observer.cpp',
        'kpx_cpu/guest_data_mmu_live.cpp','machine/guest_data_mmu.cpp',
        'machine/paged_mmu.cpp','machine/paged_mmu_live.cpp','machine/mmio_bus.cpp',
        'machine/machine_profile.cpp','machine/namespace_admission.cpp','machine/vm_data_realm.cpp')]
    sources.append(src/'kpx_cpu/ns_m18_same_store_query.cpp')
    pins=sources+[src/p for p in ('kpx_cpu/ns_m18_same_store_observer.h',
        'kpx_cpu/guest_data_mmu_live_platform.h','include/guest_data_mmu_live.hpp',
        'include/namespace_admission.h','include/vm_data_realm.h','include/paged_mmu.h')]
    before={p:hashlib.sha256(p.read_bytes()).hexdigest() for p in pins}
    for p,d in before.items(): print(d,p,flush=True)
    with tempfile.TemporaryDirectory(prefix='same-store-runtime-') as temp:
        binary=Path(temp)/'runtime'
        command=['c++','-std=c++11','-Wall','-Wextra','-Werror','-Wno-missing-field-initializers',
            '-DMACHINE_PROFILE_STANDALONE_TEST',
            '-I'+str(src/'include'),'-I'+str(src/'kpx_cpu'),*map(str,sources),'-o',str(binary)]
        print('compile',command,flush=True); subprocess.run(command,check=True,timeout=60)
        print('binary-sha256',hashlib.sha256(binary.read_bytes()).hexdigest(),flush=True)
        subprocess.run([str(binary)],check=True,timeout=30)
    assert before=={p:hashlib.sha256(p.read_bytes()).hexdigest() for p in pins},'source drift'
    print('source pins unchanged; supplied CPU provider, not native emitter/provider qualification',flush=True)

if __name__=='__main__': main()
