#!/usr/bin/env python3
"""Run the production single-owner queue observers against bounded guest RAM.

No emulator, Apple assets, guest traps, or image I/O. Queue order, sibling -63
VCBs, missing/partial registration and invalid spans are deterministic inputs.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def function(source, name):
    match = re.search(r"^(?:static )?(?:bool|void|int|uint32) " + name + r"\([^;]*?\)\s*\{", source, re.M)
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
 for(bool unix_first:{false,true}) {
  std::fill(ram.begin(),ram.end(),0); drives.clear();
  vcb(4096,1,-63,25185,"Unix",unix_first?8192:0);
  vcb(8192,2,-63,0,"Work",unix_first?0:4096);
  put32(0x358,unix_first?4096:8192);
  dqe(12000,1,-63,25185,16000+dsQLink);
  dqe(16000,2,-63,0,0); put32(0x30a,12000+dsQLink);
  drives.push_back({reinterpret_cast<void*>(1),16000,2,false,"owned-work"});
  char name[32]; int16 drive=0;
  assert(DiskRegisteredVolumesMatchRefNum(-63));
  assert(DiskFindMountedVolumeForPath("owned-work",-63,&drive,name,sizeof(name)));
  assert(drive==2 && !strcmp(name,"Work"));
  assert(DiskFindExtfsVolume(&drive,name,sizeof(name)));
  assert(drive==1 && !strcmp(name,"Unix"));
  put16(8192+0x48,3);
  assert(!DiskFindMountedVolumeForPath("owned-work",-63,&drive,name,sizeof(name)));
  put16(8192+0x48,2); put16(8192+76,25185);
  assert(!DiskFindMountedVolumeForPath("owned-work",-63,&drive,name,sizeof(name)));
  put16(8192+76,0); put16(12000+dsQFSID,0);
  assert(!DiskFindExtfsVolume(&drive,name,sizeof(name)));
  put16(12000+dsQFSID,25185); put16(16000+dsQRefNum,-95);
  assert(!DiskRegisteredVolumesMatchRefNum(-63));
  put16(16000+dsQRefNum,-63);
  drives[0].host_window=true; assert(!DiskRegisteredVolumesMatchRefNum(-63));
  drives[0].host_window=false;
  // Open can succeed while the second backend's allocation fails. Refuse all publication.
  drives.push_back({reinterpret_cast<void*>(2),0,-1,false,"partial"});
  assert(!DiskRegisteredVolumesMatchRefNum(-63));
  drives.pop_back(); drives[0].status=0; drives[0].num=-1;
  assert(DiskBackendsAwaitFreshRegistration());
  disk_driver_opened=true; assert(!DiskBackendsAwaitFreshRegistration());
  disk_driver_opened=false; drives[0].status=16000;
  assert(!DiskBackendsAwaitFreshRegistration());
  drives[0].status=65530; assert(!DiskRegisteredVolumesMatchRefNum(-63));
 }
 // +76 must be in bounds: the previous +0x4c span would accept this truncated VCB.
 put32(0x358,65536-77); int16 drive=0; char name[32];
 assert(!DiskFindExtfsVolume(&drive,name,sizeof(name)));
 return 0;
}
'''


class SharedOwnerQueues(unittest.TestCase):
    def test_actual_production_observers(self):
        source = (ROOT / "src/disk.cpp").read_text()
        names = ["disk_find_shared_volume", "DiskBackendsAwaitFreshRegistration",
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
static const uint8 disk_driver[64]={}, DiskIcon[258]={};
static const uint16 DiskDriverFlags=0x6f04;
static int16 DiskDrvrRefNum=-63;
static uint32 DiskIconAddr=0, sony_offset=0;
static bool newworld=true, exact_rom=true, configured=true, policy=true;
static bool driver_open=false, backend_ready=true, backend_registered=true;
static unsigned trap_count=0, installs=0, opens=0, allocations=0, legacy_picks=0;
static int16 installed_ref=0;
static std::string mode;
static bool MachineProfileIsNewWorld(){return newworld;}
static bool RomCompatIsV0228(){return exact_rom;}
static bool MachineFrontierGate(const char *s){assert(!strcmp(s,"NS_EXTFS_DISK_UNIT62"));return policy;}
static const char *PrefsFindString(const char *s){assert(!strcmp(s,"extfs"));return configured?"owned-shared":"false";}
static bool DiskDriverIsOpen(){return driver_open;}
static bool DiskBackendsAwaitFreshRegistration(){return backend_ready&&!driver_open;}
static bool DiskRegisteredVolumesMatchRefNum(int16 r){assert(r==-63);return backend_registered;}
static uint32 DiskRelocateIcon(){DiskIconAddr=0x1800;return DiskIconAddr;}
static int16 ns_disk_classic_pick_refnum(){++legacy_picks;return -95;}
static void DiskDumpVolumeQueues(const char*){}
static void ns_disk_classic_extfs_probe(const char*){}
static int DiskGuestHfsVolumeCount(){return 1;}
struct DiskVolumeState { bool installed=false,host_window=false,read_only=false; int16 drive=0; };
static bool DiskVolumeStateForPath(const char*,DiskVolumeState*){return false;}
static bool DiskAttachHostVolume(const char*,bool){return true;}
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
  if(mode=="occupied-after-alloc"&&allocations==2)WriteMacInt32(0x400+62*4,0x2000);
  if(mode=="reset-alloc"&&allocations==1){ns_extfs_disk_unit62_reset();stale=true;}
 } else if(trap==0xa43d) {
  ++installs; installed_ref=(int16)r->d[0]; r->d[0]=0xbeef0000;
  WriteMacInt32(0x400+(~installed_ref&0xffff)*4,0x2000);
  WriteMacInt32(0x2000,mode=="dce-span"?65520:0x2100);
  WriteMacInt16(0x2100+dCtlRefNum,mode=="install-wrong-ref"?-95:installed_ref);
  if(mode=="install-error")r->d[0]=-21;
  if(mode=="install-empty")WriteMacInt32(0x400+62*4,0);
  if(mode=="handle-span")WriteMacInt32(0x400+62*4,65535);
  if(mode=="reset-install"){ns_extfs_disk_unit62_reset();stale=true;}
 } else if(trap==0xa029) {
  WriteMacInt16(0x220,mode=="lock-error"?-109:0);
  if(mode=="lock-d0-error")r->d[0]=-109;
  if(mode=="lock-a0-clobber")r->a[0]=0xdeadbeef;
  if(mode=="lock-swap")WriteMacInt32(0x400+62*4,0x2004);
  if(mode=="reset-lock"){ns_extfs_disk_unit62_reset();stale=true;}
 } else if(trap==0xa000) {
  ++opens; uint32 pb=r->a[0]; r->d[0]=0x0f530000; driver_open=true;
  WriteMacInt16(pb+ioResult,0); WriteMacInt16(pb+ioRefNum,installed_ref);
  WriteMacInt16(0x2100+dCtlFlags,DiskDriverFlags|0x20);
  if(mode=="open-error"){r->d[0]=-1;WriteMacInt16(pb+ioResult,-1);}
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
 WriteMacInt32(0x11c,0x400);WriteMacInt16(0x1d2,128);
 if(mode=="gate-off")unsetenv("NS_EXTFS_SINGLE_DISK_OWNER");
 if(mode=="other-rom")exact_rom=false;
 if(mode=="other-profile")newworld=false;
 if(mode=="no-extfs")configured=false;
 if(mode=="policy-off")policy=false;
 if(mode=="classic-off")setenv("NS_M18_DISK_CLASSIC","0",1);
 uint16 sysv=mode=="identity-wait"?0:mode=="other-os"?0x0921:0x0922;
 const bool excluded=mode=="gate-off"||mode=="other-rom"||mode=="other-profile"||
  mode=="no-extfs"||mode=="policy-off"||mode=="classic-off"||mode=="other-os";
 assert(ns_shared_disk_owner_status(sysv)==(excluded?NS_SHARED_OWNER_OFF:NS_SHARED_OWNER_WAIT));
 if(mode=="occupied")WriteMacInt32(0x400+62*4,0x2000);
 ns_disk_classic_nw_install_tick();ns_disk_classic_nw_install_tick();
 if(mode.rfind("reset-",0)==0) {
  assert(stale);assert(g_shared_owner_generation==2);
  assert(g_shared_owner.phase==NS_SHARED_OWNER_WAIT&&g_shared_owner_sysv==0);
  return 0; // every guest read/write after the trap's reset would assert above
 }
 if(excluded){
  assert(g_shared_owner.phase==NS_SHARED_OWNER_WAIT);
  assert(legacy_picks==(newworld&&mode!="classic-off"?1u:0u));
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
 if(mode=="identity-wait"){assert(trap_count==0&&legacy_picks==0);return 0;}
 if(mode=="success"||mode=="nested"||mode=="lock-a0-clobber"||mode.rfind("status-",0)==0){
  assert(g_shared_owner.phase==NS_SHARED_OWNER_VERIFIED);assert(installed_ref==-63&&installs==1&&opens==1);
  assert(ns_shared_disk_owner_status(0x0922)==NS_SHARED_OWNER_VERIFIED);
  if(mode=="status-accRun")WriteMacInt16(0x2100+dCtlFlags,(DiskDriverFlags|0xa0)&~0x2000);
  if(mode=="status-closed")WriteMacInt16(0x2100+dCtlFlags,DiskDriverFlags);
  if(mode=="status-ref")WriteMacInt16(0x2100+dCtlRefNum,-95);
  if(mode=="status-flags")WriteMacInt16(0x2100+dCtlFlags,(DiskDriverFlags|0x20)&~0x0200);
  if(mode=="status-handle")WriteMacInt32(0x400+62*4,0x2004);
  if(mode=="status-span")WriteMacInt32(0x2000,65520);
  if(mode.rfind("status-",0)==0)assert(ns_shared_disk_owner_status(0x0922)==
   (mode=="status-accRun"?NS_SHARED_OWNER_VERIFIED:NS_SHARED_OWNER_FAILED));
 }else assert(g_shared_owner.phase==NS_SHARED_OWNER_FAILED);
 if(mode=="install-wrong-ref")assert(driver_writes==0);
 unsigned count=trap_count;ns_disk_classic_nw_install_tick();assert(trap_count==count); // no retry/fallback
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
    states_start = source.index("enum DiskClassicNwInstallState")
    states_end = source.index("void ns_disk_classic_nw_install_tick", states_start)
    body = source[globals_start:globals_end] + "\n".join(function(source, name) for name in [
        "ns_shared_disk_owner_generation", "ns_shared_disk_owner_requested",
        "ns_shared_owner_ram", "ns_shared_owner_slot", "ns_shared_disk_owner_status"])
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
static bool DiskFindExtfsVolume(int16 *drive,char*,unsigned){*drive=1;return true;}
static void ns_idle_time_service(uint32);
static bool InstallExtFS(){
 ++extfs_installs;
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
 if(mode=="idle-other-os"){
  g_detected_sysv=0x0921;depth=2;ns_idle_time_service(0);
  assert(idle_calls==1); // ordinary nested idle is preserved outside supported scope
  ns_idle_time_service(0);assert(legacy_picks==1&&extfs_installs==1);return 0;
 }
 if(mode=="idle-gate-off"){
  unsetenv("NS_EXTFS_SINGLE_DISK_OWNER");depth=2;ns_idle_time_service(0);
  assert(idle_calls==1);ns_idle_time_service(0);
  assert(legacy_picks==1&&extfs_installs==1);return 0;
 }
 if(mode=="idle-depth"){
  depth=2;ns_idle_time_service(0);assert(idle_calls==0&&trap_count==0&&extfs_installs==0);
  depth=1;
 }
 if(mode=="idle-wait"){
  g_detected_sysv=0;ns_idle_time_service(0);ns_idle_time_service(0);
  assert(trap_count==0&&extfs_installs==0);g_detected_sysv=0x0922;
 }
 ns_idle_time_service(0);assert(extfs_installs==0&&installs==0);
 ns_idle_time_service(0);assert(extfs_installs==0&&installs==1);
 assert(g_shared_owner.phase==NS_SHARED_OWNER_VERIFIED);
 ns_idle_time_service(0);assert(extfs_installs==0&&g_newworld_extfs_state==EXTFS_IDLE_ARMED);
 ns_idle_time_service(0);assert(extfs_installs==1);
 if(mode=="idle-reset"){
  assert(stale&&g_shared_owner.phase==NS_SHARED_OWNER_WAIT);
  assert(g_newworld_extfs_state==EXTFS_IDLE_DISABLED);return 0;
 }
 assert(g_newworld_extfs_state==EXTFS_IDLE_MOUNTED);
 ns_idle_time_service(0);assert(extfs_installs==1&&installs==1&&legacy_picks==0);
 return 0;
}
'''


class SharedOwnerInstallation(unittest.TestCase):
    def test_actual_installer_status_reset_and_tick(self):
        fixture_source = installer_fixture_source()
        modes = ["success", "nested", "occupied", "occupied-after-alloc", "alloc-fail",
                 "icon-fail", "alloc-error", "alloc-span", "install-error", "install-empty",
                 "handle-span", "dce-span", "install-wrong-ref", "lock-error", "lock-d0-error", "lock-a0-clobber", "lock-swap", "open-error",
                 "wrong-open", "open-latch", "closed-dce", "wrong-flags", "wrong-dce-ref",
                 "wrong-owner", "partial-backend", "reset-alloc", "reset-install", "reset-lock",
                 "reset-open", "gate-off", "other-rom", "other-profile", "no-extfs", "policy-off",
                 "classic-off", "other-os", "identity-wait", "status-accRun", "status-closed",
                 "status-ref", "status-flags", "status-handle", "status-span"]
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

    def test_removed_install_guards_are_rejected(self):
        source = (ROOT / "src/rom_patches.cpp").read_text()
        mutations = [
            ("if (checked && generation != g_shared_owner_generation) return 0;", "", "reset-open"),
            ("same_generation && DiskRegisteredVolumesMatchRefNum(DiskRefNum)",
             "same_generation && (DiskRegisteredVolumesMatchRefNum(DiskRefNum) || true)", "partial-backend"),
            ("(int16)ReadMacInt16(initial_dce + dCtlRefNum) != DiskRefNum ||", "", "install-wrong-ref"),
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
            for mode in ["idle-success", "idle-nested", "idle-reset", "idle-other-os",
                         "idle-gate-off", "idle-depth", "idle-wait"]:
                with self.subTest(mode=mode):
                    result = subprocess.run([str(path / "fixture"), mode], capture_output=True, text=True, timeout=30)
                    self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
