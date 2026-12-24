"""#3360: Compiled C++ behavioral + wiring tests for NewWorld ExtFS/unit-62 same-PID Restart reset."""
from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parents[3]
EMUL_OP = REPO / "SheepShaver/src/emul_op.cpp"
ROM_PATCHES = REPO / "SheepShaver/src/rom_patches.cpp"
ROM_PATCHES_H = REPO / "SheepShaver/src/include/rom_patches.h"
DISK_CPP = REPO / "SheepShaver/src/disk.cpp"
DISK_H = REPO / "SheepShaver/src/include/disk.h"
ADB_CPP = REPO / "SheepShaver/src/adb.cpp"
ADB_H = REPO / "SheepShaver/src/include/adb.h"
EXTFS_CPP = REPO / "SheepShaver/src/extfs.cpp"
EXTFS_H = REPO / "SheepShaver/src/include/extfs.h"
MACHINE_RESTART = REPO / "SheepShaver/src/Unix/machine_restart.cpp"


def _extract_fn(source: str, signature_prefix: str) -> str:
    idx = source.find(signature_prefix)
    assert idx != -1, f"missing {signature_prefix!r}"
    brace = source.find("{", idx)
    assert brace != -1, f"missing opening brace for {signature_prefix!r}"
    depth = 0
    for pos in range(brace, len(source)):
        ch = source[pos]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return source[idx:pos + 1]
    raise AssertionError(f"unclosed function {signature_prefix!r}")


@pytest.mark.host_integration
def test_compiled_disk_and_unit62_reset_behavior(tmp_path):
    """Compile and execute verbatim DiskResetGuestDriverState and ns_extfs_disk_unit62_reset."""
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if cxx is None:
        pytest.skip("no host C++ compiler available")

    disk_fn = _extract_fn(DISK_CPP.read_text(), "void DiskResetGuestDriverState(bool clear_relocated_icon)")
    rom_source = ROM_PATCHES.read_text()
    unit62_fn = _extract_fn(rom_source, "void ns_extfs_disk_unit62_reset(void)")
    owner_globals = rom_source[rom_source.index("static uint32 g_shared_owner_generation"):
                               rom_source.index("uint32 ns_shared_disk_owner_generation")]
    owner_requested = _extract_fn(rom_source, "bool ns_shared_disk_owner_requested(void)")

    harness = f"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include "extfs_unit62_state.h"

typedef uint32_t uint32;
typedef uint16_t uint16;
typedef int16_t int16;
typedef uint8_t uint8;

struct disk_drive_info {{
    void *fh = nullptr;
    std::string path;
    int num = -1;
    uint32 status = 0;
    uint32 num_blocks = 0;
    bool read_only = false;
    bool to_be_mounted = false;
    bool host_window = false;
}};
typedef std::vector<disk_drive_info> drive_vec;
static drive_vec drives;

struct DiskVolumeState {{
    char path[256];
    int16 drive;
    uint32 num_blocks;
    bool read_only;
    bool installed;
    bool host_window;
    bool disk_in_place;
    bool host_media_present;
}};
enum {{ dsDiskInPlace = 8 }};
static bool SysIsFixedDisk(void *) {{ return true; }}
static bool SysIsDiskInserted(void *) {{ return true; }}
static bool g_read_mac_called = false;
[[maybe_unused]] static uint8 ReadMacInt8(uint32) {{ g_read_mac_called = true; return 8; }}
// #169: the volume-state report reads the guest through this reader; a wiped
// Gen-1 status pointer must reach neither accessor.
static bool DiskRestoreReadGuest(uint32, uint8 *out, uint32) {{ g_read_mac_called = true; *out = 8; return true; }}

static bool disk_driver_opened = false;
static bool acc_run_called = false;
static const int16 DiskRefNum = -63;
static int16 DiskDrvrRefNum = -63;
static uint32 disk_startlib_regentry = 0;
static bool disk_boot_gestalt_declined = false;
uint32 DiskIconAddr = 0;

enum ExtfsUnit62TickState {{
    EXTFS_UNIT62_ST_UNREAD = -1,
    EXTFS_UNIT62_ST_OFF = 0,
    EXTFS_UNIT62_ST_WAIT = 1,
    EXTFS_UNIT62_ST_DONE = 2
}};
static int g_extfs_unit62_state = EXTFS_UNIT62_ST_UNREAD;
static time_t g_extfs_unit62_mounted_at = 0;

