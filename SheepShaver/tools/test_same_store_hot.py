#!/usr/bin/env python3
"""Actual extracted backpatch/thunk + active bracket, supplied dispatch only.

Reuses the frozen native fixture's setup/source builder, never its test driver.
No fault handler, real CPU owner, device registry, or cold-fault claim.
"""
import hashlib, pathlib, subprocess, tempfile
root=pathlib.Path(__file__).resolve().parents[1]
native=root/'tools/test_same_store_native.py'
data=native.read_bytes()
assert hashlib.sha256(data).hexdigest()=='fb75028998c4d3eea7d870f10b06dc675cac63d11c2a76e75917997d3bfa693c'
source=(root/'src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp').read_text()
# Reviewed byte-budget policy + compile-only fixture; hot functions unchanged.
assert hashlib.sha256(source.encode()).hexdigest()=='512ccd8a5feb2c64c81144a401c8450f3f8070b210566b107d76c5d4f9994f1e'
native_text=data.decode()
assert native_text.count("code=r'''")==1
prefix,rest=native_text.split("code=r'''",1)
scope={'__file__':str(native)}
exec(compile(prefix,str(native)+' (source-builder only)','exec'),scope)
code=rest.split("'''.replace('FUNCTIONS',functions)",1)[0]
helpers=source[source.index('static uint32_t mmio_stp_x('):source.index('/* Backpatch a hot fault site')]
start=source.index('extern "C" bool ppc_jit_backpatch_mmio(')
end=source.index('\n/* Standalone self-test:',start)
backpatch=source[start:end]
support=r'''
#include "a64_mmio_decode.h"
enum { MMIO_SITE_MAX=256 };
struct Entry {uint32_t *site;uint32_t orig_insn;};
static Entry mmio_sites[MMIO_SITE_MAX];
static unsigned mmio_site_census[MMIO_SITE_MAX];
struct Direct {A64MemAccess acc;int region_index;};
static Direct mmio_site_direct[MMIO_SITE_MAX];
static int n_mmio_sites=0;
static uint32_t *mmio_thunk_entry=nullptr,*jit_cache_wp=nullptr;
static bool mmio_site_binary_search_enabled(){return false;}
static bool mmio_site_census_enabled(){return false;}
static bool mmio_site_direct_enabled(){return false;}
static void jit_cache_begin_write(){pthread_jit_write_protect_np(0);}
static void jit_cache_flush(void *p,size_t n){sys_icache_invalidate(p,n);}
static void jit_cache_end_write(void*,size_t){pthread_jit_write_protect_np(1);}
static unsigned dispatch_calls;
static void ppc_jit_mmio_thunk_dispatch(uint64_t *frame,uint32_t *site){
 assert(n_mmio_sites==1&&site==mmio_sites[0].site);
 A64MemAccess acc;assert(A64DecodeMMIOAccess(mmio_sites[0].orig_insn,&acc));
 assert(!acc.is_load&&acc.size_log2==2&&acc.rt==1&&acc.rm==0);
 assert(frame[0]==0&&frame[1]==0x12345678&&frame[20]==0x10203040);
 assert(before_calls==1&&after_calls==0&&target==0xaabbccdd);
 target=(uint32_t)frame[acc.rt];++dispatch_calls;
}
'''
extra=r'''
    // Actual thunk and actual API patch only the natural STR. The supplied
    // dispatcher models its effect; no guest address or CPU authority is forged.
    vector_mode=false;before_calls=after_calls=0;target=0xaabbccdd;
    jit_cache_wp=(uint32_t*)((char*)mem+32768);emit_mmio_thunk();
    jit_cache_begin_write();jit_code_ptr=jit_cache_wp;entry=jit_code_ptr;
    a64_stp_pre(29,30,31,-16);a64_stp_pre(19,20,31,-16);
    emit_load_imm64(20,0x10203040);emit_load_imm64(0,0);emit_load_imm64(1,0x12345678);
    routing=true;emit_traced_word_store(1,0);
    // Return EA/value after the complete hot-thunk + observer-after sequence.
    a64_mov_reg(0,1);
    a64_ldp_post(19,20,31,16);a64_ldp_post(29,30,31,16);a64_ret();
    uint32_t *hot=nullptr;stores=0;
    for(uint32_t *p=entry;p<jit_code_ptr;++p)if(*p==natural){hot=p;++stores;}
    assert(stores==1);A64MemAccess access;assert(A64DecodeMMIOAccess(*hot,&access));
    size_t bytes=(char*)jit_code_ptr-(char*)entry;
    uint32_t previous=hot[-1],following=hot[1];
    jit_cache_flush(entry,bytes);jit_cache_end_write(entry,bytes);
    assert(ppc_jit_backpatch_mmio(hot,&access));
    assert((*hot&0xfc000000u)==0x94000000u&&hot[-1]==previous&&hot[1]==following);
    assert(mmio_sites[0].orig_insn==natural);
    uint64_t returned=((uint64_t(*)())entry)();
    assert(returned==0x12345678&&dispatch_calls==1&&before_calls==1&&after_calls==1);
    assert(seen_before==0xaabbccdd&&seen_after==0x12345678&&target==0x12345678);
    puts("PASS actual hot backpatch API/thunk with active extracted bracket: one patched STR, before->supplied dispatch effect->after, EA/value/RSTATE frame and returned value preserved; no real owner/cold/MMIO-bus claim");
'''
code=code.replace('FUNCTIONS',scope['functions']+'\n'+support+'\n'+helpers+'\n'+backpatch)
position=code.rfind('\n}')
assert position>=0
code=code[:position]+extra+code[position:]
with tempfile.TemporaryDirectory(prefix='ns-same-store-hot-') as directory:
    path=pathlib.Path(directory);(path/'test.cpp').write_text(code)
    subprocess.run(['clang++','-std=c++17','-O1','-I'+str(scope['SOURCE'].parent),
        '-I'+str(root/'src/include'),str(path/'test.cpp'),str(root/'src/machine/a64_mmio_decode.cpp'),'-o',str(path/'test')],check=True, timeout=120)
    subprocess.run([str(path/'test')],check=True,timeout=10)
print('source_sha256='+hashlib.sha256(source.encode()).hexdigest())
