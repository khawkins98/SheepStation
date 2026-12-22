// Parameter-block and host-size safety cases for the actual ExtFS handlers.
//
// test_extfs_pb_safety.py substitutes the shipped shared/extfs.cpp handlers at
// the STATE and BODIES markers below and links the real macOS Finder-info backend
// (shared/MacOSX/extfs_macosx.cpp), so set_finfo/get_finfo write and read real
// xattrs on an owned APFS scratch directory.  What stays synthetic is named
// here: guest memory is one flat array (no VM pages), path resolution maps a
// Pascal name straight to <root>/<name>, and the File Manager utility calls
// (UTAllocateFCB, UTResolveFCB, UTGetDefaultVol, ...) are local doubles.
// Each case prints one "CASE <name> PASS|FAIL ..." line; the driver checks
// the set.  No emulator, guest, ROM or mounted image is involved.
#include <cassert>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <string>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

using uint8 = uint8_t; using uint16 = uint16_t; using uint32 = uint32_t; using uint64 = uint64_t;
using int16 = int16_t; using int32 = int32_t; using int64 = int64_t; using uintptr = uintptr_t;
// Keep the real record offsets without importing emulator memory accessors.
#define MACOS_UTIL_H
#define FOURCC(a,b,c,d) ((uint32(a) << 24) | (uint32(b) << 16) | (uint32(c) << 8) | uint32(d))
#include "extfs_defs.h"
#include "extfs.h"
#define D(x)
#define DEBUG 0
// Mac OS error codes (macos_util.h values; that header needs the CPU core).
enum { noErr = 0, dirFulErr = -33, dskFulErr = -34, nsvErr = -35, ioErr = -36, bdNamErr = -37,
       fnOpnErr = -38, eofErr = -39, posErr = -40, tmfoErr = -42, fnfErr = -43, wPrErr = -44,
       fLckdErr = -45, fBsyErr = -47, dupFNErr = -48, paramErr = -50, rfNumErr = -51,
       permErr = -54, wrPermErr = -61, memFullErr = -108, dirNFErr = -120 };
// IOParam / HFileParam offsets used by the handlers (macos_util.h).
enum { ioTrap = 6, ioResult = 16, ioNamePtr = 18, ioVRefNum = 22, ioRefNum = 24, ioPermssn = 27,
       ioMisc = 28, ioBuffer = 32, ioReqCount = 36, ioActCount = 40, ioPosMode = 44,
       ioPosOffset = 46, SIZEOF_IOParam = 50 };
enum { fsCurPerm = 0, fsRdPerm = 1, fsWrPerm = 2, fsRdWrPerm = 3, fsRdWrShPerm = 4,
       fsAtMark = 0, fsFromStart = 1, fsFromLEOF = 2, fsFromMark = 3 };
enum { VMGB_ACCESS_UNKNOWN = 0, VMGB_ACCESS_READ, VMGB_ACCESS_WRITE, VMGB_ACCESS_READWRITE };
#define EXTFS_SITE(x) 0
#define EXTFS_FCB_EXTENT (fcbCName + 32)
static const int MY_FSID = 0x4e53;
static int drive_number = 7;
static struct stat root_stat;
static const char VOLUME_NAME[28] = {4, 'U', 'n', 'i', 'x'};
static uint32 next_cnid = 100;
uint32 TimeToMacTime(time_t value) { return uint32(value); }
time_t MacTimeToTime(uint32 value) { return time_t(value); }
static uint32 get_creation_time(const char *) { return 0; }
static uint32 get_creation_time_at(int, const char *) { return 0; }
#define save_trace_current 0
static void save_trace_field(const char *, int64_t, int64_t = 0, int64_t = 0, int64_t = 0) {}
void ss_extfs_note_handle_open(void) {}
void ss_extfs_note_handle_close(void) {}

// ---- guest memory: one flat array; address 0 is ordinary RAM (low memory) ----
static constexpr uint32 MEM_SIZE = 1u << 20;
static uint8 memory[MEM_SIZE];
uint8 ReadMacInt8(uint32 a) { assert(a < MEM_SIZE); return memory[a]; }
void WriteMacInt8(uint32 a, uint8 v) { assert(a < MEM_SIZE); memory[a] = v; }
static uint16 ReadMacInt16(uint32 a) { return uint16(ReadMacInt8(a) << 8 | ReadMacInt8(a + 1)); }
static uint32 ReadMacInt32(uint32 a) { return uint32(ReadMacInt16(a)) << 16 | ReadMacInt16(a + 2); }
static void WriteMacInt16(uint32 a, uint16 v) { WriteMacInt8(a, uint8(v >> 8)); WriteMacInt8(a + 1, uint8(v)); }
static void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, uint16(v >> 16)); WriteMacInt16(a + 2, uint16(v)); }
static uint8 *Mac2HostAddr(uint32 a) { assert(a < MEM_SIZE); return memory + a; }
// Flat RAM: every in-array span resolves (the VM page rules are not under test).
static bool extfs_fields_ok(int, uint32 a, uint32 n, int) { return uint64(a) + n <= MEM_SIZE; }