enum DiskClassicNwInstallState {{
    DISK_CLASSIC_NW_UNREAD = -1,
    DISK_CLASSIC_NW_OFF = 0,
    DISK_CLASSIC_NW_ARMED = 1,
    DISK_CLASSIC_NW_OBSERVING = 2,
    DISK_CLASSIC_NW_DONE = 3
}};
static bool g_disk_classic_restore_pending = false;
static bool g_disk_classic_restore_preattached = false;
static int g_disk_classic_restore_bind_result = 0;
static int g_disk_classic_nw_state = DISK_CLASSIC_NW_UNREAD;
static time_t g_disk_classic_nw_installed_at = 0;
static time_t g_disk_classic_nw_ready_at = 0;
static uint32 sony_offset = 0;

// Host configuration boundaries only; owner eligibility/reset is production code.
static bool MachineProfileIsNewWorld() {{ return sony_offset == 0; }}
static bool RomCompatIsV0228() {{ return true; }}
static bool MachineFrontierGate(const char *) {{ return true; }}
[[maybe_unused]] static const char *PrefsFindString(const char *) {{ return "owned-shared"; }}
static bool ss_extfs_has_roots(void) {{ return true; }}
{owner_globals}
{owner_requested}

{disk_fn}

{_extract_fn(DISK_CPP.read_text(), "static void disk_fill_volume_state(const disk_drive_info &info, DiskVolumeState *out)")}

{_extract_fn(DISK_CPP.read_text(), "bool DiskVolumeStateAt(int index, DiskVolumeState *out)")}

{unit62_fn}

