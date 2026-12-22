#!/usr/bin/env python3
"""Execute production Product HLE bodies with explicit host seams.

The legacy resolver, guest execution and macOS metadata syscalls are mocked;
these tests do NOT assert architectural PP permission or real guest acceptance.
They exercise actual intent forwarding, nested result reacquisition, SheepString,
and Finder-info merging/copying. No guest_xlate dependency is admitted.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
INC = ROOT / 'SheepShaver/src/include'

def function(source, signature):
    start = source.index(signature)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]

def bodies():
    vm = (ROOT/'SheepShaver/src/machine/vm_guest_buffer.cpp').read_text()
    emul = (ROOT/'SheepShaver/src/emul_op.cpp').read_text()
    guard = (INC/'hle_guest_guard.h').read_text()
    mac = (ROOT/'SheepShaver/src/MacOSX/extfs_macosx.cpp').read_text()
    defs = (ROOT/'SheepShaver/src/include/extfs_defs.h').read_text()
    finfo = defs[defs.index('// Finder Flags'):defs.index('enum {\t// HFileParam')]
    finfo += '\nconst uint16 DEFAULT_FINDER_FLAGS = kHasBeenInited;\n'
    finfo += mac[mac.index('typedef uint8 FinderInfo'):mac.index('/*\n *  Finder info are kept')]
    finfo += mac[mac.index('struct ext2type {'):mac.index('// Get emulated Finder info',mac.index('struct ext2type {'))]
    finfo += '\n' + function(mac,'void get_finfo(') + '\n' + function(mac,'void set_finfo(')
    return {
        'trace':function((INC/'extfs.h').read_text(),'struct ExtFSSaveTraceCall')+';',
        'intent':function(vm,'uint8_t *vm_guest_buffer_host_access_ex('),
        'guard':function(guard,'static inline bool hle_guest_fields_ok_access('),
        'cases':'\n'.join(function(emul,s) for s in ['case OP_EXTFS_COMM: {','case OP_EXTFS_HFS: {']),
        'string':function((INC/'thunks.h').read_text(),'struct SheepString')+';',
        'finfo':finfo,
    }

PRELUDE = r'''
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdexcept>
#include <initializer_list>
#include "vm_guest_buffer.h"
#include "hle_guest_span.h"
using uint8=uint8_t;using uint16=uint16_t;using uint32=uint32_t;using int16=int16_t;
#define FOURCC(a,b,c,d) ((uint32(a)<<24)|(uint32(b)<<16)|(uint32(c)<<8)|uint32(d))
static unsigned checks;
#define CHECK(x) do {++checks;if(!(x)){fprintf(stderr,"FAIL line%d %s\n",__LINE__,#x);exit(2);}}while(0)
static uint8 ram[0x10000],rom[0x1000];
static uint32 pages[8]={0,0x1000,0x4000,0x6000,0x3000,0x5000,0x7000,0x8000};
static uint32 ROMBase=0x50000000;
#define ROM_AREA_SIZE 0x1000u
static unsigned resolves, reads, writes;static bool gate=true, denied=false, forbid_read=false, forbid_write=false;
static uint32 denied_page=0xffffffffu;
extern "C" int ns_m18_hle_guest_buffer_xlate_on(){return gate;}
// Exact policy seam: legacy host resolver, not architectural MMU/PP authority.
extern "C" uint8 *vm_guest_buffer_host_ex(uint32 a,uint32 n,int *r,uint32 *p,int *ar){
 ++resolves;if(r)*r=VMGB_SERVED_HOST_REGION;if(p)*p=0;if(ar)*ar=-1;
 if(!n || uint64_t(a)+n>0x100000000ULL){if(r)*r=n?VMGB_REFUSED_WRAP:VMGB_REFUSED_ZERO_LEN;return nullptr;}
 if(a>=ROMBase && uint64_t(a)+n<=uint64_t(ROMBase)+sizeof(rom))return rom+a-ROMBase;
 if(a>=0x8000 || uint64_t(a)+n>0x8000)return nullptr;
 for(unsigned i=0;i<n;i++)if((denied && ((a+i)>>12)==denied_page) || pages[(a+i)>>12]+((a+i)&4095)!=pages[a>>12]+(a&4095)+i)return nullptr;
 return ram+pages[a>>12]+(a&4095);
}
/* INTENT */
extern "C" int ns_hle_guest_fields_ok_access(int,uint32 a,uint32 n,int access){
 if(uint64_t(a)+n>0x100000000ULL)return 0;
 for(unsigned i=0;i<n;i++)if(!vm_guest_buffer_host_access_ex(a+i,1,access,nullptr,nullptr,nullptr))return 0;
 return 1;
}
#define NS_HLE_SITE(s) NS_HLE_SITE_##s
/* GUARD */
static uint8 ReadMacInt8(uint32 a){CHECK(!forbid_read);++reads;uint8 *p=vm_guest_buffer_host_access_ex(a,1,VMGB_ACCESS_READ,nullptr,nullptr,nullptr);CHECK(p);return *p;}
static uint16 ReadMacInt16(uint32 a){return uint16(ReadMacInt8(a))<<8|ReadMacInt8(a+1);}
static uint32 ReadMacInt32(uint32 a){return uint32(ReadMacInt16(a))<<16|ReadMacInt16(a+2);}
static void WriteMacInt8(uint32 a,uint8 v){CHECK(!forbid_write);++writes;uint8 *p=vm_guest_buffer_host_access_ex(a,1,VMGB_ACCESS_WRITE,nullptr,nullptr,nullptr);CHECK(p);*p=v;}
static void WriteMacInt16(uint32 a,uint16 v){WriteMacInt8(a,v>>8);WriteMacInt8(a+1,v);}
static void Host2Mac_memcpy(uint32 a,const void*p,size_t n){for(unsigned i=0;i<n;i++)WriteMacInt8(a+i,static_cast<const uint8*>(p)[i]);}
static uint8 *Mac2HostAddr(uint32){throw std::runtime_error("unsized-borrow");}
struct M68kRegisters {uint32 a[8];};
enum {OP_EXTFS_COMM=1,OP_EXTFS_HFS};
static unsigned calls;static uint32 seen[5];static unsigned mode;static M68kRegisters *current;
/* TRACE */
// Explicit disabled-diagnostic boundary: no guest reads, result writes or nested
// dispatch. Enabled observer behavior is covered by test_extfs_save_trace; the
// real EmulOp guards/handlers below must still enforce all buffer invariants.
static ExtFSSaveTraceCall ExtFSSaveTraceBegin(uint32,uint16 selector,uint32 pb,int16){return {0,0,pb,selector};}
static void ExtFSSaveTraceEnd(ExtFSSaveTraceCall call,int16,bool){CHECK(call.id==0);}
static void nested(){++calls;if(mode==1)pages[2]=0x9000;if(mode==2){denied=true;denied_page=2;}current->a[7]=0x3333;}
static int16 ExtFSComm(uint16 m,uint32 p,uint32 g){seen[0]=m;seen[1]=p;seen[2]=g;nested();return -42;}
static int16 ExtFSHFS(uint32 h,uint16 s,uint32 p,uint32 g,uint16 m){seen[0]=h;seen[1]=s;seen[2]=p;seen[3]=g;seen[4]=m;nested();return -43;}
static void execute_extfs(M68kRegisters *r,int selector){current=r;switch(selector){/* CASES */}}
struct SheepVar {unsigned reserved;explicit SheepVar(unsigned n):reserved(n){}uint32 addr()const{return 0x5000;}};
/* STRING */
static uint8 metadata_emu[16],metadata_fx[16],metadata_native[16],metadata_native_fx[16];
static uint8 saved_emu[16],saved_fx[16],saved_native[16],saved_native_fx[16];
static bool metadata_present,metadata_wants_fx,saved_has_fx;static unsigned metadata_writes;
static int64_t get_rfork_size(const char *) { return 0; }
static bool do_get_finfo(const char*,bool fx,bool,uint8*e,uint8*x,uint8*n,uint8*nx){metadata_wants_fx=fx;memcpy(e,metadata_emu,16);memcpy(x,metadata_fx,16);memcpy(n,metadata_native,16);memcpy(nx,metadata_native_fx,16);return metadata_present;}
static bool set_finfo_to_xattr(const char*,const uint8*e,const uint8*x){++metadata_writes;memcpy(saved_emu,e,16);saved_has_fx=x!=nullptr;if(x)memcpy(saved_fx,x,16);return true;}
static bool set_finfo_to_helper(const char*p,const uint8*e,const uint8*x){return set_finfo_to_xattr(p,e,x);}
static bool set_finfo_to_native(const char*,const uint8*n,const uint8*x,bool){++metadata_writes;memcpy(saved_native,n,16);CHECK(saved_has_fx==(x!=nullptr));if(x)memcpy(saved_native_fx,x,16);return true;}
#define abort() throw std::runtime_error("extent")
/* FINFO */
#undef abort
'''
MAIN = r'''
int main(){
 int reason=-1;uint32 pa=77;int arch=77;unsigned before=resolves;
 CHECK(!vm_guest_buffer_host_access_ex(0x1000,4,99,&reason,&pa,&arch));CHECK(reason==VMGB_REFUSED_INVALID_INTENT&&pa==0&&arch==-1&&resolves==before);
 for(int access:{VMGB_ACCESS_WRITE,VMGB_ACCESS_READWRITE}){
  CHECK(!vm_guest_buffer_host_access_ex(ROMBase,4,access,&reason,&pa,&arch));CHECK(reason==VMGB_REFUSED_ROM_WRITE);
  CHECK(!vm_guest_buffer_host_access_ex(ROMBase-2,4,access,&reason,&pa,&arch));
 }
 CHECK(vm_guest_buffer_host_access_ex(ROMBase,4,VMGB_ACCESS_READ,nullptr,nullptr,nullptr)==rom);
 CHECK(vm_guest_buffer_host_access_ex(0x2000,4,VMGB_ACCESS_WRITE,nullptr,nullptr,nullptr)==ram+0x4000);
 CHECK(!vm_guest_buffer_host_access_ex(0xffffffff,4,VMGB_ACCESS_WRITE,&reason,nullptr,nullptr)&&reason==VMGB_REFUSED_WRAP);
 CHECK(vm_guest_buffer_host_access_ex(0x2000,4,VMGB_ACCESS_UNKNOWN,nullptr,nullptr,nullptr)==ram+0x4000);
 for(int selector:{OP_EXTFS_COMM,OP_EXTFS_HFS})for(unsigned m=0;m<4;m++){
  pages[2]=0x4000;memset(ram,0x55,sizeof(ram));denied=false;mode=m;calls=0;
  M68kRegisters r={};r.a[7]=0x2000-(selector==OP_EXTFS_COMM?14:20);
  unsigned len=selector==OP_EXTFS_COMM?10:16;for(unsigned i=0;i<len;i++)WriteMacInt8(r.a[7]+4+i,i+1);
  if(m==3){denied=true;denied_page=2;}
  execute_extfs(&r,selector);
  CHECK(calls==(m==3?0u:1u));
  if(m==0)CHECK(ram[0x4000]==0xff&&ram[0x4001]==(selector==OP_EXTFS_COMM?0xd6:0xd5));
  else CHECK(ram[0x4000]==0x55&&ram[0x4001]==0x55);
  if(m==1)CHECK(ram[0x9000]==0xff&&ram[0x9001]==(selector==OP_EXTFS_COMM?0xd6:0xd5));
  if(m!=3){if(selector==OP_EXTFS_COMM)CHECK(seen[0]==0x090a&&seen[1]==0x05060708&&seen[2]==0x01020304);
   else CHECK(seen[0]==0x0d0e0f10&&seen[1]==0x0b0c&&seen[2]==0x0708090a&&seen[3]==0x03040506&&seen[4]==0x0102);}
 }
 denied=false;M68kRegisters wrap={};wrap.a[7]=0xfffffffc;calls=0;execute_extfs(&wrap,OP_EXTFS_COMM);CHECK(calls==0);execute_extfs(&wrap,OP_EXTFS_HFS);CHECK(calls==0);
 SheepString value("\005.Disk");CHECK(value.reserved==7&&!memcmp(ram+pages[5],"\005.Disk",7));
 SheepString empty("");CHECK(empty.reserved==1&&ram[pages[5]]==0);SheepString nil(nullptr);CHECK(nil.reserved==1&&ram[pages[5]]==0);
 // Backend-only discontiguous pages; frontend contiguous admission is unchanged.
 pages[2]=0x4000;const uint32 f=0x1ff8,x=0x3ff8;
 for(unsigned i=0;i<16;i++){metadata_emu[i]=0x20+i;metadata_fx[i]=0x40+i;metadata_native[i]=0x60+i;metadata_native_fx[i]=0x80+i;}
 for(bool dir:{false,true}){
  metadata_present=true;forbid_read=true;get_finfo("sample.pdf",f,x,dir);forbid_read=false;CHECK(metadata_wants_fx);
  for(unsigned i=0;i<16;i++){CHECK(ReadMacInt8(f+i)==((dir?(i==8||i==9):i<10)?metadata_native[i]:metadata_emu[i]));CHECK(ReadMacInt8(x+i)==metadata_fx[i]);}
  forbid_write=true;metadata_writes=0;set_finfo("sample.pdf",f,x,dir);CHECK(metadata_writes==2&&saved_has_fx);
  for(unsigned i=0;i<16;i++){CHECK(saved_emu[i]==ReadMacInt8(f+i));CHECK(saved_native[i]==((dir?(i==8||i==9):i<10)?saved_emu[i]:0));}
  memset(saved_native_fx,0x99,16);set_finfo("sample.pdf",f,0,dir);CHECK(!saved_has_fx);for(unsigned i=0;i<16;i++)CHECK(saved_native_fx[i]==0x99);forbid_write=false;
 }
 metadata_present=false;get_finfo("sample.pdf",f,0,false);CHECK(ReadMacInt32(f)==FOURCC('P','D','F',' '));CHECK(ReadMacInt32(f+4)==FOURCC('C','A','R','O'));CHECK(ReadMacInt16(f+8)==kHasBeenInited&&ReadMacInt32(f+10)==0xffffffff);
 get_finfo("sample.PDF",f,0,false);CHECK(ReadMacInt32(f)==FOURCC('P','D','F',' '));get_finfo("sample.pdf",f,0,true);CHECK(ReadMacInt32(f)==0&&ReadMacInt16(f+8)==0&&ReadMacInt32(f+10)==0);
 finfo_require_extent(0xfffffff0);bool caught=false;try{finfo_require_extent(0xfffffff1);}catch(...){caught=true;}CHECK(caught);
 printf("PRODUCT-HLE checks=%u PASS legacy_resolver=SEAM guest_PP=UNMEASURED\n",checks);
}
'''

def execute(parts):
    code=PRELUDE
    for key,body in parts.items(): code=code.replace('/* '+key.upper()+' */',body)
    with tempfile.TemporaryDirectory(prefix='product-hle-') as td:
        path=Path(td);(path/'test.cpp').write_text(code+MAIN)
        build=subprocess.run([os.environ.get('CXX','c++'),'-std=c++17','-Wall','-Wextra','-I',str(INC),str(path/'test.cpp'),'-o',str(path/'test')],capture_output=True,text=True, timeout=120)
        if build.returncode: raise AssertionError(build.stderr)
        return subprocess.run([str(path/'test')],capture_output=True,text=True, timeout=30)

class ProductBuffers(unittest.TestCase):
    def test_no_research_dependency(self):
        for name in ['SheepShaver/src/machine/vm_guest_buffer.cpp', 'SheepShaver/src/machine/hle_guest_span.cpp', 'SheepShaver/src/include/hle_guest_guard.h', 'SheepShaver/src/extfs.cpp']:
            text=(ROOT/name).read_text()
            self.assertNotIn('ns_xlate',text)
            self.assertNotIn('guest_xlate',text)
        text=(ROOT/'SheepShaver/src/extfs.cpp').read_text()
        self.assertNotIn('static inline bool ns_m18_hle_guest_buffer_xlate_on',text)
    def test_production_bodies(self):
        run=execute(bodies());self.assertEqual(run.returncode,0,run.stderr);print(run.stdout.strip())
    def test_mutations(self):
        original=bodies()
        mutations=[('intent','len && ROMBase &&','false && ROMBase &&'),
          ('cases','if (!hle_guest_fields_ok_access(NS_HLE_SITE(EXTFS_COMM_STACK), result_addr, 2, VMGB_ACCESS_WRITE)) break;',''),
          ('finfo','fxinfo ? nat_fxinfo : NULL, is_dir','nat_fxinfo, is_dir'),
          ('finfo','i < SIZEOF_FInfo; ++i','i < SIZEOF_FInfo - 1; ++i'),
          ('string','str ? strlen(str) + 1 : 1','strlen(str) + 1')]
        for key,old,new in mutations:
            with self.subTest(key=key,mutation=old):
                parts=original.copy();self.assertIn(old,parts[key]);parts[key]=parts[key].replace(old,new)
                run=execute(parts);self.assertNotEqual(run.returncode,0,'mutation survived: '+old)

if __name__=='__main__':unittest.main()
