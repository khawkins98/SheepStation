"""Exhaust the real encoder's geometry and execute the extracted admission arm.

The A64 bit-mask model is independent of the PPC bit-by-bit mask oracle. Native
execution/allocator/CR parity is covered by the registered test-jit vectors.
"""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
JIT = ROOT / "src/kpx_cpu/src/cpu/jit/aarch64"


class RlwimiBfi(unittest.TestCase):
    def test_encoder_and_actual_admission(self):
        source = (JIT / "ppc-jit-alu.cpp").read_text()
        init_source = (JIT / "ppc-jit.cpp").read_text()
        start = source.index("case 20: /* rlwimi rA,rS,SH,MB,ME")
        start = source.index("{", start) + 1
        end = source.index("/* Rotate rS left", start)
        actual = source[start:end]
        # A getenv in compile_one would undo the purpose of the init latch.
        self.assertEqual((source + "\n" + init_source).count('getenv("NS_JIT_RLWIMI_BFI")'), 1)
        self.assertIn('getenv("NS_JIT_RLWIMI_BFI")',
                      init_source[init_source.index("bool ppc_jit_aarch64_init("):])
        code = r'''
#include <cassert>
#include <cstdio>
#include <vector>
#include "ppc-rlwimi-bfi.hpp"
struct JitCompilerState {};
static std::vector<uint32_t> emitted;
static bool jit_rlwimi_bfi_enabled;
static unsigned dirty, recorded;
static int ra_load(JitCompilerState &, int n) { return n; } // allocation seam; runtime suite owns RA
static int ra_store(JitCompilerState &, int n) { ++dirty; return n; }
static void emit32(JitCompilerState &, uint32_t w) { emitted.push_back(w); }
static void lazy_update_cr0(JitCompilerState &, int) { ++recorded; }
#define PPC_RS(op) (((op)>>21)&31)
#define PPC_RA(op) (((op)>>16)&31)
static bool actual_arm(uint32_t op) { JitCompilerState jit{}; int ra;
''' + actual + r'''
return false;
}
static uint32_t low(unsigned n) { return n==32 ? ~0u : (1u<<n)-1; }
static uint32_t ror(uint32_t n,unsigned r) {
    return r ? (n>>r)|(n<<(32-r)) : n;
}
static uint32_t ppc(uint32_t s,uint32_t d,unsigned sh,unsigned mb,unsigned me) {
    uint32_t mask=0;
    for (unsigned i=0;i<32;++i)
        if (mb<=me ? (i>=mb&&i<=me) : (i>=mb||i<=me)) mask|=0x80000000u>>i;
    return (d&~mask)|(ror(s,(32-sh)&31)&mask);
}
static uint32_t arm(uint32_t word,uint32_t s,uint32_t d) {
    // ARM BFM DecodeBitMasks (32-bit element), not the proposed insertion formula.
    assert((word&0xffe00000u)==0x33000000u);
    unsigned r=(word>>16)&31, imms=(word>>10)&31;
    uint32_t wm=ror(low(imms+1),r), tm=low(((imms-r)&31)+1);
    uint32_t bot=(d&~wm)|(ror(s,r)&wm);
    return (d&~tm)|(bot&tm);
}
int main() {
    unsigned admitted=0, comparisons=0;
    for(unsigned sh=0;sh<32;++sh) for(unsigned mb=0;mb<32;++mb)
    for(unsigned me=0;me<32;++me) {
        uint32_t word=0xdeadbeef;
        bool yes=a64_encode_rlwimi_bfi(sh,mb,me,3,5,&word);
        assert(yes==(mb<=me&&sh==31-me));
        if(!yes) { assert(word==0xdeadbeef); continue; }
        ++admitted;
        assert((word&31)==5 && ((word>>5)&31)==3);
        // Zero plus all 64 independent input bits proves these bit-selection maps.
        for(unsigned k=0;k<=64;++k) {
            uint32_t s=k<32 ? 1u<<k : 0, d=k>=32&&k<64 ? 1u<<(k-32) : 0;
            assert(arm(word,s,d)==ppc(s,d,sh,mb,me)); ++comparisons;
        }
        for(uint32_t x : {0u,~0u,0x80000001u,0x13579bdfu,0xaaaaaaaaU}) {
            assert(arm(word,x,x)==ppc(x,x,sh,mb,me)); ++comparisons;
        }
        uint32_t op=0x50000000u|(3u<<21)|(5u<<16)|(sh<<11)|(mb<<6)|(me<<1);
        for(bool on : {false,true}) for(unsigned rc=0;rc<2;++rc) {
            jit_rlwimi_bfi_enabled=on; emitted.clear(); dirty=recorded=0;
            assert(actual_arm(op|rc)==on);
            assert(emitted.size()==(on?1u:0u));
            assert(dirty==(on?1u:0u) && recorded==(on?rc:0u));
            if(on) assert(emitted[0]==word);
        }
    }
    assert(admitted==528);
    for(unsigned bad : {32u,~0u}) {
        uint32_t w=17;
        assert(!a64_encode_rlwimi_bfi(bad,0,31,3,5,&w));
        assert(!a64_encode_rlwimi_bfi(0,bad,31,3,5,&w));
        assert(!a64_encode_rlwimi_bfi(0,0,bad,3,5,&w));
        assert(w==17);
    }
    uint32_t w=17;
    assert(!a64_encode_rlwimi_bfi(0,0,31,31,5,&w));
    assert(!a64_encode_rlwimi_bfi(0,0,31,3,31,&w));
    assert(!a64_encode_rlwimi_bfi(0,0,31,3,5,nullptr));
    // Actual compiler arm must refuse wrapping and rotated-source forms too.
    jit_rlwimi_bfi_enabled=true;
    for(uint32_t op : {0x50651b7au,0x506507c0u}) {
        emitted.clear(); assert(!actual_arm(op)); assert(emitted.empty());
    }
    printf("PASS geometries=32768 admitted=%u semantic_comparisons=%u actual_arm=2112\n",
           admitted,comparisons);
}
'''
        with tempfile.TemporaryDirectory(prefix="ss-rlwimi-bfi-") as td:
            cpp = pathlib.Path(td) / "fixture.cpp"
            exe = pathlib.Path(td) / "fixture"
            cpp.write_text(code)
            subprocess.run(["c++", "-std=c++17", "-O2", "-Wall", "-Wextra",
                            "-I", str(JIT), str(cpp), "-o", str(exe)], check=True, timeout=120)
            subprocess.run([str(exe)], check=True, timeout=30)


if __name__ == "__main__":
    unittest.main()
