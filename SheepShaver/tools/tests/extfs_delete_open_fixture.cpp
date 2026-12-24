// Actual delete/lookup/stub bodies are substituted by the Python driver.
// Memory translation, path resolution and the FSM trap are explicit boundaries.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <fcntl.h>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>
using uint8 = uint8_t; using uint16 = uint16_t; using int16 = int16_t;
using uint32 = uint32_t; using uint64 = uint64_t; using uintptr = uintptr_t;
// Keep the real record offsets without importing emulator memory accessors.
#define MACOS_UTIL_H
#define FOURCC(a,b,c,d) ((uint32(a) << 24) | (uint32(b) << 16) | (uint32(c) << 8) | uint32(d))
#include "extfs_defs.h"
#include "vm_guest_buffer.h"
#define SHEEPSHAVER 1
#define D(x)
static constexpr int noErr = 0, wPrErr = -44, paramErr = -50, fnfErr = -43, fBsyErr = -47;
static int guest_reason = VMGB_SERVED_HOST_REGION;
static constexpr int MY_FSID = 0x4e53, MAX_PATH_LENGTH = 1024, M68K_RTS = 0x4e75;
static constexpr unsigned fsLocateFCB = 802, SIZEOF_fsLocateFCB = 40, SIZEOF_fsdat = 842;
static constexpr unsigned ioVRefNum = 22; // IOParam, macos_util.h
static constexpr unsigned qLink = 0;      // QElem, macos_util.h
static constexpr uint32 VCB_QHEAD = 0x358; // VCBQHdr.qHead low-memory global
static constexpr unsigned fsReturn = 306, fsAllocateVCB = 562, fsAddNewVCB = 578, fsDisposeVCB = 670;
static constexpr unsigned AL_BLK_SIZE = 512, CLUMP_SIZE = 8192;
#define DEBUG 0
#define EXTFS_SITE(x) 0
#define EXTFS_VCB_EXTENT (vcbDirCnt + 4)
static struct stat root_stat;
#if defined __APPLE__ && defined __MACH__
// Used only by fs_volume_mount()'s Apple creation-date branch.
static const char *RootPath = "/unused";
static uint32 get_creation_time(const char *) { return 0; }
static const char *extfs_vol_stat_path(void) { return RootPath; }
#endif
static const char VOLUME_NAME[28] = {4, 'U', 'n', 'i', 'x'};
static uint32 next_cnid = 16;
static uint32 TimeToMacTime(time_t value) { return uint32(value); }
static bool extfs_fields_ok(int, uint32 p, uint32 n, int) { return uint64(p) + n <= 4096; }
static uint8 memory[4096];
static bool forbid_reads, unreadable;
static uint32 deny_addr = ~0u; // one guest record without proven backing
static unsigned removes, calls, checks, byte_reads, queue_head_reads, queue_head_reads_total;
static uint32 save_trace_current = 1;
static uint32 fs_data = 1024;
static int drive_number = 7;
static bool ready = true, g_extfs_volume_mounted = true;
static uint8 emu_lowmem[0x400]; // stands in for the 68k NATMEM_EMU low-memory view
static uint16 ReadMacInt16(uint32 p) { assert(!forbid_reads && p + 2 <= sizeof memory); return (memory[p] << 8) | memory[p + 1]; }
static uint32 ReadMacInt32(uint32 p) { queue_head_reads += p == VCB_QHEAD; queue_head_reads_total += p == VCB_QHEAD; return (uint32(ReadMacInt16(p)) << 16) | ReadMacInt16(p + 2); }
static uint8 ReadMacInt8(uint32 p) { ++byte_reads; assert(!forbid_reads && p < sizeof memory); return memory[p]; }
static void WriteMacInt16(uint32 p, uint16 v) { assert(p + 2 <= sizeof memory); memory[p] = v >> 8; memory[p + 1] = v; }
static void WriteMacInt8(uint32 p, uint8 v) { assert(p < sizeof memory); memory[p] = v; }
static void WriteMacInt32(uint32 p, uint32 v) { WriteMacInt16(p, v >> 16); WriteMacInt16(p + 2, v); }
uint8_t *vm_guest_buffer_host_access_ex(uint32 p, uint32 n, int, int *reason, uint32 *, int *) {
    *reason = guest_reason;
    return !unreadable && p != deny_addr && uint64(p) + n <= sizeof memory ? memory + p : nullptr;
}
struct M68kRegisters { uint32 d[8] = {}, a[8] = {}; };
struct FSItem { uint32 id; uint32 parent_id; char *name; char *mount_root_path; bool mount_read_only; };
static char target_name[] = "target";
static char other_name[] = "other";
static FSItem item{42, 2, target_name, nullptr, false};
static FSItem renamed_item{42, 2, other_name, nullptr, false};
static time_t g_extfs_root_virtual_mtime = 0;
static bool extfs_item_is_read_only(FSItem *) { return false; }
static char full_path[MAX_PATH_LENGTH];
static std::string path;
static bool renamed, replaced, item_absent;
static int16 path_result;
static int16 get_item_and_path(uint32, uint32, FSItem *&out, bool = false, bool = true) { out = &item; std::strcpy(full_path, path.c_str()); return path_result; }
static FSItem *find_fsitem_by_id(uint32 id) { return item_absent || id != item.id ? nullptr : (renamed ? &renamed_item : &item); }
static void retire_fsitem(FSItem *) {}
static int16 errno2oserr() { return errno == ENOENT ? fnfErr : paramErr; }
static int extfs_open_strict_parent_anchored(FSItem *it, char *leaf_buf, size_t leaf_cap) {
    if (!it || !it->name || !it->name[0]) { errno = ENOENT; return -1; }
    const size_t slash = path.find_last_of('/');
    const std::string dir = (slash == std::string::npos) ? "." : path.substr(0, slash);
    std::snprintf(leaf_buf, leaf_cap, "%s", it->name);
    return open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}