// ---- prefs for the real backend ----
static const char *extfs_root;
const char *PrefsFindString(const char *name, int index)
{
    return (std::strcmp(name, "extfs") == 0 && index == 0) ? extfs_root : nullptr;
}
int32 PrefsFindInt32(const char *) { std::abort(); }

struct M68kRegisters { uint32 d[8] = {}, a[8] = {}; };
static void Execute68k(uint32 pc, M68kRegisters *r);
static void Execute68kTrap(uint16, M68kRegisters *) { std::abort(); }

@STATE@

// ---- path resolution doubles ----
static char full_path[MAX_PATH_LENGTH];
static FSItem dir_item, file_item;
// Pascal name at ioNamePtr -> <root>/<name>; the item's guest name is the
// canonical host leaf, which differs from the caller's spelling on purpose.
static int16 get_item_and_path(uint32 pb, uint32, FSItem *&out, bool = false, bool = true)
{
    const uint32 np = ReadMacInt32(pb + ioNamePtr);
    if (!np) return bdNamErr;
    char name[256] = {};
    const uint8 len = ReadMacInt8(np);
    for (unsigned i = 0; i < len; ++i) name[i] = char(ReadMacInt8(np + 1 + i));
    const char *leaf = name[0] == ':' ? name + 1 : name;
    std::snprintf(full_path, sizeof full_path, "%s/%s", extfs_root, leaf);
    std::snprintf(file_item.guest_name, sizeof file_item.guest_name, "%s", leaf);
    out = &file_item;
    return noErr;
}
static int16 get_current_dir(uint32, uint32, uint32 &current, bool) { current = dir_item.id; return noErr; }
static FSItem *find_fsitem_by_id(uint32 id) { return id == dir_item.id ? &dir_item : nullptr; }
static void get_path_for_fsitem(FSItem *) { std::snprintf(full_path, sizeof full_path, "%s", extfs_root); }
static void add_path_comp(const char *s) { std::strncat(full_path, "/", sizeof full_path - std::strlen(full_path) - 1);
                                           std::strncat(full_path, s, sizeof full_path - std::strlen(full_path) - 1); }
