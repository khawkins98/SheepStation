#!/usr/bin/env python3
"""Run the production single-owner queue observers against bounded guest RAM.

No emulator, Apple assets, guest traps, or image I/O. Queue order, sibling
VCBs sharing the owner's refnum, missing/partial registration and invalid spans
are deterministic inputs.

#38: the owner is installed at a FREE unit chosen by the production picker
(compiled in below), never unit 62. With 128 unit-table entries and nothing
installed, that is unit 127 (refnum -128). Unit 62 may hold another driver
(.AppleCD on app Macs); the owner must leave it alone and Unix must be labelled
with the owner's refnum. A pre-mutation refusal falls back to the classic path.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def function(source, name):
    match = re.search(r"^(?:static )?(?:bool|void|int|int16|uint32) " + name + r"\([^;]*?\)\s*\{", source, re.M)
    if not match:
        raise ValueError(name)
    brace = source.index("{", match.start())
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[match.start():end]


PRELUDE = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "extfs_unit62_state.h"
using uint32=uint32_t; using uint16=uint16_t; using int16=int16_t;
enum { DiskRefNum=-63, EMULATOR_ID_2=25185, dsQLink=6, dsQDrive=12,
       dsQRefNum=14, dsQFSID=16, qLink=0, SIZEOF_DrvSts=30 };
static std::vector<uint8_t> ram(65536);
static bool disk_driver_opened=false;
static int16 DiskDrvrRefNum=DiskRefNum;
struct disk_drive_info {
 void *fh; uint32 status; int num; bool host_window; std::string path;
};
using drive_vec=std::vector<disk_drive_info>;
static drive_vec drives;
struct DiskVolumeState { bool installed; int16 drive; };
static bool DiskVolumeStateForPath(const char *p, DiskVolumeState *s) {
 for (auto &d:drives) if (d.path==p) { s->installed=d.status!=0; s->drive=d.num; return true; }
 return false;
}
static bool ns_m18_queue_pointer_valid(uint32 p,uint32 n) { return p && uint64_t(p)+n<=ram.size(); }
static uint16 ReadMacInt16(uint32 p) { return (ram.at(p)<<8)|ram.at(p+1); }
static uint32 ReadMacInt32(uint32 p) { return (uint32(ReadMacInt16(p))<<16)|ReadMacInt16(p+2); }
static uint32 ns_m18_read_68k_lowmem32(uint32 p) { return ReadMacInt32(p); }
static void put16(uint32 p,uint16 v) { ram.at(p)=v>>8; ram.at(p+1)=v; }
static void put32(uint32 p,uint32 v) { put16(p,v>>16); put16(p+2,v); }
static void ns_disk_read_vcb_name(uint32 p,char *s,unsigned n) {
 if (!n) return;
 unsigned k=ram.at(p+0x2c); if(k>=n) k=n-1;
 memcpy(s,ram.data()+p+0x2d,k); s[k]=0;
}
static void vcb(uint32 p,int drive,int ref,int fsid,const char *name,uint32 next) {
 put32(p,next); put16(p+8,0x4244); put16(p+0x48,drive);
 put16(p+0x4a,ref); put16(p+76,fsid);
 ram.at(p+0x2c)=strlen(name); memcpy(ram.data()+p+0x2d,name,strlen(name));
}
static void dqe(uint32 status,int drive,int ref,int fsid,uint32 next) {
 put32(status+dsQLink,next); put16(status+dsQDrive,drive);
 put16(status+dsQRefNum,ref); put16(status+dsQFSID,fsid);
}
'''

MAIN = r'''
int main() {
 drives.push_back({reinterpret_cast<void*>(1),16000,2,false,"owned-work"});
 assert(!DiskRestoreEmptyDriver(-95));
 drives.clear();
 assert(!DiskRestoreEmptyDriver(-63)&&!DiskRestoreEmptyDriver(0));
 assert(!disk_driver_opened&&DiskDrvrRefNum==-63);
 assert(DiskRestoreEmptyDriver(-95)&&disk_driver_opened&&DiskDrvrRefNum==-95);
 assert(!DiskRestoreEmptyDriver(-94)&&DiskDrvrRefNum==-95);
 disk_driver_opened=false;
 // The shared observers are refnum-generic: Unix and Work share whatever refnum the
 // owner holds. -63 is the historical value; -128 is a #38 free-unit owner.
 for(int16 R:{int16(-63),int16(-128)})
 for(bool unix_first:{false,true}) {
  std::fill(ram.begin(),ram.end(),0); drives.clear();
  vcb(4096,1,R,25185,"Unix",unix_first?8192:0);
  vcb(8192,2,R,0,"Work",unix_first?0:4096);
  put32(0x358,unix_first?4096:8192);
  dqe(12000,1,R,25185,16000+dsQLink);
  dqe(16000,2,R,0,0); put32(0x30a,12000+dsQLink);
  drives.push_back({reinterpret_cast<void*>(1),16000,2,false,"owned-work"});
  char name[32]; int16 drive=0;
  assert(DiskRegisteredVolumesMatchRefNum(R));
  assert(DiskFindMountedVolumeForPath("owned-work",R,&drive,name,sizeof(name)));
  assert(drive==2 && !strcmp(name,"Work"));
  assert(DiskFindExtfsVolume(R,&drive,name,sizeof(name)));
  assert(drive==1 && !strcmp(name,"Unix"));
  put16(8192+0x48,3);
  assert(!DiskFindMountedVolumeForPath("owned-work",R,&drive,name,sizeof(name)));
  put16(8192+0x48,2); put16(8192+76,25185);
  assert(!DiskFindMountedVolumeForPath("owned-work",R,&drive,name,sizeof(name)));
  put16(8192+76,0); put16(12000+dsQFSID,0);
  assert(!DiskFindExtfsVolume(R,&drive,name,sizeof(name)));
  put16(12000+dsQFSID,25185); put16(16000+dsQRefNum,-95);
  assert(!DiskRegisteredVolumesMatchRefNum(R));
  put16(16000+dsQRefNum,R);
  drives[0].host_window=true; assert(!DiskRegisteredVolumesMatchRefNum(R));
  drives[0].host_window=false;
  // Open can succeed while the second backend's allocation fails. Refuse all publication.
  drives.push_back({reinterpret_cast<void*>(2),0,-1,false,"partial"});
  assert(!DiskRegisteredVolumesMatchRefNum(R));
  drives.pop_back(); drives[0].status=0; drives[0].num=-1;
  assert(DiskBackendsAwaitFreshRegistration());
  disk_driver_opened=true; assert(!DiskBackendsAwaitFreshRegistration());
  disk_driver_opened=false; drives[0].status=16000;
  assert(!DiskBackendsAwaitFreshRegistration());
  drives[0].status=65530; assert(!DiskRegisteredVolumesMatchRefNum(R));
 }
 // #38: owner at -128. Observers accept the actual refnum and reject -63.
 for(bool unix_first:{false,true}) {
  std::fill(ram.begin(),ram.end(),0); drives.clear();
  vcb(4096,1,-128,25185,"Unix",unix_first?8192:0);
  vcb(8192,2,-128,0,"Work",unix_first?0:4096);
  put32(0x358,unix_first?4096:8192);
  dqe(12000,1,-128,25185,16000+dsQLink);
  dqe(16000,2,-128,0,0); put32(0x30a,12000+dsQLink);
  drives.push_back({reinterpret_cast<void*>(1),16000,2,false,"owned-work"});
  char name[32]; int16 drive=0;
  assert(DiskFindExtfsVolume(-128,&drive,name,sizeof(name)) && drive==1);
  assert(!DiskFindExtfsVolume(-63,&drive,name,sizeof(name)));
  assert(DiskRegisteredVolumesMatchRefNum(-128));
  assert(!DiskRegisteredVolumesMatchRefNum(-63));
  assert(!DiskFindMountedVolumeForPath("owned-work",-63,&drive,name,sizeof(name)));
  // A stale classic -63 label on either Unix's VCB or its DQE is not the owner's Unix.
  put16(4096+0x4a,-63);
  assert(!DiskFindExtfsVolume(-128,&drive,name,sizeof(name)));
  assert(!DiskFindExtfsVolume(-63,&drive,name,sizeof(name)));
  put16(4096+0x4a,-128); put16(12000+dsQRefNum,-63);
  assert(!DiskFindExtfsVolume(-128,&drive,name,sizeof(name)));
  assert(!DiskFindExtfsVolume(-63,&drive,name,sizeof(name)));
  // Both labels -63 (the classic path) is a match only for a -63 query.
  put16(4096+0x4a,-63);
  assert(DiskFindExtfsVolume(-63,&drive,name,sizeof(name)));
  assert(!DiskFindExtfsVolume(-128,&drive,name,sizeof(name)));
 }
 // +76 must be in bounds: the previous +0x4c span would accept this truncated VCB.
 put32(0x358,65536-77); int16 drive=0; char name[32];
 assert(!DiskFindExtfsVolume(-63,&drive,name,sizeof(name)));
 assert(!DiskFindExtfsVolume(-128,&drive,name,sizeof(name)));
 return 0;
}
'''


class SharedOwnerQueues(unittest.TestCase):
    def test_actual_production_observers(self):
        source = (ROOT / "src/disk.cpp").read_text()
        names = ["DiskRestoreEmptyDriver", "disk_find_shared_volume", "DiskBackendsAwaitFreshRegistration",
                 "DiskRegisteredVolumesMatchRefNum", "DiskFindMountedVolumeForPath",
                 "DiskFindExtfsVolume"]
        body = "\n".join(function(source, name) for name in names)
        with tempfile.TemporaryDirectory(prefix="shared-owner-") as temp:
            path = Path(temp)
            cpp = path / "fixture.cpp"
            cpp.write_text(PRELUDE + body + MAIN)
            subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            "-I", str(ROOT / "src/include"), str(cpp), "-o", str(path / "fixture")],
                           check=True, capture_output=True, text=True, timeout=30)
            subprocess.run([str(path / "fixture")], check=True, timeout=30)


INSTALL_PRELUDE = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include "extfs_unit62_state.h"
using uint8=uint8_t; using uint16=uint16_t; using uint32=uint32_t;
using uint64=uint64_t; using int16=int16_t; using uintptr=uintptr_t;
static const uint32 RAMBase=0, RAMSize=65536, ROMBase=0x50000000;
static std::vector<uint8> ram(RAMSize);
static bool stale=false;
static unsigned driver_writes=0;
static uint16 ReadMacInt16(uint32 p) { assert(!stale); return (ram.at(p)<<8)|ram.at(p+1); }
static uint32 ReadMacInt32(uint32 p) { return (uint32(ReadMacInt16(p))<<16)|ReadMacInt16(p+2); }
static void WriteMacInt8(uint32 p,unsigned v) { assert(!stale); ram.at(p)=v; }
static void WriteMacInt16(uint32 p,unsigned v) { assert(!stale); ram.at(p)=v>>8; ram.at(p+1)=v; }
static void WriteMacInt32(uint32 p,uint32 v) { if(p==0x2100)++driver_writes; WriteMacInt16(p,v>>16); WriteMacInt16(p+2,v); }
static void Host2Mac_memcpy(uint32 p,const void *s,unsigned n) { assert(!stale); memcpy(ram.data()+p,s,n); }
struct M68kRegisters { uint32 a[8],d[8]; };
static uint32 sheep_next=32768;
template<unsigned N> struct SheepArray { uint32 p; SheepArray():p(sheep_next) { sheep_next+=N+16; } uint32 addr()const{return p;} };
struct SheepString { uint32 p; explicit SheepString(const char *s):p(sheep_next) { sheep_next+=strlen(s)+16; Host2Mac_memcpy(p,s,strlen(s)+1); } uint32 addr()const{return p;} };
static void Mac2Host_memcpy(void *dst,uint32 p,unsigned n){
 assert(!stale&&uint64(p)+n<=RAMSize);memcpy(dst,ram.data()+p,n);
}
static const uint8 disk_driver[64]={0x6f,0x04}, DiskIcon[258]={};
static const uint16 DiskDriverFlags=0x6f04;
static int16 DiskDrvrRefNum=-63;
static uint32 DiskIconAddr=0, sony_offset=0;
static bool newworld=true, exact_rom=true, configured=true, policy=true;
static bool driver_open=false, backend_ready=true, backend_registered=true;
static unsigned trap_count=0, installs=0, opens=0, allocations=0, picks=0;
static int16 installed_ref=0;
static std::string mode;
static bool MachineProfileIsNewWorld(){return newworld;}
static bool RomCompatIsV0228(){return exact_rom;}
static bool MachineFrontierGate(const char *s){assert(!strcmp(s,"NS_EXTFS_DISK_UNIT62"));return policy;}
[[maybe_unused]] static const char *PrefsFindString(const char *s){assert(!strcmp(s,"extfs"));return configured?"owned-shared":"false";}
static bool ss_extfs_has_roots(void){return configured;}
static bool DiskDriverIsOpen(){return driver_open;}
static bool DiskRestoreEmptyDriver(int16 refnum){
 if(driver_open||!backend_ready)return false;
 driver_open=true;DiskDrvrRefNum=refnum;return true;
}
static bool DiskBackendsAwaitFreshRegistration(){return backend_ready&&!driver_open;}
static bool DiskRegisteredVolumesMatchRefNum(int16 r){assert(r==installed_ref&&r!=-63);return backend_registered;}
static uint32 DiskRelocateIcon(){DiskIconAddr=0x1800;return DiskIconAddr;}
// The production picker is compiled in (renamed); this wrapper only counts calls.
static int16 ns_disk_classic_pick_refnum_real(void);
static int16 ns_disk_classic_pick_refnum(){++picks;return ns_disk_classic_pick_refnum_real();}
// 128 entries at 0x400 with nothing installed: the picker's first free unit is 127.
static const uint32 OWNER_SLOT=0x400+127*4, UNIT62_SLOT=0x400+62*4;
[[maybe_unused]] static const int16 OWNER_REF=-128;
static void occupy_unit62(){ // another driver (.AppleCD on app Macs) at -63
 WriteMacInt32(UNIT62_SLOT,0x3000);WriteMacInt32(0x3000,0x3100);WriteMacInt16(0x3100+dCtlRefNum,-63);
}
[[maybe_unused]] static void fill_units(bool keep62_free){
 for(uint32 u=0;u<128;++u) if(!(keep62_free&&u==62)&&!ReadMacInt32(0x400+u*4)) WriteMacInt32(0x400+u*4,0x3000);
}
static void DiskDumpVolumeQueues(const char*){}
static unsigned extfs_probes=0;
static void ns_disk_classic_extfs_probe(const char*){++extfs_probes;}
static int DiskGuestHfsVolumeCount(){return 1;}
struct DiskVolumeState { bool installed=false,host_window=false,read_only=false; int16 drive=0; };
static bool DiskVolumeStateForPath(const char*,DiskVolumeState*){return false;}
static bool DiskAttachHostVolume(const char*,bool){return mode!="attach-fail";}
static bool DiskFindVolumeForRefNum(int16,int16*,char*,unsigned){return false;}
static bool DiskFindMountedVolumeForPath(const char*,int16,int16*,char*,unsigned){return false;}
static void DiskResetGuestDriverState(bool clear){driver_open=false;if(clear)DiskIconAddr=0;}
static int g_extfs_unit62_state=-1;
static time_t g_extfs_unit62_mounted_at=0;
enum { EXTFS_UNIT62_ST_UNREAD=-1 };
void ns_extfs_disk_unit62_reset(void);
void ns_disk_classic_nw_install_tick(void);
static void Execute68kTrap(uint16 trap,M68kRegisters *r) {
 ++trap_count;
 if (trap==0xa71e) {
  ++allocations; r->a[0]=0x1000+allocations*512; r->d[0]=0xbeef0000;
  if(mode=="alloc-fail"&&allocations==1)r->a[0]=0;
  if(mode=="icon-fail"&&allocations==2)r->a[0]=0;
  if(mode=="alloc-error"&&allocations==1)r->d[0]=-108;
  if(mode=="alloc-span"&&allocations==1)r->a[0]=65530;
  if(mode=="nested"&&allocations==1){unsigned n=trap_count;ns_disk_classic_nw_install_tick();assert(trap_count==n);}
  if(mode=="occupied-after-alloc"&&allocations==2)WriteMacInt32(OWNER_SLOT,0x2000);
  if(mode=="reset-alloc"&&allocations==1){ns_extfs_disk_unit62_reset();stale=true;}
 } else if(trap==0xa43d) {
  ++installs; installed_ref=(int16)r->d[0]; r->d[0]=0xbeef0000;
  WriteMacInt32(0x400+(~installed_ref&0xffff)*4,0x2000);
  WriteMacInt32(0x2000,mode=="dce-span"?65520:0x2100);
  WriteMacInt16(0x2100+dCtlRefNum,mode=="install-wrong-ref"?-95:installed_ref);
  if(mode=="install-error")r->d[0]=-21;
  if(mode=="install-empty")WriteMacInt32(OWNER_SLOT,0);
  if(mode=="handle-span")WriteMacInt32(OWNER_SLOT,65535);
  if(mode=="reset-install"){ns_extfs_disk_unit62_reset();stale=true;}
 } else if(trap==0xa029) {
  WriteMacInt16(0x220,mode=="lock-error"?-109:0);
  if(mode=="lock-d0-error")r->d[0]=-109;
  if(mode=="lock-a0-clobber")r->a[0]=0xdeadbeef;
  if(mode=="lock-swap")WriteMacInt32(OWNER_SLOT,0x2004);
  if(mode=="reset-lock"){ns_extfs_disk_unit62_reset();stale=true;}
 } else if(trap==0xa000) {
  ++opens; uint32 pb=r->a[0]; r->d[0]=0x0f530000; driver_open=true;
  WriteMacInt16(pb+ioResult,0); WriteMacInt16(pb+ioRefNum,installed_ref);
  WriteMacInt16(0x2100+dCtlFlags,DiskDriverFlags|0x20);
  if(mode=="open-error"||mode=="idle-owner-failed"){r->d[0]=-1;WriteMacInt16(pb+ioResult,-1);}
  if(mode=="wrong-open")WriteMacInt16(pb+ioRefNum,-94);
  if(mode=="open-latch")driver_open=false;
  if(mode=="closed-dce")WriteMacInt16(0x2100+dCtlFlags,DiskDriverFlags);
  if(mode=="wrong-flags")WriteMacInt16(0x2100+dCtlFlags,(DiskDriverFlags|0x20)&~0x0100);
  if(mode=="wrong-dce-ref")WriteMacInt16(0x2100+dCtlRefNum,-95);
  if(mode=="wrong-owner")WriteMacInt32(0x2100+dCtlDriver,0x9999);
  if(mode=="partial-backend")backend_registered=false;
  if(mode=="reset-open"){ns_extfs_disk_unit62_reset();stale=true;}
 } else assert(false);
}
'''

INSTALL_MAIN = r'''
int main(int argc,char **argv) {
 assert(argc==2);mode=argv[1];
 setenv("NS_EXTFS_SINGLE_DISK_OWNER","1",1);setenv("NS_M18_DISK_CLASSIC","1",1);
 setenv("NS_M18_DISK_CLASSIC_DELAY","0",1);unsetenv("NS_M18_DISK_CLASSIC_IMAGE");
 unsetenv("NS_M18_DISK_CLASSIC_EXTFS_PROBE");
 if(mode=="attach-fail")setenv("NS_M18_DISK_CLASSIC_IMAGE","owned-work",1);
 WriteMacInt32(0x11c,0x400);WriteMacInt16(0x1d2,128);
 if(mode.rfind("resume-",0)==0){
  if(mode=="resume-classic")unsetenv("NS_EXTFS_SINGLE_DISK_OWNER");
  ns_shared_disk_owner_status(0x0922);
  occupy_unit62();
  auto put=[](uint32 unit,uint32 h,uint32 d,uint32 stub){
   WriteMacInt32(0x400+unit*4,h);WriteMacInt32(h,d);
   WriteMacInt32(d+dCtlDriver,stub);WriteMacInt16(d+dCtlFlags,DiskDriverFlags|0x20);
   WriteMacInt16(d+dCtlRefNum,~unit);Host2Mac_memcpy(stub,disk_driver,sizeof(disk_driver));
  };
  put(94,0x2400,0x2500,0x2600);
  if(mode=="resume-duplicate")put(93,0x2700,0x2800,0x2900);
  if(mode=="resume-closed")WriteMacInt16(0x2500+dCtlFlags,DiskDriverFlags);
  if(mode=="resume-mismatch")WriteMacInt16(0x2500+dCtlRefNum,-94);
  if(mode=="resume-table")WriteMacInt32(0x11c,RAMSize-1);
  if(mode=="resume-busy")backend_ready=false;
  if(mode=="resume-foreign")WriteMacInt8(0x2600+sizeof(disk_driver)-1,1);
  if(mode=="resume-span")WriteMacInt32(0x2500+dCtlDriver,RAMSize-1);
  const auto saved=ram;
  for(int n=0;n<3;++n){
   ns_disk_classic_snapshot_restored();
   if(mode=="resume-reset"){ns_extfs_disk_unit62_reset();ns_shared_disk_owner_status(0x0922);}
   ns_disk_classic_nw_install_tick();ns_disk_classic_nw_install_tick();
   if(mode=="resume-foreign"||mode=="resume-span"||mode=="resume-reset"){
    assert(installs==1&&opens==1&&DiskDrvrRefNum==OWNER_REF);return 0;
   }
   assert(ram==saved&&trap_count==0&&picks==0);
   if(mode!="resume-ok"&&mode!="resume-classic"){
    assert(!driver_open&&ns_shared_disk_owner_status(0x0922)==NS_SHARED_OWNER_FAILED);return 0;
   }
   assert(driver_open&&DiskDrvrRefNum==-95);
   assert(ns_shared_disk_owner_status(0x0922)==(mode=="resume-ok"?NS_SHARED_OWNER_VERIFIED:NS_SHARED_OWNER_OFF));
   ns_extfs_disk_unit62_reset();ns_shared_disk_owner_status(0x0922);
  }
  return 0;
 }
 if(mode=="gate-off")unsetenv("NS_EXTFS_SINGLE_DISK_OWNER");
 if(mode=="other-rom")exact_rom=false;
 if(mode=="other-profile")newworld=false;
 if(mode=="no-extfs")configured=false;
 if(mode=="policy-off")policy=false;
 if(mode=="classic-off")setenv("NS_M18_DISK_CLASSIC","0",1);
 uint16 sysv=mode=="identity-wait"?0:mode=="other-os"?0x0921:0x0922;
 const bool excluded=mode=="gate-off"||mode=="other-rom"||mode=="other-profile"||
  mode=="no-extfs"||mode=="policy-off"||mode=="classic-off"||mode=="other-os";
 // #38 pre-mutation refusals: FALLBACK to the classic path, never FAILED.
 const bool fallback=mode=="no-free-unit"||mode=="only-unit62-free"||
  mode=="unit-table-unreadable"||mode=="backends-stale"||mode=="attach-fail";
 const bool verified=mode=="success"||mode=="nested"||mode=="lock-a0-clobber"||
  mode=="unit62-occupied"||mode.rfind("status-",0)==0;
 assert(ns_shared_disk_owner_status(sysv)==(excluded?NS_SHARED_OWNER_OFF:NS_SHARED_OWNER_WAIT));
 // Unit 62 occupied by another driver no longer blocks the owner (#38).
 if(mode=="unit62-occupied"||mode=="occupied-after-alloc"||mode=="no-free-unit")occupy_unit62();
 if(mode=="no-free-unit")fill_units(false);
 if(mode=="only-unit62-free")fill_units(true);
 if(mode=="unit-table-unreadable")WriteMacInt16(0x1d2,0);
 if(mode=="backends-stale")backend_ready=false;
 const uint32 unit62_before=ReadMacInt32(UNIT62_SLOT);
 ns_disk_classic_nw_install_tick();ns_disk_classic_nw_install_tick();
 if(mode.rfind("reset-",0)==0) {
  assert(stale);assert(g_shared_owner_generation==2);
  assert(g_shared_owner.phase==NS_SHARED_OWNER_WAIT&&g_shared_owner_sysv==0);
  return 0; // every guest read/write after the trap's reset would assert above
 }
 // Nothing in any mode may touch unit 62.
 assert(ReadMacInt32(UNIT62_SLOT)==unit62_before);
 if(excluded){
  assert(g_shared_owner.phase==NS_SHARED_OWNER_WAIT);
  assert(picks==(newworld&&mode!="classic-off"?1u:0u));
  assert(ExtFSUnixDriveRefNum()==-63);
  if(mode=="gate-off"){
   // Disabled decision is cached per boot generation and invalidated on reset.
   setenv("NS_EXTFS_SINGLE_DISK_OWNER","1",1);
   assert(!ns_shared_disk_owner_requested());
   ns_extfs_disk_unit62_reset();
   assert(ns_shared_disk_owner_requested());
   unsetenv("NS_EXTFS_SINGLE_DISK_OWNER");
   assert(!ns_shared_disk_owner_requested());
  }
  return 0;
 }
 if(mode=="identity-wait"){assert(trap_count==0&&picks==0);return 0;}
 if(fallback){
  assert(g_shared_owner.phase==NS_SHARED_OWNER_FALLBACK);
  assert(ns_shared_disk_owner_status(0x0922)==NS_SHARED_OWNER_OFF);
  assert(ExtFSUnixDriveRefNum()==-63);
  if(mode=="attach-fail")assert(picks==0&&trap_count==0);
  else if(mode=="backends-stale"){
   // Classic path runs exactly as with the owner off: one unchecked install at a free unit.
   assert(picks==2&&installs==1&&installed_ref==OWNER_REF);
  } else if(mode=="unit-table-unreadable") assert(picks==1&&trap_count==0);
  else assert(picks==2&&trap_count==0); // no unit for the owner, none for classic either
 } else if(verified){
  assert(g_shared_owner.phase==NS_SHARED_OWNER_VERIFIED);
  assert(installed_ref==OWNER_REF&&installs==1&&opens==1&&picks==1);
  assert(g_shared_owner.refnum==OWNER_REF&&DiskDrvrRefNum==OWNER_REF);
  assert(ns_shared_disk_owner_status(0x0922)==NS_SHARED_OWNER_VERIFIED);
  assert(ExtFSUnixDriveRefNum()==OWNER_REF); // Unix is labelled with the owner's unit
  if(mode=="status-accRun")WriteMacInt16(0x2100+dCtlFlags,(DiskDriverFlags|0xa0)&~0x2000);
  if(mode=="status-closed")WriteMacInt16(0x2100+dCtlFlags,DiskDriverFlags);
  if(mode=="status-ref")WriteMacInt16(0x2100+dCtlRefNum,-95);
  if(mode=="status-ref63")WriteMacInt16(0x2100+dCtlRefNum,-63);
  if(mode=="status-flags")WriteMacInt16(0x2100+dCtlFlags,(DiskDriverFlags|0x20)&~0x0200);
  if(mode=="status-handle")WriteMacInt32(OWNER_SLOT,0x2004);
  if(mode=="status-span")WriteMacInt32(0x2000,65520);
  if(mode.rfind("status-",0)==0){
   const bool still=mode=="status-accRun";
   assert(ns_shared_disk_owner_status(0x0922)==(still?NS_SHARED_OWNER_VERIFIED:NS_SHARED_OWNER_FAILED));
   assert(ExtFSUnixDriveRefNum()==(still?OWNER_REF:-63));
  }
 }else{
  assert(g_shared_owner.phase==NS_SHARED_OWNER_FAILED);
  assert(picks==1); // post-mutation failure: no second slot, no classic retry
  assert(ExtFSUnixDriveRefNum()==-63); // never labels Unix with a failed owner's unit
 }
 if(mode=="install-wrong-ref")assert(driver_writes==0);
 unsigned count=trap_count;ns_disk_classic_nw_install_tick();assert(trap_count==count); // no retry
 return 0;
}
'''


def installer_fixture_source(source=None):
    source = source if source is not None else (ROOT / "src/rom_patches.cpp").read_text()
    defs = (ROOT / "src/include/macos_util.h").read_text(encoding="latin-1")
    names = ["dCtlDriver", "dCtlFlags", "dCtlPosition", "dCtlRefNum", "ioNamePtr",
         "ioPermssn", "ioResult", "ioRefNum", "SIZEOF_IOParam"]
    constants = "enum { noErr=0, DiskRefNum=-63," + ",".join(
        name + "=" + re.search(r"\b"+name+r"\s*=\s*(\d+)", defs)[1] for name in names) + "};\n"
    globals_start = source.index("static uint32 g_shared_owner_generation")
    globals_end = source.index("uint32 ns_shared_disk_owner_generation", globals_start)
    states_start = source.index("static bool g_disk_classic_restore_pending")
    states_end = source.index("void ns_disk_classic_nw_install_tick", states_start)
    body = source[globals_start:globals_end] + "\n".join(function(source, name) for name in [
        "ns_shared_disk_owner_generation", "ns_shared_disk_owner_requested",
        "ns_shared_owner_ram", "ns_shared_owner_slot", "ns_shared_disk_owner_status",
        "ExtFSUnixDriveRefNum"])
    body += "\n" + function(source, "ns_disk_classic_pick_refnum").replace(
        "ns_disk_classic_pick_refnum(void)", "ns_disk_classic_pick_refnum_real(void)", 1)
    body += "\n" + function(source, "ns_shared_owner_preflight")
    body += "\n" + function(source, "ns_shared_owner_fall_back")
    body += "\n" + function(source, "ns_disk_classic_allocate_icon")
    body += "\n" + function(source, "ns_disk_classic_install_at")
    body += "\n" + function(source, "InstallDiskClassicNW")
    # The production declaration supplies the default argument to the legacy caller.
    body = "static uint32 ns_disk_classic_install_at(int16,bool=false);\n" + body
    body += "\n" + function(source, "ns_disk_classic_env_int")
    body += "\n" + source[states_start:states_end]
    body += "\n" + function(source, "ns_disk_classic_nw_install_tick")
    body += "\n" + function(source, "ns_extfs_disk_unit62_reset")
    return constants + INSTALL_PRELUDE + body


IDLE_PRELUDE = r'''
#define EMULATED_PPC 1
static unsigned depth=1, idle_calls=0, extfs_installs=0;
static uint16 g_detected_sysv=0x0922;
static bool g_boot_emitted=true,g_ready_emitted=false;
enum { EXTFS_IDLE_DISABLED,EXTFS_IDLE_ARMED,EXTFS_IDLE_INSTALLING,EXTFS_IDLE_MOUNTED,EXTFS_IDLE_FAILED };
static int g_newworld_extfs_state=EXTFS_IDLE_DISABLED;
static bool idlestat_on=false;
static uint64_t idlestat_t0_ns=0,idlestat_last_ns=0,idlestat_report_ns=0,
 idlestat_cpu0_ns=0,idlestat_cpu_last_ns=0,idlestat_calls=0,idlestat_prefoff=0,
 idlestat_evtpending=0,idlestat_slept=0,idlestat_sleep_ns=0,idlestat_report_calls=0,
 idlestat_hist[8]={};
static uint64_t idlestat_clock_ns(clockid_t){return 0;}
static void idlestat_dump(){}
static bool PrefsFindBool(const char*){return false;}
static bool MachineProfileIsNewClassic(){return false;}
static inline bool ns_guest_clock_armed(){return false;}
static inline bool ns_guest_clock_idle_relax_armed(){return false;}
static inline void ns_guest_clock_idle_begin(uint64_t){}
static inline void ns_guest_clock_idle_end(){}
static inline void ns_cpu_pace_idle_begin(){}
static inline void ns_cpu_pace_idle_end(){}
extern "C" unsigned ns_m18_cpu_execute_depth(){return depth;}
static void force_altivec_idle_service(){++idle_calls;}
static void ns_m18_memsize_legacy_idle_rebase(){}
static void e2e_emit_idle_signals(){}
static void ns_nm_queue_idle(){}
static void file_mapping_gestalt_idle_service(){}
static void ns_extfs_disk_unit62_tick(bool){}
static void VideoServiceDynamicMode(uint32){}
static void ns_m18_disk_newworld_mount_tick(){}
static void NsIiBootDiskReceiptTick(bool){}
static void ns_disk_volume_probe_tick(){}
static void e2e_check_host_shutdown(){}
static int InterruptFlags=0;
enum { INTFLAG_ADB=1 };
static void ClearInterruptFlag(int){}
static void PkTicksRefresh(){}
static void ADBInterrupt(){}
namespace ns_process_census { static void guest_census(){} static void guest_foreground_snapshot(){} }
namespace ns_ui_dialog_text { static void guest_dialog_text(){} }
static void ui_introspect_service(void(*)(),void(*)(),void(*)()){}
static void ns_ui_snapshot_mailbox_service_idle(void(*)(),void(*)(),void(*)()){}
static void idle_wait(){}
static bool ss_extfs_is_mounted(){return mode=="idle-restored";}
static int16 extfs_label=0;
static bool DiskFindExtfsVolume(int16 refnum,int16 *drive,char*,unsigned){
 assert(refnum==extfs_label);*drive=1;return true;}
static void ns_idle_time_service(uint32);
static bool InstallExtFS(){
 ++extfs_installs;
 extfs_label=ExtFSUnixDriveRefNum(); // the production label InstallExtFS stamps on AddDrive
 if(mode=="idle-nested") {
  unsigned n=idle_calls;ns_idle_time_service(0);assert(idle_calls==n);
 }
 if(mode=="idle-reset"){
  ns_extfs_disk_unit62_reset();g_detected_sysv=0;
  g_newworld_extfs_state=EXTFS_IDLE_DISABLED;stale=true;
 }
 return true;
}
'''

IDLE_MAIN = r'''
int main(int argc,char **argv){
 assert(argc==2);mode=argv[1];
 unsetenv("NS_IDLE_STAT");setenv("NS_EXTFS_SINGLE_DISK_OWNER","1",1);
 setenv("NS_M18_DISK_CLASSIC","1",1);setenv("NS_M18_DISK_CLASSIC_DELAY","0",1);
 unsetenv("NS_M18_DISK_CLASSIC_IMAGE");unsetenv("NS_M18_DISK_CLASSIC_EXTFS_PROBE");
 WriteMacInt32(0x11c,0x400);WriteMacInt16(0x1d2,128);
 if(mode=="idle-restored"){
  unsetenv("NS_EXTFS_SINGLE_DISK_OWNER");
  // A restored guest already has a Unix mount. Neither idle may reinstall it.
  ns_idle_time_service(0);ns_idle_time_service(0);
  assert(idle_calls==2&&extfs_installs==0&&g_newworld_extfs_state==EXTFS_IDLE_MOUNTED);
  return 0;
 }
 if(mode=="idle-other-os"){
  g_detected_sysv=0x0921;depth=2;ns_idle_time_service(0);
  assert(idle_calls==1); // ordinary nested idle is preserved outside supported scope
  ns_idle_time_service(0);assert(picks==1&&extfs_installs==1&&extfs_label==-63);return 0;
 }
 if(mode=="idle-gate-off"){
  unsetenv("NS_EXTFS_SINGLE_DISK_OWNER");depth=2;ns_idle_time_service(0);
  assert(idle_calls==1);ns_idle_time_service(0);
  assert(picks==1&&extfs_installs==1&&extfs_label==-63);return 0;
 }
 if(mode=="idle-depth"){
  depth=2;ns_idle_time_service(0);assert(idle_calls==0&&trap_count==0&&extfs_installs==0);
  depth=1;
 }
 if(mode=="idle-wait"){
  g_detected_sysv=0;ns_idle_time_service(0);ns_idle_time_service(0);
  assert(trap_count==0&&extfs_installs==0);g_detected_sysv=0x0922;
 }
 // #38: the app-Mac case (another driver at unit 62), no usable unit (pre-mutation
 // FALLBACK), and an owner that fails after installing (FAILED). Unix appears in all three.
 const bool fallback=mode=="idle-no-free-unit", failed=mode=="idle-owner-failed";
 if(mode=="idle-unit62-occupied"||fallback)occupy_unit62();
 if(fallback)fill_units(false);
 const uint32 unit62_before=ReadMacInt32(UNIT62_SLOT);
 ns_idle_time_service(0);assert(extfs_installs==0&&installs==0);
 ns_idle_time_service(0);assert(extfs_installs==0&&installs==(fallback?0u:1u));
 assert(g_shared_owner.phase==(fallback?NS_SHARED_OWNER_FALLBACK:
  failed?NS_SHARED_OWNER_FAILED:NS_SHARED_OWNER_VERIFIED));
 ns_idle_time_service(0);assert(extfs_installs==0&&g_newworld_extfs_state==EXTFS_IDLE_ARMED);
 ns_idle_time_service(0);assert(extfs_installs==1);
 if(mode=="idle-reset"){
  assert(stale&&g_shared_owner.phase==NS_SHARED_OWNER_WAIT);
  assert(g_newworld_extfs_state==EXTFS_IDLE_DISABLED);return 0;
 }
 assert(g_newworld_extfs_state==EXTFS_IDLE_MOUNTED);
 assert(extfs_label==(fallback||failed?int16(-63):OWNER_REF));
 assert(ReadMacInt32(UNIT62_SLOT)==unit62_before);
 ns_idle_time_service(0);
 assert(extfs_installs==1&&installs==(fallback?0u:1u)&&picks==(fallback?2u:1u));
 return 0;
}
'''


TICK_PRELUDE = r'''
enum { EXTFS_UNIT62_ST_OFF=0, EXTFS_UNIT62_ST_WAIT=1, EXTFS_UNIT62_ST_DONE=2 };
static volatile uint32_t ns_lowmem_zero_suspended=0;
static bool ns_coherent_vmon_active=false;
static unsigned put_aways=0, census_arms=0;
static bool MachineProfileIsNewClassic(){return false;}
static bool DiskFindDriveQueueRefNum(int16 r,int16 *d){assert(r==-63);*d=1;return true;} // Unix at -63
static int DiskVolumeCount(){return 0;}
static void DiskCallCensusArm(int16){++census_arms;}
static void ns_extfs_unit62_put_away(){++put_aways;}
'''

TICK_MAIN = r'''
int main(int argc,char **argv){
 assert(argc==2);mode=argv[1];
 setenv("NS_EXTFS_SINGLE_DISK_OWNER","1",1);setenv("NS_M18_DISK_CLASSIC","1",1);
 setenv("NS_M18_DISK_CLASSIC_DELAY","0",1);unsetenv("NS_M18_DISK_CLASSIC_IMAGE");
 unsetenv("NS_M18_DISK_CLASSIC_EXTFS_PROBE");
 setenv("NS_EXTFS_DISK_UNIT62_PROBE","2",1); // probes must stay off for a failed owner
 setenv("NS_EXTFS_DISK_UNIT62_DELAY","0",1);
 WriteMacInt32(0x11c,0x400);WriteMacInt16(0x1d2,128);
 assert(ns_shared_disk_owner_status(0x0922)==NS_SHARED_OWNER_WAIT); // latches the request
 if(mode=="tick-verified"){
  ns_disk_classic_nw_install_tick();ns_disk_classic_nw_install_tick();
  assert(g_shared_owner.phase==NS_SHARED_OWNER_VERIFIED);
 } else if(mode=="tick-fallback") g_shared_owner.phase=NS_SHARED_OWNER_FALLBACK;
 else { g_shared_owner.phase=NS_SHARED_OWNER_FAILED; driver_open=true; }
 if(mode=="tick-failed-unit62-live")occupy_unit62();
 if(mode=="tick-failed-install-withheld"){
  // Only reachable if admission order changed: classic disarmed after the request latched.
  setenv("NS_M18_DISK_CLASSIC","0",1);driver_open=false;
 }
 const unsigned installs_before=installs;
 ns_extfs_disk_unit62_tick(true);ns_extfs_disk_unit62_tick(true);
 assert(installs==installs_before&&census_arms==0);
 const unsigned legacy_probes=extfs_probes+put_aways;
 if(mode=="tick-verified"){
  // The owner backs Unix at its own unit; nothing labelled -63 needs the hand-back.
  assert(ns_lowmem_zero_suspended==0&&legacy_probes==0&&g_extfs_unit62_state==-1);
 } else if(mode=="tick-failed-unit62-live"){
  assert(ns_lowmem_zero_suspended==0&&legacy_probes==0); // .AppleCD backs -63
 } else if(mode=="tick-failed-install-withheld"){
  assert(ns_lowmem_zero_suspended==0&&legacy_probes==0);
 } else if(mode=="tick-fallback"){
  // Ordinary classic path: REFUSE_CLASSIC hands [$0] back, probes are the classic opt-in.
  assert(ns_lowmem_zero_suspended==1&&extfs_probes==1&&put_aways==1);
 } else {
  // FAILED + empty unit 62: Unix carries -63, so [$0] goes back to the historical reseed.
  assert(ns_lowmem_zero_suspended==1&&legacy_probes==0);
 }
 return 0;
}
'''


class SharedOwnerInstallation(unittest.TestCase):
    def test_actual_installer_status_reset_and_tick(self):
        fixture_source = installer_fixture_source()
        modes = ["resume-ok", "resume-classic", "resume-duplicate", "resume-mismatch",
                 "resume-closed", "resume-table", "resume-busy", "resume-foreign", "resume-span", "resume-reset",
                 "success", "nested", "unit62-occupied", "occupied-after-alloc", "alloc-fail",
                 "icon-fail", "alloc-error", "alloc-span", "install-error", "install-empty",
                 "handle-span", "dce-span", "install-wrong-ref", "lock-error", "lock-d0-error", "lock-a0-clobber", "lock-swap", "open-error",
                 "wrong-open", "open-latch", "closed-dce", "wrong-flags", "wrong-dce-ref",
                 "wrong-owner", "partial-backend", "reset-alloc", "reset-install", "reset-lock",
                 "reset-open", "gate-off", "other-rom", "other-profile", "no-extfs", "policy-off",
                 "classic-off", "other-os", "identity-wait", "status-accRun", "status-closed",
                 "status-ref", "status-ref63", "status-flags", "status-handle", "status-span",
                 "no-free-unit", "only-unit62-free", "unit-table-unreadable", "backends-stale",
                 "attach-fail"]
        with tempfile.TemporaryDirectory(prefix="shared-installer-") as temp:
            path = Path(temp)
            cpp = path / "fixture.cpp"
            cpp.write_text(fixture_source + INSTALL_MAIN)
            result = subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                     "-I", str(ROOT / "src/include"), str(cpp), "-o", str(path / "fixture")],
                                    capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr)
            for mode in modes:
                with self.subTest(mode=mode):
                    result = subprocess.run([str(path / "fixture"), mode], capture_output=True, text=True, timeout=30)
                    self.assertEqual(result.returncode, 0, result.stderr)

    def test_unit62_tick_hands_zero_back_for_failed_owner(self):
        source = (ROOT / "src/rom_patches.cpp").read_text()
        body = function(source, "ns_extfs_disk_unit62_tick")
        with tempfile.TemporaryDirectory(prefix="shared-tick-") as temp:
            path = Path(temp)
            cpp = path / "fixture.cpp"
            text = installer_fixture_source() + TICK_PRELUDE + body + TICK_MAIN
            cpp.write_text(text)
            result = subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                     "-I", str(ROOT / "src/include"), str(cpp), "-o", str(path / "fixture")],
                                    capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr)
            for mode in ["tick-failed-unit62-empty", "tick-failed-unit62-live",
                         "tick-failed-install-withheld", "tick-fallback", "tick-verified"]:
                with self.subTest(mode=mode):
                    result = subprocess.run([str(path / "fixture"), mode], capture_output=True, text=True, timeout=30)
                    self.assertEqual(result.returncode, 0, result.stderr)
            # The FAILED hand-back, the withheld install and the skipped probes must each bite.
            mutations = [
                ("if (owner_status != NS_SHARED_OWNER_OFF && !owner_failed) {",
                 "if (owner_status != NS_SHARED_OWNER_OFF) {", "tick-failed-unit62-empty"),
                ("if (v == NS_UNIT62_INSTALL && owner_failed) {", "if (false) {",
                 "tick-failed-install-withheld"),
                ("if (probe >= 1 && !owner_failed)", "if (probe >= 1)", "tick-failed-unit62-empty"),
            ]
            for index, (before, after, mode) in enumerate(mutations):
                with self.subTest(mutation=mode, index=index):
                    self.assertEqual(body.count(before), 1)
                    cpp = path / ("m%d.cpp" % index)
                    binary = path / ("m%d" % index)
                    cpp.write_text(installer_fixture_source() + TICK_PRELUDE + body.replace(before, after) + TICK_MAIN)
                    result = subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                             "-I", str(ROOT / "src/include"), str(cpp), "-o", str(binary)],
                                            capture_output=True, text=True, timeout=30)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    result = subprocess.run([str(binary), mode], capture_output=True, text=True, timeout=5)
                    self.assertNotEqual(result.returncode, 0, "Unsafe production mutation escaped the fixture")

    def test_removed_install_guards_are_rejected(self):
        source = (ROOT / "src/rom_patches.cpp").read_text()
        mutations = [
            ("if (checked && generation != g_shared_owner_generation) return 0;", "", "reset-open"),
            ("same_generation && DiskRegisteredVolumesMatchRefNum(refnum)",
             "same_generation && (DiskRegisteredVolumesMatchRefNum(refnum) || true)", "partial-backend"),
            ("(int16)ReadMacInt16(initial_dce + dCtlRefNum) != refnum ||", "", "install-wrong-ref"),
            # #38: status must re-check the DCE names the recorded owner unit.
            ("(int16)ReadMacInt16(dce + dCtlRefNum) != g_shared_owner.refnum ||", "", "status-ref"),
            # #38: a verified owner must move the Unix label to its own unit.
            ("\t\treturn g_shared_owner.refnum;\n", "\t\treturn (int16)DiskRefNum;\n", "unit62-occupied"),
            # #38: the picker must keep skipping unit 62, or the classic fallback would take it.
            ("\t\tif (unit == (uint32)~DiskRefNum)\n\t\t\tcontinue;", "\t\tif (false)\n\t\t\tcontinue;",
             "only-unit62-free"),
            # #38: a pre-mutation refusal must fall back, not latch FAILED.
            ("\tg_shared_owner.phase = NS_SHARED_OWNER_FALLBACK;\n",
             "\tg_shared_owner.phase = NS_SHARED_OWNER_FAILED;\n", "no-free-unit"),
        ]
        with tempfile.TemporaryDirectory(prefix="shared-owner-mutations-") as temp:
            path = Path(temp)
            for index, (before, after, mode) in enumerate(mutations):
                with self.subTest(mode=mode):
                    self.assertEqual(source.count(before), 1)
                    cpp = path / (str(index) + ".cpp")
                    binary = path / str(index)
                    cpp.write_text(installer_fixture_source(source.replace(before, after)) + INSTALL_MAIN)
                    result = subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                             "-I", str(ROOT / "src/include"), str(cpp), "-o", str(binary)],
                                            capture_output=True, text=True, timeout=30)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    result = subprocess.run([str(binary), mode], capture_output=True, text=True, timeout=5)
                    self.assertNotEqual(result.returncode, 0, "Unsafe production mutation escaped the fixture")

    def test_actual_idle_order_and_nested_or_reset_returns(self):
        source = (ROOT / "src/emul_op.cpp").read_text()
        guard_start = source.index("struct NsSharedOwnerIdleGuard")
        guard_end = source.index("static void ns_idle_time_service", guard_start)
        body = source[guard_start:guard_end] + function(source, "ns_idle_time_service")
        with tempfile.TemporaryDirectory(prefix="shared-idle-") as temp:
            path = Path(temp)
            cpp = path / "fixture.cpp"
            cpp.write_text(installer_fixture_source() + IDLE_PRELUDE + body + IDLE_MAIN)
            result = subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                     "-I", str(ROOT / "src/include"), str(cpp), "-o", str(path / "fixture")],
                                    capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr)
            for mode in ["idle-success", "idle-restored", "idle-nested", "idle-reset", "idle-other-os",
                         "idle-gate-off", "idle-depth", "idle-wait", "idle-unit62-occupied",
                         "idle-no-free-unit", "idle-owner-failed"]:
                with self.subTest(mode=mode):
                    result = subprocess.run([str(path / "fixture"), mode], capture_output=True, text=True, timeout=30)
                    self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
