"""Exercise the production mailbox functions with a host-only owner.

The narrow C++ harness compiles the actual request/completion/reset bodies from
rom_patches.cpp. No emulator or guest media is started. In particular a timeout
must not release a slot whose guest continuation still owns it.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


def declaration(text, marker):
    start = text.index(marker)
    opening = text.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


class VolumeMailboxLifecycle(unittest.TestCase):
    def test_owned_timeout_late_completion_and_restart(self):
        compiler = shutil.which("c++")
        self.assertIsNotNone(compiler, "C++ compiler required for mailbox regression")
        source = (ROOT / "SheepShaver/src/rom_patches.cpp").read_text()
        header = (ROOT / "SheepShaver/src/include/rom_patches.h").read_text()
        pieces = ["""
#include <pthread.h>
#include <time.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <thread>
#include <cassert>
#include <chrono>
using uint64 = uint64_t; using uint32 = uint32_t; using int16 = int16_t;
"""]
        for marker in ("enum NsVolumeOutcome", "struct NsVolumeResult"):
            pieces.append(declaration(header, marker) + ";\n")
        for marker in ("enum NsVolumeRequestKind", "struct NsVolumeRequest",
                       "struct NsProbeHeldFork"):
            pieces.append(declaration(source, marker) + ";\n")
        pieces.append("""
static const int NS_VOL_SLOTS = 4;
static NsVolumeRequest ns_vol_slots[NS_VOL_SLOTS];
static pthread_mutex_t ns_vol_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ns_vol_cond = PTHREAD_COND_INITIALIZER;
static uint64 ns_vol_idle_generation = 0;
static bool ns_vol_servicing = false;
static uint32 ns_vol_boot_generation = 1;
static uint32 ns_vol_eject_generation = 0;
static uint32 g_ns_boot_generation = 2;
static bool EmulOpGuestDesktopReady() {return true;}
static int ns_vol_mount_slot = -1;
static int16 ns_vol_pending_mount = 0;
static NsVolumeResult ns_vol_mount_result;
static NsProbeHeldFork ns_probe_held[2];
static bool ns_probe_uncertain_ref = false;
static void ns_vol_lifecycle(const NsVolumeRequest &, int, const char *) {}
""")
        for marker in ("static uint32 ns_os93_desktop_generation(",
                       "static void ns_vol_request(", "static void ns_vol_complete(",
                       "void ns_disk_volume_mount_reset("):
            pieces.append(declaration(source, marker) + "\n")
        pieces.append(r"""
static void claim(int slot) {
 pthread_mutex_lock(&ns_vol_mutex);
 assert(ns_vol_slots[slot].ready);
 ns_vol_slots[slot].ready = false;
 ns_vol_slots[slot].dequeue_idle = ++ns_vol_idle_generation;
 pthread_mutex_unlock(&ns_vol_mutex);
}
static void wait_ready(int slot) {
 for (int tries=0; tries<1000; ++tries) {
  pthread_mutex_lock(&ns_vol_mutex);
  bool ready=ns_vol_slots[slot].ready;
  pthread_mutex_unlock(&ns_vol_mutex);
  if(ready)return;
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
 }
 assert(false);
}
int main() {
 NsVolumeResult out;
 // A queued request cancels exactly, with no owner or late disk operation.
 ns_vol_request(1,NS_VOL_REQ_ATTACH,"queued",false,1,&out);
 assert(out.outcome==NS_VOL_TIMEOUT && out.mailbox_cleaned);
 assert(!ns_vol_slots[0].in_use && !ns_vol_slots[0].ready);
 // Once claimed, an RPC timeout leaves ownership alive until late completion.
 std::thread caller([&] {ns_vol_request(2,NS_VOL_REQ_ATTACH,"owned",false,100,&out);});
 wait_ready(0);claim(0);caller.join();
 assert(out.outcome==NS_VOL_TIMEOUT && !out.mailbox_cleaned);
 assert(ns_vol_slots[0].in_use && ns_vol_slots[0].abandoned);
 NsVolumeResult queued;
 ns_vol_request(3,NS_VOL_REQ_ATTACH,"second",false,1,&queued);
 assert(queued.mailbox_slot==1); // owned slot zero cannot be reused
 NsVolumeResult result={};result.request_id=2;result.outcome=NS_VOL_OK;
 ns_vol_complete(0,result);
 assert(!ns_vol_slots[0].in_use && ns_vol_slots[0].done);
 assert(ns_vol_slots[0].result.mailbox_completed && ns_vol_slots[0].result.mailbox_cleaned);
 // Restart invalidates generation and wakes a waiting caller, without touching
 // an old guest heap allocation. Caller cleanup remains the sole slot releaser.
 std::thread restarting([&] {ns_vol_request(4,NS_VOL_REQ_ATTACH,"restart",false,500,&out);});
 wait_ready(0);claim(0);
 ns_vol_mount_slot=0;ns_vol_mount_result={};ns_vol_mount_result.request_id=4;
 uint32 previous=ns_vol_boot_generation;
 ns_disk_volume_mount_reset();restarting.join();
 assert(ns_vol_boot_generation!=previous && ns_vol_mount_slot==-1);
 assert(out.outcome==NS_VOL_TIMEOUT && out.mailbox_completed && out.mailbox_cleaned);
 assert(strcmp(out.loss_boundary,"guest-restarted")==0 && !ns_vol_slots[0].in_use);
 // Also release an abandoned continuation when restart supersedes its heap.
 std::thread abandoned([&] {ns_vol_request(5,NS_VOL_REQ_ATTACH,"abandoned",false,100,&out);});
 wait_ready(0);claim(0);abandoned.join();
 ns_vol_mount_slot=0;ns_vol_mount_result={};ns_vol_mount_result.request_id=5;
 ns_disk_volume_mount_reset();
 assert(!ns_vol_slots[0].in_use && ns_vol_slots[0].result.mailbox_cleaned);
 // The companion detach has succeeded by the time the Apple CD eject
 // continuation is staged. A Restart must preserve that detach result.
 std::thread detach([&] {ns_vol_request(6,NS_VOL_REQ_DETACH,"companion",false,500,&out);});
 wait_ready(0);claim(0);
 assert(ns_vol_slots[0].boot_generation==g_ns_boot_generation);
 ns_vol_mount_slot=0;ns_vol_mount_result={};ns_vol_mount_result.request_id=6;
 ns_vol_mount_result.outcome=NS_VOL_OK;
 ns_vol_eject_generation=ns_vol_slots[0].boot_generation;
 ns_disk_volume_mount_reset();detach.join();
 assert(out.outcome==NS_VOL_OK && out.mailbox_completed && out.mailbox_cleaned);
 assert(!ns_vol_slots[0].in_use && !ns_vol_eject_generation && ns_vol_mount_slot==-1);
 puts("production volume mailbox lifecycle: PASS");
}
""")
        with tempfile.TemporaryDirectory(prefix="volume-mailbox-") as temp:
            cpp = Path(temp) / "mailbox.cpp"
            binary = Path(temp) / "mailbox"
            cpp.write_text("\n".join(pieces))
            subprocess.run([compiler, "-std=c++11", "-pthread", str(cpp), "-o", str(binary)],
                           check=True, capture_output=True, text=True, timeout=60)
            result = subprocess.run([str(binary)], check=True, capture_output=True,
                                    text=True, timeout=10)
            self.assertIn("production volume mailbox lifecycle: PASS", result.stdout)