static bool extfs_remove_at(int parent_fd, const char *leaf) { ++removes; return unlinkat(parent_fd, leaf, 0) == 0; }
struct Field { std::string kind; int64_t a, b, c, d; };
static std::vector<Field> fields;
static void save_trace_field(const char *k, int64_t a, int64_t b = 0, int64_t c = 0, int64_t d = 0) { if (save_trace_current) fields.push_back({k, a, b, c, d}); }
@STATE@
extern "C" { uint64 ns_m18_natmem_emu_base = 0; }
static void Execute68k(uint32, M68kRegisters *);
static void Execute68kTrap(uint16 trap, M68kRegisters *r) { assert(trap == 0xa02f && r->d[0] == 7); }
@BODIES@

struct Open { uint32 volume, cnid, fcb; int16 ref; bool resource; };
static std::vector<Open> opens;
static int16 forced_result;
static bool incomplete, reset_in_call, remount_in_call, wrong_fcb, wrong_cnid;
static bool nil_success, bad_pointer, unreadable_after, replace_with_symlink;
static void make_file() { FILE *f = fopen(path.c_str(), "wb"); assert(f); assert(fputs("payload", f) >= 0); assert(fclose(f) == 0); }

static void fsm_trap(uint32 &sp, M68kRegisters *r) {
    // Independently decode Pascal's callee stack; outputs must be distinct,
    // initialized own-frame locals above the word result, not shared fsReturn.
    assert(r->d[0] == 2);
    const uint32 fcb_out = ReadMacInt32(sp), ref_out = ReadMacInt32(sp + 4);
    const uint32 name = ReadMacInt32(sp + 8), cnid = ReadMacInt32(sp + 12), vcb = ReadMacInt32(sp + 16);
    assert(name == 0 && cnid == 42 && vcb == 128);
    assert(ref_out == sp + 22 && fcb_out == ref_out + 2);
    assert(ReadMacInt16(ref_out) == 0 && ReadMacInt32(fcb_out) == 0);
    int16 result = fnfErr;
    for (const auto &open : opens) if (open.volume == vcb && open.cnid == cnid) {
        result = noErr;
        WriteMacInt16(ref_out, open.ref);
        WriteMacInt32(fcb_out, bad_pointer ? 4095 : open.fcb);
        WriteMacInt32(open.fcb + fcbFlNm, wrong_cnid ? 99 : open.cnid);
        WriteMacInt32(open.fcb + fcbVPtr, wrong_fcb ? 129 : open.volume);
        memory[open.fcb + fcbFlags] = open.resource ? fcbResourceMask : 0;
        break;
    }
    if (forced_result) result = forced_result;
    if (nil_success) result = noErr;
    WriteMacInt16(sp + 20, result); sp += 20; // Pascal callee pops arguments
}

