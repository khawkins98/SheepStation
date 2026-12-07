#!/usr/bin/env python3
"""Actual header dispatcher, supplied callbacks explicitly isolate ring custody."""
import argparse, hashlib, subprocess, tempfile
from pathlib import Path

def main():
    p=argparse.ArgumentParser();p.add_argument('--implementation-root',type=Path,required=True)
    src=p.parse_args().implementation_root.resolve()/'SheepShaver/src'
    fixture=Path(__file__).resolve().with_name('same_store_dispatch_fixture.cpp')
    pins=[fixture,src/'kpx_cpu/src/cpu/jit/aarch64/arena_tracedb.h',
          src/'kpx_cpu/ns_m18_same_store_observer.h',src/'kpx_cpu/src/cpu/ppc/tracedb_sigsafe.h']
    before={p:hashlib.sha256(p.read_bytes()).hexdigest() for p in pins}
    for p,h in before.items():print(h,p,flush=True)
    with tempfile.TemporaryDirectory(prefix='same-store-dispatch-') as temp:
        binary=Path(temp)/'dispatch'
        cmd=['c++','-std=c++11','-Wall','-Wextra','-Werror','-Wno-unused-function',
             '-Wno-unused-variable','-Wno-missing-field-initializers',
             '-I'+str(src/'include'),'-I'+str(src/'kpx_cpu/src'),str(fixture),'-o',str(binary)]
        print('compile',cmd,flush=True);subprocess.run(cmd,check=True,timeout=60)
        print('binary-sha256',hashlib.sha256(binary.read_bytes()).hexdigest(),flush=True)
        subprocess.run([str(binary)],check=True,timeout=30)
    assert before=={p:hashlib.sha256(p.read_bytes()).hexdigest() for p in pins},'source drift'
    print('source pins unchanged; dispatcher isolation only',flush=True)
if __name__=='__main__':main()
