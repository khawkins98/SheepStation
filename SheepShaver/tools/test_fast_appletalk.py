"""Exercise both exact DDP entry shapes through the production compile hook."""
from pathlib import Path
import subprocess
import tempfile
import unittest

JIT = Path(__file__).resolve().parents[1] / "src/kpx_cpu/src/cpu/jit/aarch64"


class FastAppleTalk(unittest.TestCase):
    def test_actual_hook_and_fail_closed_guards(self):
        source = (JIT / "ppc-jit.cpp").read_text()
        begin = source.index("\tstatic bool fastappletalk_reported = false;")
        end = source.index("\n\t/* Resolve a semantic landmark", begin)
        actual = source[begin:end]
        fixture = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "ppc-fast-appletalk.hpp"
static int fastappletalk = -1;
static uint64_t fastappletalk_probes, fastappletalk_matches,
    fastappletalk_applied, fastappletalk_already, fastappletalk_refused;
static uint32_t s_xl_fetch_page = 0x1000, base = 0x1000;
static bool preference = true;
static uint8_t frame[4096], logical_home[4096];
static bool split_write_view, mmio;
static unsigned flat_writes, write_resolutions;
static bool PrefsFindBool(const char*) { return preference; }
static bool translated_fetch() {
#if defined(PPC_JIT_STANDALONE_HARNESS)
    return false;
#else
    return s_xl_fetch_page != 0xffffffffu;
#endif
}
static const uint8_t *jit_fetch_ptr(uint32_t pc, const uint8_t*, size_t) {
    if (pc < base || (uint64_t)pc-base+4 > sizeof(frame))
        return nullptr;
    if (translated_fetch() && (pc & 0xfffff000u) != s_xl_fetch_page)
        return nullptr;
    return frame + pc-base;
}
static void put_at(uint8_t *p, uint32_t w) {
    p[0]=w>>24; p[1]=w>>16; p[2]=w>>8; p[3]=w;
}
static void put(unsigned index, uint32_t w) {
    put_at(frame+index*4,w);
}
static bool vm_is_mmio(uint32_t) { return mmio; }
static uint8_t *vm_do_get_real_address_write(uint32_t pc, uint32_t width) {
    assert(width==4 && pc>=base && (uint64_t)pc-base+4<=sizeof(frame));
    ++write_resolutions;
    return (split_write_view ? logical_home : frame)+pc-base;
}
static void vm_write_memory_4(uint32_t pc, uint32_t w) {
    assert(!mmio);
    ++flat_writes; put_at(vm_do_get_real_address_write(pc,4),w);
}
static void probe(uint32_t pc, const uint8_t *ram = nullptr, size_t ramsize = 0) {
    const uint8_t *const entry_word_ptr = jit_fetch_ptr(pc, ram, ramsize);
    const uint32_t entry_word0 = entry_word_ptr ? ns_fast_appletalk::word(entry_word_ptr) : 0u;
''' + actual + r'''
}
static const uint32_t block[16] = {
    0x3b400001,0x9b5e000a,0x9b5e000b,0x9b3e000c,0x807b000c,0x9b43000d,
    0x809b000c,0x39200050,0x7cfc2214,0x388001f4,0x38e7000d,0x90fb0010,
    0x807f005c,0x8103000c,0x91280000,0x48005541
};
static void reset(uint32_t address = 0x1000) {
    base=address; s_xl_fetch_page=base&0xfffff000u;
    preference=true; fastappletalk=-1;
    fastappletalk_probes=fastappletalk_matches=fastappletalk_applied=0;
    fastappletalk_already=fastappletalk_refused=0; flat_writes=0;
    split_write_view=mmio=false; write_resolutions=0;
    memset(frame,0,sizeof(frame));
    memset(logical_home,0,sizeof(logical_home));
    for (unsigned i=0;i<16;++i) put(i,block[i]);
}
static void only_timer_changed(const uint8_t *before) {
    assert(ns_fast_appletalk::word(frame+36)==0x38800032);
    for(unsigned i=0;i<4096;++i)
        if(i<36 || i>=40) assert(frame[i]==before[i]);
}
int main() {
    uint8_t before[4096], logical_before[4096];
    for (bool translated : {true,false}) {
        for (unsigned entry : {0u,24u}) {
            reset();
            if(!translated) s_xl_fetch_page=0xffffffffu;
            memcpy(before,frame,sizeof(frame));
            probe(base+entry);
            assert(fastappletalk_matches==1 && fastappletalk_applied==1);
#if defined(PPC_JIT_STANDALONE_HARNESS)
            assert(flat_writes==1u);
#else
            assert(flat_writes==(translated?0u:1u));
#endif
            only_timer_changed(before);
            probe(base+entry);
            assert(fastappletalk_already==1 && fastappletalk_refused==0);
        }
    }
    // Shared entry is the regression: the extended-address branch jumps here
    // without ever compiling/executing the six-instruction legacy prefix.
    for (unsigned i=6;i<16;++i) {
        if(i==9) continue; // immediate has its own explicit policy below
        reset(); put(i,block[i]^1u); memcpy(before,frame,sizeof(frame));
        probe(base+24);
        assert(fastappletalk_matches==0 && fastappletalk_applied==0);
        assert(memcmp(before,frame,sizeof(frame))==0);
    }
    reset(); put(9,0x38800033); memcpy(before,frame,sizeof(frame)); probe(base+24);
    assert(fastappletalk_matches==1 && fastappletalk_refused==1);
    assert(memcmp(before,frame,sizeof(frame))==0);
    reset(); preference=false; memcpy(before,frame,sizeof(frame)); probe(base+24);
    assert(fastappletalk==0 && fastappletalk_probes==0);
    assert(memcmp(before,frame,sizeof(frame))==0);
    // XLATE admits one fetch page. Ordinary RAM (including the standalone
    // harness) admits a contiguous span crossing the same page boundary.
    for (bool translated : {true,false}) {
        for (unsigned entry : {0u,24u}) {
            reset(0x1fe0);
            if(!translated) s_xl_fetch_page=0xffffffffu;
            const bool one_page=translated_fetch();
            memcpy(before,frame,sizeof(frame)); probe(base+entry);
            if(one_page) {
                assert(fastappletalk_matches==0 && flat_writes==0);
                assert(memcmp(before,frame,sizeof(frame))==0);
            } else {
                assert(fastappletalk_applied==1 && flat_writes==1);
                only_timer_changed(before);
            }
        }
    }
    // Matching values do not prove ownership: both an unrelated opcode and
    // a coincidentally matching timer in a distinct logical home must survive.
    for (uint32_t other : {0xdeadbeefu,0x388001f4u}) {
        for(unsigned entry : {0u,24u}) {
            reset(); s_xl_fetch_page=0xffffffffu; split_write_view=true;
            put_at(logical_home+36,other);
            memcpy(before,frame,sizeof(frame));
            memcpy(logical_before,logical_home,sizeof(logical_home));
            probe(base+entry);
            assert(fastappletalk_refused==1 && fastappletalk_applied==0 && flat_writes==0);
            assert(write_resolutions==1);
            assert(memcmp(before,frame,sizeof(frame))==0);
            assert(memcmp(logical_before,logical_home,sizeof(logical_home))==0);
        }
    }
    reset(); s_xl_fetch_page=0xffffffffu; mmio=true;
    memcpy(before,frame,sizeof(frame)); probe(base+24);
    assert(fastappletalk_refused==1 && fastappletalk_applied==0);
    assert(flat_writes==0 && write_resolutions==0);
    assert(memcmp(before,frame,sizeof(frame))==0);
    reset(0xffffffe0u); memcpy(before,frame,sizeof(frame)); probe(base);
    assert(fastappletalk_matches==0 && flat_writes==0);
    assert(memcmp(before,frame,sizeof(frame))==0);
    puts("PASS legacy/shared entries, write-view identity/MMIO, immutable guards, policy, XLATE/ordinary spans, overflow");
}
'''
        # initializer_list is explicit so the fixture is equally portable with
        # Clang/libc++ and GCC/libstdc++.
        fixture = "#include <initializer_list>\n" + fixture
        with tempfile.TemporaryDirectory(prefix="fast-appletalk-") as tmp:
            path = Path(tmp)
            (path / "test.cpp").write_text(fixture)
            for flags in ([], ["-DPPC_JIT_STANDALONE_HARNESS"]):
                subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                *flags, "-I", str(JIT), str(path / "test.cpp"),
                                "-o", str(path / "test")], check=True, timeout=120)
                subprocess.run([str(path / "test")], check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
