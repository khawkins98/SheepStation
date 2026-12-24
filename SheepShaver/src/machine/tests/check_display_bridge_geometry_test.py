#!/usr/bin/env python3
"""Exercise the real 8-bit bridge geometry checks without a guest or SDL."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[4]
SOURCE = ROOT / 'SheepShaver/src/SDL/video_sdl3.cpp'

class DisplayBridgeGeometryTest(unittest.TestCase):
 def test_row_extent_and_mutation(self):
  text = SOURCE.read_text()
  start = text.index('int gw = gRight - gLeft, gh = gBottom - gTop;', text.index('static void ns_display_bridge_tick(void)'))
  end = text.index('\n\n\t\t// `the_buffer`', start)
  block = text[start:end]
  source = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
static const char *check(int gw0,int gh0,int rowBytes,uint32_t baseAddr,uint32_t RAMBase,uint32_t RAMSize){
 int gRight=gw0,gLeft=0,gBottom=gh0,gTop=0;const char *bail=nullptr;
 do {
''' + block + r'''
 } while(false);return bail;
}
// Null-safe comparison: a pre-fix source returns nullptr (accepted) where the
// fixed source bails, and that must fail as an assertion, not crash strcmp.
static bool is(const char *got,const char *want){return got&&!strcmp(got,want);}
int main(){
 assert(check(8,2,8,100,0,116)==nullptr);
 assert(check(7,2,8,100,0,116)==nullptr);
 assert(is(check(9,2,8,100,0,116),"row-too-short"));
 assert(is(check(8,2,8,100,0,115),"extent-unmapped"));
 assert(is(check(0,2,8,100,0,116),"geometry<=0"));
 // The 32-bit RAM end is exactly 4 GiB; add before narrowing would wrap.
 assert(check(256,1,256,0xffffff00u,0x80000000u,0x80000000u)==nullptr);
 assert(is(check(256,2,256,0xffffff00u,0x80000000u,0x80000000u),"extent-unmapped"));
}
'''
  old='if (gw > rowBytes) { bail = "row-too-short"; break; }'
  with tempfile.TemporaryDirectory() as td:
   path,exe=Path(td)/'bridge.cpp',Path(td)/'bridge'
   for mutant in (0,1,2):
    candidate=source if mutant==0 else source.replace(old,'(void)0;') if mutant==1 else source.replace('((uint64_t)RAMBase + (uint64_t)RAMSize)', '(uint64_t)(RAMBase + RAMSize)')
    if mutant:self.assertNotEqual(candidate,source)
    path.write_text(candidate)
    build=subprocess.run(['clang++','-std=c++17',str(path),'-o',str(exe)],capture_output=True,text=True,timeout=120)
    self.assertEqual(build.returncode,0,build.stderr)
    run=subprocess.run([str(exe)],capture_output=True,text=True,timeout=30)
    if mutant:self.assertNotEqual(run.returncode,0,'extent mutation survived')
    else:self.assertEqual(run.returncode,0,run.stderr)

if __name__=='__main__':unittest.main()
