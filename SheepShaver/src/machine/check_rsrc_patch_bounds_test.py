#!/usr/bin/env python3
"""Exercise production CheckLoad branches at inaccessible resource edges."""
from pathlib import Path
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1] / 'rsrc_patches.cpp'

PREFIX = r'''
#include <arpa/inet.h>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>
using uint8=uint8_t; using uint16=uint16_t; using uint32=uint32_t;
using uint64=uint64_t; using int16=int16_t; using int64=int64_t;
using uintptr=uintptr_t;
#define D(x)
static constexpr uint16 M68K_NOP=0x4e71;
static constexpr uint16 M68K_RTS=0x4e75;
static constexpr uint16 M68K_EMUL_OP_FIX_BOOTSTACK=0x7101;
static constexpr uint16 M68K_EMUL_OP_NTRB_17_PATCH3=0x7102;
static constexpr uint16 M68K_EMUL_OP_NTRB_17_PATCH=0x7103;
static constexpr uint16 M68K_EMUL_OP_NTRB_17_PATCH4=0x7104;
static constexpr uint16 M68K_EMUL_OP_CHECK_SYSV=0x7105;
static constexpr uint16 M68K_EMUL_OP_AUDIO_DISPATCH=0x7106;
static constexpr uint16 M68K_EMUL_OP_SOUNDIN_OPEN=0x7110;
static constexpr uint16 M68K_EMUL_OP_SOUNDIN_PRIME=0x7111;
static constexpr uint16 M68K_EMUL_OP_SOUNDIN_CONTROL=0x7112;
static constexpr uint16 M68K_EMUL_OP_SOUNDIN_STATUS=0x7113;
static constexpr uint16 M68K_EMUL_OP_SOUNDIN_CLOSE=0x7114;
static constexpr int ROMTYPE_NEWWORLD=1;
static int ROMType=ROMTYPE_NEWWORLD;
static bool MachineProfileIsNewWorld(){return true;}
// The extracted sifter branch prints a receipt only on New Classic (#2851); this
// fixture measures the product (NewWorld) bounds, so New Classic is off.
static bool MachineProfileIsNewClassic(){return false;}
static bool FindSifter(uint32,int16){return true;}
static uint32 Host2MacAddr(const uint8*){return 0;}
// #2847 B-prime staging maps a staged-copy pointer back to the guest address;
// no staging happens in this fixture, so it is the plain Host2MacAddr stub.
static uint32 ns_cl_host2mac(const uint8*){return 0;}
static void NsBootStackResourceWriter(...){}
'''

