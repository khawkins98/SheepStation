#!/usr/bin/env python3
"""Exercise actual SDL3 PixMap pointer walks against bounded synthetic RAM."""
from pathlib import Path
import subprocess,tempfile,unittest
ROOT=Path(__file__).resolve().parents[3]
s=(ROOT/'shared/SDL/video_sdl3.cpp').read_text()
a=s.index('static inline bool ns_bridge_span_ok(');b=s.index('\n}',a)+2;helper=s[a:b]
a=s.index('gdH = ns_bridge_read_lowmem32(',s.index('static void ns_display_bridge_tick(void)'));b=s.index('\n\n\t\tbaseAddr ',a);bridge=s[a:b]
a=s.index('uint32 gdH = ns_bridge_read_lowmem32(',s.index('static bool ns_ati_native_scanout_tick(void)'));b=s.index('\n\n\tconst uint32 base =',a);ati=s[a:b].replace('return s_ati_native_scanout_active;','return false;')
prefix=r'''
#include <cassert>
#include <cstdint>
#include <cstring>
using uint8=uint8_t;using uint32=uint32_t;
static uint32 RAMBase=0x10000000,RAMSize=4096,root;static uint8 ram[4096];
static uint32 ns_bridge_read_lowmem32(uint32){return root;}
static uint32 ReadMacInt32(uint32 a){assert(a>=RAMBase&&uint64_t(a)+4<=uint64_t(RAMBase)+RAMSize);a-=RAMBase;return uint32(ram[a])<<24|uint32(ram[a+1])<<16|uint32(ram[a+2])<<8|ram[a+3];}
static void put(uint32 a,uint32 v){a-=RAMBase;ram[a]=v>>24;ram[a+1]=v>>16;ram[a+2]=v>>8;ram[a+3]=v;}
'''
code=prefix+helper+'\nstatic bool bridge(){uint32 gdH=0,gd=0,pmH=0,pm=0;const char *bail=nullptr;do {\n'+bridge+'\n}while(false);return !bail;}\nstatic bool ati(){\n'+ati+'\nreturn true;}\n'+r'''
int main(){
 const uint32 good=RAMBase+0x100,gd=RAMBase+0x200,pmh=RAMBase+0x300,pm=RAMBase+0x400,end=RAMBase+RAMSize;
 root=good;put(good,gd);put(gd+0x16,pmh);put(pmh,pm);assert(bridge()&&ati());
 root=end-2;assert(!bridge()&&!ati());root=good;
 put(good,end-0x18);assert(!bridge()&&!ati());put(good,gd);
 put(gd+0x16,end-2);assert(!bridge()&&!ati());put(gd+0x16,pmh);
 put(pmh,end-0x20);assert(!bridge()&&!ati());
 put(pmh,pm);root=0xfffffffeu;assert(!bridge()&&!ati());
 root=RAMBase-2;assert(!bridge()&&!ati());
}
'''
class PixmapBoundsTest(unittest.TestCase):
 def test_actual_pointer_walks(self):
  mutations=[('ns_bridge_span_ok(gdH, 4)','ns_bridge_span_ok(gdH, 1)'),('ns_bridge_span_ok((uint64_t)gd + 0x16, 4)','ns_bridge_span_ok((uint64_t)gd + 0x16, 1)'),('ns_bridge_span_ok(pmH, 4)','ns_bridge_span_ok(pmH, 1)'),('ns_bridge_span_ok(pm, 0x22)','ns_bridge_span_ok(pm, 1)'),('ns_bridge_span_ok(pm, 0x26)','ns_bridge_span_ok(pm, 1)')]
  with tempfile.TemporaryDirectory() as td:
   p,e=Path(td)/'pixmap.cpp',Path(td)/'pixmap'
   for mutation in [None]+mutations:
    candidate=code if mutation is None else code.replace(*mutation)
    if mutation:self.assertNotEqual(candidate,code)
    p.write_text(candidate);build=subprocess.run(['clang++','-std=c++17',str(p),'-o',str(e)],capture_output=True,text=True,timeout=120);self.assertEqual(build.returncode,0,build.stderr)
    run=subprocess.run([str(e)],capture_output=True,text=True,timeout=30)
    if mutation:self.assertNotEqual(run.returncode,0,'width mutation survived '+mutation[0])
    else:self.assertEqual(run.returncode,0,run.stderr)
if __name__=='__main__':unittest.main()