int main() {{
    setenv("NS_EXTFS_SINGLE_DISK_OWNER", "1", 1);
    setenv("NS_M18_DISK_CLASSIC", "1", 1);
    // 1. NewWorld (sony_offset == 0): DiskIconAddr, drives[] status/num/to_be_mounted,
    //    and StartLib/Gestalt statics must all be cleared across same-PID Restart.
    sony_offset = 0;
    disk_driver_opened = true;
    acc_run_called = true;
    DiskDrvrRefNum = -49;
    DiskIconAddr = 0x00b370c0u;
    disk_startlib_regentry = 0x00abcdefu;
    disk_boot_gestalt_declined = true;
    g_extfs_unit62_state = EXTFS_UNIT62_ST_DONE;
    g_extfs_unit62_mounted_at = 12345;
    g_disk_classic_restore_pending = true;
    g_disk_classic_restore_preattached = true;   // #169 bind describes the wiped guest
    g_disk_classic_restore_bind_result = 1;
    g_disk_classic_nw_state = DISK_CLASSIC_NW_DONE;
    g_disk_classic_nw_installed_at = 67890;
    g_disk_classic_nw_ready_at = 11111;

    int dummy_fh = 1;
    drives.clear();
    drives.push_back({{&dummy_fh, "/tmp/attached.dsk", 8, 0x00401000u, 1024, false, true, false}});
    drives.push_back({{nullptr, "/tmp/detached.dsk", 9, 0x00402000u, 2048, false, true, false}});

    const uint32 previous_owner_generation = g_shared_owner_generation;
    g_shared_owner_sysv = 0x0922;
    g_shared_owner = {{NS_SHARED_OWNER_VERIFIED, previous_owner_generation, 1, 2, 3}};

    ns_extfs_disk_unit62_reset();

    assert(g_shared_owner_generation == previous_owner_generation + 1);
    assert(g_shared_owner_sysv == 0 && g_shared_owner.phase == NS_SHARED_OWNER_WAIT);
    assert(g_shared_owner.generation == g_shared_owner_generation);
    assert(!g_shared_owner.handle && !g_shared_owner.dce && !g_shared_owner.stub);

    assert(!disk_driver_opened);
    assert(!acc_run_called);
    assert(DiskDrvrRefNum == DiskRefNum);
    assert(DiskIconAddr == 0u);
    assert(disk_startlib_regentry == 0u);
    assert(!disk_boot_gestalt_declined);
    assert(g_extfs_unit62_state == EXTFS_UNIT62_ST_UNREAD);
    assert(g_extfs_unit62_mounted_at == 0);
    assert(!g_disk_classic_restore_pending);
    assert(!g_disk_classic_restore_preattached && g_disk_classic_restore_bind_result == 0);
    assert(g_disk_classic_nw_state == DISK_CLASSIC_NW_UNREAD);
    assert(g_disk_classic_nw_installed_at == 0);
    assert(g_disk_classic_nw_ready_at == 0);

    // Attached and detached slots both reset to DiskInit() defaults: status=0, num=-1, to_be_mounted=false.
    assert(drives[0].status == 0u);
    assert(drives[0].num == -1);
    assert(drives[0].to_be_mounted == false);
    assert(drives[1].status == 0u);
    assert(drives[1].num == -1);
    assert(drives[1].to_be_mounted == false);

    // DiskVolumeStateAt() must report installed=false, disk_in_place=false, drive=0
    // without touching guest RAM (ReadMacInt8 must not be called).
    g_read_mac_called = false;
    DiskVolumeState st = {{}};
    assert(DiskVolumeStateAt(0, &st));
    assert(!st.installed && !st.disk_in_place && st.drive == 0);
    assert(DiskVolumeStateAt(1, &st));
    assert(!st.installed && !st.disk_in_place && st.drive == 0);
    assert(!g_read_mac_called);

    // 2. OldWorld (sony_offset != 0): PatchROM() placed DiskIconAddr in ROM before OP_RESET;
    //    OP_RESET -> EmulOpResetGuestServices() MUST preserve DiskIconAddr while clearing driver flags.
    sony_offset = 0x00123400u;
    disk_driver_opened = true;
    acc_run_called = true;
    DiskIconAddr = 0x50124000u;
    g_extfs_unit62_state = EXTFS_UNIT62_ST_DONE;
    g_extfs_unit62_mounted_at = 99;

    ns_extfs_disk_unit62_reset();

    assert(!disk_driver_opened);
    assert(!acc_run_called);
    assert(DiskIconAddr == 0x50124000u);
    assert(g_extfs_unit62_state == EXTFS_UNIT62_ST_UNREAD);
    assert(g_extfs_unit62_mounted_at == 0);
    return 0;
}}
"""
    cpp = tmp_path / "test_reset.cpp"
    exe = tmp_path / "test_reset"
    cpp.write_text(harness)
    subprocess.run([cxx, "-std=c++17", "-Wall", "-Werror", "-I", str(REPO / "SheepShaver/src/include"), str(cpp), "-o", str(exe)],
                   check=True, timeout=120)
    subprocess.run([str(exe)], check=True, timeout=30)


@pytest.mark.host_integration
def test_compiled_adb_and_extfs_restart_reset_behavior(tmp_path):
    """Compile and execute verbatim ADBResetForRestart() and ExtFSResetForRestart()."""
    cxx = shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if cxx is None:
        pytest.skip("no host C++ compiler available")

    adb_src = ADB_CPP.read_text()
    hw_key_pending_fn = _extract_fn(adb_src, "static unsigned hw_key_pending(void)\n{")
    hw_key_reset_fn = _extract_fn(adb_src, "static void hw_key_reset_queue(void)\n{")
    hw_key_drop_owed_fn = _extract_fn(adb_src, "static void hw_key_drop_owed_on_reset(void)\n{")
    adb_fn = _extract_fn(adb_src, "void ADBResetForRestart(void)\n{")
    extfs_source = EXTFS_CPP.read_text()
    extfs_fn = _extract_fn(extfs_source, "void ExtFSResetForRestart(void)")
    delete_state = extfs_source[extfs_source.index("struct ExtFSDeleteMount {"):
                                extfs_source.index("static const uint16 extfs_locate_fcb_stub_words[]")]


    harness = f"""
#include <cassert>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

typedef uint8_t uint8;
typedef int16_t int16;
typedef uint32_t uint32;
typedef uint64_t uint64;

struct B2_mutex {{ int locked = 0; int lock_calls = 0; int unlock_calls = 0; }};
static B2_mutex g_mutex_obj;
static B2_mutex *mouse_lock = &g_mutex_obj;
static void B2_lock_mutex(B2_mutex *m) {{ m->locked++; m->lock_calls++; }}
static void B2_unlock_mutex(B2_mutex *m) {{ m->locked--; m->unlock_calls++; }}

