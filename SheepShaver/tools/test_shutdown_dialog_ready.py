#!/usr/bin/env python3
"""Actual copied-read dialog header controls; no CPU/S3 or guest shutdown claim."""
from pathlib import Path
import subprocess
import tempfile
import unittest
ROOT = Path(__file__).resolve().parents[1]
MUTANTS = {
 'disabled': ('!c.bytes[16] || c.bytes[17] == 255))', '!c.bytes[16] || false))'),
 'owner': ('be(c.bytes+4,4) != owner', '((void)owner, false)'),
 'replacement': ('!(target == next)', 'false'),
 'ticks': ('uint32_t(ticks-first) >= 30', 'uint32_t(ticks-first) >= 1'),
 'type7': ('item[12] == 4', '(item[12] == 4 || item[12] == 7)'),
 'duplicate': ('restart_matches != 1', 'restart_matches == 0'),
 'shutdown-title': ('if (!shutdown_title) return false;', 'if (false && !shutdown_title) return false;'),
}
FIXTURE = r'''
#include "ns_shutdown_dialog_ready.h"
#include <vector>
#include <cstdio>
#include <stdexcept>
#include <utility>
static std::vector<uint8_t> mem(0x10000);
static std::vector<std::pair<uint32_t,uint32_t>> denied;
static unsigned checks,reads;
#define CHECK(x) do {++checks;if(!(x))throw std::runtime_error(#x);}while(0)
static bool read(uint32_t a,uint8_t *b,uint32_t n){++reads;if(uint64_t(a)+n>mem.size())return false;for(auto d:denied)if(uint64_t(a)+n>d.first&&uint64_t(d.first)+d.second>a)return false;memcpy(b,mem.data()+a,n);return true;}
static void w(uint32_t a,uint32_t v,unsigned n){for(unsigned i=0;i<n;i++)mem[a+i]=uint8_t(v>>(8*(n-1-i)));}
static void title(uint32_t a,const char *s){w(a,strlen(s),1);memcpy(mem.data()+a+1,s,strlen(s));}
static void reset(){std::fill(mem.begin(),mem.end(),0);denied.clear();reads=0;w(0x6000,0x7000,4);w(0x7000,1,2);for(unsigned i=0;i<2;i++){uint32_t p=0x7002+i*14,h=0x8000+i*4,c=0x9000+i*0x200;w(p,h,4);w(p+8,20,2);w(p+10,100,2);w(p+12,4,1);w(h,c,4);w(c+4,0x3000,4);w(c+12,20,2);w(c+14,100,2);w(c+16,1,1);title(c+40,i?"Restart":"Shut Down");}}
static bool probe(ns_shutdown::Target &t,bool restart=false,int def=1){return ns_shutdown::probe(read,0x3000,0x6000,def,restart,t);}
int main(){try{ns_shutdown::Target t;reset();CHECK(probe(t));CHECK(t.action_item==1&&t.action_control.record==0x9000);CHECK(probe(t,true)&&t.action_item==2);
// A stable foreign default must not authorize Return, even with a nondefault
// Shut Down control present. Refusal preserves the caller's previous target.
for(const char *label:{"Save","Quit","Cancel","Restart","","Shut Down Now","shut down","Ausschalten"}){
 reset();title(0x9028,label);title(0x9228,"Shut Down");auto before=t;
 CHECK(!probe(t));CHECK(t==before);
}
reset();CHECK(!probe(t,false,2));title(0x9228,"Shut Down");CHECK(probe(t,false,2)&&t.default_item==2&&t.action_item==2);
for(auto f:std::vector<std::pair<uint32_t,uint32_t>>{{0x9010,0},{0x9011,255},{0x700e,0x84},{0x700e,7},{0x900a,16384}}){reset();w(f.first,f.second,f.first==0x900a?2:1);CHECK(!probe(t));}
reset();w(0x9004,0x4000,4);CHECK(!probe(t));reset();w(0x8000,0,4);CHECK(!probe(t));reset();w(0x6000,0,4);CHECK(!probe(t));for(unsigned n:{0xffffu,255u}){reset();w(0x7000,n,2);CHECK(!probe(t));}for(int n:{0,-1,3,256}){reset();CHECK(!probe(t,false,n));}
reset();title(0x9228,"Other");CHECK(!probe(t,true));reset();title(0x9028,"Restart");CHECK(!probe(t,true));reset();denied={{0x9229,7}};CHECK(!probe(t,true));
for(auto r:std::vector<std::pair<uint32_t,uint32_t>>{{0x6000,4},{0x7000,2},{0x7002,14},{0x8000,4},{0x9000,41},{0x9029,9}}){reset();denied={r};auto before=t;CHECK(!probe(t));CHECK(t==before);}
reset();title(0x9228,"Shut Down");memmove(mem.data()+0x7012,mem.data()+0x7010,14);w(0x700f,1,1);w(0x7010,'X',1);CHECK(probe(t,false,2));denied={{0x7011,1}};CHECK(!probe(t,false,2));
reset();w(0x7000,2,2);memcpy(mem.data()+0x701e,mem.data()+0x7010,14);w(0x701e,0x8008,4);w(0x8008,0x9400,4);memcpy(mem.data()+0x9400,mem.data()+0x9200,296);title(0x9428,"Sleep");w(0x9411,255,1);CHECK(probe(t,true));
ns_shutdown::Dwell d;reset();CHECK(probe(t));CHECK(!d.observe(t,100));for(unsigned i=0;i<100;i++)CHECK(!d.observe(t,100));CHECK(d.samples==1);CHECK(!d.observe(t,101));CHECK(!d.observe(t,129));CHECK(d.observe(t,130));auto next=t;next.action_control.record+=4;CHECK(!d.observe(next,160));CHECK(d.first==160);CHECK(d.observe(next,190));CHECK(!d.observe(next,180));CHECK(d.first==180);CHECK(d.observe(next,210));d.reset();CHECK(!d.active&&!d.samples);CHECK(!d.observe(t,0xfffffff0));CHECK(d.observe(t,0x0e));
reset();uint32_t v;unsigned before=reads;CHECK(!ns_shutdown::word(read,UINT32_MAX-2,v)&&reads==before);CHECK(!ns_shutdown::control(read,UINT32_MAX-2,0x3000,t.action_control));printf("PASS %u actual-header controls; guest lifecycle UNMEASURED\n",checks);return 0;}catch(const std::exception&e){fprintf(stderr,"FAIL %s\n",e.what());return 1;}}
'''
class ShutdownDialogReady(unittest.TestCase):
 def test_actual_header_and_mutants(self):
  header=(ROOT/'src/include/ns_shutdown_dialog_ready.h').read_text()
  with tempfile.TemporaryDirectory(prefix='ns-shutdown-ready-') as tmp:
   p=Path(tmp);(p/'fixture.cpp').write_text(FIXTURE)
   for name,change in [('production',None),*MUTANTS.items()]:
    text=header
    if change:
     old,new=change;self.assertEqual(text.count(old),1,name);text=text.replace(old,new)
    (p/'ns_shutdown_dialog_ready.h').write_text(text);binary=p/name
    result=subprocess.run(['clang++','-std=c++11','-Wall','-Wextra','-Werror','-I'+tmp,str(p/'fixture.cpp'),'-o',str(binary)],capture_output=True,text=True, timeout=120)
    self.assertEqual(result.returncode,0,result.stderr)
    result=subprocess.run([str(binary)],capture_output=True,text=True, timeout=30)
    self.assertEqual(result.returncode==0,name=='production',result.stdout+result.stderr)
    self.assertIn('actual-header controls' if name=='production' else 'FAIL',result.stdout if name=='production' else result.stderr)
    print(result.stdout.strip() if name=='production' else 'mutation rejected: '+name)
if __name__=='__main__':unittest.main()
