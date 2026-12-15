#!/usr/bin/env python3
"""Exercise the actual named CheckLoad recognizer with Pascal name lengths."""
from pathlib import Path
import subprocess
import tempfile
import unittest

FIXTURE = '#include <cstdint>\n#include <cstring>\n#include <cassert>\n#include <cstdio>\n#include <arpa/inet.h>\nusing uint8=uint8_t;using uint16=uint16_t;using uint32=uint32_t;using uintptr=uintptr_t;\n#define D(x)\n#define FOURCC(a,b,c,d) ((uint32(a)<<24)|(uint32(b)<<16)|(uint32(c)<<8)|uint32(d))\nstatic uint8 rom[32];static uint8 *ROMBaseHost=rom;static constexpr uint32 ROM_SIZE=16;static constexpr uint16 M68K_NOP=0x4e71;\nstatic bool test_soundin=false;static inline bool SoundInFeatureEnabled(){return test_soundin;}\nstatic const uint8 sound_input_driver[36]={0x4d,0x00};\n\n@@SEARCH@@\n@@NAMED@@\nint main(){\n const char literal[]=".AFPTranslator";const uint8 pat[]={0x3a,0x2e,0,0x0a,0x55,0x4f,0x3e,0xb8,0x02,0x8e,0x30,0x1f,0x48,0xc0,0x24,0x40,0x20,0x40};\n for(unsigned n=0;n<=15;n++){char name[20]={};name[0]=n;memcpy(name+1,literal,n<14?n:14);if(n==15)name[15]=\'X\';uint8 payload[64]={};memcpy(payload+2,pat,sizeof pat);\n CheckLoad(FOURCC(\'D\',\'R\',\'V\',\'R\'),name,payload,sizeof payload);assert((payload[6]==0x30)==(n==14));}\n const char soundin[]=".AppleSoundInput";\n for(int en=0;en<=1;en++){test_soundin=(en==1);for(unsigned n=0;n<=17;n++){char name[24]={};name[0]=n;memcpy(name+1,soundin,n<16?n:16);if(n==17)name[17]=\'X\';uint8 payload[64]={};CheckLoad(FOURCC(\'D\',\'R\',\'V\',\'R\'),name,payload,sizeof payload);assert((payload[0]==0x4d)==(en==1&&n==16));}}\n puts("named resource exact match and prefix controls pass");\n}'

class NamedResourceMatchTest(unittest.TestCase):
 def test_exact_name_and_prefixes(self):
  source=(Path(__file__).resolve().parents[1] / "rsrc_patches.cpp").read_text()
  def extract(needle):
   start=source.index(needle);pos=source.index("{",start)+1;depth=1
   while depth:
    depth+=(source[pos]=="{")-(source[pos]=="}");pos+=1
   return source[start:pos]
  case=FIXTURE.replace("@@SEARCH@@",extract("static uint32 find_rsrc_data("))
  case=case.replace("@@NAMED@@",extract("void CheckLoad(uint32 type, const char *name, uint8 *p, uint32 size)"))
  with tempfile.TemporaryDirectory() as td:
   path=Path(td)/"test.cpp";exe=Path(td)/"test";path.write_text(case)
   subprocess.run(["clang++","-std=c++17",str(path),"-o",str(exe)],check=True,timeout=120)
   subprocess.run([str(exe)],check=True,timeout=30)
if __name__=="__main__":unittest.main()