MAIN = r'''
int main(){
 const long page=sysconf(_SC_PAGESIZE);assert(page>0);
 auto mem=(uint8*)mmap(nullptr,3*page,PROT_NONE,MAP_PRIVATE|MAP_ANON,-1,0);
 assert(mem!=MAP_FAILED);uint8 *rw=mem+page;
 assert(mprotect(rw,page,PROT_READ|PROT_WRITE)==0);

 // Forward writes must not cross the declared tail even when the match fits.
 uint16 boot_tail[]={htons(0x4267),htons(0x3f01),htons(0x3f2a),htons(0x0006),htons(0x6100)};
 uint8 *p=rw+page-sizeof boot_tail;memcpy(p,boot_tail,sizeof boot_tail);
 boot_patch((uint16*)p,sizeof boot_tail);assert(!memcmp(p,boot_tail,sizeof boot_tail));
 uint16 boot_ok[8]={htons(0x4267),htons(0x3f01),htons(0x3f2a),htons(0x0006),htons(0x6100)};
 boot_patch(boot_ok,sizeof boot_ok);assert(ntohs(boot_ok[7])==M68K_EMUL_OP_NTRB_17_PATCH3);

 // Backward compatibility patches must not escape before resource_start.
 uint16 gpch_bad[]={htons(0x6618),htons(0x2278),htons(0x0134)};
 memcpy(rw,gpch_bad,sizeof gpch_bad);gpch650_patch((uint16*)rw,sizeof gpch_bad);
 assert(!memcmp(rw,gpch_bad,sizeof gpch_bad));
 uint16 gpch_ok[9]={0,0,0,0,0,0,htons(0x6618),htons(0x2278),htons(0x0134)};
 gpch650_patch(gpch_ok,sizeof gpch_ok);
 assert(ntohs(gpch_ok[0])==M68K_NOP&&ntohs(gpch_ok[3])==M68K_NOP&&ntohs(gpch_ok[6])==0x6018);

 // Fixed offsets must decline a short resource before the first load.
 p=rw+page-2;memset(p,0,2);nsrd_patch((uint16*)p,2);
 uint16 nsrd_ok[1310]={};nsrd_ok[(0x378+0x6c0)>>1]=htons(0x7c08);
 nsrd_ok[(0x37a+0x6c0)>>1]=htons(0x02a6);nsrd_patch(nsrd_ok,sizeof nsrd_ok);
 assert(ntohs(nsrd_ok[(0x378+0x6c0)>>1])==0x4e80);

 // Whole-resource replacements are all-or-nothing at their exact extents.
 p=rw+page-30;memset(p,0xa5,30);sifter_patch((uint16*)p,30);
 for(int i=0;i<30;i++)assert(p[i]==0xa5);
 uint16 sifter_ok[16]={};sifter_patch(sifter_ok,sizeof sifter_ok);
 assert(ntohs(sifter_ok[0])==0x4e56&&ntohs(sifter_ok[15])==0x0008);
 p=rw+page-(sizeof(sound_input_driver)-1);memset(p,0xa5,sizeof(sound_input_driver)-1);
 drvr_patch((uint16*)p,sizeof(sound_input_driver)-1);
 for(size_t i=0;i<sizeof(sound_input_driver)-1;i++)assert(p[i]==0xa5);
 alignas(uint16) uint8 drvr_ok[sizeof(sound_input_driver)]={};
 drvr_patch((uint16*)drvr_ok,sizeof drvr_ok);
 assert(!memcmp(drvr_ok,sound_input_driver,sizeof drvr_ok));

 // A late INIT signature cannot authorize its 23-word mutation footprint.
 p=rw+page-1208;memset(p,0,1208);uint16 *late=(uint16*)(p+1208-6);
 late[0]=htons(0x247c);late[1]=htons(0xf301);late[2]=htons(0x9000);
 init_patch((uint16*)p,1208);assert(ntohs(late[0])==0x247c);

 // A heap block's extent is its LOGICAL size, not the block size at p-8. Model
 // the PID63134 16-byte header: back-link, flags (low byte = correction),
 // block size, link; the next block's header follows at hdr + block size.
 // A ntrb signature ending at the logical tail would otherwise authorize its
 // p[7] store into that next header's back-link.
 alignas(16) uint8 arena[0x40+16]={};
 auto put32=[](uint8 *a,uint32 v){a[0]=v>>24;a[1]=v>>16;a[2]=v>>8;a[3]=v;};
 const uint8 next_hdr[16]={0x00,0xe0,0x75,0x70,0,0,0,0,0x00,0xfe,0xfd,0xf0,0x00,0xef,0xf8,0x60};
 for(int tail=0;tail<2;tail++){
  memset(arena,0,sizeof arena);
  put32(arena+4,0xab200006);put32(arena+8,0x40);put32(arena+12,0x3044);
  memcpy(arena+0x40,next_hdr,16);
  uint16 *payload=(uint16*)(arena+16);
  uint32 declared=0;
  const uint32 logical=ns_checkload_logical_size(0xab200006,0x40,&declared);
  assert(declared==0x40&&logical==0x40-12-6);
  const int m=tail?18:14;  // 18: match ends at the logical tail; 14: room for p[7]
  const uint16 sig[]={0x4267,0x3f01,0x3f2a,0x0006,0x6100};
  for(int i=0;i<5;i++)payload[m+i]=htons(sig[i]);
  boot_patch(payload,logical);
  assert(!memcmp(arena+0x40,next_hdr,16));
  // tail: payload[m+7] IS the next header's back-link, covered by the memcmp.
  if(!tail)assert(ntohs(payload[m+7])==M68K_EMUL_OP_NTRB_17_PATCH3);
 }
 // Inconsistent metadata (correction larger than the block) owns nothing.
 assert(ns_checkload_logical_size(0xab2000ff,0x40,nullptr)==0);
 assert(ns_checkload_logical_size(0,12,nullptr)==0);
 // The mask never widens the old extent: a 16 MiB-or-larger block reads small.
 assert(ns_checkload_logical_size(0,0x01000010,nullptr)==4);

 assert(munmap(mem,3*page)==0);
}
'''


def branch_body(text, marker):
    branch = text.index(marker)
    start = text.index('{', branch) + 1
    end, depth = start, 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end - 1]


class ResourcePatchBoundsTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        text = SOURCE.read_text()
        size_start = text.index('uint32 ns_checkload_logical_size(')
        size_end = text.index('\n}\n', size_start) + 3
        helper_start = text.index('static bool rsrc_word_span(')
        helper_end = text.index('\n', text.index('#define PS(', helper_start)) + 1
        driver_start = text.index('static const uint8 sound_input_driver[]')
        driver_end = text.index('\n};', driver_start) + 3
        branches = [
            ('boot_patch', "if (type == FOURCC('b','o','o','t') && id == 3) {"),
            ('gpch650_patch', "} else if (type == FOURCC('g','p','c','h') && id == 650) {"),
            ('nsrd_patch', "} else if (type == FOURCC('n','s','r','d') && id == 1) {"),
            ('sifter_patch', "} else if (type == FOURCC('s','i','f','t') || type == FOURCC('n','i','f','t')) {"),
            ('drvr_patch', "} else if (type == FOURCC('D','R','V','R') && (id == -16501 || id == -16500)) {"),
            ('init_patch', "} else if (type == FOURCC('I','N','I','T') && id == 1 && declared_size == (2416 >> 1)) {"),
        ]
        wrappers = []
        for name, marker in branches:
            body = branch_body(text, marker)
            wrappers.append(
                f'static void {name}(uint16 *p,uint32 size){{'
                'uint16 *resource_start=p;const uint32 header_size=size;'
                'uint32 type=0,resource_ea=0,handle_ea=0;int16 id=0;'
                f'{body}'
                '}'
            )
        cls.temporary = tempfile.TemporaryDirectory()
        source = Path(cls.temporary.name) / 'bounds.cpp'
        cls.binary = Path(cls.temporary.name) / 'bounds'
        source.write_text(PREFIX + text[size_start:size_end] + text[driver_start:driver_end] +
                          text[helper_start:helper_end] + ''.join(wrappers) + MAIN)
        result = subprocess.run(
            ['clang++', '-std=c++17', str(source), '-o', str(cls.binary)],
            capture_output=True, text=True, timeout=120)
        if result.returncode:
            raise RuntimeError(result.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def test_production_patch_extents_stop_at_resource_boundaries(self):
        result = subprocess.run([str(self.binary)], capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
