"""Compile the production startup seam and host-volume lifecycle with guest calls mocked.

This covers the actual idle state machine, duplicate attach guard, retained
handles, reset and DiskOpen enumeration. It does not claim a live guest mount.
"""
from pathlib import Path
import re
import shutil
import subprocess
import pytest

ROOT = Path(__file__).resolve().parents[3]


def extract(source, signature):
    start = source.index(signature)
    opening = source.index("{", start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def test_production_startup_reuses_retained_volumes_after_restart(tmp_path):
    compiler = shutil.which("c++")
    assert compiler, "host C++ compiler required for startup ownership regression"
    disk = (ROOT / "SheepShaver/src/disk.cpp").read_text()
    rom = (ROOT / "SheepShaver/src/rom_patches.cpp").read_text()
    header = (ROOT / "SheepShaver/src/include/disk.h").read_text()
    definitions = (ROOT / "SheepShaver/src/include/macos_util.h").read_text(encoding="latin-1")
    constants = ["dCtlDriver", "dCtlFlags", "dCtlRefNum", "ioNamePtr", "ioPermssn",
                 "ioResult", "ioRefNum", "SIZEOF_IOParam", "SIZEOF_DrvSts",
                 "dsQLink", "dsQDrive", "dsQRefNum", "qLink"]
    parts = [r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <pthread.h>
#include <string>
#include <vector>
#include "disk_mount_state.h"
#include "extfs_unit62_state.h"
#define D(x)
using uint32=uint32_t;using uint64=uint64_t;using uint8=uint8_t;using uint16=uint16_t;using int16=int16_t;
static int opens=0,closes=0,registrations=0,installs=0,next_drive=1;
static bool force_read_only=false;
struct Handle {bool ro;}; static Handle handles[16];
static void *Sys_open(const char *,bool ro){handles[opens].ro=ro||force_read_only;return &handles[opens++];}
static void Sys_close(void *){++closes;}
static bool SysIsReadOnly(void *fh){return static_cast<Handle *>(fh)->ro;}
static bool SysIsFixedDisk(void *){return true;}
static bool SysIsDiskInserted(void *){return true;}
struct disk_drive_info {
 int num=0;void *fh=nullptr;uint32 start_byte=0,num_blocks=0;
 bool to_be_mounted=false,read_only=false;uint32 status=0;bool host_window=false;
 std::string path;
 disk_drive_info(void *f,bool ro):fh(f),read_only(ro){}
};
using drive_vec=std::vector<disk_drive_info>;static drive_vec drives;
static uint64 disk_profile_generation=0;
static bool disk_driver_opened=false,acc_run_called=false,disk_boot_gestalt_declined=false;
static uint32 disk_startlib_regentry=0,DiskIconAddr=0;
static const int16 DiskRefNum=-63;static int16 DiskDrvrRefNum=DiskRefNum;
static pthread_mutex_t disk_block_io_mutex=PTHREAD_MUTEX_INITIALIZER;
enum {dsDiskInPlace=8,dCtlPosition=0,noErr=0};
static uint8 ReadMacInt8(uint32){return 8;}
// The volume-state report reads dsDiskInPlace through the context-aware reader (#169).
// Nothing else on this startup/restart route may read guest memory through it.
static bool DiskRestoreReadGuest(uint32,uint8 *out,uint32 len){assert(len==1);*out=8;return true;}
static void WriteMacInt32(uint32,uint32){}
static int FindFreeDriveNumber(int){return next_drive++;}
// Mock the guest's allocation/AddDrive contract, not the startup decision.
static bool disk_install_drive(disk_drive_info &info){
 assert(info.fh && !info.status);info.status=0x1000+registrations++*128;
 info.num_blocks=1024;info.to_be_mounted=true;return true;
}
static bool DiskRepresentDrive(int16){assert(false);return false;}
''']
    parts.append("enum {" + ",".join(
        name + "=" + re.search(r"\b" + name + r"\s*=\s*(\d+)", definitions)[1]
        for name in constants) + "};\n")
    parts.append(r'''
static const uint32 RAMBase=0,RAMSize=65536,ROMBase=0x50000000;
static uint32 sony_offset=0;
static const uint8 disk_driver[64]={},DiskIcon[258]={};
static const uint16 DiskDriverFlags=0x6f04;
using uintptr=uintptr_t;
struct M68kRegisters {uint32 a[8],d[8];};
// This fixture measures the legacy startup/restart route. Keep real owner
// decisions compiled, and fail loudly if they unexpectedly reach a guest trap
// or guest-memory boundary; owner installation has its own production fixture.
static uint16 ReadMacInt16(uint32){assert(false);return 0;}
static uint32 ReadMacInt32(uint32){assert(false);return 0;}
static void WriteMacInt8(uint32,uint32){assert(false);}
static void WriteMacInt16(uint32,uint32){assert(false);}
static void Mac2Host_memcpy(void*,uint32,unsigned){assert(false);}
static void Host2Mac_memcpy(uint32,const void*,unsigned){assert(false);}
static uint32 ns_m18_read_68k_lowmem32(uint32 p){return ReadMacInt32(p);}
static bool ns_m18_queue_pointer_valid(uint32,unsigned){assert(false);return false;}
static void Execute68kTrap(uint16,M68kRegisters*){assert(false);}
static uint32 DiskRelocateIcon(){assert(false);return 0;}
template<unsigned N> struct SheepArray {uint32 addr()const{assert(false);return 0;}};
struct SheepString {explicit SheepString(const char*){assert(false);}uint32 addr()const{assert(false);return 0;}};
enum {EMULATOR_ID_2=25185};
''')
    parts.append(extract(header, "struct DiskVolumeState") + ";\n")
    for signature in (
        "static drive_vec::iterator find_drive_by_path(",
        "bool DiskAttachHostVolume(", "bool DiskDriverIsOpen(",
        "void DiskResetGuestDriverState(", "static void disk_fill_volume_state(",
        "bool DiskVolumeStateForPath(", "int16 DiskOpen(",
        "bool DiskRestoreEmptyDriver(", "int DiskInstallPendingDrives(", "bool DiskSetHostWriteWindow(",
        "static void ns_disk_read_vcb_name(", "static bool disk_find_shared_volume(",
        "bool DiskBackendsAwaitFreshRegistration(", "bool DiskRegisteredVolumesMatchRefNum(",
        "bool DiskFindMountedVolumeForPath(",
    ):
        parts.append(extract(disk, signature) + "\n")
    parts.append(extract(rom, "enum DiskClassicNwInstallState") + ";\n")
    parts.append(r'''
static bool g_disk_classic_restore_pending=false;
static int g_disk_classic_nw_state=DISK_CLASSIC_NW_UNREAD;
static time_t g_disk_classic_nw_installed_at=0,g_disk_classic_nw_ready_at=0;
static bool MachineProfileIsNewWorld(){return true;}
static bool RomCompatIsV0228(){return true;}
static bool MachineFrontierGate(const char*){return true;}
[[maybe_unused]] static const char *PrefsFindString(const char*){return "owned-shared";}
static bool ss_extfs_has_roots(){return true;}
static int DiskGuestHfsVolumeCount(){return 1;}
static bool DiskFindVolumeForRefNum(int16,int16 *,char *,unsigned){return false;}
static void DiskDumpVolumeQueues(const char *){}
static void ns_disk_classic_extfs_probe(const char *){}
static uint32 InstallDiskClassicNW(){++installs;assert(!DiskDriverIsOpen());DiskOpen(0,0);return 0x50200000;}
// #169 restore bind has its own production fixture (test_shared_disk_owner.py);
// this startup/restart route must never reach it.
static bool DiskRestoreBindDriver(int16,uint32,char *,unsigned){assert(false);return false;}
''')
    # Compile the actual owner state and guards; do not replace status with OFF.
    parts.append(rom[rom.index("static uint32 g_shared_owner_generation"):
                     rom.index("uint32 ns_shared_disk_owner_generation")])
    for signature in ("bool ns_shared_disk_owner_requested(", "static bool ns_shared_owner_ram(",
                      "static bool ns_shared_owner_slot(", "int ns_shared_disk_owner_status(",
                      # #56/#63: the install tick's pre-mutation refusals. Compiled
                      # real (not stubbed) so an owner decision that reaches guest
                      # memory still trips the assert(false) accessors above.
                      "static int16 ns_disk_classic_pick_refnum(void)\n{",
                      "static int16 ns_shared_owner_preflight(",
                      "static void ns_shared_owner_fall_back(",
                      "static bool ns_disk_classic_allocate_icon(",
                      "static uint32 ns_disk_classic_install_at(int16 refnum, bool checked)\n{"):
        parts.append(extract(rom, signature))
    parts.append(extract(rom, "static int ns_disk_classic_env_int(") + "\n")
    # The shared image parser, the restored-driver scan, the #149 empty resume and
    # the #169 pre-attach/bind latches, exactly as the tick sees them.
    parts.append(rom[rom.index("static NsOs93SetupMedia ns_os93_media;"):
                     rom.index("static int g_disk_classic_nw_state = ")])
    parts.append(extract(rom, "void ns_disk_classic_nw_install_tick(") + "\n")
    parts.append(r'''
static void configure(const char *image,bool ro){
 setenv("NS_M18_DISK_CLASSIC","1",1);
 if(image)setenv("NS_M18_DISK_CLASSIC_IMAGE",image,1);else unsetenv("NS_M18_DISK_CLASSIC_IMAGE");
 setenv("NS_M18_DISK_CLASSIC_RO",ro?"1":"0",1);setenv("NS_M18_DISK_CLASSIC_DELAY","0",1);
 g_disk_classic_nw_state=DISK_CLASSIC_NW_UNREAD;g_disk_classic_nw_ready_at=0;
}
static void tick(){ns_disk_classic_nw_install_tick();ns_disk_classic_nw_install_tick();}
static void reset_guest(){DiskResetGuestDriverState(true);next_drive=1;}
static void fresh(){drives.clear();opens=closes=registrations=installs=0;force_read_only=false;reset_guest();}
int main(){
 unsetenv("NS_EXTFS_SINGLE_DISK_OWNER");
 // The real owner guard with unresolved OS identity must withhold startup,
 // then permit the original legacy route once the experiment is off.
 fresh();configure("startup.dsk",false);setenv("NS_EXTFS_SINGLE_DISK_OWNER","1",1);
 tick();assert(g_shared_owner_sysv==0 && !opens && !installs);
 assert(ns_shared_disk_owner_status(0)==NS_SHARED_OWNER_WAIT);
 unsetenv("NS_EXTFS_SINGLE_DISK_OWNER");
 fresh();configure("startup.dsk",false);tick();
 assert(opens==1 && installs==1 && registrations==1 && DiskDriverIsOpen());
 void *startup=drives[0].fh;
 assert(!DiskAttachHostVolume("startup.dsk",false));assert(opens==1);
 assert(DiskAttachHostVolume("runtime.dsk",false));assert(DiskInstallPendingDrives()==1);
 void *runtime=drives[1].fh;assert(registrations==2);
 for(int generation=0;generation<2;++generation){
  reset_guest();configure("startup.dsk",false);tick();
  assert(opens==2 && closes==0 && drives.size()==2 && installs==generation+2);
  assert(registrations==4+generation*2);
  assert(drives[0].fh==startup && drives[1].fh==runtime);
  assert(drives[0].status && drives[1].status && DiskDriverIsOpen());
  assert(!DiskAttachHostVolume("startup.dsk",false));assert(opens==2);
 }
 // A still-installed/current driver is never reinstalled by this reuse seam.
 configure("startup.dsk",false);tick();assert(installs==3 && registrations==6);
 // An open host write window retains the name but releases its handle. Restart
 // must not reopen that file or pass the blocked entry into guest registration.
 assert(DiskSetHostWriteWindow(drives[0].num,true));assert(!drives[0].fh && closes==1);
 reset_guest();configure("startup.dsk",false);tick();assert(installs==3 && opens==2);
 // A new RO request cannot reuse a retained RW handle.
 fresh();configure("startup.dsk",false);tick();reset_guest();configure("startup.dsk",true);tick();
 assert(installs==1 && opens==1 && closes==0 && !drives[0].read_only);
 // Preserve effective RO fallback for RW requests; never promote the handle.
 fresh();force_read_only=true;configure("startup.dsk",false);tick();startup=drives[0].fh;
 reset_guest();configure("startup.dsk",false);tick();
 assert(installs==2 && opens==1 && closes==0 && drives[0].fh==startup && drives[0].read_only);
 // Matching requested/effective RO works across Restart too.
 reset_guest();configure("startup.dsk",true);tick();assert(installs==3 && opens==1 && drives[0].read_only);
 // With no named startup image, ordinary DiskOpen still enumerates retained
 // runtime media. No fabricated mount claim is needed for startup observation.
 reset_guest();configure(nullptr,false);tick();assert(installs==4 && opens==1 && registrations==4);
 // A warm Restart must not reopen the retired setup path. A different
 // read-only startup disk still goes through the normal parser.
 ns_os93_media.retire("companion.dsk");
 reset_guest();configure("companion.dsk",true);
 bool ro=false;
 assert(ns_disk_classic_startup_image(&ro)==nullptr);
 configure("tools.dsk",true);
 const char *other=ns_disk_classic_startup_image(&ro);
 assert(other && !strcmp(other,"tools.dsk") && ro);
 puts("production startup retained-volume restart: PASS");
}
''')
    cpp, binary = tmp_path / "startup.cpp", tmp_path / "startup"
    cpp.write_text("\n".join(parts))
    compiled = subprocess.run([compiler, "-std=c++17", "-pthread", "-I", str(ROOT / "SheepShaver/src/include"), str(cpp), "-o", str(binary)],
                              capture_output=True, text=True, timeout=120)
    assert compiled.returncode == 0, compiled.stdout + compiled.stderr
    result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
    assert result.returncode == 0, result.stdout + result.stderr
    assert "production startup retained-volume restart: PASS" in result.stdout