struct MouseButtonQueue {{
    uint8_t states[8];
    uint8_t read_index;
    uint8_t count;
    uint8_t current;
    bool needs_convergence;
    uint64_t transitions_in;
    uint64_t transitions_out;
    uint64_t duplicates_coalesced;
    uint64_t overflow_dropped;
}};
struct ADBMouseButtonQueue {{
    MouseButtonQueue pending;
    uint8_t last_reported;
}};
struct ADBHleKeyRing {{
    uint8_t slot[64];
    unsigned read, write;
    uint64_t attempted, enqueued, delivered, overflow;
}};
struct ADBOwedKeyUps {{
    uint8_t bits[16];
    unsigned count;
    uint64_t deferred;
    uint64_t coalesced;
    uint64_t flushed;
}};

static const unsigned KEY_BUFFER_SIZE = 64;
static bool ns_phase_enabled = true;
static uint64_t ns_phase_epoch = 7;
static bool hle_mouse_r3_seen = true;
static bool hle_key_r3_seen = true;
static bool hle_input_bridge_ready = true;
static ADBMouseButtonQueue hw_mouse_button_queue = {{
    {{{{1, 0, 1}}, 2, 3, 1, true, 50, 47, 5, 2}},
    1
}};
static uint8 hw_key_buffer[KEY_BUFFER_SIZE] = {{}};
static unsigned int hw_key_read_ptr = 0, hw_key_write_ptr = 0;
static uint64 hw_key_attempted = 0;
static uint64 hw_key_enqueued = 0;
static uint64 hw_key_delivered = 0;
static uint64 hw_key_overflow = 0;
static uint64 hw_key_reset_discarded = 0;
static uint64 hw_key_reset_discarded_up = 0;
static uint64 hw_key_owed_reset = 0;
static ADBOwedKeyUps hw_owed = {{}};
static ADBHleKeyRing hle_keys = {{}};
static ADBOwedKeyUps hle_owed = {{}};
static bool hw_abs_valid = true;
static int hw_mouse_dx = 42, hw_mouse_dy = -17;
static bool hw_guest_valid = true;
static int hw_guest_x = 320, hw_guest_y = 240;
static int hw_guest_obs_x = 320, hw_guest_obs_y = 240;
static uint32 hw_guest_obs_seq = 99;
static int mouse_x = 12, mouse_y = 34, old_mouse_x = 56, old_mouse_y = 78;
static bool mouse_button[3] = {{true, false, true}};
static bool old_mouse_button[3] = {{false, true, true}};
static uint8 key_states[16] = {{0xff, 0x01}};
static unsigned int button_read_ptr = 2, button_write_ptr = 7;
static uint8 mouse_reg_3[2] = {{0x99, 0x04}};
static uint8 key_reg_2[2] = {{0x11, 0x22}};
static uint8 key_reg_3[2] = {{0x77, 0x09}};
static uint8 m_keyboard_type = 0x05;

{hw_key_pending_fn}

{hw_key_reset_fn}

{hw_key_drop_owed_fn}

{adb_fn}

struct FSItem {{
    FSItem *next;
    uint32 id;
    uint32 parent_id;
    FSItem *parent;
    char *name;
    char guest_name[32];
    char *mount_root_path;
    bool mount_read_only;
    time_t mtime;
    int cache_dircount;
}};
typedef int32_t int32;
enum {{ ROOT_PARENT_ID = 1, ROOT_ID = 2, fsUsrCNID = 16 }};
static uint32 fs_data = 0x00b01000u;
static int drive_number = 7;
static uint32 next_cnid = 99;
static FSItem *first_fs_item = nullptr;
static FSItem *last_fs_item = nullptr;
static char RootPath[64] = "/tmp/shared-folder";
static bool ready = true;
static bool g_extfs_volume_mounted = true;
static bool g_virtual_root_mode = false;
static std::recursive_mutex g_extfs_mutex;
static std::vector<FSItem *> g_mount_roots;
static std::unordered_map<uint32, int32> g_mount_open_handles;
static std::unordered_map<uint32, uint32> g_open_fcb_mount;
static unsigned index_insert_calls = 0;
static void extfs_index_insert(FSItem *) {{ ++index_insert_calls; }}
{delete_state}
// Exercise the real reset body's observer guard and exact restart reason.
static bool trace_enabled = false;
static unsigned trace_stop_calls = 0;
static bool save_trace_enabled() {{ return trace_enabled; }}
struct ResetSaveTrace {{
    void stop(const char *reason) {{
        assert(trace_enabled && std::strcmp(reason, "restart") == 0);
        ++trace_stop_calls;
    }}
}};
static ResetSaveTrace save_trace;
static unsigned reset_open_handles_calls = 0;
static void ss_extfs_reset_open_handles(void) {{ ++reset_open_handles_calls; }}
static unsigned handle_table_reset_calls = 0;
static void extfs_handle_table_reset(void) {{ ++handle_table_reset_calls; g_mount_open_handles.clear(); g_open_fcb_mount.clear(); ss_extfs_reset_open_handles(); }}
static unsigned index_clear_calls = 0;
static bool last_index_clear_keep_roots = false;
static void extfs_index_clear(bool keep_roots) {{
    ++index_clear_calls;
    last_index_clear_keep_roots = keep_roots;
}}

