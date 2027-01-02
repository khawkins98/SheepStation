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

ROOT = Path(__file__).resolve().parents[2]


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


BIND_PRELUDE = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
using uint8=uint8_t; using uint16=uint16_t; using uint32=uint32_t; using int16=int16_t;
enum { DiskRefNum=-63, EMULATOR_ID_2=25185, qLink=0 };
static std::vector<uint8> ram(65536);
// Two readers, as in production outside an HLE scope with guest VM on.  The
// page-resolving one sees the guest's bytes; the plain accessor models a flat
// read of the wrong frame (always 0) and counts itself, and main() requires
// that count to stay 0.  `unresolved` is a byte the guest map cannot answer.
static unsigned flat_reads=0;
[[maybe_unused]] static uint32 ReadMacInt8(uint32) { ++flat_reads; return 0; }
struct DiskVolumeState {
 char path[64]; int16 drive; uint32 num_blocks;
 bool read_only, installed, host_window, disk_in_place, host_media_present;
};
static uint32 unresolved=0;
// Exercise the real reader. Synthetic physical frames are displaced so using
// the logical address directly will also fail. Low memory uses its own alias.
#define EMULATED_PPC 1
static uint8 ns_m18_read_68k_lowmem8(uint32 a) { assert(a<0x3000); return ram.at(a); }
static uint8 vm_phys_read_memory_1(uint32 pa) { return ram.at(pa-0x10000); }
static int translate(uint32 a,uint32 *pa) {
 assert(a>=0x3000);
 if(a>=ram.size()||a==unresolved)return -1;
 *pa=a+0x10000; return 1;
}
static auto ns_xlate_host_thread_pa=&translate;
static bool cpu_thread=false;
static bool (*ns_cpu_execution_tls_active)()=[] { return cpu_thread; };
static volatile uint32 scope=0;
static volatile uint32 *scope_ptr=&scope;
#define ns_xlate_hle_scope (*scope_ptr)
static bool ns_m18_queue_pointer_valid(uint32 p,uint32 n) { return p && uint64_t(p)+n<=ram.size(); }
static void put8(uint32 p,unsigned v) { ram.at(p)=v; }
static void put16(uint32 p,unsigned v) { ram.at(p)=v>>8; ram.at(p+1)=v; }
static void put32(uint32 p,uint32 v) { put16(p,v>>16); put16(p+2,v&0xffff); }
struct disk_drive_info {
 int num=-1; void *fh=nullptr; int64_t start_byte=0; uint32 num_blocks=0; uint64_t io_bytes=0;
 bool to_be_mounted=false, read_only=false; uint32 status=0; bool host_window=false;
 std::string path;
};
using drive_vec=std::vector<disk_drive_info>;
static drive_vec drives;
static bool disk_driver_opened=false, acc_run_called=false;
static int16 DiskDrvrRefNum=DiskRefNum;
// Host file: a flat 4000-block image unless a partition map says otherwise.
static uint32 host_blocks=4000, partition_blocks=0;
static bool host_fixed=true, host_inserted=true;
static void find_hfs_partition(disk_drive_info &info) {
 info.start_byte=partition_blocks?512*96:0; info.num_blocks=partition_blocks?partition_blocks:host_blocks;
 info.io_bytes=uint64_t(host_blocks)*512-info.start_byte;
}

