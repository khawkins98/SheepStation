#!/usr/bin/env python3
"""Execute the actual production bank emitter against an adversarial native helper."""
import pathlib, subprocess, tempfile, os
ROOT=pathlib.Path(__file__).resolve().parents[1]
SOURCE=ROOT/'src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp'
def extract(text, name):
    start=text.index('static void '+name+'(')
    while text.index('{',start)>text.index(';',start):
        start=text.index('static void '+name+'(',start+1)
    opening=text.index('{',start); depth=1; end=opening+1
    while depth:
        depth+=(text[end]=='{')-(text[end]=='}'); end+=1
    return text[start:end]
text=SOURCE.read_text()
functions='\n'.join(extract(text,n) for n in ['emit_load_imm64','emit_load_imm32'])
functions+=r'''
static bool routing=false;
static uint32_t target=0, seen_before=0, seen_after=0;
static unsigned before_calls=0,after_calls=0;
static bool vector_mode=false;
static uint32_t vector_target[4],vector_expected[4];
static bool arena_stlog_armed(){return routing;}
static bool arena_stlog_pc_allowed(uint32_t){return true;}
static bool arena_routing_enabled(){return routing;}
static void emit_shadow_base(int,unsigned){emit_load_imm64(10,vector_mode?(uintptr_t)vector_target:(uintptr_t)&target);}
static void emit_arena_stlog(unsigned,int,int){} // Logger is independently tested; preserve helper placement.
static void arena_routing_before(const void*,uint64_t host,uint32_t ea,uint32_t raw,uint64_t,uint64_t,unsigned lane){
    if(vector_mode){assert(lane==before_calls && ea==lane*4 && host==(uintptr_t)&vector_target[lane]);assert(raw==vector_expected[lane] && vector_target[lane]==0xaabbccdd);++before_calls;return;}
    assert(host==(uintptr_t)&target && ea==0 && raw==0x12345678);seen_before=target;++before_calls;
}
static void arena_routing_after(const void*,uint64_t host,uint32_t ea,uint32_t raw,uint64_t,uint64_t,unsigned lane){
    if(vector_mode){assert(lane==after_calls && ea==lane*4 && host==(uintptr_t)&vector_target[lane]);assert(raw==vector_expected[lane] && vector_target[lane]==raw);++after_calls;return;}
    assert(host==(uintptr_t)&target && ea==0 && raw==0x12345678);seen_after=target;++after_calls;
}
'''
functions+='\n'.join(extract(text,n) for n in ['emit_routing_call','emit_traced_word_store','emit_stvx_words'])
code=r'''
#include <sys/mman.h>
#include <pthread.h>
#include <libkern/OSCacheControl.h>
#include <cstdio>
#include <cstring>
#include <cassert>
#include "ppc-codegen-aarch64.h"
#define RSTATE 20
#define RSHADOW_BASE 10
#define RTMP0 0
#define RTMP1 1
#define PPCR_VR(n) (512+(n)*16)
static unsigned s_arena_compile_pc=0x68061414,s_arena_compile_opcode=0x90900000;
FUNCTIONS
static unsigned calls;
extern "C" void hostile();
asm(".text\n.globl _hostile\n_hostile:\n"
    "mov x0,#0\nmov x1,#1\nmov x2,#2\nmov x3,#3\nmov x4,#4\n"
    "mov x5,#5\nmov x6,#6\nmov x7,#7\nmov x8,#8\nmov x9,#9\n"
    "mov x10,#10\nmov x11,#11\nmov x12,#12\nmov x13,#13\nmov x14,#14\n"
    "mov x15,#15\nmov x16,#16\nmov x17,#17\n"
    "movi v0.16b,#0\nmovi v1.16b,#1\nmovi v2.16b,#2\nmovi v3.16b,#3\n"
    "movi v4.16b,#4\nmovi v5.16b,#5\nmovi v6.16b,#6\nmovi v7.16b,#7\n"
    "movi v8.16b,#8\nmovi v9.16b,#9\nmovi v10.16b,#10\nmovi v11.16b,#11\n"
    "movi v12.16b,#12\nmovi v13.16b,#13\nmovi v14.16b,#14\nmovi v15.16b,#15\n"
    "movi v16.16b,#16\nmovi v17.16b,#17\nmovi v18.16b,#18\nmovi v19.16b,#19\n"
    "movi v20.16b,#20\nmovi v21.16b,#21\nmovi v22.16b,#22\nmovi v23.16b,#23\n"
    "movi v24.16b,#24\nmovi v25.16b,#25\nmovi v26.16b,#26\nmovi v27.16b,#27\n"
    "movi v28.16b,#28\nmovi v29.16b,#29\nmovi v30.16b,#30\nmovi v31.16b,#31\n"
    "msr nzcv,xzr\nmsr fpcr,xzr\nmsr fpsr,xzr\nret\n");
static void check(const unsigned char *p) { assert(!memcmp(p,p+800,784)); ++calls; }
static void snapshot(unsigned off) {
    for(unsigned r=0;r<31;++r) emit32(0xF90003E0u|(((off/8)+r)<<10)|r);
    emit32(0xD53B4210); a64_str_imm(16,A64_SP,off+248);
    emit32(0xD53B4410); a64_str_imm(16,A64_SP,off+256);
    emit32(0xD53B4430); a64_str_imm(16,A64_SP,off+264);
    for(unsigned q=0;q<32;++q) emit32(0x3D8003E0u|(((off+272)/16+q)<<10)|q);
    a64_ldr_imm(16,A64_SP,off+128);
}
int main() {
    void *mem=mmap(nullptr,65536,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_PRIVATE|MAP_ANON|MAP_JIT,-1,0);
    assert(mem!=MAP_FAILED); pthread_jit_write_protect_np(0); jit_code_ptr=(uint32_t*)mem;
    a64_stp_pre(29,30,31,-16);
    for(unsigned r=19;r<29;r+=2) a64_stp_pre(r,r+1,31,-16);
    emit32(0xD10003FFu|(128u<<10));
    for(unsigned q=8;q<16;++q) emit32(0x3D8003E0u|((q-8)<<10)|q);
    emit32(0xD10003FFu|(1600u<<10));
    alignas(16) unsigned char patterns[512];
    for(unsigned i=0;i<512;++i) patterns[i]=(i*37+19)&255;
    emit_load_imm64(16,(uintptr_t)patterns);
    for(unsigned q=0;q<32;++q) emit32(0x3DC00200u|(q<<10)|q);
    for(unsigned r=0;r<31;++r) if(r!=18) emit_load_imm64(r,0xfedc000012340000ull+r*0x101u);
    emit_load_imm64(16,0xa0000000); emit32(0xD51B4210);
    emit_load_imm64(16,0x400000); emit32(0xD51B4410);
    emit_load_imm64(16,0x08000001); emit32(0xD51B4430);
    emit_load_imm64(16,0xfedc000012341010ull);
    snapshot(0);
    emit_routing_call((uintptr_t)&hostile,1,0,0x1234,2);
    emit_routing_call((uintptr_t)&hostile,21,0,0x1234,2);
    snapshot(800);
    a64_mov_reg(0,31); // SP requires ADD, not MOV-register (which names XZR).
    emit32(0x910003e0u);
    emit_load_imm64(16,(uintptr_t)&check); emit32(0xD63F0200);
    emit32(0x910003FFu|(1600u<<10));
    for(unsigned q=8;q<16;++q) emit32(0x3DC003E0u|((q-8)<<10)|q);
    emit32(0x910003FFu|(128u<<10));
    for(int r=27;r>=19;r-=2) a64_ldp_post(r,r+1,31,16);
    a64_ldp_post(29,30,31,16); a64_ret();
    sys_icache_invalidate(mem,(char*)jit_code_ptr-(char*)mem); pthread_jit_write_protect_np(1);
    ((void(*)())mem)(); assert(calls==1);
    puts("PASS actual emitter: two calls preserve x0-30 (platform x18 retained), all Q, NZCV/FPCR/FPSR");
    pthread_jit_write_protect_np(0);
    jit_code_ptr=(uint32_t*)((char*)mem+8192); uint32_t *off=jit_code_ptr;
    routing=false; emit_traced_word_store(1,0); size_t offn=jit_code_ptr-off;
    uint32_t *legacy=jit_code_ptr; emit_shadow_base(0,4);a64_str_w_reg(1,10,0);
    assert(size_t(jit_code_ptr-legacy)==offn && !memcmp(off,legacy,offn*4));
    uint32_t *entry=jit_code_ptr;
    a64_stp_pre(29,30,31,-16);a64_stp_pre(19,20,31,-16);
    emit_load_imm64(20,0x10203040);emit_load_imm64(0,0);emit_load_imm64(1,0x12345678);
    routing=true;emit_traced_word_store(1,0);
    a64_ldp_post(19,20,31,16);a64_ldp_post(29,30,31,16);a64_ret();
    unsigned stores=0;for(uint32_t *p=entry;p<jit_code_ptr;++p) if(*p==0xB8205941u)++stores;
    // Compare against the actual encoder instead of silently accepting an opcode guess.
    uint32_t *scratch=jit_code_ptr;a64_str_w_reg(1,10,0);uint32_t natural=*scratch;
    stores=0;for(uint32_t *p=entry;p<scratch;++p) if(*p==natural)++stores;assert(stores==1);
    target=0xaabbccdd;sys_icache_invalidate(entry,(char*)jit_code_ptr-(char*)entry);
    pthread_jit_write_protect_np(1);((void(*)())entry)();
    assert(before_calls==1&&after_calls==1&&seen_before==0xaabbccdd&&seen_after==0x12345678&&target==0x12345678);
    puts("PASS actual word wrapper: preserved single STR, before/after natural effect; disarmed equals original emission (deterministic selector fixture)");
    pthread_jit_write_protect_np(0);vector_mode=true;before_calls=after_calls=0;
    alignas(16) unsigned char registers[1024]={};
    uint32_t words[4]={0x01234567,0x89abcdef,0x10325476,0x98badcfe};
    memcpy(registers+PPCR_VR(2),words,16);
    for(unsigned lane=0;lane<4;++lane){vector_target[lane]=0xaabbccdd;vector_expected[lane]=__builtin_bswap32(words[lane]);}
    entry=jit_code_ptr;a64_stp_pre(29,30,31,-16);a64_stp_pre(19,20,31,-16);
    emit_load_imm64(20,(uintptr_t)registers);emit_load_imm64(0,0);
    emit_stvx_words(2);
    a64_ldp_post(19,20,31,16);a64_ldp_post(29,30,31,16);a64_ret();
    stores=0;for(uint32_t *p=entry;p<jit_code_ptr;++p)if(*p==natural)++stores;assert(stores==4);
    sys_icache_invalidate(entry,(char*)jit_code_ptr-(char*)entry);pthread_jit_write_protect_np(1);
    ((void(*)())entry)();assert(before_calls==4&&after_calls==4);
    assert(!memcmp(registers+PPCR_VR(2),words,16));
    puts("PASS actual STVX helper: four natural STRs, ordered per-word lanes/EA/raw values, source vector preserved (mock selector/logger/observer; not whole-instruction policy)");
}
'''.replace('FUNCTIONS',functions)
with tempfile.TemporaryDirectory(prefix='ns-same-store-native-',dir=os.environ.get('TMPDIR')) as d:
    p=pathlib.Path(d); (p/'test.cpp').write_text(code)
    subprocess.run(['clang++','-std=c++17','-O1','-I'+str(SOURCE.parent),str(p/'test.cpp'),'-o',str(p/'test')],check=True, timeout=120)
    subprocess.run([str(p/'test')],check=True,timeout=10)