static void Execute68k(uint32 pc, M68kRegisters *r) {
    if (pc == fs_data + fsAllocateVCB) {
        assert(r->a[0] == fs_data + fsReturn && r->a[1] == fs_data + fsReturn + 2);
        WriteMacInt16(r->a[0], EXTFS_VCB_EXTENT); WriteMacInt32(r->a[1], 128);
        r->d[0] = 0x12340000; return;
    }
    if (pc == fs_data + fsAddNewVCB) {
        assert(r->a[0] == fs_data + fsReturn && r->a[1] == 128 && r->d[0] == 7);
        WriteMacInt16(r->a[0], uint16(-5)); // API writes exactly a short*
        WriteMacInt16(r->a[0] + 2, 0x1234); // distinct adjacent word must not become vRef
        WriteMacInt16(128 + vcbVRefNum, uint16(-5)); WriteMacInt16(128 + vcbDrvNum, 7);
        r->d[0] = 0x56780000; return;
    }
    ++calls;
    assert(pc == fs_data + fsLocateFCB && r->d[2] == 0);
    uint32 sp = 3800;
    const uint32 initial_sp = sp;
    for (unsigned step = 0; step < 32; ++step) {
        const uint16 op = ReadMacInt16(pc); pc += 2;
        switch (op) {
            case 0x42a7: sp -= 4; WriteMacInt32(sp, 0); break;
            case 0x4267: sp -= 2; WriteMacInt16(sp, 0); break;
            case 0x244f: r->a[2] = sp; break;
            case 0x47ef: r->a[3] = sp + int16(ReadMacInt16(pc)); pc += 2; break;
            case 0x2f08: case 0x2f09: case 0x2f0a: case 0x2f0b:
                sp -= 4; WriteMacInt32(sp, r->a[op - 0x2f08]); break;
            case 0x2f00: sp -= 4; WriteMacInt32(sp, r->d[0]); break;
            case 0x7002: r->d[0] = 2; break;
            case 0xa824:
                if (incomplete) return; // no completion marker, cannot authorize unlink
                if (reset_in_call || remount_in_call) {
                    extfs_delete_mount_clear();
                    if (remount_in_call) { extfs_delete_mount.vcb = 128; extfs_delete_mount.vref = -5; extfs_delete_mount.drive = 7; }
                    else fs_data = 0;
                    forbid_reads = true; return; // host must check epoch before any guest read
                }
                fsm_trap(sp, r);
                if (unreadable_after) unreadable = true;
                if (renamed) {} // mapping is changed before caller re-resolves it
                if (replaced || replace_with_symlink) {
                    assert(rename(path.c_str(), (path + ".old").c_str()) == 0);
                    if (replace_with_symlink) assert(symlink((path + ".old").c_str(), path.c_str()) == 0);
                    else make_file();
                }
                break;
            case 0x301f: r->d[0] = 0x12340000 | ReadMacInt16(sp); sp += 2; break;
            case 0x321f: r->d[1] = 0x56780000 | ReadMacInt16(sp); sp += 2; break;
            case 0x205f: r->a[0] = ReadMacInt32(sp); sp += 4; break;
            case 0x243c: r->d[2] = ReadMacInt32(pc); pc += 4; break;
            case M68K_RTS: assert(sp == initial_sp); return;
            default: assert(false && "unexpected stub instruction");
        }
    }
    assert(false && "stub did not complete within instruction bound");
}