{extfs_fn}

int main() {{
    // Seed consistent Gen-1 conservation state:
    // 10 delivered + 3 pending (1 key-down 0x00, 2 key-ups 0x80, 0x81) => enqueued=13
    // 2 owed key-ups still pending, 1 flushed, 1 coalesced => deferred=4
    // 1 overflow => attempted = (13 - 1) + 1 + 4 = 17
    hw_key_delivered = 10;
    hw_key_enqueued = 13;
    hw_key_overflow = 1;
    hw_key_attempted = 17;
    hw_key_read_ptr = 2;
    hw_key_write_ptr = 5;
    hw_key_buffer[2] = 0x00;
    hw_key_buffer[3] = 0x80;
    hw_key_buffer[4] = 0x81;
    hw_owed.bits[0] = 0x03;
    hw_owed.count = 2;
    hw_owed.flushed = 1;
    hw_owed.coalesced = 1;
    hw_owed.deferred = 4;
    hle_keys.write = 3;
    hle_owed.count = 1;

    ADBResetForRestart();

    // Conservation math must remain 100% intact across Restart.
    const unsigned key_pending = hw_key_pending();
    const bool accepted_conserve =
        hw_key_enqueued == hw_key_delivered + hw_key_reset_discarded + key_pending;
    const bool attempted_conserve =
        hw_key_attempted == (hw_key_enqueued - hw_owed.flushed) + hw_key_overflow + hw_owed.deferred &&
        hw_owed.deferred == hw_owed.flushed + hw_owed.coalesced + hw_owed.count + hw_key_owed_reset;
    assert(accepted_conserve);
    assert(attempted_conserve);
    assert(hw_key_reset_discarded == 3);
    assert(hw_key_reset_discarded_up == 4); // 2 queued key-ups + 2 owed key-ups
    assert(hw_key_owed_reset == 2);
    assert(ns_phase_epoch == 8);

    assert(mouse_lock == &g_mutex_obj);
    assert(g_mutex_obj.locked == 0 && g_mutex_obj.lock_calls == 1 && g_mutex_obj.unlock_calls == 1);
    assert(!hle_mouse_r3_seen && !hle_key_r3_seen && !hle_input_bridge_ready);
    // Pending button slots cleared while cumulative process-exit counters preserved.
    assert(hw_mouse_button_queue.pending.count == 0 && hw_mouse_button_queue.pending.read_index == 0);
    assert(hw_mouse_button_queue.pending.current == 0 && !hw_mouse_button_queue.pending.needs_convergence);
    assert(hw_mouse_button_queue.last_reported == 0);
    assert(hw_mouse_button_queue.pending.transitions_in == 50);
    assert(hw_mouse_button_queue.pending.transitions_out == 47);
    assert(hw_mouse_button_queue.pending.duplicates_coalesced == 5);
    assert(hw_mouse_button_queue.pending.overflow_dropped == 2);

    assert(hw_key_read_ptr == 0 && hw_key_write_ptr == 0);
    assert(hw_owed.count == 0 && hw_owed.bits[0] == 0);
    assert(hle_keys.write == 0 && hle_owed.count == 0);
    assert(!hw_abs_valid && hw_mouse_dx == 0 && hw_mouse_dy == 0);
    assert(!hw_guest_valid && hw_guest_x == 0 && hw_guest_y == 0);
    assert(hw_guest_obs_x == 0 && hw_guest_obs_y == 0 && hw_guest_obs_seq == 0);
    assert(mouse_x == 0 && mouse_y == 0 && old_mouse_x == 0 && old_mouse_y == 0);
    assert(!mouse_button[0] && !mouse_button[2] && !old_mouse_button[1] && !old_mouse_button[2]);
    assert(key_states[0] == 0 && key_states[1] == 0);
    assert(button_read_ptr == 0 && button_write_ptr == 0);
    assert(mouse_reg_3[0] == 0x63 && mouse_reg_3[1] == 0x01);
    assert(key_reg_2[0] == 0xff && key_reg_2[1] == 0xff);
    assert(key_reg_3[0] == 0x62 && key_reg_3[1] == 0x05);
    assert(m_keyboard_type == 0x05);

    // Edge case: mouse_lock == NULL. The reset clears every held key, Caps Lock
    // included: the #995 bootcapslock re-seed was retired with the D11E4 spike.
    mouse_lock = nullptr;
    key_states[0x39 >> 3] = 0xff;
    ADBResetForRestart();
    assert(key_states[0x39 >> 3] == 0);
    assert(ns_phase_epoch == 9);

    // Edge case: ExtFSResetForRestart() when first_fs_item == NULL must be safe.
    first_fs_item = nullptr;
    last_fs_item = nullptr;
    fs_data = 0x12345678u;
    drive_number = 5;
    next_cnid = 42;
    extfs_delete_mount = {{7, 0x345600u, -5, 5}};
    ExtFSResetForRestart();
    assert(extfs_delete_mount.epoch == 8);
    assert(extfs_delete_mount.vcb == 0 && extfs_delete_mount.vref == 0 && extfs_delete_mount.drive == 0);
    assert(fs_data == 0u && drive_number == 0 && next_cnid == fsUsrCNID);
    assert(first_fs_item == nullptr && last_fs_item == nullptr);
    assert(index_clear_calls == 1 && last_index_clear_keep_roots);

    // Build root parent + root + 2 dynamic Gen-1 FSItems.
    auto make_item = [](uint32 id, const char *s, const char *mroot = nullptr, bool mro = false) {{
        FSItem *it = new FSItem{{}};
        it->id = id;
        it->name = new char[std::strlen(s) + 1];
        std::strcpy(it->name, s);
        std::strncpy(it->guest_name, s, 31);
        it->guest_name[31] = 0;
        if (mroot) {{
            it->mount_root_path = new char[std::strlen(mroot) + 1];
            std::strcpy(it->mount_root_path, mroot);
        }}
        it->mount_read_only = mro;
        return it;
    }};
    FSItem *root_parent = make_item(ROOT_PARENT_ID, "");
    FSItem *root = make_item(ROOT_ID, "Unix");
    FSItem *dyn1 = make_item(16, "file1.txt");
    FSItem *dyn2 = make_item(17, "file2.txt");
    root_parent->next = root;
    root->next = dyn1;
    dyn1->next = dyn2;
    first_fs_item = root_parent;
    last_fs_item = dyn2;
    fs_data = 0x00b01000u;
    drive_number = 7;
    next_cnid = 99;

    ExtFSResetForRestart();

    assert(fs_data == 0u);
    assert(drive_number == 0);
    assert(next_cnid == fsUsrCNID);
    assert(first_fs_item == root_parent);
    assert(first_fs_item->next == root);
    assert(root->next == nullptr);
    assert(last_fs_item == root);
    assert(ready && std::strcmp(RootPath, "/tmp/shared-folder") == 0);
    assert(index_clear_calls == 2 && last_index_clear_keep_roots);
    assert(trace_stop_calls == 0); // disabled resets must not stop the observer

    trace_enabled = true;
    ExtFSResetForRestart();
    assert(trace_stop_calls == 1); // enabled reset stops exactly once with "restart"
    assert(reset_open_handles_calls == 3);
    assert(index_clear_calls == 3 && last_index_clear_keep_roots);
    assert(fs_data == 0u && drive_number == 0 && next_cnid == fsUsrCNID);
    assert(first_fs_item == root_parent && root_parent->next == root);
    assert(last_fs_item == root && root->next == nullptr);
    assert(ready && std::strcmp(RootPath, "/tmp/shared-folder") == 0);

    // Multi-root preservation across ExtFSResetForRestart: configured mount roots survive reset while dynamic children clear.
    FSItem *mount1 = make_item(42, "ExtraRO", "/tmp/extra-ro", true);
    mount1->parent_id = ROOT_ID;
    mount1->parent = root;
    FSItem *dyn3 = make_item(43, "transient.txt");
    root->next = mount1;
    mount1->next = dyn3;
    last_fs_item = dyn3;
    g_mount_roots.push_back(mount1);
    g_mount_open_handles[42] = 2;
    next_cnid = 44;
    ExtFSResetForRestart();
    assert(g_mount_open_handles.empty());
    assert(g_mount_roots.size() == 1);
    assert(g_mount_roots[0]->id == fsUsrCNID && next_cnid == fsUsrCNID + 1);
    assert(std::strcmp(g_mount_roots[0]->mount_root_path, "/tmp/extra-ro") == 0);
    assert(g_mount_roots[0]->mount_read_only);
    assert(root->next == g_mount_roots[0] && last_fs_item == g_mount_roots[0] && g_mount_roots[0]->next == nullptr);
    assert(index_insert_calls >= 1);
    assert(!g_extfs_volume_mounted);
    g_open_fcb_mount.clear();

    // Cleanup sentinels
    delete[] g_mount_roots[0]->mount_root_path;
    delete[] g_mount_roots[0]->name;
    delete g_mount_roots[0];
    g_mount_roots.clear();

    // Empty virtual-root restart clears virtual-root latch when no primary or mount roots remain.
    RootPath[0] = 0;
    g_virtual_root_mode = true;
    ready = true;
    root->next = nullptr;
    last_fs_item = root;
    ExtFSResetForRestart();
    assert(!g_virtual_root_mode && !ready);
    assert(g_mount_open_handles.empty() && g_open_fcb_mount.empty());

    delete[] root->name; delete root;
    delete[] root_parent->name; delete root_parent;
    return 0;
}}
"""
    cpp = tmp_path / "test_adb_extfs_reset.cpp"
    exe = tmp_path / "test_adb_extfs_reset"
    cpp.write_text(harness)
    subprocess.run([cxx, "-std=c++17", "-Wall", "-Werror", str(cpp), "-o", str(exe)],
                   check=True, timeout=120)
    subprocess.run([str(exe)], check=True, timeout=30)


def test_emul_op_and_newworld_restart_wiring():
    emul_src = EMUL_OP.read_text()
    rom_src = ROM_PATCHES.read_text()
    assert "extern void ns_extfs_disk_unit62_reset(void);" in ROM_PATCHES_H.read_text()
    assert "extern void DiskResetGuestDriverState(bool clear_relocated_icon);" in DISK_H.read_text()
    assert "extern void ADBResetForRestart(void);" in ADB_H.read_text()
    assert "extern void ExtFSResetForRestart(void);" in EXTFS_H.read_text()

    # No function-local latches left in idle hooks.
    assert "static int newworld_extfs_state" not in emul_src
    assert "static bool s_done = false;" not in _extract_fn(emul_src, "static void force_altivec_idle_service")
    assert "static int state" not in _extract_fn(rom_src, "void ns_extfs_disk_unit62_tick(bool extfs_mounted)")
    assert "static int state" not in _extract_fn(rom_src, "void ns_disk_classic_nw_install_tick(void)")

    # EmulOpResetGuestServices resets all idle latches and delegates to ns_extfs_disk_unit62_reset().
    reset_body = _extract_fn(emul_src, 'extern "C" void EmulOpResetGuestServices(void)')
    assert "g_newworld_extfs_state = EXTFS_IDLE_DISABLED;" in reset_body
    assert "g_force_altivec_done = false;" in reset_body
    assert "ns_extfs_disk_unit62_reset();" in reset_body

    # Scoped check: ns_newworld_reset_machine() invokes EmulOp, ADB, and ExtFS restart resets.
    nw_reset = _extract_fn(MACHINE_RESTART.read_text(), "bool ns_newworld_reset_machine(void)")
    assert "EmulOpResetGuestServices();" in nw_reset
    assert "ADBResetForRestart();" in nw_reset
    assert "ExtFSResetForRestart();" in nw_reset