static FSItem *find_fsitem(const char *name, FSItem *)
{
    std::snprintf(file_item.guest_name, sizeof file_item.guest_name, "%s", name);
    return &file_item;
}
static void retire_fsitem(FSItem *) {}
static bool g_virtual_root_mode = false;
static time_t g_extfs_root_virtual_mtime = 0;
static std::vector<FSItem *> g_mount_roots;
static std::unordered_map<uint32, int32> g_mount_open_handles;
static std::unordered_map<uint32, uint32> g_open_fcb_mount;
static FSItem *first_fs_item = nullptr;
static bool extfs_zero_fields(int, uint32 a, uint32 n) {
    for (uint32 i = 0; i < n; ++i) WriteMacInt8(a + i, 0);
    return true;
}
static FSItem *extfs_item_mount_root(FSItem *) { return nullptr; }
static bool extfs_item_is_read_only(FSItem *) { return false; }
static const char *extfs_vol_stat_path(void) { return extfs_root ? extfs_root : "/"; }
static bool extfs_dir_entry_at(FSItem *, const char *dir_path, int dir_index, char *out_name, size_t out_cap)
{
    DIR *d = opendir(dir_path);
    if (!d) return false;
    struct dirent *de = nullptr;
    for (int i = 0; i < dir_index; ++i) {
        do { de = readdir(d); } while (de && de->d_name[0] == '.');
        if (!de) { closedir(d); return false; }
    }
    std::snprintf(out_name, out_cap, "%s", de->d_name);
    closedir(d);
    return true;
}
static int16 extfs_resolve_indexed_item(FSItem *p, int dir_index, FSItem *&out_item)
{
    char entry[MAX_PATH_LENGTH];
    if (!extfs_dir_entry_at(p, full_path, dir_index, entry, sizeof(entry)))
        return fnfErr;
    add_path_comp(entry);
    out_item = find_fsitem(entry, p);
    return out_item ? noErr : fnfErr;
}
static int extfs_open_dir_anchored(FSItem *)
{
    return open(extfs_root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}
static int extfs_open_parent_anchored(FSItem *item, char *leaf_buf, size_t leaf_cap)
{
    const char *leaf = (item && item->id != ROOT_ID && item->guest_name[0]) ? item->guest_name : ".";
    std::snprintf(leaf_buf, leaf_cap, "%s", leaf);
    return open(extfs_root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}
static int extfs_open_strict_parent_anchored(FSItem *item, char *leaf_buf, size_t leaf_cap)
{
    if (!item || !item->guest_name[0]) {
        errno = ENOENT;
        return -1;
    }
    std::snprintf(leaf_buf, leaf_cap, "%s", item->guest_name);
    return open(extfs_root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

@BODIES@

// ---- File Manager utility doubles ----
static constexpr uint32 FCB_ADDR = 0x9000, FCB_REF = 2;
static bool fcb_allocated;
static void Execute68k(uint32 pc, M68kRegisters *r)
{
    const uint32 off = pc - fs_data;
    if (off == fsAllocateFCB) {
        WriteMacInt16(r->a[0], FCB_REF); WriteMacInt32(r->a[1], FCB_ADDR);
        fcb_allocated = true; r->d[0] = 0; return;
    }
    if (off == fsReleaseFCB) { fcb_allocated = false; r->d[0] = 0; return; }
    if (off == fsResolveFCB) {
        WriteMacInt32(r->a[0], FCB_ADDR); r->d[0] = r->d[0] == FCB_REF ? 0 : uint32(rfNumErr); return;
    }
    if (off == fsAdjustEOF) { r->d[0] = 0; return; }
    if (off == fsGetDefaultVol) {
        // UTGetDefaultVol fills a WDPBRec: name, ioVRefNum and ioWDDirID (48..51).
        const uint32 wd = r->a[0];
        if (const uint32 np = ReadMacInt32(wd + ioNamePtr))
            for (unsigned i = 0; i < 5; ++i) WriteMacInt8(np + i, uint8(VOLUME_NAME[i]));
        WriteMacInt16(wd + ioVRefNum, uint16(-5));
        WriteMacInt32(wd + ioWDDirID, 2);
        r->d[0] = 0; return;
    }
    std::fprintf(stderr, "unexpected Execute68k offset %u\n", off);
    std::abort();
}

// ---- case helpers ----
static constexpr uint32 PB = 0x1000, NAME = 0x2000, OUTNAME = 0x2100, BUF = 0x3000;
static int failures;
static void report(const char *name, bool ok, const std::string &detail = "")
{
    std::printf("CASE %s %s%s%s\n", name, ok ? "PASS" : "FAIL", detail.empty() ? "" : " ", detail.c_str());
    if (!ok) ++failures;
}
static void fill(uint32 a, uint32 n, uint8 v) { std::memset(memory + a, v, n); }
static bool all(uint32 a, uint32 n, uint8 v) { for (uint32 i = 0; i < n; ++i) if (memory[a + i] != v) return false; return true; }
static void put_pname(uint32 a, const char *s) { memory[a] = uint8(std::strlen(s)); std::memcpy(memory + a + 1, s, std::strlen(s)); }
static std::string root_file(const char *leaf) { return std::string(extfs_root) + "/" + leaf; }
static void write_file(const char *leaf, const char *text)
{
    FILE *f = std::fopen(root_file(leaf).c_str(), "wb"); assert(f);
    std::fputs(text, f); std::fclose(f);
}
static void sparse_file(const char *leaf, int64 size)
{
    const int fd = open(root_file(leaf).c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644); assert(fd >= 0);
    assert(ftruncate(fd, off_t(size)) == 0); close(fd);  // sparse: no data blocks written
}
static int64 host_size(const char *leaf) { struct stat st; assert(stat(root_file(leaf).c_str(), &st) == 0); return st.st_size; }
static void new_pb(uint32 size_with_canary, uint32 canary_from)
{
    fill(PB, 256, 0);
    fill(PB + canary_from, size_with_canary - canary_from, 0xA5);
}
static void close_fcb()
{
    if (!fcb_allocated) return;
    const uint32 handle = ReadMacInt32(FCB_ADDR + fcbCatPos);
    const uint32 cnid = ReadMacInt32(FCB_ADDR + fcbFlNm);
    extfs_handle_close(handle, cnid, nullptr);
    fcb_allocated = false;
}
static int16 open_file(const char *leaf, uint8 perm)
{
    close_fcb();
    fill(PB, 128, 0);
    put_pname(NAME, leaf);
    WriteMacInt32(PB + ioNamePtr, NAME);
    WriteMacInt8(PB + ioPermssn, perm);
    return fs_open(PB, 0, 0x7000, false);
}
static void io_pb(uint16 mode, uint32 offset, uint32 count)
{
    fill(PB, 128, 0);
    WriteMacInt16(PB + ioRefNum, FCB_REF);
    WriteMacInt16(PB + ioPosMode, mode);
    WriteMacInt32(PB + ioPosOffset, offset);
    WriteMacInt32(PB + ioReqCount, count);
    WriteMacInt32(PB + ioBuffer, BUF);
}
static std::string num(const char *k, int64 v) { return std::string(k) + "=" + std::to_string(v) + " "; }

// ---- cases ----
static void finder_info_cases()
{
    // PBHSetFInfo hands an HFileParam (80 bytes); bytes 84..99 are not part of
    // it.  Seed the host file's native extended Finder info, then call with
    // 0xA5 there: the host extended info must not change.
    write_file("finfo", "x");
    uint8 native[32] = {};
    native[0] = 'T'; native[4] = 'C';
    for (int i = 16; i < 32; ++i) native[i] = uint8(0x30 + i);
    native[24] = 0; native[25] = 0;           // extended flags: leave the masked bytes clear
    const std::string path = root_file("finfo");
    assert(setxattr(path.c_str(), "com.apple.FinderInfo", native, 32, 0, 0) == 0);
    new_pb(256, 80);
    put_pname(NAME, "finfo");
    WriteMacInt32(PB + ioNamePtr, NAME);
    std::memcpy(memory + PB + ioFlFndrInfo, "TEXTttxt", 8);
    const int16 err = fs_set_file_info(PB, @HFS_ARG@0);
    uint8 after[32] = {};
    const ssize_t got = getxattr(path.c_str(), "com.apple.FinderInfo", after, 32, 0, 0);
    const bool native_ext_same = got == 32 && std::memcmp(after + 16, native + 16, 16) == 0;
    const bool no_emu_ext = getxattr(path.c_str(), "org.BasiliskII.ExtendedFinderInfo", nullptr, 0, 0, 0) < 0;
    report("setfinfo-ignores-bytes-84-99", err == noErr && native_ext_same && no_emu_ext,
           num("err", err) + num("native_ext_same", native_ext_same) + num("no_emu_ext", no_emu_ext));
    const bool type_set = got == 32 && std::memcmp(after, "TEXTttxt", 8) == 0;
    report("setfinfo-still-sets-finfo", type_set);  // positive control: FInfo itself is written
}

static void get_file_info_cases()
{
    write_file("leaf", "abc");
    // 80-byte HFileParam followed by canaries: nothing at 80..107 may change.
    new_pb(256, 80);
    put_pname(NAME, ":leaf");
    WriteMacInt32(PB + ioNamePtr, NAME);
    WriteMacInt16(PB + ioFDirIndex, 0);
    int16 err = fs_get_file_info(PB, @HFS_ARG@0);
    report("getfinfo-80-byte-block-canary", err == noErr && all(PB + 80, 176, 0xA5),
           num("err", err) + num("first_byte_80", memory[PB + 80]));
    report("getfinfo-fills-hfileparam", ReadMacInt32(PB + ioFlLgLen) == 3);

    // ioFDirIndex = 0: ioNamePtr is the caller's input (here a partial path).
    new_pb(256, 128);
    put_pname(NAME, ":leaf");
    WriteMacInt32(PB + ioNamePtr, NAME);
    err = fs_get_file_info(PB, @HFS_ARG@0);
    report("getfinfo-index0-keeps-input-name", err == noErr && memory[NAME] == 5 && std::memcmp(memory + NAME + 1, ":leaf", 5) == 0,
           num("err", err) + num("len", memory[NAME]));
    // ioFDirIndex > 0: the name is an output (positive control).
    new_pb(256, 128);
    fill(OUTNAME, 64, 0xEE);
    WriteMacInt32(PB + ioNamePtr, OUTNAME);
    WriteMacInt16(PB + ioFDirIndex, 1);
    err = fs_get_file_info(PB, @HFS_ARG@0);
    report("getfinfo-indexed-returns-name", err == noErr && memory[OUTNAME] != 0xEE && memory[OUTNAME] > 0, num("err", err));

    // GetCatInfo: ioFDirIndex = 0 keeps the input; -1 and > 0 return a name.
    new_pb(256, 120);
    put_pname(NAME, ":leaf");
    WriteMacInt32(PB + ioNamePtr, NAME);
    err = fs_get_cat_info(PB);
    report("getcatinfo-index0-keeps-input-name", err == noErr && memory[NAME] == 5 && std::memcmp(memory + NAME + 1, ":leaf", 5) == 0,
           num("err", err) + num("len", memory[NAME]));
    new_pb(256, 120);
    fill(OUTNAME, 64, 0xEE);
    WriteMacInt32(PB + ioNamePtr, OUTNAME);
    WriteMacInt16(PB + ioFDirIndex, int16(-1));
    WriteMacInt32(PB + ioDrDirID, dir_item.id);
    err = fs_get_cat_info(PB);
    report("getcatinfo-dirindex-minus1-returns-name", err == noErr && memory[OUTNAME] == std::strlen(dir_item.guest_name), num("err", err));
    new_pb(256, 120);
    fill(OUTNAME, 64, 0xEE);
    WriteMacInt32(PB + ioNamePtr, OUTNAME);
    WriteMacInt16(PB + ioFDirIndex, 1);
    err = fs_get_cat_info(PB);
    report("getcatinfo-indexed-returns-name", err == noErr && memory[OUTNAME] != 0xEE && memory[OUTNAME] > 0, num("err", err));
}

static void volume_cases()
{
    // Non-HFS PBGetVol: a 50-byte IOParam followed by canaries.
    new_pb(256, SIZEOF_IOParam);
    fill(OUTNAME, 64, 0);
    WriteMacInt32(PB + ioNamePtr, OUTNAME);
    int16 err = fs_get_vol(PB@GETVOL_ARG@);
    report("getvol-50-byte-block-canary", err == noErr && all(PB + SIZEOF_IOParam, 256 - SIZEOF_IOParam, 0xA5)
           && int16(ReadMacInt16(PB + ioVRefNum)) == -5 && memory[OUTNAME] == 4,
           num("err", err) + num("vref", int16(ReadMacInt16(PB + ioVRefNum))) + num("byte50", memory[PB + 50]));

    // GetVolParms: copy exactly ioReqCount bytes.
    auto volparms = [](uint32 buffer, uint32 req) {
        fill(PB, 128, 0);
        WriteMacInt32(PB + ioBuffer, buffer);
        WriteMacInt32(PB + ioReqCount, req);
        return fs_get_vol_parms(PB);
    };
    fill(BUF, 64, 0xA5);
    int16 e1 = volparms(BUF, 1);
    report("getvolparms-reqcount-1-writes-1-byte", e1 == noErr && memory[BUF] == 0x00 && all(BUF + 1, 63, 0xA5)
           && ReadMacInt32(PB + ioActCount) == 1, num("err", e1) + num("byte1", memory[BUF + 1]));
    fill(BUF, 64, 0xA5);
    e1 = volparms(BUF, 7);
    report("getvolparms-reqcount-7-prefix", e1 == noErr && ReadMacInt16(BUF) == 2 && memory[BUF + 6] == 0
           && all(BUF + 7, 57, 0xA5) && ReadMacInt32(PB + ioActCount) == 7, num("err", e1));
    fill(BUF, 64, 0xA5);
    e1 = volparms(BUF, 100);
    report("getvolparms-full", e1 == noErr && ReadMacInt16(BUF) == 2 && ReadMacInt32(BUF + vMAttrib) != 0
           && all(BUF + 20, 44, 0xA5) && ReadMacInt32(PB + ioActCount) == 20, num("err", e1));
    fill(0, 32, 0x5A);  // low memory
    e1 = volparms(0, 20);
    report("getvolparms-null-buffer", e1 == paramErr && all(0, 32, 0x5A), num("err", e1));
}

static constexpr uint32 LIMIT = 0x7fffffffu - 0x4000u;  // upstream clamp: 0x7fffffff - AL_BLK_SIZE
static void large_file_cases(const char *leaf, int64 size)
{
    const std::string tag = std::string(leaf) + "-";
    auto name = [&](const char *c) { static std::string s; s = tag + c; return s.c_str(); };
    sparse_file(leaf, size);

    // Reported size and lock bit (GetFileInfo, GetCatInfo).
    new_pb(256, 128);
    put_pname(NAME, leaf);
    WriteMacInt32(PB + ioNamePtr, NAME);
    int16 err = fs_get_file_info(PB, @HFS_ARG@0);
    const uint32 lg = ReadMacInt32(PB + ioFlLgLen), py = ReadMacInt32(PB + ioFlPyLen);
    report(name("getfinfo-clamped-size"), err == noErr && lg == LIMIT && py >= lg && py <= 0x7fffffffu,
           num("lg", lg) + num("py", py));
    report(name("getfinfo-locked"), (ReadMacInt8(PB + ioFlAttrib) & faLocked) != 0);
    new_pb(256, 120);
    put_pname(NAME, leaf);
    WriteMacInt32(PB + ioNamePtr, NAME);
    err = fs_get_cat_info(PB);
    report(name("getcatinfo-clamped-size"), err == noErr && ReadMacInt32(PB + ioFlLgLen) == LIMIT
           && (ReadMacInt8(PB + ioFlAttrib) & faLocked) != 0, num("lg", ReadMacInt32(PB + ioFlLgLen)));

    // Explicit write permission is refused; nothing stays allocated.
    err = open_file(leaf, fsRdWrPerm);
    report(name("open-rdwr-refused"), err == permErr && !fcb_allocated, num("err", err));
    err = open_file(leaf, fsWrPerm);
    report(name("open-wr-refused"), err == permErr && !fcb_allocated, num("err", err));

    // fsCurPerm opens read-only, flagged locked, with the clamped EOF.
    err = open_file(leaf, fsCurPerm);
    const int fd = fcb_allocated ? extfs_handle_lookup(ReadMacInt32(FCB_ADDR + fcbCatPos), ReadMacInt32(FCB_ADDR + fcbFlNm), nullptr) : -1;
    const bool ro = fd >= 0 && (fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDONLY;
    const uint8 flags = ReadMacInt8(FCB_ADDR + fcbFlags);
    report(name("open-curperm-readonly"), err == noErr && ro && !(flags & fcbWriteMask) && (flags & fcbFileLockedMask)
           && ReadMacInt32(FCB_ADDR + fcbEOF) == LIMIT, num("err", err) + num("ro", ro) + num("flags", flags)
           + num("eof", ReadMacInt32(FCB_ADDR + fcbEOF)));
    if (err != noErr) return;

    // GetEOF agrees with the reported size.
    io_pb(0, 0, 0);
    err = fs_get_eof(PB);
    report(name("geteof-clamped"), err == noErr && ReadMacInt32(PB + ioMisc) == LIMIT, num("eof", ReadMacInt32(PB + ioMisc)));

    // SetEOF is refused and the host file keeps its size.
    io_pb(0, 0, 0);
    WriteMacInt32(PB + ioMisc, 1);
    err = fs_set_eof(PB);
    report(name("seteof-refused"), err == wrPermErr && host_size(leaf) == size, num("err", err) + num("host", host_size(leaf)));

    // fsFromLEOF positions are relative to the reported EOF.
    io_pb(fsFromLEOF, 0, 0);
    err = fs_set_fpos(PB);
    report(name("setfpos-leof-0"), err == noErr && ReadMacInt32(PB + ioPosOffset) == LIMIT, num("err", err) + num("pos", ReadMacInt32(PB + ioPosOffset)));
    io_pb(fsFromLEOF, uint32(-16), 0);
    err = fs_set_fpos(PB);
    report(name("setfpos-leof-minus16"), err == noErr && ReadMacInt32(PB + ioPosOffset) == LIMIT - 16, num("err", err) + num("pos", ReadMacInt32(PB + ioPosOffset)));
    io_pb(fsFromLEOF, 1, 0);
    err = fs_set_fpos(PB);
    report(name("setfpos-past-eof"), err == eofErr && ReadMacInt32(PB + ioPosOffset) == LIMIT, num("err", err) + num("pos", ReadMacInt32(PB + ioPosOffset)));
    io_pb(fsFromStart, LIMIT + 0x1000, 0);
    err = fs_set_fpos(PB);
    report(name("setfpos-start-past-eof"), err == eofErr && ReadMacInt32(PB + ioPosOffset) == LIMIT, num("err", err) + num("pos", ReadMacInt32(PB + ioPosOffset)));

    // Reads stop at the reported EOF.
    fill(BUF, 64, 0xA5);
    io_pb(fsFromLEOF, uint32(-4), 16);
    err = fs_read(PB);
    report(name("read-leof-stops-at-eof"), err == eofErr && ReadMacInt32(PB + ioActCount) == 4 && ReadMacInt32(PB + ioPosOffset) == LIMIT
           && all(BUF + 4, 60, 0xA5), num("err", err) + num("act", ReadMacInt32(PB + ioActCount)) + num("pos", ReadMacInt32(PB + ioPosOffset)));
    fill(BUF, 64, 0xA5);
    io_pb(fsFromStart, LIMIT - 2, 8);
    err = fs_read(PB);
    report(name("read-start-crossing-eof"), err == eofErr && ReadMacInt32(PB + ioActCount) == 2 && all(BUF + 2, 62, 0xA5),
           num("err", err) + num("act", ReadMacInt32(PB + ioActCount)));
    io_pb(fsFromLEOF, 8, 0);
    err = fs_read(PB);
    report(name("read-zero-count-past-eof"), err == eofErr && ReadMacInt32(PB + ioPosOffset) == LIMIT,
           num("err", err) + num("pos", ReadMacInt32(PB + ioPosOffset)));
    io_pb(fsFromStart, 0, 8);
    err = fs_read(PB);
    report(name("read-inside-eof"), err == noErr && ReadMacInt32(PB + ioActCount) == 8, num("err", err));

    // Writes are refused and the host file is unchanged.
    io_pb(fsFromLEOF, 0, 8);
    err = fs_write(PB);
    report(name("write-refused"), err != noErr && ReadMacInt32(PB + ioActCount) == 0 && host_size(leaf) == size,
           num("err", err) + num("host", host_size(leaf)));
    close_fcb();

    // A host file that grows past the limit after a writable open: SetEOF and
    // Write must still refuse rather than act on the real host size.
    sparse_file(leaf, 1024);
    err = open_file(leaf, fsRdWrPerm);
    assert(err == noErr);
    sparse_file(leaf, size);  // same inode, now oversized
    io_pb(0, 0, 0);
    WriteMacInt32(PB + ioMisc, 1);
    err = fs_set_eof(PB);
    report(name("grown-seteof-refused"), err == wrPermErr && host_size(leaf) == size, num("err", err) + num("host", host_size(leaf)));
    io_pb(fsFromLEOF, 0, 8);
    err = fs_write(PB);
    report(name("grown-write-refused"), err == wrPermErr && host_size(leaf) == size, num("err", err) + num("host", host_size(leaf)));
    close_fcb();
    unlink(root_file(leaf).c_str());
}

static void sparse_rfork(const char *leaf, int64 size)
{
    write_file(leaf, "data");
    const std::string rpath = root_file(leaf) + "/..namedfork/rsrc";
    const int fd = open(rpath.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
    assert(fd >= 0);
    assert(ftruncate(fd, off_t(size)) == 0);
    close(fd);
}

static void grow_past_limit_and_large_rfork_cases()
{
    // Ordinary file: SetEOF past 2 GiB limit must fail and leave host size unchanged.
    write_file("grow-seteof", "0123456789");
    int16 err = open_file("grow-seteof", fsRdWrPerm);
    assert(err == noErr);
    io_pb(0, 0, 0);
    WriteMacInt32(PB + ioMisc, 0x80000000u);  // 2 GiB
    err = fs_set_eof(PB);
    report("ordinary-seteof-2g-refused", err == dskFulErr && host_size("grow-seteof") == 10,
           num("err", err) + num("host", host_size("grow-seteof")));
    io_pb(0, 0, 0);
    WriteMacInt32(PB + ioMisc, LIMIT + 1);
    err = fs_set_eof(PB);
    report("ordinary-seteof-over-limit-refused", err == dskFulErr && host_size("grow-seteof") == 10,
           num("err", err) + num("host", host_size("grow-seteof")));
    close_fcb();
    unlink(root_file("grow-seteof").c_str());

    // Ordinary file: Write past 2 GiB limit (fsFromStart) must fail and leave host size unchanged.
    write_file("grow-write", "0123456789");
    err = open_file("grow-write", fsRdWrPerm);
    assert(err == noErr);
    io_pb(fsFromStart, 0x80000000u, 4);
    std::memcpy(memory + BUF, "ABCD", 4);
    err = fs_write(PB);
    report("ordinary-write-start-2g-refused", err == dskFulErr && ReadMacInt32(PB + ioActCount) == 0 && host_size("grow-write") == 10,
           num("err", err) + num("act", ReadMacInt32(PB + ioActCount)) + num("host", host_size("grow-write")));
    // Crossing limit from below (offset = LIMIT - 2, count = 4).
    io_pb(fsFromStart, LIMIT - 2, 4);
    err = fs_write(PB);
    report("ordinary-write-cross-limit-refused", err == dskFulErr && ReadMacInt32(PB + ioActCount) == 0 && host_size("grow-write") == 10,
           num("err", err) + num("act", ReadMacInt32(PB + ioActCount)) + num("host", host_size("grow-write")));
    close_fcb();
    unlink(root_file("grow-write").c_str());

    // Near-limit file: fsFromLEOF write crossing LIMIT must fail without growing past LIMIT.
    sparse_file("near-limit", LIMIT - 2);
    err = open_file("near-limit", fsRdWrPerm);
    assert(err == noErr);
    io_pb(fsFromLEOF, 0, 4);
    std::memcpy(memory + BUF, "ABCD", 4);
    err = fs_write(PB);
    report("near-limit-write-leof-refused", err == dskFulErr && ReadMacInt32(PB + ioActCount) == 0 && host_size("near-limit") == LIMIT - 2,
           num("err", err) + num("act", ReadMacInt32(PB + ioActCount)) + num("host", host_size("near-limit")));
    // Writing exactly up to LIMIT succeeds.
    io_pb(fsFromLEOF, 0, 2);
    err = fs_write(PB);
    report("near-limit-write-at-limit-ok", err == noErr && ReadMacInt32(PB + ioActCount) == 2 && host_size("near-limit") == LIMIT,
           num("err", err) + num("act", ReadMacInt32(PB + ioActCount)) + num("host", host_size("near-limit")));
    close_fcb();
    unlink(root_file("near-limit").c_str());

    // >4 GiB resource fork: GetFileInfo/GetCatInfo must clamp to LIMIT, not wrap to 0 or 1 GiB.
    sparse_rfork("rsrc5g", INT64_C(0x140000000));  // 5 GiB
    new_pb(256, 128);
    put_pname(NAME, "rsrc5g");
    WriteMacInt32(PB + ioNamePtr, NAME);
    err = fs_get_file_info(PB, @HFS_ARG@0);
    report("rsrc5g-getfinfo-clamped", err == noErr && ReadMacInt32(PB + ioFlRLgLen) == LIMIT && (ReadMacInt8(PB + ioFlAttrib) & faLocked) != 0,
           num("err", err) + num("rlg", ReadMacInt32(PB + ioFlRLgLen)));
    new_pb(256, 120);
    put_pname(NAME, "rsrc5g");
    WriteMacInt32(PB + ioNamePtr, NAME);
    err = fs_get_cat_info(PB);
    report("rsrc5g-getcatinfo-clamped", err == noErr && ReadMacInt32(PB + ioFlRLgLen) == LIMIT && (ReadMacInt8(PB + ioFlAttrib) & faLocked) != 0,
           num("err", err) + num("rlg", ReadMacInt32(PB + ioFlRLgLen)));
    unlink(root_file("rsrc5g").c_str());
}

static void small_file_cases()
{
    // Ordinary files keep their existing behaviour (positive controls).
    write_file("small", "0123456789");
    int16 err = open_file("small", fsCurPerm);
    const int fd = fcb_allocated ? extfs_handle_lookup(ReadMacInt32(FCB_ADDR + fcbCatPos), ReadMacInt32(FCB_ADDR + fcbFlNm), nullptr) : -1;
    report("small-open-curperm-readwrite", err == noErr && fd >= 0 && (fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDWR
           && !(ReadMacInt8(FCB_ADDR + fcbFlags) & fcbFileLockedMask), num("err", err));
    io_pb(fsFromLEOF, uint32(-3), 8);
    err = fs_read(PB);
    report("small-read-leof", err == eofErr && ReadMacInt32(PB + ioActCount) == 3 && std::memcmp(memory + BUF, "789", 3) == 0,
           num("err", err));
    io_pb(fsFromLEOF, 0, 2);
    std::memcpy(memory + BUF, "AB", 2);
    err = fs_write(PB);
    report("small-write-append", err == noErr && host_size("small") == 12, num("err", err));
    io_pb(0, 0, 0);
    WriteMacInt32(PB + ioMisc, 4);
    err = fs_set_eof(PB);
    report("small-seteof", err == noErr && host_size("small") == 4, num("err", err));
    io_pb(fsFromLEOF, 0, 0);
    err = fs_set_fpos(PB);
    report("small-setfpos-leof", err == noErr && ReadMacInt32(PB + ioPosOffset) == 4, num("err", err));
    close_fcb();
}

int main(int argc, char **argv)
{
    if (argc != 3) return 2;
    extfs_root = argv[1];
    struct statfs fs{};
    if (statfs(extfs_root, &fs) != 0) return 2;
    if (std::strcmp(fs.f_fstypename, "apfs") != 0) {
        // Sparse files and native Finder-info xattrs are what make these cases real.
        std::printf("UNMEASURED: fixture requires APFS (found %s)\n", fs.f_fstypename);
        return 77;
    }
    const std::string which = argv[2];
    extfs_init();
    fs_data = 0x8000;
    dir_item.id = 2; dir_item.parent_id = 1; std::strcpy(dir_item.guest_name, "Unix");
    file_item.id = 42; file_item.parent_id = 2; file_item.parent = &dir_item;
    if (which == "pb") {
        finder_info_cases();
        get_file_info_cases();
        volume_cases();
        small_file_cases();
    } else if (which == "large") {
        large_file_cases("big2g5", INT64_C(0xA0000000));   // 2.5 GiB
        large_file_cases("big5g", INT64_C(0x140000000));   // 5 GiB
        grow_past_limit_and_large_rfork_cases();
    } else {
        return 2;
    }
    extfs_exit();
    std::printf("SUMMARY failures=%d\n", failures);
    return failures ? 1 : 0;
}
