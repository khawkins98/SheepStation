#!/usr/bin/env python3
"""Production CheckLoad pattern search at an inaccessible payload boundary."""
from pathlib import Path
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1] / 'rsrc_patches.cpp'
PREFIX = r'''
#include <cstdint>
#include <cstring>
#include <cassert>
#include <sys/mman.h>
#include <unistd.h>
#include <arpa/inet.h>
#define D(x)
static constexpr uint16_t M68K_RTS=0x4e75;
using uint8=uint8_t; using uint32=uint32_t; using uint16=uint16_t; using uintptr=uintptr_t;
static unsigned low_reads;
static uint16 ReadMacInt16(uint32 a){assert(a==0x3f6);++low_reads;return 4;}
'''
MAIN = r'''
int main(int argc,char **argv){
 assert(argc==2);long page=sysconf(_SC_PAGESIZE);assert(page>0);
 auto mem=(uint8*)mmap(nullptr,16*page,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
 assert(mem!=MAP_FAILED);uint8 *edge=mem+15*page;assert(mprotect(edge,page,PROT_NONE)==0);
 // Actual scod -16465 recognizer: the resource may be shorter than its pattern.
 const uint8 pattern[]={0x4e,0x56,0,0,0x48,0xe7,3,0x18,0x2c,0x2e,0,0x10};
 if(!strcmp(argv[1],"code")){
  const uint8 code_pattern[]={0x2d,0x78,3,0x4e,0xff,0xf8,0x20,0x6e,0xff,0xf8};
  uint8 *payload=edge-25024;memset(payload,0xa5,25024);
  memcpy(payload+25024-sizeof code_pattern,code_pattern,sizeof code_pattern);
  code_patch((uint16*)payload,25024);assert(low_reads==0);
  memset(payload,0xa5,25024);const uint32 base=25024-0x82;
  memcpy(payload+base,code_pattern,sizeof code_pattern);
  payload[base+0x1a]=0x60;payload[base+0x1b]=0x5e;
  payload[base+0x80]=0x70;payload[base+0x81]=0;
  code_patch((uint16*)payload,25024);assert(low_reads==1);
  assert(payload[base+0x1a]==0x60&&payload[base+0x1b]==0x64);
 }else if(!strcmp(argv[1],"short")){
  for(uint32 n=0;n<sizeof pattern;++n){
   uint8 *payload=edge-n;memcpy(payload,pattern,n);
   assert(find_rsrc_data(payload,n,pattern,sizeof pattern)==0);
  }
 }else{
  uint8 *payload=edge-32;memset(payload,0xa5,32);
  memcpy(payload+20,pattern,sizeof pattern);
  assert(find_rsrc_data(payload,32,pattern,sizeof pattern)==20); // final legal offset
  assert(find_rsrc_data(payload,32,pattern,sizeof pattern,20)==20);
  scod_patch((uint16_t*)payload,32);
  assert(payload[20]==0x70 && payload[21]==0 && payload[22]==0x4e && payload[23]==0x75);
  memcpy(payload+20,pattern,sizeof pattern);
  assert(find_rsrc_data(payload,32,pattern,sizeof pattern,21)==0);
  assert(find_rsrc_data(payload,32,pattern,sizeof pattern,UINT32_MAX)==0);
  assert(find_rsrc_data(payload,31,pattern,sizeof pattern)==0); // truncated tail
  memcpy(payload+4,pattern,sizeof pattern);
  assert(find_rsrc_data(payload,32,pattern,sizeof pattern)==4); // first match
  assert(find_rsrc_data(payload,32,pattern,sizeof pattern,5)==20);
  assert(find_rsrc_data(edge,0,edge,0)==0); // no read for empty pattern
  assert(find_rsrc_data(payload,32,pattern,0,1)==0);
  memcpy(payload,pattern,sizeof pattern);
  assert(find_rsrc_data(payload,sizeof pattern,pattern,sizeof pattern)==0);
  // Offset zero retains the existing not-found/zero-match sentinel convention.
 }
 assert(munmap(mem,16*page)==0);
}
'''


class ResourceSearchTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        text = SOURCE.read_text()
        start = text.index('static uint32 find_rsrc_data(')
        end = text.index('\n}', start) + 2
        cls.temporary = tempfile.TemporaryDirectory()
        source = Path(cls.temporary.name) / 'search.cpp'
        cls.binary = Path(cls.temporary.name) / 'search'
        branch = text.index("} else if (type == FOURCC('s','c','o','d') && id == -16465) {")
        body_start = text.index('{', branch) + 1
        body_end, depth = body_start, 1
        while depth:
            depth += (text[body_end] == '{') - (text[body_end] == '}')
            body_end += 1
        wrapper = ('static void scod_patch(uint16_t *p,uint32 size){'
                   'uint32 base;uint16_t *p16;' + text[body_start:body_end-1] + '}')
        branch = text.index("} else if (type == FOURCC('C','O','D','E') && id == 27 && declared_size == 25024) {")
        body_start = text.index('{', branch) + 1
        body_end, depth = body_start, 1
        while depth:
            depth += (text[body_end] == '{') - (text[body_end] == '}')
            body_end += 1
        wrapper += ('static void code_patch(uint16 *p,uint32 size){'
                    'uint32 base;' + text[body_start:body_end-1] + '}')
        source.write_text(PREFIX + text[start:end] + wrapper + MAIN)
        p = subprocess.run(['clang++', '-std=c++17', str(source), '-o', str(cls.binary)],
                           capture_output=True, text=True, timeout=120)
        if p.returncode:
            raise RuntimeError(p.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def check(self, mode):
        p = subprocess.run([str(self.binary), mode], capture_output=True, text=True, timeout=30)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)

    def test_code27_extended_match_footprint(self):
        self.check('code')

    def test_short_resources_never_read_guard_page(self):
        self.check('short')

    def test_inclusive_tail_start_offset_and_zero_conventions(self):
        self.check('bounds')


if __name__ == '__main__':
    unittest.main()