static bool SysIsFixedDisk(void *) { return host_fixed; }
static bool SysIsDiskInserted(void *) { return host_inserted; }
'''

BIND_MAIN = r'''
static const int16 R=-95;
static const uint32 DCE=0x3000, WORK=16000, UNIX=12000, ATA=9000;
static int handle;
static void dqe(uint32 status,int drive,int ref,int fsid,uint32 next,uint32 blocks,unsigned in_place) {
 put32(status+dsQLink,next); put16(status+dsQDrive,drive); put16(status+dsQRefNum,ref);
 put16(status+dsQFSID,fsid); put8(status+dsInstalled,1); put8(status+dsDiskInPlace,in_place);
 put16(status+dsDriveSize,blocks&0xffff); put16(status+dsDriveS1,blocks>>16);
}
// Apple's boot drive, ExtFS's Unix drive sharing the owner's refnum (#38), then Work.
static void vcb(uint32 p,int drive,uint32 next) { put32(p,next); put16(p+8,0x4244); put16(p+0x48,drive); }
static void guest() {
 std::fill(ram.begin(),ram.end(),0); unresolved=0;
 vcb(20000,1,21000); vcb(21000,3,0); put32(0x358,20000); // boot volume, then Work
 dqe(ATA,1,-54,0,UNIX+dsQLink,800000,8);
 dqe(UNIX,2,R,EMULATOR_ID_2,WORK+dsQLink,0,8);
 dqe(WORK,3,R,0,0,4000,8);
 put32(0x30a,ATA+dsQLink);
 put16(DCE+dCtlFlags,0x6f24&~0x2000); // open, accRun already issued
}
static void host() {
 drives.clear(); drives.push_back(disk_drive_info()); drives[0].fh=&handle; drives[0].path="work.dsk";
 disk_driver_opened=false; acc_run_called=false; DiskDrvrRefNum=DiskRefNum;
 host_blocks=4000; partition_blocks=0; host_fixed=true; host_inserted=true;
}
static bool bind(const char *expect=nullptr) {
 const auto before=ram; char err[192]="unset";
 const bool was_registered=drives.size()==1&&drives[0].status!=0;
 const bool ok=DiskRestoreBindDriver(R,DCE,err,sizeof(err));
 assert(ram==before); // read-only on the guest, bound or refused
 if(ok){assert(!err[0]);return true;}
 assert(err[0]&&strcmp(err,"unset"));
 if(expect&&!strstr(err,expect)){fprintf(stderr,"got '%s', want '%s'\\n",err,expect);assert(false);}
 // A refusal leaves the host exactly as pre-attach left it.
 if(!disk_driver_opened&&drives.size()==1&&!was_registered)assert(drives[0].status==0&&drives[0].num<=0&&drives[0].num_blocks==0);
 return false;
}
int main() {
 // One element binds: every host field DiskPrime/DiskControl consult is rebuilt.
 guest(); host(); assert(bind());
 assert(disk_driver_opened&&DiskDrvrRefNum==R&&acc_run_called);
 assert(drives[0].status==WORK&&drives[0].num==3&&drives[0].num_blocks==4000);
 assert(drives[0].io_bytes==4000*512);
 assert(drives[0].start_byte==0&&!drives[0].to_be_mounted&&drives.size()==1);
 // The volume report after a bind (what a park-and-resave records as `mounted`)
 // reads the DrvSts through the resolving reader, never the flat accessor.
 DiskVolumeState st;
 // Another thread observes the CPU's open scope while listing volumes.
 scope=1;
 assert(DiskVolumeStateAt(0,&st)&&st.disk_in_place&&flat_reads==0);
 scope=0;
 assert(DiskVolumeStateAt(0,&st)&&st.installed&&st.drive==3&&st.disk_in_place&&st.host_media_present);
 std::string save_error;
 assert(CheckClassicDiskForSave(st,"hle_disk_0",&save_error)&&save_error.empty());
 assert(!CheckClassicDiskForSave(st,"hle_disk_1",&save_error));
 assert(save_error.find("hle_disk_1")!=std::string::npos);
 save_error.clear();
 st.read_only=true;
 assert(!CheckClassicDiskForSave(st,"hle_disk_0",&save_error));
 assert(save_error.find("hle_disk_0")!=std::string::npos);
 st.read_only=false;
 save_error.clear();
 unresolved=WORK+dsDiskInPlace;
 assert(DiskVolumeStateAt(0,&st)&&!st.disk_in_place);
 assert(!CheckClassicDiskForSave(st,"hle_disk_0",&save_error));
 assert(save_error.find("hle_disk_0")!=std::string::npos);
 unresolved=0;
 put8(WORK+dsDiskInPlace,0); assert(DiskVolumeStateAt(0,&st)&&!st.disk_in_place); put8(WORK+dsDiskInPlace,8);
 assert(!DiskVolumeStateAt(1,&st)&&flat_reads==0);
 // Already open (a second bind, or a driver DiskOpen opened): refused, unchanged.
 assert(!bind("already open")&&drives[0].status==WORK&&DiskDrvrRefNum==R);
 // Saved after the install but before the guest mounted it: no VCB names the
 // drive, so the diskEvt the driver still owed is re-armed.
 guest(); host(); put16(21000+0x48,7); assert(bind()&&drives[0].to_be_mounted);
 guest(); host(); put32(0x358,0); assert(bind()&&drives[0].to_be_mounted);
 // An EMPTY element left by an earlier detach shares the refnum and is not a candidate,
 // in either queue order.
 guest(); host(); dqe(18000,4,R,0,0,0,0); put32(WORK+dsQLink,18000+dsQLink); assert(bind());
 assert(drives[0].status==WORK&&drives[0].num==3);
 guest(); host(); dqe(18000,4,R,0,WORK+dsQLink,0,0); put32(UNIX+dsQLink,18000+dsQLink); assert(bind());
 assert(drives[0].status==WORK&&drives[0].num==3);
 // dsWriteProt is "nonzero": 0xff (DiskMountVolume) and 0x01 both mean protected.
 guest(); host(); drives[0].read_only=true; put8(WORK+dsWriteProt,0xff); assert(bind());
 guest(); host(); put8(WORK+dsWriteProt,0x01); assert(!bind("write protection"));
 // A guest byte the map cannot resolve refuses; nothing is read flat instead.
 for(uint32 at:{WORK+dsQRefNum,WORK+dsDriveSize,DCE+dCtlFlags,uint32(21000+0x48)}){
  guest(); host(); unresolved=at; assert(!bind()&&!disk_driver_opened);
 }
 // accRun not yet issued by the saved guest: leave it to the guest.
 guest(); host(); put16(DCE+dCtlFlags,0x6f24|0x2000); assert(bind()&&!acc_run_called);
 // A partitioned image: geometry comes from the partition map, not the file size.
 guest(); host(); partition_blocks=3000; put16(WORK+dsDriveSize,3000);
 assert(bind()&&drives[0].io_bytes==3904*512&&drives[0].num_blocks==3000&&drives[0].start_byte==512*96);
 // Sizes above 16 bits use dsDriveS1.
 guest(); host(); host_blocks=0x12345; put16(WORK+dsDriveSize,0x2345); put16(WORK+dsDriveS1,1);
 assert(bind()&&drives[0].num_blocks==0x12345);
 // Write protection agrees both ways.
 guest(); host(); drives[0].read_only=true; put8(WORK+dsWriteProt,0x80); assert(bind());

 // Zero elements: only ExtFS's Unix element carries the refnum.
 guest(); host(); put16(WORK+dsQRefNum,-54); assert(!bind("0 occupied drive queue element"));
 // Two occupied elements: no way to say which one this file is.
 guest(); host(); put16(UNIX+dsQFSID,0); assert(!bind("2 occupied drive queue element"));
 // Wrong geometry: a different (resized) image under the same name.
 guest(); host(); host_blocks=4001; assert(!bind("size differs: guest=4000 host=4001"));
 // Protection differs.
 guest(); host(); drives[0].read_only=true; assert(!bind("write protection"));
 guest(); host(); put8(WORK+dsWriteProt,0x80); assert(!bind("write protection"));
 // Not installed, medium not in place, or a removable/fixed disagreement.
 guest(); host(); put8(WORK+dsInstalled,0); assert(!bind("not installed"));
 guest(); host(); put8(WORK+dsDiskInPlace,0); assert(!bind("0 occupied drive queue element"));
 guest(); host(); put8(WORK+dsDiskInPlace,1); assert(!bind("not installed"));
 guest(); host(); host_fixed=false; put8(WORK+dsDiskInPlace,2); assert(bind());
 guest(); host(); host_fixed=false; host_inserted=false; put8(WORK+dsDiskInPlace,2);
 assert(!bind("not installed"));
 guest(); host(); put16(WORK+dsQDrive,0); assert(!bind("not installed"));
 // Host side not exactly one fresh backend.
 guest(); host(); drives.clear(); assert(!bind("exactly one"));
 guest(); host(); drives.push_back(drives[0]); assert(!bind("exactly one"));
 guest(); host(); drives[0].status=WORK; assert(!bind("exactly one"));
 guest(); host(); drives[0].host_window=true; assert(!bind("exactly one"));
 guest(); host(); drives[0].fh=nullptr; assert(!bind("exactly one"));
 // Refnum bounds and an unreadable queue.
 char err[64];
 guest(); host(); assert(!DiskRestoreBindDriver(-63,DCE,err,sizeof(err)));
 assert(!DiskRestoreBindDriver(5,DCE,err,sizeof(err))&&!disk_driver_opened);
 guest(); host(); put32(0x30a,0); assert(!bind("drive queue unreadable"));
 guest(); host(); put32(0x30a,65530); assert(!bind("drive queue unreadable"));
 // The element's DrvSts must lie wholly in RAM.
 guest(); host(); put32(UNIX+dsQLink,65536-14); assert(!bind("not walkable"));
 // The flag bytes sit before the link: an element whose base is below RAM start,
 // or a queue that never reaches a nil link, is refused before any read.
 guest(); host(); put32(UNIX+dsQLink,4); assert(!bind("not walkable"));
 guest(); host(); put32(WORK+dsQLink,ATA+dsQLink); assert(!bind("not walkable"));
 assert(flat_reads==0);
 return 0;
}
'''


class RestoreBind(unittest.TestCase):
    """#169: DiskRestoreBindDriver, the production function, over synthetic guest RAM."""

    def test_bind_matches_one_drive_queue_element_or_refuses(self):
        source = (ROOT / "src/disk.cpp").read_text()
        defs = (ROOT / "src/include/macos_util.h").read_text(encoding="latin-1")
        names = ["dsWriteProt", "dsDiskInPlace", "dsInstalled", "dsQLink", "dsQDrive", "dsQRefNum",
                 "dsQFSID", "dsDriveSize", "dsDriveS1", "SIZEOF_DrvSts", "dCtlFlags"]
        constants = "enum {" + ",".join(
            name + "=" + re.search(r"\b" + name + r"\s*=\s*(\d+)", defs)[1] for name in names) + "};\n"
        body = "\n".join(function(source, name) for name in
                         ["DiskRestoreReadGuest", "DiskRestoreBindDriver", "disk_fill_volume_state", "DiskVolumeStateAt"])
        runtime = (ROOT / "src/Unix/vm_snapshot_runtime.cpp").read_text()
        body += "\n" + function(runtime, "CheckClassicDiskForSave")
        with tempfile.TemporaryDirectory(prefix="restore-bind-") as temp:
            path = Path(temp)

            def build(text, name):
                cpp = path / (name + ".cpp")
                cpp.write_text(constants + BIND_PRELUDE + text + BIND_MAIN)
                result = subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                                         str(cpp), "-o", str(path / name)],
                                        capture_output=True, text=True, timeout=30)
                self.assertEqual(result.returncode, 0, result.stderr)
                return subprocess.run([str(path / name)], capture_output=True, text=True, timeout=30)

            result = build(body, "fixture")
            self.assertEqual(result.returncode, 0, result.stderr)
            # Each cross-check must bite: dropping it lets a refusal case bind.
            mutations = [
                "rd(base + dsQFSID, 2) != EMULATOR_ID_2",
                "rd(base + dsDiskInPlace, 1) != 0",
                "guest_blocks != probe.num_blocks",
                "readable && found != 1",
                "(in_place == 8) != fixed ||",
                "installed != 1 ||",
                "disk_driver_opened ||",
                "guest_protected != info.read_only",
                "info.to_be_mounted = !has_vcb;",
                "if (!readable) {",
                # B1: the volume report must not go back to the plain accessor.
                "DiskRestoreReadGuest(info.status + dsDiskInPlace, &in_place, 1) && in_place != 0",
                # N1: an unwalkable queue must refuse, not truncate.
                "if (readable && dqe != 0) {",
            ]
            replacements = ["true", "true", "false", "false", "", "", "", "((void)guest_protected, false)",
                            "info.to_be_mounted = false;", "if (false) {",
                            "((void)in_place, ReadMacInt8(info.status + dsDiskInPlace) != 0)",
                            "if (false) {"]
            for index, (before, after) in enumerate(zip(mutations, replacements)):
                with self.subTest(mutation=before):
                    self.assertEqual(body.count(before), 1)
                    result = build(body.replace(before, after), "m%d" % index)
                    self.assertNotEqual(result.returncode, 0, "Unsafe production mutation escaped the fixture")


INSTALL_PRELUDE = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include "disk_mount_state.h"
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
static unsigned attaches=0, binds=0;
static bool bind_ok=true;
static bool DiskAttachHostVolume(const char*,bool){++attaches;return mode!="attach-fail";}
// #169: the guest-RAM half of the bind has its own fixture (RestoreBind below).
static bool DiskRestoreBindDriver(int16 refnum,uint32 dce,char *err,unsigned n){
 ++binds;assert(dce==0x2500);
 if(!bind_ok||driver_open){snprintf(err,n,"fixture refusal");return false;}
 driver_open=true;DiskDrvrRefNum=refnum;return true;
}
// The page-resolving reader; `unresolved` models a page the guest map cannot answer.
static uint32 unresolved=0;
static bool DiskRestoreReadGuest(uint32 addr,uint8 *out,uint32 len){
 assert(!stale);
 if(uint64(addr)+len>RAMSize||(unresolved&&addr<=unresolved&&unresolved<addr+len))return false;
 memcpy(out,ram.data()+addr,len);return true;
}
int ns_disk_classic_restore_preattach(void);
bool ns_disk_classic_restore_bind(char *,unsigned);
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
 if(mode.rfind("bind-",0)==0){
  // #169: a restored guest that already holds the driver with the Work Disk on it.
  setenv("NS_M18_DISK_CLASSIC_IMAGE","owned-work",1);
  if(mode=="bind-classic")unsetenv("NS_EXTFS_SINGLE_DISK_OWNER");
  ns_shared_disk_owner_status(0x0922);
  occupy_unit62();
  const bool guest_has_driver=mode!="bind-settle"&&mode!="bind-no-driver";
  if(guest_has_driver){
   const uint32 unit=94,h=0x2400,d=0x2500,stub=0x2600;
   WriteMacInt32(0x400+unit*4,h);WriteMacInt32(h,d);
   WriteMacInt32(d+dCtlDriver,stub);WriteMacInt16(d+dCtlFlags,DiskDriverFlags|0x20);
   WriteMacInt16(d+dCtlRefNum,~unit);Host2Mac_memcpy(stub,disk_driver,sizeof(disk_driver));
  }
  // The manifest decides the pre-attach: none for a session saved before the
  // first install (settle) or saved with the driver open and empty.
  const bool manifest_has_work=mode!="bind-settle"&&mode!="bind-saved-without";
  if(mode=="bind-open-failed"){ // missing or locked image: reported, nothing latched
   mode="attach-fail";assert(ns_disk_classic_restore_preattach()==-1);mode="bind-open-failed";
   char why[192]="";assert(!ns_disk_classic_restore_bind(why,sizeof(why))&&binds==0);return 0;
  }
  if(mode=="bind-no-image"){
   unsetenv("NS_M18_DISK_CLASSIC_IMAGE");assert(ns_disk_classic_restore_preattach()==0&&attaches==0);return 0;
  }
  if(mode=="bind-opted-out"){
   setenv("NS_M18_DISK_CLASSIC","0",1);assert(ns_disk_classic_restore_preattach()==0&&attaches==0);return 0;
  }
  if(manifest_has_work)assert(ns_disk_classic_restore_preattach()==1&&attaches==1);
  if(mode=="bind-refused")bind_ok=false;
  if(mode=="bind-unresolved")unresolved=0x2500+dCtlDriver; // the DCE's page is not resident
  char why[192]="";
  const bool expect_bound=manifest_has_work&&guest_has_driver&&bind_ok&&
   mode!="bind-unbound"&&mode!="bind-unresolved";
  if(mode!="bind-unbound"&&manifest_has_work){ // restore completion on the CPU thread
   assert(ns_disk_classic_restore_bind(why,sizeof(why))==expect_bound);
   assert(expect_bound||why[0]);
   assert(trap_count==0);
   // One attempt: asking again repeats the answer and does not bind twice.
   const unsigned before=binds;
   assert(ns_disk_classic_restore_bind(why,sizeof(why))==expect_bound&&binds==before);
  }
  unresolved=0;
  ns_disk_classic_snapshot_restored();
  ns_disk_classic_nw_install_tick();ns_disk_classic_nw_install_tick();
  if(mode=="bind-settle"){ // nothing to adopt: the ordinary install presents the image
   assert(installs==1&&opens==1&&attaches==1&&binds==0);return 0;
  }
  // Every other restored guest: NEVER a second driver, NEVER a second attach.
  assert(installs==0&&opens==0&&picks==0&&attaches==(manifest_has_work?1u:0u));
  if(mode=="bind-saved-without"){ // #149 empty resume; the named image is not presented
   assert(driver_open&&DiskDrvrRefNum==-95&&binds==0&&trap_count==0);return 0;
  }
  // The tick never binds: only restore completion may, where a failure is fatal.
  assert(binds==(guest_has_driver&&mode!="bind-unbound"&&mode!="bind-unresolved"?1u:0u));
  if(!expect_bound){
   assert(!driver_open&&trap_count==0&&DiskIconAddr==0);
   assert(ns_shared_disk_owner_status(0x0922)==NS_SHARED_OWNER_FAILED);
   return 0;
  }
  assert(driver_open&&DiskDrvrRefNum==-95);
  assert(trap_count==1&&allocations==1&&DiskIconAddr==0x1200); // the icon, nothing else
  assert(ns_shared_disk_owner_status(0x0922)==
   (mode=="bind-classic"?NS_SHARED_OWNER_OFF:NS_SHARED_OWNER_VERIFIED));
  if(mode!="bind-classic")assert(g_shared_owner.refnum==-95&&ExtFSUnixDriveRefNum()==-95);
  ns_disk_classic_nw_install_tick();assert(trap_count==1&&installs==0);
  if(mode=="bind-reset"||mode=="bind-reset2"){ // a same-PID Restart wipes the guest
   ns_extfs_disk_unit62_reset();ns_shared_disk_owner_status(0x0922);
   WriteMacInt32(0x400+94*4,0);driver_open=false;
   if(mode=="bind-reset2"){ // the new latches are gone: a bind is neither assumed nor remembered
    char again[192]="";assert(!ns_disk_classic_restore_bind(again,sizeof(again)));
    assert(strstr(again,"no host image was pre-attached"));return 0;
   }
   ns_disk_classic_nw_install_tick();ns_disk_classic_nw_install_tick();
   assert(installs==1&&opens==1&&binds==1);
  }
  return 0;
 }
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
static void hybrid_gestalt_idle_service(void) {}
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
                 "attach-fail",
                 # #169: restore with a Work Disk attached.
                 "bind-ok", "bind-unbound", "bind-classic", "bind-refused", "bind-no-driver",
                 "bind-unresolved", "bind-settle", "bind-saved-without", "bind-reset",
                 "bind-reset2",
                 "bind-open-failed", "bind-no-image", "bind-opted-out"]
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
            # #169: a bound restored driver must return before the install...
            ("\t\tif (g_disk_classic_restore_preattached && !sony_offset) {", "\t\tif (false) {", "bind-ok"),
            # ...a refused bind must not fall through to a second driver either...
            ("\t\t\t\tg_disk_classic_nw_state = DISK_CLASSIC_NW_DONE;\n\t\t\t\treturn;\n\t\t\t}\n"
             "\t\t\tif (shared_owner) g_shared_owner = g_disk_classic_restore_owner;",
             "\t\t\t}\n\t\t\tif (shared_owner) g_shared_owner = g_disk_classic_restore_owner;",
             "bind-refused"),
            # ...nor may an unbound pre-attach be treated as bound...
            ("\t\t\tif (g_disk_classic_restore_bind_result <= 0) {", "\t\t\tif (false) {", "bind-unbound"),
            # ...a Restart must drop the restore latches so the install runs afresh...
            ("\tg_disk_classic_restore_bind_result = 0;\n\tg_disk_classic_nw_state = DISK_CLASSIC_NW_UNREAD;",
             "\tg_disk_classic_nw_state = DISK_CLASSIC_NW_UNREAD;", "bind-reset2"),
            # ...and an image named for a session saved without it must not install.
            ("\t\tif (!sony_offset) {\n\t\t\t// No pre-attach:", "\t\tif (!image && !sony_offset) {\n\t\t\t// No pre-attach:",
             "bind-saved-without"),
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