static void init() {
    deny_addr = ~0u; forbid_reads = unreadable = renamed = replaced = item_absent = false;
    incomplete = reset_in_call = remount_in_call = wrong_fcb = wrong_cnid = false;
    nil_success = bad_pointer = unreadable_after = replace_with_symlink = false;
    forced_result = path_result = 0; calls = removes = byte_reads = queue_head_reads = 0; save_trace_current = 1; fields.clear(); opens.clear();
    ready = g_extfs_volume_mounted = true; ns_m18_natmem_emu_base = 0; memset(emu_lowmem, 0, sizeof emu_lowmem);
    fs_data = 1024; drive_number = 7; guest_reason = VMGB_SERVED_HOST_REGION; memset(memory, 0, sizeof memory);
    extfs_delete_mount = {1, 128, -5, 7, 0};
    WriteMacInt16(128 + vcbFSID, MY_FSID); WriteMacInt16(128 + vcbVRefNum, -5); WriteMacInt16(128 + vcbDrvNum, 7);
    // A plausible live queue exists on every path; only a restore may read it.
    WriteMacInt32(VCB_QHEAD, 128);
    extfs_init_locate_fcb_stub(fs_data + fsLocateFCB); make_file();
}
static void check(int16 expected, bool removed) {
    assert(fs_delete(0, 0, 128) == expected); ++checks;
    assert(removes == unsigned(removed));
    assert(access(path.c_str(), F_OK) == (removed ? -1 : 0));
}
// State as a successful ss_extfs_load_cnids() leaves it: no identity, adoption armed.
static void restored() {
    init(); extfs_delete_mount = {};
    extfs_delete_mount.epoch = 1; extfs_delete_mount.restore_pending = 1;
}
static void add_vcb(uint32 at, int16 fsid, int16 vref, int16 drive, uint32 next) {
    WriteMacInt32(at + qLink, next); WriteMacInt16(at + vcbFSID, fsid);
    WriteMacInt16(at + vcbVRefNum, vref); WriteMacInt16(at + vcbDrvNum, drive);
}
// Refused adoption: paramErr, no host removal, no UTLocateFCB call, identity
// still empty, and the proof stays armed for a later delete.
static void refused(uint32 failures = 1) {
    check(paramErr, false);
    assert(calls == 0 && extfs_delete_mount.vcb == 0 && extfs_delete_mount.restore_pending == 1 + failures);
}
// Overlapping filler VCBs 16 bytes apart: link at +0, compared fields at +72..79
// land in the unused second half of a later slot. Foreign FSID 0 throughout.
static void chain(unsigned fillers, uint32 tail) {
    const uint32 base = 1880;
    assert(fillers && base + 16 * fillers + vcbVRefNum + 2 <= sizeof memory);
    WriteMacInt32(VCB_QHEAD, base);
    for (unsigned i = 0; i < fillers; ++i)
        WriteMacInt32(base + 16 * i + qLink, i + 1 < fillers ? base + 16 * (i + 1) : tail);
}
int main(int argc, char **argv) {
    assert(argc == 2); path = std::string(argv[1]) + "/target";
    const Open df{128, 42, 256, 506, false}, rf{128, 42, 512, 514, true};
    // Bind through the actual mount producer; no manually seeded vRef for these.
    init(); extfs_delete_mount.vcb = 0;
    assert(fs_volume_mount(64) == noErr);
    assert(extfs_delete_mount.vcb == 128 && extfs_delete_mount.vref == -5);
    assert(int16(ReadMacInt16(64 + ioVRefNum)) == -5);
    assert(ReadMacInt16(fs_data + fsReturn + 2) == 0x1234);
    check(noErr, true);
    init(); extfs_delete_mount.vcb = 0;
    assert(fs_volume_mount(64) == noErr); opens = {df}; check(fBsyErr, false);
    // Disabled tracing must not read the extra fcbFlags byte at all.
    init(); opens = {df}; save_trace_current = 0; check(fBsyErr, false);
    assert(byte_reads == 0 && fields.empty());
    // Unlink concerns the entry, including dangling symbolic links.
    init(); assert(unlink(path.c_str()) == 0);
    assert(symlink((path + ".missing").c_str(), path.c_str()) == 0);
    check(noErr, true);
    init(); replace_with_symlink = true; check(fBsyErr, false);
    assert(unlink(path.c_str()) == 0 && unlink((path + ".old").c_str()) == 0);
    init(); guest_reason = VMGB_SERVED_TRANSLATED; check(noErr, true); assert(calls == 1);
    init(); guest_reason = VMGB_SERVED_TRANSLATED; opens = {df}; check(fBsyErr, false); assert(calls == 1);
    init(); guest_reason = VMGB_SERVED_FLAT_NO_MMU; check(paramErr, false); assert(calls == 0);
    init(); guest_reason = VMGB_REASON_COUNT + 99; check(paramErr, false); assert(calls == 0);
    init(); opens = {df}; check(fBsyErr, false);
    assert(fields.back().kind == "delete-fcb-match" && fields.back().a == 506 && fields.back().c == 0);
    init(); opens = {rf}; check(fBsyErr, false);
    assert(fields.back().c == 1);
    init(); opens = {df, rf}; check(fBsyErr, false);
    init(); opens = {df}; check(fBsyErr, false); // one fork closed, other remains
    init(); check(noErr, true); // both forks closed: exact fnfErr, initialized outputs
    init(); opens = {{129, 42, 256, 506, false}, {128, 99, 512, 514, true}}; check(noErr, true);
    for (int16 err : {-38, -51, -50}) { init(); forced_result = err; check(err, false); }
    init(); opens = {df}; forced_result = fnfErr; check(paramErr, false);
    init(); opens = {df}; wrong_fcb = true; check(paramErr, false);
    init(); opens = {df}; wrong_cnid = true; check(paramErr, false);
    init(); unreadable = true; check(paramErr, false); assert(calls == 0);
    init(); extfs_delete_mount.vcb = 129; check(paramErr, false); assert(calls == 0);
    init(); WriteMacInt16(128 + vcbVRefNum, -6); check(paramErr, false); assert(calls == 0);
    init(); WriteMacInt16(128 + vcbDrvNum, 8); check(paramErr, false); assert(calls == 0);
    init(); WriteMacInt16(128 + vcbFSID, 0); check(paramErr, false); assert(calls == 0);
    init(); nil_success = true; check(paramErr, false);
    init(); opens = {{128, 42, 256, 0, false}}; check(paramErr, false);
    init(); opens = {{128, 42, 256, -5, false}}; check(paramErr, false);
    init(); opens = {df}; bad_pointer = true; check(paramErr, false);
    init(); unreadable_after = true; check(paramErr, false);
    init(); incomplete = true; check(paramErr, false);
    init(); reset_in_call = true; check(paramErr, false);
    init(); remount_in_call = true; check(paramErr, false); // same pointer, different lifetime
    init(); renamed = true; check(fBsyErr, false);
    init(); replaced = true; check(fBsyErr, false); assert(unlink((path + ".old").c_str()) == 0);
    init(); item_absent = true; check(paramErr, false);
    init(); path_result = fnfErr; check(fnfErr, false); assert(calls == 0);
    // Every case above is a normal boot: adoption is never armed, so the guest's
    // VCB queue is never consulted, including when the identity is empty.
    init(); extfs_delete_mount.vcb = 0; check(paramErr, false);
    assert(calls == 0 && queue_head_reads_total == 0 && extfs_delete_mount.restore_pending == 0);

    // Session restore (#170): identity rebuilt by live proof at the first delete.
    restored(); const uint64 before = extfs_delete_mount.epoch; check(noErr, true);
    assert(extfs_delete_mount.vcb == 128 && extfs_delete_mount.vref == -5 && extfs_delete_mount.drive == 7);
    assert(extfs_delete_mount.epoch == before + 1 && extfs_delete_mount.restore_pending == 0);
    assert(calls == 1 && queue_head_reads == 1);
    // One walk per restore: a later delete uses the adopted identity as mounted.
    make_file(); removes = 0; check(noErr, true); assert(queue_head_reads == 1);
    // Our VCB behind foreign volumes, as on a real queue led by the boot volume.
    restored(); WriteMacInt32(VCB_QHEAD, 2048); add_vcb(2048, 0x4244, -1, 3, 2304);
    add_vcb(2304, 0, -2, 4, 128); check(noErr, true);
    // The queue head comes from the 68k low-memory view when the emulator has
    // one (as disk.cpp's walkers read it), not from the plain guest address.
    restored(); WriteMacInt32(VCB_QHEAD, 0); emu_lowmem[VCB_QHEAD + 3] = 128;
    ns_m18_natmem_emu_base = uint64(uintptr(emu_lowmem)); unsigned walks = queue_head_reads;
    check(noErr, true); assert(queue_head_reads == walks);
    restored(); ns_m18_natmem_emu_base = uint64(uintptr(emu_lowmem)); refused(); // that view's queue is empty
    // Open forks are still refused through the adopted identity.
    restored(); opens = {df}; check(fBsyErr, false); assert(calls == 1 && extfs_delete_mount.vcb == 128);
    restored(); opens = {rf}; check(fBsyErr, false); assert(fields.back().c == 1);
    restored(); opens = {df, rf}; check(fBsyErr, false);
    restored(); opens = {df}; check(fBsyErr, false);
    opens.clear(); check(noErr, true); // closing it then permits the delete
    // Unmount, reset or remount after adoption invalidates it; nothing re-arms.
    restored(); check(noErr, true); extfs_delete_mount_clear(); make_file(); removes = 0;
    walks = queue_head_reads;
    check(paramErr, false); assert(queue_head_reads == walks && extfs_delete_mount.restore_pending == 0);
    restored(); reset_in_call = true; check(paramErr, false);
    restored(); remount_in_call = true; check(paramErr, false);
    // Reset or unmount after the load and before the first delete drops the
    // pending state as well: no walk, and nothing adopts afterwards.
    restored(); walks = queue_head_reads; extfs_delete_mount_clear(); check(paramErr, false);
    assert(calls == 0 && queue_head_reads == walks && extfs_delete_mount.vcb == 0);
    // Restore, guest Restart, fresh mount: the published identity is never
    // re-adopted, even if a pending flag were somehow still set beside it.
    restored(); assert(fs_volume_mount(64) == noErr);
    assert(extfs_delete_mount.restore_pending == 0 && extfs_delete_mount.vcb == 128);
    walks = queue_head_reads; check(noErr, true); assert(queue_head_reads == walks);
    init(); extfs_delete_mount.restore_pending = 1; const uint64 valid = extfs_delete_mount.epoch;
    check(noErr, true); assert(queue_head_reads == 0 && extfs_delete_mount.epoch == valid);

    // Refusals: each paramErr without host removal or UTLocateFCB call.
    restored(); WriteMacInt32(VCB_QHEAD, 0); refused();                           // empty queue
    restored(); WriteMacInt32(VCB_QHEAD, 2048); add_vcb(2048, MY_FSID, -5, 7, 0); refused(); // foreign dispatch
    restored(); WriteMacInt16(128 + vcbFSID, 0x4244); refused();                // queued, not ExtFS
    restored(); WriteMacInt16(128 + vcbDrvNum, 8); refused();                   // wrong drive
    restored(); WriteMacInt16(128 + vcbDrvNum, 0); refused();                   // offline volume
    restored(); add_vcb(128, MY_FSID, -5, 7, 2048); add_vcb(2048, MY_FSID, -6, 9, 0); refused(); // two ExtFS
    restored(); WriteMacInt32(VCB_QHEAD, 2048); add_vcb(2048, MY_FSID, -6, 9, 128); refused(); // other order
    restored(); add_vcb(128, MY_FSID, -5, 7, 2048); add_vcb(2048, MY_FSID, -5, 7, 0); refused(); // twin
    restored(); WriteMacInt16(128 + vcbVRefNum, 0); refused();                  // non-negative vRefNum
    restored(); WriteMacInt16(128 + vcbVRefNum, 5); refused();
    restored(); unreadable = true; refused();                                   // nothing readable
    restored(); deny_addr = VCB_QHEAD; refused();                               // queue head unreadable
    restored(); deny_addr = 128; refused();                                     // our own VCB unreadable
    restored(); deny_addr = fs_data + fsLocateFCB; refused();                   // stub unreadable
    restored(); guest_reason = VMGB_SERVED_FLAT_NO_MMU; refused();              // unproven backing
    restored(); WriteMacInt32(128 + qLink, 4090); refused();                    // later entry unreadable
    restored(); WriteMacInt32(VCB_QHEAD, 2048); add_vcb(2048, 0, -1, 3, 4090); refused();
    restored(); WriteMacInt32(VCB_QHEAD, 4090); refused();                      // head entry unreadable
    restored(); WriteMacInt32(128 + qLink, 128); refused();                     // cyclic queue
    restored(); WriteMacInt32(VCB_QHEAD, 2048); add_vcb(2048, 0, -1, 3, 128);
    WriteMacInt32(128 + qLink, 2048); refused();
    restored(); chain(128, 128); refused();                                     // ours is entry 129
    // Ours inside the bound, a second ExtFS VCB just past it: refusing (not
    // truncating) at the bound is what keeps that second volume from hiding.
    restored(); chain(127, 128); add_vcb(128, MY_FSID, -5, 7, 600); add_vcb(600, MY_FSID, -6, 9, 0); refused();
    assert(extfs_delete_mount.restore_pending == 2); // and for that reason: see the driver's queue=129 extfs=1 line
    // Host-state gate: the loader takes drive and fs_data from the record unvalidated.
    for (int bad : {0, -1, 32768, 0x10007}) { restored(); drive_number = bad; refused(); }
    restored(); fs_data = 0; refused();
    restored(); ready = false; refused();
    restored(); g_extfs_volume_mounted = false; refused();
    // A session from a build with another fsdat layout: the bytes at the stub
    // address are not our stub, so adoption must not arm their execution.
    restored(); WriteMacInt16(fs_data + fsLocateFCB + SIZEOF_fsLocateFCB - 2, 0x4e71); refused();
    restored(); WriteMacInt16(fs_data + fsLocateFCB, 0x4e75); refused();
    restored(); fs_data = 2048; refused();                                      // zeroes there
    // Exactly at the bound the proof still holds: 127 foreign entries, then ours.
    restored(); chain(127, 128); check(noErr, true);
    // A failed proof is retried by every later delete and succeeds once it holds.
    restored(); WriteMacInt32(VCB_QHEAD, 0);
    for (uint32 n = 1; n <= 40; ++n) refused(n);
    WriteMacInt32(VCB_QHEAD, 128); check(noErr, true);
    assert(extfs_delete_mount.vcb == 128 && extfs_delete_mount.restore_pending == 0);
    // The attempt counter saturates instead of wrapping to "not pending".
    restored(); WriteMacInt32(VCB_QHEAD, 0); extfs_delete_mount.restore_pending = UINT32_MAX;
    check(paramErr, false); assert(extfs_delete_mount.restore_pending == UINT32_MAX);
    printf("PASS: %u actual producer cases, Pascal frame and busy-result mutation control\n", checks);
    assert(unlink(path.c_str()) == 0);
}
