#!/usr/bin/env python3
"""Run actual SDL3 CLUT readers against a bounded synthetic guest RAM."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[4]
SOURCE=(ROOT/'SheepShaver/src/SDL/video_sdl3.cpp').read_text()
def function(marker):
 start=SOURCE.index(marker);brace=SOURCE.index('{',start);depth=1;end=brace+1
 while depth:
  depth+=(SOURCE[end]=='{')-(SOURCE[end]=='}');end+=1
 return SOURCE[start:end]

PREFIX=r'''
#include <cstdint>
#include <cassert>
#include <cstdio>
#include <cstring>
#define EMULATED_PPC 0
using uint8=uint8_t;using uint16=uint16_t;using uint32=uint32_t;using uint64=uint64_t;using int16=int16_t;
static uint32 RAMBase=0x10000000,RAMSize=4096;static uint8 ram[4096];static unsigned reads;
static uint64 ns_m18_natmem_emu_base=0;
static uint8 ReadMacInt8(uint32 a){assert(a>=RAMBase&&uint64_t(a)+1<=uint64_t(RAMBase)+RAMSize);reads++;return ram[a-RAMBase];}
static uint16 ReadMacInt16(uint32 a){assert(a>=RAMBase&&uint64_t(a)+2<=uint64_t(RAMBase)+RAMSize);reads++;a-=RAMBase;return uint16(ram[a])<<8|ram[a+1];}
static uint32 ReadMacInt32(uint32 a){return uint32(ReadMacInt16(a))<<16|ReadMacInt16(a+2);}
static void put16(uint32 a,uint16 v){a-=RAMBase;ram[a]=v>>8;ram[a+1]=v;}
static void put32(uint32 a,uint32 v){put16(a,v>>16);put16(a+2,v);}
static uint32 s_ns_bridge_clut[256],s_ns_bridge_clut_seed;static bool s_ns_bridge_clut_guest;
static void ns_bridge_build_clut(){}
'''
MAIN=r'''
int main(){
 const uint32 pm=RAMBase+0x100,handle=RAMBase+0x200,good=RAMBase+RAMSize-(8+256*8),bad=good+6;
 assert(ns_bridge_span_ok(good,8+256*8));assert(!ns_bridge_span_ok(bad,8+256*8));
 assert(!ns_bridge_span_ok(RAMBase-2,4));assert(!ns_bridge_span_ok(0xfffffffeULL+42,4));
 assert(ns_bridge_span_ok(RAMBase+RAMSize-4,4));assert(!ns_bridge_span_ok(RAMBase+RAMSize-2,4));
 put32(pm+0x2a,handle);put32(handle,good);put32(good,1);put16(good+4,0x8000);put16(good+6,255);
 uint32 out[256],seed=0;assert(ns_ati_read_live_clut(pm,out,&seed)&&seed==1);
 s_ns_bridge_clut_guest=false;ns_bridge_refresh_clut(pm);assert(s_ns_bridge_clut_guest);
 // Last ColorSpec starts in RAM but extends six bytes past its end.
 put32(handle,bad);put32(bad,2);put16(bad+4,0x8000);put16(bad+6,255);
 reads=0;assert(!ns_ati_read_live_clut(pm,out,&seed));assert(reads<20);
 s_ns_bridge_clut_guest=false;reads=0;ns_bridge_refresh_clut(pm);assert(!s_ns_bridge_clut_guest&&reads<20);
}
'''
class ClutBoundsTest(unittest.TestCase):
 def test_actual_readers_and_mutants(self):
  # This bounds fixture runs the production unarmed reader. The separate
  # test_ati_metadata_read fixture exercises its actual Coherent mapping branch.
  parts=[function(marker) for marker in (
   'static inline bool ns_bridge_span_ok(',
   'static inline uint32 ns_bridge_read_lowmem32(uint32 addr)\n{',
   'static bool ns_ati_read_metadata_bytes(',
   'static uint32 ns_ati_metadata_u32(',
   'static uint16 ns_ati_metadata_u16(',
   'static bool ns_ati_read_metadata_u32(',
   'static void ns_bridge_refresh_clut(',
   'static bool ns_ati_read_live_clut(')]
  code=PREFIX+'\n'.join(parts)+MAIN
  mutations=[('ns_bridge_span_ok(ct, 8u + (uint64_t)n * 8u)','ns_bridge_span_ok(ct, 8u + 255u * 8u + 2u)'),('ns_ati_read_metadata_bytes(ct + 8u, sizeof(table), table)','ns_ati_read_metadata_bytes(ct + 8u, 255u * 8u + 2u, table)')]
  with tempfile.TemporaryDirectory() as td:
   src,exe=Path(td)/'clut.cpp',Path(td)/'clut'
   for mutation in [None]+mutations:
    candidate=code if mutation is None else code.replace(*mutation)
    if mutation:self.assertNotEqual(candidate,code)
    src.write_text(candidate);built=subprocess.run(['clang++','-std=c++17',str(src),'-o',str(exe)],capture_output=True,text=True,timeout=120);self.assertEqual(built.returncode,0,built.stderr)
    run=subprocess.run([str(exe)],capture_output=True,text=True,timeout=30)
    if mutation:self.assertNotEqual(run.returncode,0,'truncated-table mutation survived')
    else:self.assertEqual(run.returncode,0,run.stderr)
if __name__=='__main__':unittest.main()
