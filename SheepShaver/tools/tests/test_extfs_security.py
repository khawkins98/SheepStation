"""Security regression tests for ExtFS handle table, path containment, and bounds.

Tests shared/extfs.cpp alongside both shared/Unix/extfs_unix.cpp and (on macOS)
shared/MacOSX/extfs_macosx.cpp on owned scratch directories:
1. Forged/stale/wrong-CNID/post-reset fcbCatPos handles -> rfNumErr/fnOpnErr,
   leaving host sentinel FDs untouched.
2. HFS slash round-trip and rejection of dot-prefixed, NUL and empty components.
3. Symlink containment inside RootPath and secondary #114 multi-roots,
   including .rsrc / .finf helpers and symlinked root directories (/tmp).
4. Overlong path component assembly bounds in extfs_unix.cpp and extfs_macosx.cpp.
5. Positive control: normal file/dir/fork/rename/move/delete on primary and secondary roots.
"""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


def block(source, start):
    opening = source.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return end


def extract_fn(source, signature):
    start = source.index(signature)
    return start, source[start:block(source, start)]


def extract_extfs_sources(source):
    signatures = [
        'static inline void pstrcpy(',
        'static void cstr2pstr(',
        'static void strn2cstr(',
        'static int16 errno2oserr(',
        'static bool extfs_read_bytes(',
        'static bool extfs_write_bytes(',
        'static bool extfs_copy_guest_bytes(',
        'static bool extfs_put_guest_name(',
        'static bool extfs_finfo_blocks_ok(',
        'static bool extfs_zero_fields(',
        'static bool extfs_copy_pb_to_scratch(',
        'static FSItem *find_fsitem_by_id(',
        'static FSItem *create_fsitem(',
        'static FSItem *find_fsitem(',
        'static FSItem *find_fsitem_guest(',
        'static void add_path_comp(',
        'static void get_path_for_fsitem(',
        'static void swap_parent_ids(',
        'static uint32 find_fcb(',
        'static int16 get_current_dir(',
        'static int16 get_path_component_name(',
        'static int16 get_item_and_path(',
        'static int16 fs_mount_vol(',
        'static int16 fs_volume_mount(',
        'static int16 fs_unmount_vol(',
        'static int16 fs_get_vol_info(',
        'static int16 fs_x_get_vol_info(',
        'static int16 fs_set_vol_info(',
        'static int16 fs_get_vol_parms(',
        'static int16 fs_get_vol(',
        'static int16 fs_set_vol(',
        'static int16 fs_get_file_info(',
        'static int16 fs_set_file_info(',
        'static int16 fs_get_cat_info(',
        'static int16 fs_set_cat_info(',
        'static int16 fs_open(',
        'static int16 fs_close(',
        'static int16 fs_get_fcb_info(',
        'static int16 fs_get_eof(',
        'static int16 fs_set_eof(',
        'static int16 fs_get_fpos(',
        'static int16 fs_set_fpos(',
        'static ssize_t extfs_iobuf_io(',
        'static int16 fs_read(',
        'static int16 fs_write(',
        'static void retire_missing_create_leaf(',
        'static int16 fs_create(',
        'static int16 fs_dir_create(',
        'static bool extfs_delete_record_ok(',
        'static bool extfs_delete_volume_current(',
        'static bool extfs_delete_adopt_restored(',
        'static int16 extfs_delete_check_open(',
        'static int16 fs_delete(',
        'static int16 fs_rename(',
        'static int16 fs_cat_move(',
        'static int16 fs_open_wd(',
        'static int16 fs_close_wd(',
        'static int16 fs_get_wd_info(',
        'static uint32 extfs_hfs_pb_extent(',
        'int16 ExtFSHFS(',
        'void ExtFSResetForRestart(',
    ]
    optional_signatures = [
        'static bool extfs_mac_japanese(',
        'static bool extfs_japanese_lead(',
        'static std::string extfs_fold_mac_name(',
        'static uint32 extfs_fnv1a_32(',
        'static void extfs_index_attach_parent(',
        'static void extfs_index_detach_parent(',
        'static void extfs_index_insert(',
        'static void extfs_index_erase(',
        'static void extfs_index_clear(',
        'static void extfs_dir_invalidate(',
        'static void extfs_unique_guest_name(',
        'static void retire_fsitem(',
        'static bool extfs_dir_entry_at(',
        'static int16 fs_make_fsspec(',
        'static uint32 extfs_size_to_mac(',
        'static bool extfs_size_oversized(',
        'static int16 extfs_size_seek(',
        'static void extfs_init_locate_fcb_stub(',
        'static void extfs_delete_mount_clear(',
        'static inline void extfs_put_u32(',
        'static inline void extfs_put_u64(',
        'static inline bool extfs_get_u32(',
        'static inline bool extfs_get_u64(',
        'bool ss_extfs_save_cnids(',
        'bool ss_extfs_load_cnids(',
        'static FSItem *extfs_item_mount_root(',
        'static bool extfs_item_is_read_only(',
        'static const char *extfs_vol_stat_path(',
        'static void extfs_bump_root_virtual_mtime(',
        'static int16 extfs_resolve_indexed_item(',
        'static bool extfs_realpath_alloc(',
        'static bool extfs_canonical_dir(',
        'static void extfs_set_err(',
        'static std::string extfs_sanitize_mount_label(',
        'static void extfs_fill_root_info(',
        'bool ss_extfs_has_roots(',
        'bool ss_extfs_is_mounted(',
        'bool ss_extfs_is_virtual_root(',
        'const char *ss_extfs_primary_path(',
        'size_t ss_extfs_list_roots(',
        'size_t ss_extfs_get_snapshot(',
        'bool ss_extfs_add_root(',
        'bool ss_extfs_remove_root(',
        'void ss_extfs_note_handle_open(',
        'void ss_extfs_note_handle_close(',
        'void ss_extfs_reset_open_handles(',
        'bool ss_extfs_has_open_handles(',
        # Item 2 handle-table & component/containment helpers (present after fix)
        'static inline void extfs_handle_bump_gen(',
        'static uint32 extfs_handle_alloc(',
        'static int extfs_handle_lookup(',
        'static bool extfs_handle_close(',
        'static void extfs_handle_table_reset(',
        'static bool extfs_raw_mac_component_ok(',
        'static bool extfs_guest_component_ok(',
        'static bool extfs_host_component_ok(',
        'static const char *extfs_item_host_root(',
        'static int extfs_open_dir_anchored(',
        'static int extfs_open_parent_anchored(',
        'static int extfs_open_strict_parent_anchored(',
    ]
    darwin_optional_signatures = [
        'static uint32 do_get_creation_time(',
        'static uint32 get_creation_time(',
        'static uint32 get_creation_time_at(',
    ]
    chunks = []
    for sig in signatures:
        chunks.append(extract_fn(source, sig))
    for sig in optional_signatures:
        if sig in source:
            chunks.append(extract_fn(source, sig))
    for sig in darwin_optional_signatures:
        if sig in source:
            pos, text = extract_fn(source, sig)
            chunks.append((pos, '#if defined(__APPLE__) && defined(__MACH__)\n' + text + '\n#endif'))
    for struct_sig in (
        'struct ExtfsVmHoldGuard {',
        'struct ExtFSDirCache {',
        'struct crtimebuf {',
    ):
        for m in re.finditer(r'^' + re.escape(struct_sig), source, re.M):
            text = source[m.start():block(source, m.start())] + ';'
            if struct_sig == 'struct crtimebuf {':
                text = '#if defined(__APPLE__) && defined(__MACH__)\n' + text + '\n#endif'
            chunks.append((m.start(), text))
    chunks.sort()
    bodies = '\n\n'.join(text for _, text in chunks)

    state_lines = [
        'const uint32 ROOT_ID = 2;',
        'const uint32 ROOT_PARENT_ID = 1;',
        'const int AL_BLK_SIZE = 0x4000;',
        'const int CLUMP_SIZE = 0x4000;',
        'const int16 MY_FSID = 0x6261;',
        'static int drive_number = 7;',
        'static struct stat root_stat = {};',
        'static char RootPath[MAX_PATH_LENGTH];',
        'static char VOLUME_NAME[32] = {4, \'U\', \'n\', \'i\', \'x\'};',
        'struct FSItem { FSItem *next; uint32 id; uint32 parent_id; FSItem *parent; char *name; char guest_name[32]; char *mount_root_path; bool mount_read_only; time_t mtime; int cache_dircount; };',
        'static FSItem *first_fs_item, *last_fs_item;',
        'static uint32 next_cnid = 16;',
        'static char full_path[MAX_PATH_LENGTH];',
        'static bool ready = true;',
        'static bool g_extfs_volume_mounted = true;',
        'struct ExtFSDeleteMount { uint64 epoch; uint32 vcb; int16 vref; int drive; uint32 restore_pending; };',
        'extern "C" { uint64 ns_m18_natmem_emu_base = 0; }',
        'static constexpr unsigned qLink = 0;',
        'static ExtFSDeleteMount extfs_delete_mount = {};',
        'static uint32 fs_data = 0;',
        'static bool g_virtual_root_mode = false;',
        'static time_t g_extfs_root_virtual_mtime = 0;',
        'static std::recursive_mutex g_extfs_mutex;',
        'static std::vector<FSItem *> g_mount_roots;',
        'static std::unordered_map<uint32, int32> g_mount_open_handles;',
        'static std::unordered_map<uint32, uint32> g_open_fcb_mount;',
        'struct ExtFSDirCache;',
        'static std::unordered_map<uint32, FSItem *> g_cnid_index;',
        'static std::unordered_map<FSItem *, std::unordered_map<std::string, FSItem *> > g_host_child_index;',
        'static std::unordered_map<FSItem *, std::unordered_map<std::string, FSItem *> > g_guest_child_index;',
        'static std::unordered_map<FSItem *, ExtFSDirCache> g_dir_cache;',
        'static std::atomic<int64_t> g_ss_extfs_open_handles{0};',
    ]
    if 'EXTFS_MAX_OPEN_HANDLES' in source:
        start_ht = source.index('static constexpr uint32 EXTFS_MAX_OPEN_HANDLES')
        end_ht = source.index(';', source.index('g_extfs_handles[', start_ht)) + 1
        state_lines.append(source[start_ht:end_ht])
    enum_start = source.index('enum {\n\tfsCommProcStub')
    enum_text = source[enum_start:source.index('};', enum_start) + 2]
    state_lines.append(enum_text)
    table = source.index('static const uint16 extfs_locate_fcb_stub_words[]')
    state_lines.append(source[table:source.index('static void extfs_init_locate_fcb_stub(', table)])
    return '\n'.join(state_lines), bodies


HARNESS_HEAD = r'''
#include <algorithm>
#include <atomic>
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
#include <mutex>
#include <string>
#include <sys/stat.h>
#if defined __APPLE__ && defined __MACH__
#include <sys/attr.h>
#endif
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using uint8 = uint8_t;
using uint16 = uint16_t;
using uint32 = uint32_t;
using uint64 = uint64_t;
using int16 = int16_t;
using int32 = int32_t;
using int64 = int64_t;
using uintptr = uintptr_t;

#define MACOS_UTIL_H
#define FOURCC(a,b,c,d) ((uint32(a) << 24) | (uint32(b) << 16) | (uint32(c) << 8) | uint32(d))
#include "extfs_defs.h"
#include "extfs.h"

#define D(x)
#define DEBUG 0

enum {
    noErr = 0, dirFulErr = -33, dskFulErr = -34, nsvErr = -35, ioErr = -36, bdNamErr = -37,
    fnOpnErr = -38, eofErr = -39, posErr = -40, tmfoErr = -42, fnfErr = -43, wPrErr = -44,
    fLckdErr = -45, vLckdErr = -46, fBsyErr = -47, dupFNErr = -48, paramErr = -50, rfNumErr = -51,
    permErr = -54, extFSErr = -58, wrPermErr = -61, memFullErr = -108, dirNFErr = -120
};
enum {
    ioTrap = 6, ioResult = 16, ioNamePtr = 18, ioVRefNum = 22, ioRefNum = 24, ioPermssn = 27,
    ioMisc = 28, ioBuffer = 32, ioReqCount = 36, ioActCount = 40, ioPosMode = 44,
    ioPosOffset = 46, SIZEOF_IOParam = 50, dsQRefNum = 14
};
enum {
    fsCurPerm = 0, fsRdPerm = 1, fsWrPerm = 2, fsRdWrPerm = 3, fsRdWrShPerm = 4,
    fsAtMark = 0, fsFromStart = 1, fsFromLEOF = 2, fsFromMark = 3
};
enum { M68K_RTS = 0x4e75 };
enum { VMGB_ACCESS_UNKNOWN = 0, VMGB_ACCESS_READ, VMGB_ACCESS_WRITE, VMGB_ACCESS_READWRITE };
#define EXTFS_SITE(x) 0
#define EXTFS_FCB_EXTENT (fcbCName + 32)
#define EXTFS_VCB_EXTENT (vcbDirCnt + 4)

static constexpr uint32 MEM_SIZE = 1u << 20;
static uint8 memory[MEM_SIZE];
uint8 ReadMacInt8(uint32 a) { assert(a < MEM_SIZE); return memory[a]; }
void WriteMacInt8(uint32 a, uint8 v) { assert(a < MEM_SIZE); memory[a] = v; }
uint16 ReadMacInt16(uint32 a) { return uint16(ReadMacInt8(a) << 8 | ReadMacInt8(a + 1)); }
uint32 ReadMacInt32(uint32 a) { return uint32(ReadMacInt16(a)) << 16 | ReadMacInt16(a + 2); }
void WriteMacInt16(uint32 a, uint16 v) { WriteMacInt8(a, uint8(v >> 8)); WriteMacInt8(a + 1, uint8(v)); }
void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, uint16(v >> 16)); WriteMacInt16(a + 2, uint16(v)); }
static uint8 *Mac2HostAddr(uint32 a) { assert(a < MEM_SIZE); return memory + a; }
static bool extfs_fields_ok(int, uint32 a, uint32 n, int) { return uint64(a) + n <= MEM_SIZE; }
void Mac_memset(uint32 a, int c, size_t n) { assert(uint64(a) + n <= MEM_SIZE); std::memset(memory + a, c, n); }

uint32 TimeToMacTime(time_t v) { return uint32(v); }
time_t MacTimeToTime(uint32 v) { return time_t(v); }
const char *PrefsFindString(const char *, int) { return nullptr; }
static int32 name_encoding;
int32 PrefsFindInt32(const char *name) { return std::strcmp(name, "name_encoding") == 0 ? name_encoding : 0; }
#define save_trace_current 0
static struct {
    int host_path_class(const char *, const char *) { return 0; }
    void stop(const char *) {}
} save_trace;
static bool save_trace_enabled() { return false; }
static void save_trace_field(const char *, int64_t, int64_t = 0, int64_t = 0, int64_t = 0) {}

struct M68kRegisters { uint32 d[8] = {}, a[8] = {}; };
static void Execute68k(uint32 pc, M68kRegisters *r);
static void Execute68kTrap(uint16, M68kRegisters *) {}

@STATE@
@BODIES@

// ---- File Manager utility double (2048 FCBs so table-exhaustion at 1024 can be tested) ----
static constexpr uint32 VCB_ADDR = 0x6000;
static constexpr int16 VOL_VREF = -5;
static constexpr uint32 FCB_BASE = 0x10000;
static constexpr int MAX_FCBS = 2048;
static bool fcb_used[MAX_FCBS];

static void Execute68k(uint32 pc, M68kRegisters *r)
{
    const uint32 off = pc - fs_data;
    if (off == fsDetermineVol) {
        const uint32 pb = r->a[0];
        const uint32 np = ReadMacInt32(pb + ioNamePtr);
        WriteMacInt16(r->a[2], 0);
        WriteMacInt16(r->a[3], uint16(VOL_VREF));
        WriteMacInt32(r->a[4], VCB_ADDR);
        if (np && ReadMacInt8(np) >= 5 && std::memcmp(memory + np + 1, "Unix:", 5) == 0) {
            WriteMacInt16(r->a[1], dtmvFullPathname);
        } else if (ReadMacInt16(pb + ioVRefNum) != 0) {
            WriteMacInt16(r->a[1], dtmvVRefNum);
        } else {
            WriteMacInt16(r->a[1], dtmvDefault);
        }
        r->d[0] = 0;
        return;
    }
    if (off == fsGetDefaultVol) {
        const uint32 wdpb = r->a[0];
        WriteMacInt16(wdpb + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(wdpb + ioWDDirID, ROOT_ID);
        r->d[0] = 0;
        return;
    }
    if (off == fsParsePathname) {
        const uint32 start_ptr = r->a[0];
        const uint32 np = r->a[1];
        if (!np || ReadMacInt8(np) == 0) {
            WriteMacInt16(start_ptr, 0);
            r->d[0] = uint32(bdNamErr);
            return;
        }
        const uint8 len = ReadMacInt8(np);
        uint16 start = 0;
        if (len >= 5 && std::memcmp(memory + np + 1, "Unix:", 5) == 0)
            start = 4;
        WriteMacInt16(start_ptr, start);
        r->d[0] = 0;
        return;
    }
    if (off == fsGetPathComponentName) {
        const uint32 rec = r->a[0];
        const uint32 np = ReadMacInt32(rec + ppNamePtr);
        const uint8 plen = ReadMacInt8(np);
        const uint16 off0 = ReadMacInt16(rec + ppStartOffset);
        if (off0 >= plen) {
            WriteMacInt16(rec + ppComponentLength, 0);
            WriteMacInt8(rec + ppMoreName, 0);
            WriteMacInt8(rec + ppFoundDelimiter, 0);
            r->d[0] = 0;
            return;
        }
        uint16 i = off0;
        while (i < plen && ReadMacInt8(np + 1 + i) != ':')
            ++i;
        WriteMacInt16(rec + ppComponentLength, i - off0);
        const bool found_delim = (i < plen);
        WriteMacInt8(rec + ppFoundDelimiter, found_delim ? 1 : 0);
        WriteMacInt8(rec + ppMoreName, (found_delim && i + 1 < plen) ? 1 : 0);
        r->d[0] = 0;
        return;
    }
    if (off == fsAllocateFCB) {
        for (int i = 0; i < MAX_FCBS; ++i) {
            if (!fcb_used[i]) {
                fcb_used[i] = true;
                const int16 ref = int16(2 + i * 94);
                const uint32 fcb = FCB_BASE + uint32(i) * 128;
                std::memset(memory + fcb, 0, 128);
                WriteMacInt16(r->a[0], uint16(ref));
                WriteMacInt32(r->a[1], fcb);
                r->d[0] = 0;
                return;
            }
        }
        r->d[0] = uint32(tmfoErr);
        return;
    }
    if (off == fsReleaseFCB) {
        const int16 ref = int16(r->d[0] & 0xffff);
        const int idx = (ref - 2) / 94;
        if (idx >= 0 && idx < MAX_FCBS) fcb_used[idx] = false;
        r->d[0] = 0;
        return;
    }
    if (off == fsResolveFCB) {
        const int16 ref = int16(r->d[0] & 0xffff);
        const int idx = (ref - 2) / 94;
        if (idx >= 0 && idx < MAX_FCBS && fcb_used[idx]) {
            WriteMacInt32(r->a[0], FCB_BASE + uint32(idx) * 128);
            r->d[0] = 0;
        } else {
            r->d[0] = uint32(rfNumErr);
        }
        return;
    }
    if (off == fsLocateFCB) {
        const uint32 target_vcb = r->a[0];
        const uint32 target_cnid = r->d[0];
        r->d[2] = 0x55464c43;
        for (int i = 0; i < MAX_FCBS; ++i) {
            if (fcb_used[i]) {
                const uint32 fcb = FCB_BASE + uint32(i) * 128;
                if (ReadMacInt32(fcb + fcbFlNm) == target_cnid && ReadMacInt32(fcb + fcbVPtr) == target_vcb) {
                    r->d[0] = 0;
                    r->d[1] = uint32(2 + i * 94);
                    r->a[0] = fcb;
                    return;
                }
            }
        }
        r->d[0] = uint32(fnfErr);
        r->d[1] = 0;
        r->a[0] = 0;
        return;
    }
    if (off == fsAdjustEOF) { r->d[0] = 0; return; }
    std::fprintf(stderr, "unexpected Execute68k off=%u\n", off);
    std::abort();
}

static void init_catalog(const char *root)
{
    std::snprintf(RootPath, sizeof(RootPath), "%s", root);
    stat(RootPath, &root_stat);
    fs_data = 0x8000;
    extfs_delete_mount.epoch = 1;
    extfs_delete_mount.vcb = VCB_ADDR;
    extfs_delete_mount.vref = VOL_VREF;
    extfs_delete_mount.drive = drive_number;
    std::memset(memory + VCB_ADDR, 0, SIZEOF_VCB);
    WriteMacInt16(VCB_ADDR + vcbSigWord, 0x4244);
    WriteMacInt16(VCB_ADDR + vcbDrvNum, uint16(drive_number));
    WriteMacInt16(VCB_ADDR + vcbFSID, uint16(MY_FSID));
    WriteMacInt16(VCB_ADDR + vcbVRefNum, uint16(VOL_VREF));
    std::memset(fcb_used, 0, sizeof(fcb_used));

    FSItem *p0 = new FSItem{};
    p0->id = ROOT_PARENT_ID;
    p0->name = new char[1]{0};
    FSItem *p1 = new FSItem{};
    p1->id = ROOT_ID;
    p1->parent_id = ROOT_PARENT_ID;
    p1->parent = p0;
    p1->name = new char[5]{'U','n','i','x',0};
    std::strcpy(p1->guest_name, "Unix");
    p0->next = p1;
    first_fs_item = p0;
    last_fs_item = p1;
    extfs_index_clear(true);
    extfs_init();
}

static constexpr uint32 PB = 0x1000, NAME = 0x2000, NAME2 = 0x2200, BUF = 0x3000;
static int failures = 0;
static FILE *log_file = nullptr;
static void report(const char *name, bool ok, const std::string &detail = "")
{
    FILE *out = log_file ? log_file : stdout;
    std::fprintf(out, "CASE %s %s%s%s\n", name, ok ? "PASS" : "FAIL", detail.empty() ? "" : " ", detail.c_str());
    std::fflush(out);
    if (!ok) ++failures;
}
static void put_pname_bytes(uint32 a, const char *s, size_t n)
{
    assert(n < 256);
    WriteMacInt8(a, uint8(n));
    for (size_t i = 0; i < n; ++i) WriteMacInt8(a + 1 + i, uint8(s[i]));
}
static void put_pname(uint32 a, const char *s)
{
    put_pname_bytes(a, s, std::strlen(s));
}
static uint32 fcb_for_ref(int16 ref)
{
    return FCB_BASE + uint32((ref - 2) / 94) * 128;
}
static void write_host_file(const std::string &path, const std::string &data)
{
    FILE *f = std::fopen(path.c_str(), "wb");
    assert(f != nullptr);
    std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
}
static std::string read_host_file(const std::string &path)
{
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return "";
    std::string out;
    char buf[256];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        out.append(buf, n);
    std::fclose(f);
    return out;
}

int main(int argc, char **argv)
{
    int dup_out = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 20);
    log_file = (dup_out >= 0) ? fdopen(dup_out, "w") : stdout;
    std::setvbuf(log_file, nullptr, _IONBF, 0);
    if (argc != 3) return 2;
    const std::string base = argv[1];
    const std::string backend = argv[2]; // "unix" or "macosx"
    const std::string root_real = base + "/root_real";
    const std::string root_link = base + "/root_symlink";
    const std::string sec_root = base + "/sec_root";
    const std::string outside = base + "/outside";
    assert(mkdir(root_real.c_str(), 0755) == 0);
    assert(symlink(root_real.c_str(), root_link.c_str()) == 0);
    assert(mkdir(sec_root.c_str(), 0755) == 0);
    assert(mkdir(outside.c_str(), 0755) == 0);

    // Initialize with symlinked RootPath (like /tmp -> /private/tmp on macOS)
    if (backend == "japanese" || backend == "japanese-reverse") {
        name_encoding = 1; // kCFStringEncodingMacJapanese
        init_catalog(root_link.c_str());
        FSItem *dir = first_fs_item->next;
        // These distinct kana encode as 83 41 and 83 61. The second byte
        // looks like ASCII A/a, so test direct lookup before enumeration.
        const char *a = u8"\u30a2", *b = u8"\u30c2";
        if (backend == "japanese-reverse")
            std::swap(a, b);
        for (const char *name : {a, b}) {
            FILE *fp = fopen((root_real + "/" + name).c_str(), "wb");
            assert(fp);
            fclose(fp);
        }
        const std::string first = host_encoding_to_macroman(a);
        const std::string second = host_encoding_to_macroman(b);
        FSItem *x = find_fsitem_guest(first.c_str(), dir, false);
        FSItem *y = find_fsitem_guest(second.c_str(), dir, false);
        report("japanese-distinct-siblings", x && y && x != y &&
               !strcmp(x->name, a) && !strcmp(y->name, b));
        report("japanese-ascii-fold", extfs_fold_mac_name((first + "Ab").c_str()) == first + "ab");

        // A 21-byte prefix budget must retain ten whole kanji, plus
        // the deterministic six-byte hash tag and four-byte extension.
        const std::string day = host_encoding_to_macroman(u8"\u65e5");
        std::string stem;
        for (int n = 1; n <= 14; ++n) {
            stem += day;
            if (n < 13) continue;
            const std::string candidate = stem + ".txt";
            const std::string host = macroman_to_host_encoding(candidate.c_str());
            FSItem *item = find_fsitem(host.c_str(), dir);
            const std::string alias = item->guest_name;
            if (n == 13)
                report("japanese-fits", alias == candidate);
            else
                report("japanese-shortened", alias.size() == 30 &&
                       alias.substr(0, 21) == stem.substr(0, 20) + "#" &&
                       alias.substr(26) == ".txt" && find_fsitem_guest(alias.c_str(), dir, false) == item);
        }
        return failures ? 1 : 0;
    }
    init_catalog(root_link.c_str());

    // ------------------------------------------------------------------
    // 1. Forged / stale / wrong-CNID / post-reset fcbCatPos tests
    // ------------------------------------------------------------------
    const std::string sentinel_path = outside + "/sentinel.txt";
    write_host_file(sentinel_path, "CANARY_DATA_1234");
    const int sentinel_fd = open(sentinel_path.c_str(), O_RDWR);
    assert(sentinel_fd >= 0);
    assert(lseek(sentinel_fd, 0, SEEK_SET) == 0);

    write_host_file(root_real + "/legit_a.txt", "alpha_payload");
    write_host_file(root_real + "/legit_b.txt", "bravo_payload");

    auto open_df = [&](uint32 dir_id, const char *name, uint8 perm, int16 &out_ref) -> int16 {
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, name);
        WriteMacInt16(PB + ioTrap, uint16(kHFSMask | 0x001a));
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, dir_id);
        WriteMacInt8(PB + ioPermssn, perm);
        int16 e = ExtFSHFS(VCB_ADDR, kFSMOpenDF, PB, 0, MY_FSID);
        out_ref = int16(ReadMacInt16(PB + ioRefNum));
        return e;
    };

    int16 ref_a = 0, ref_b = 0;
    assert(open_df(ROOT_ID, "legit_a.txt", fsRdWrPerm, ref_a) == noErr);
    assert(open_df(ROOT_ID, "legit_b.txt", fsRdWrPerm, ref_b) == noErr);
    const uint32 fcb_a = fcb_for_ref(ref_a);
    const uint32 fcb_b = fcb_for_ref(ref_b);
    const uint32 real_handle_a = ReadMacInt32(fcb_a + fcbCatPos);
    const uint32 real_handle_b = ReadMacInt32(fcb_b + fcbCatPos);
    const uint32 cnid_a = ReadMacInt32(fcb_a + fcbFlNm);
    const uint32 cnid_b = ReadMacInt32(fcb_b + fcbFlNm);

    // Handle must be opaque generation-tagged (never 0, 0xffffffff, 0xfffffffe, or small fd)
    const bool opaque_ok = (real_handle_a >= 0x401u) && (real_handle_a != 0xffffffffu) &&
        (real_handle_a != 0xfffffffeu) && (real_handle_a != uint32(sentinel_fd));
    report("handle-opaque-encoding", opaque_ok, "h=" + std::to_string(real_handle_a));

    auto test_forged_ops = [&](const char *tag, uint32 forged_val, uint32 use_cnid) {
        const uint32 saved_pos = ReadMacInt32(fcb_a + fcbCatPos);
        const uint32 saved_cnid = ReadMacInt32(fcb_a + fcbFlNm);
        WriteMacInt32(fcb_a + fcbCatPos, forged_val);
        WriteMacInt32(fcb_a + fcbFlNm, use_cnid);

        std::memset(memory + PB, 0, 128);
        std::memset(memory + BUF, 0xCC, 32);
        WriteMacInt16(PB + ioRefNum, uint16(ref_a));
        WriteMacInt32(PB + ioBuffer, BUF);
        WriteMacInt32(PB + ioReqCount, 16);
        WriteMacInt16(PB + ioPosMode, fsFromStart);
        int16 er = ExtFSHFS(VCB_ADDR, kFSMRead, PB, 0, MY_FSID);

        std::memset(memory + PB, 0, 128);
        std::memcpy(memory + BUF, "PWNED_BY_FORGERY", 16);
        WriteMacInt16(PB + ioRefNum, uint16(ref_a));
        WriteMacInt32(PB + ioBuffer, BUF);
        WriteMacInt32(PB + ioReqCount, 16);
        WriteMacInt16(PB + ioPosMode, fsFromStart);
        int16 ew = ExtFSHFS(VCB_ADDR, kFSMWrite, PB, 0, MY_FSID);

        std::memset(memory + PB, 0, 128);
        WriteMacInt16(PB + ioRefNum, uint16(ref_a));
        int16 ege = ExtFSHFS(VCB_ADDR, kFSMGetEOF, PB, 0, MY_FSID);

        std::memset(memory + PB, 0, 128);
        WriteMacInt16(PB + ioRefNum, uint16(ref_a));
        WriteMacInt32(PB + ioMisc, 4);
        int16 ese = ExtFSHFS(VCB_ADDR, kFSMSetEOF, PB, 0, MY_FSID);

        std::memset(memory + PB, 0, 128);
        WriteMacInt16(PB + ioRefNum, uint16(ref_a));
        int16 egp = ExtFSHFS(VCB_ADDR, kFSMGetFPos, PB, 0, MY_FSID);

        std::memset(memory + PB, 0, 128);
        WriteMacInt16(PB + ioRefNum, uint16(ref_a));
        WriteMacInt16(PB + ioPosMode, fsFromStart);
        WriteMacInt32(PB + ioPosOffset, 5);
        int16 esp = ExtFSHFS(VCB_ADDR, kFSMSetFPos, PB, 0, MY_FSID);

        std::memset(memory + PB, 0, 128);
        WriteMacInt16(PB + ioRefNum, uint16(ref_a));
        int16 ecl = ExtFSHFS(VCB_ADDR, kFSMClose, PB, 0, MY_FSID);
        // Re-mark FCB as allocated in our double if fs_close actually released it.
        fcb_used[(ref_a - 2) / 94] = true;

        WriteMacInt32(fcb_a + fcbCatPos, saved_pos);
        WriteMacInt32(fcb_a + fcbFlNm, saved_cnid);

        const off_t cur_off = lseek(sentinel_fd, 0, SEEK_CUR);
        const bool fd_alive = (fcntl(sentinel_fd, F_GETFD) != -1);
        const std::string content = read_host_file(sentinel_path);
        const bool all_refused = (er == rfNumErr || er == fnOpnErr) &&
                                 (ew == rfNumErr || ew == fnOpnErr) &&
                                 (ege == rfNumErr || ege == fnOpnErr) &&
                                 (ese == rfNumErr || ese == fnOpnErr) &&
                                 (egp == rfNumErr || egp == fnOpnErr) &&
                                 (esp == rfNumErr || esp == fnOpnErr) &&
                                 (ecl == rfNumErr || ecl == fnOpnErr);
        report(tag, all_refused && fd_alive && cur_off == 0 && content == "CANARY_DATA_1234",
               "er=" + std::to_string(er) + " ew=" + std::to_string(ew) +
               " ese=" + std::to_string(ese) + " ecl=" + std::to_string(ecl) +
               " alive=" + std::to_string(fd_alive) + " off=" + std::to_string(cur_off));
    };

    test_forged_ops("forged-fd-0", 0u, cnid_a);
    test_forged_ops("forged-fd-1", 1u, cnid_a);
    test_forged_ops("forged-fd-2", 2u, cnid_a);
    test_forged_ops("forged-fd-sentinel", uint32(sentinel_fd), cnid_a);
    test_forged_ops("forged-fd-ffffffff", 0xffffffffu, cnid_a);
    test_forged_ops("forged-fd-fffffffe", 0xfffffffeu, cnid_a);
    test_forged_ops("forged-wrong-gen", real_handle_a ^ (1u << 10), cnid_a);
    test_forged_ops("forged-wrong-cnid", real_handle_b, cnid_a);

    // Close B cleanly, then forge stale handle_b on A's FCB with B's CNID
    std::memset(memory + PB, 0, 128);
    WriteMacInt16(PB + ioRefNum, uint16(ref_b));
    assert(ExtFSHFS(VCB_ADDR, kFSMClose, PB, 0, MY_FSID) == noErr);
    test_forged_ops("forged-stale-closed-handle", real_handle_b, cnid_b);

    // Also forge 0xffffffff with fcbResourceMask set (forged pseudo-rfork!)
    const uint8 saved_flags_a = ReadMacInt8(fcb_a + fcbFlags);
    WriteMacInt8(fcb_a + fcbFlags, saved_flags_a | fcbResourceMask);
    test_forged_ops("forged-pseudo-rfork", 0xffffffffu, cnid_a);
    WriteMacInt8(fcb_a + fcbFlags, saved_flags_a);

    // Close A cleanly
    std::memset(memory + PB, 0, 128);
    WriteMacInt16(PB + ioRefNum, uint16(ref_a));
    assert(ExtFSHFS(VCB_ADDR, kFSMClose, PB, 0, MY_FSID) == noErr);

    // Post-reset handle invalidation (ExtFSResetForRestart)
    int16 ref_pre = 0;
    assert(open_df(ROOT_ID, "legit_a.txt", fsRdWrPerm, ref_pre) == noErr);
    const uint32 fcb_pre = fcb_for_ref(ref_pre);
    const uint32 handle_pre = ReadMacInt32(fcb_pre + fcbCatPos);
    const uint32 cnid_pre = ReadMacInt32(fcb_pre + fcbFlNm);
    // Save CNID snapshot before reset for snapshot-restore test too
    size_t snap_need = 0;
    (void)ss_extfs_save_cnids(nullptr, 0, &snap_need);
    std::vector<uint8> snap_buf(snap_need);
    assert(ss_extfs_save_cnids(snap_buf.data(), snap_buf.size(), &snap_need));

    ExtFSResetForRestart();
    // Re-register FCB in double with pre-reset handle_pre and cnid_pre
    fcb_used[(ref_pre - 2) / 94] = true;
    WriteMacInt32(fcb_pre + fcbCatPos, handle_pre);
    WriteMacInt32(fcb_pre + fcbFlNm, cnid_pre);
    std::memset(memory + PB, 0, 128);
    WriteMacInt16(PB + ioRefNum, uint16(ref_pre));
    WriteMacInt32(PB + ioBuffer, BUF);
    WriteMacInt32(PB + ioReqCount, 8);
    const int16 err_post_reset = ExtFSHFS(VCB_ADDR, kFSMRead, PB, 0, MY_FSID);
    report("post-reset-handle-invalidated", err_post_reset == rfNumErr || err_post_reset == fnOpnErr,
           "err=" + std::to_string(err_post_reset));
    fcb_used[(ref_pre - 2) / 94] = false;

    // Re-init catalog cleanly and verify ss_extfs_load_cnids also invalidates live handles
    init_catalog(root_link.c_str());
    int16 ref_snap = 0;
    assert(open_df(ROOT_ID, "legit_a.txt", fsRdPerm, ref_snap) == noErr);
    const uint32 fcb_snap = fcb_for_ref(ref_snap);
    const uint32 handle_snap = ReadMacInt32(fcb_snap + fcbCatPos);
    const uint32 cnid_snap = ReadMacInt32(fcb_snap + fcbFlNm);
    assert(ss_extfs_load_cnids(snap_buf.data(), snap_need));
    std::memset(memory + PB, 0, 128);
    WriteMacInt16(PB + ioRefNum, uint16(ref_snap));
    WriteMacInt32(PB + ioBuffer, BUF);
    WriteMacInt32(PB + ioReqCount, 8);
    const int16 err_post_snap = ExtFSHFS(VCB_ADDR, kFSMRead, PB, 0, MY_FSID);
    report("post-snapshot-load-handle-invalidated",
           (err_post_snap == rfNumErr || err_post_snap == fnOpnErr) && !ss_extfs_has_open_handles(),
           "err=" + std::to_string(err_post_snap) + " h=" + std::to_string(handle_snap) + " c=" + std::to_string(cnid_snap));
    fcb_used[(ref_snap - 2) / 94] = false;

    // Handle table exhaustion (EXTFS_MAX_OPEN_HANDLES = 1024, 1023 active slots):
    // when full, fs_open must return tmfoErr, release the allocated FCB, and close the host FD.
    init_catalog(root_link.c_str());
    {
        std::vector<uint32> dummy_handles;
        for (int i = 0; i < 1023; ++i) {
            const uint32 dh = extfs_handle_alloc(-1, 9999u, true);
            if (dh == 0u) break;
            dummy_handles.push_back(dh);
        }
        int active_fcbs_before = 0;
        for (int i = 0; i < MAX_FCBS; ++i) if (fcb_used[i]) ++active_fcbs_before;
        int16 ref_full = 0;
        const int16 err_full = open_df(ROOT_ID, "legit_a.txt", fsRdPerm, ref_full);
        int active_fcbs_after = 0;
        for (int i = 0; i < MAX_FCBS; ++i) if (fcb_used[i]) ++active_fcbs_after;
        for (uint32 dh : dummy_handles) extfs_handle_close(dh, 9999u, nullptr);
        report("handle-table-exhaustion-tmfo",
               dummy_handles.size() == 1023u && err_full == tmfoErr &&
               active_fcbs_before == 0 && active_fcbs_after == 0,
               "slots=" + std::to_string(dummy_handles.size()) + " err=" + std::to_string(err_full) +
               " fcb_after=" + std::to_string(active_fcbs_after));
    }

    close(sentinel_fd);

    // ------------------------------------------------------------------
    // 2. Unsafe guest path components (., .., embedded NUL)
    // ------------------------------------------------------------------
    init_catalog(root_link.c_str());
    assert(mkdir((root_real + "/sub").c_str(), 0755) == 0);
    write_host_file(root_real + "/sub/ok.txt", "ok");
    write_host_file(root_real + "/ok.txt", "ok");
    write_host_file(outside + "/escaped_parent.txt", "SECRET_PARENT");

    auto call_with_raw_name = [&](uint16 sel, uint32 dir_id, const char *raw, size_t raw_len) -> int16 {
        std::memset(memory + PB, 0, 128);
        put_pname_bytes(NAME, raw, raw_len);
        WriteMacInt16(PB + ioTrap, uint16(kHFSMask | (sel & 0x00ff)));
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, dir_id);
        return ExtFSHFS(VCB_ADDR, sel, PB, 0, MY_FSID);
    };

    // HFS uses ':' as a path separator. A listed slash must address the
    // literal host colon, even when the corresponding Unix path also exists.
    {
        const std::string original = root_real + "/sub:ok.txt";
        const std::string renamed = root_real + "/sub:new";
        write_host_file(original, "leaf");
        std::string listed;
        for (int i = 1; i <= 64; ++i) {
            std::memset(memory + PB, 0, 128);
            WriteMacInt32(PB + ioNamePtr, NAME);
            WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
            WriteMacInt32(PB + ioDirID, ROOT_ID);
            WriteMacInt16(PB + ioFDirIndex, i);
            if (ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID) != noErr)
                break;
            listed.assign((const char *)memory + NAME + 1, ReadMacInt8(NAME));
            if (listed == "sub/ok.txt")
                break;
        }
        assert(listed == "sub/ok.txt");
        int16 ref = 0;
        assert(open_df(ROOT_ID, listed.c_str(), fsRdPerm, ref) == noErr);
        std::memset(memory + PB, 0, 128);
        WriteMacInt16(PB + ioRefNum, uint16(ref));
        WriteMacInt32(PB + ioBuffer, BUF);
        WriteMacInt32(PB + ioReqCount, 4);
        WriteMacInt16(PB + ioPosMode, fsFromStart);
        assert(ExtFSHFS(VCB_ADDR, kFSMRead, PB, 0, MY_FSID) == noErr);
        assert(!std::memcmp(memory + BUF, "leaf", 4));
        assert(ExtFSHFS(VCB_ADDR, kFSMClose, PB, 0, MY_FSID) == noErr);

        std::memset(memory + PB, 0, 128);
        put_pname(NAME, listed.c_str());
        put_pname(NAME2, "sub/new");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt32(PB + ioMisc, NAME2);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        assert(ExtFSHFS(VCB_ADDR, kFSMRename | kHFSMask, PB, 0, MY_FSID) == noErr);
        assert(access(original.c_str(), F_OK) != 0 && read_host_file(renamed) == "leaf");
        assert(call_with_raw_name(kFSMDelete | kHFSMask, ROOT_ID, "sub/new", 7) == noErr);
        assert(access(renamed.c_str(), F_OK) != 0);
        assert(call_with_raw_name(kFSMCreate | kHFSMask, ROOT_ID, ":sub:a/b", 8) == noErr);
        report("slash-roundtrip", access((root_real + "/sub/a:b").c_str(), F_OK) == 0 &&
               read_host_file(root_real + "/sub/ok.txt") == "ok");
    }

    struct BadName { const char *label; const char *bytes; size_t len; };
    const BadName bad_names[] = {
        {"dot", ".", 1},
        {"dotdot", "..", 2},
        {"dot-rsrc", ".rsrc", 5},
        {"dot-finf", ".finf", 5},
        {"dot-rsrc-upper", ".RSRC", 5},
        {"dot-ds-store", ".DS_Store", 9},
        {"sub-dot-rsrc", ":sub:.rsrc", 10},
        {"colon-dot", ":.", 2},
        {"colon-dotdot", ":..", 3},
        {"sub-dotdot", ":sub:..:outside", 15},
        {"sub-dot", ":sub:.:ok.txt", 13},
        {"slash-escape", "../outside/escaped_parent.txt", 29},
        {"nul-embed", "foo\0bar", 7},
        {"sub-nul", ":sub:foo\0bar", 12},
    };
    for (const BadName &bn : bad_names) {
        const int16 e_info = call_with_raw_name(kFSMGetCatInfo | kHFSMask, ROOT_ID, bn.bytes, bn.len);
        const int16 e_open = call_with_raw_name(kFSMOpenDF | kHFSMask, ROOT_ID, bn.bytes, bn.len);
        const int16 e_creat = call_with_raw_name(kFSMCreate | kHFSMask, ROOT_ID, bn.bytes, bn.len);
        const int16 e_mkdir = call_with_raw_name(kFSMDirCreate | kHFSMask, ROOT_ID, bn.bytes, bn.len);
        const bool all_bd = (e_info == bdNamErr && e_open == bdNamErr && e_creat == bdNamErr && e_mkdir == bdNamErr);
        report((std::string("unsafe-name-") + bn.label).c_str(), all_bd,
               "info=" + std::to_string(e_info) + " open=" + std::to_string(e_open) +
               " creat=" + std::to_string(e_creat) + " mkdir=" + std::to_string(e_mkdir));
    }
    // find_fsitem_guest direct rejection
    FSItem *root_item = find_fsitem_by_id(ROOT_ID);
    const bool direct_guest_ok =
        find_fsitem_guest("", root_item, true) == nullptr &&
        find_fsitem_guest(".", root_item, true) == nullptr &&
        find_fsitem_guest("..", root_item, true) == nullptr &&
        find_fsitem_guest(".rsrc", root_item, true) == nullptr &&
        find_fsitem_guest(".finf", root_item, true) == nullptr &&
        find_fsitem_guest(".DS_Store", root_item, true) == nullptr &&
        find_fsitem_guest("a/b", root_item, true) == nullptr;
    report("find-fsitem-guest-rejects-unsafe", direct_guest_ok);

    // Regression: missing-item lookup in uncached non-empty directory must not clobber host_cand
    assert(mkdir((root_real + "/nonempty_dir").c_str(), 0755) == 0);
    write_host_file(root_real + "/nonempty_dir/alpha.txt", "a");
    write_host_file(root_real + "/nonempty_dir/zeta.txt", "z");
    if (backend == "unix") {
        assert(mkdir((root_real + "/nonempty_dir/.rsrc").c_str(), 0755) == 0);
        assert(mkdir((root_real + "/nonempty_dir/.finf").c_str(), 0755) == 0);
    }
    const int16 e_rsrc_probe = call_with_raw_name(kFSMGetCatInfo | kHFSMask, ROOT_ID, ":nonempty_dir:.rsrc", 19);
    const int16 e_new_creat = call_with_raw_name(kFSMCreate | kHFSMask, ROOT_ID, ":nonempty_dir:brand_new.txt", 27);
    const bool alias_free = (e_rsrc_probe == bdNamErr) && (e_new_creat == noErr) &&
                            (access((root_real + "/nonempty_dir/brand_new.txt").c_str(), F_OK) == 0);
    report("uncached-dir-create-and-rsrc-hide", alias_free,
           "e_rsrc=" + std::to_string(e_rsrc_probe) + " e_new=" + std::to_string(e_new_creat));

    // fs_rename unsafe new name -> bdNamErr
    for (const BadName &bn : bad_names) {
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "ok.txt");
        put_pname_bytes(NAME2, bn.bytes, bn.len);
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt32(PB + ioMisc, NAME2);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        const int16 eren = ExtFSHFS(VCB_ADDR, kFSMRename | kHFSMask, PB, 0, MY_FSID);
        report((std::string("rename-unsafe-") + bn.label).c_str(), eren == bdNamErr, "err=" + std::to_string(eren));
    }

    // ------------------------------------------------------------------
    // 3. Symlink escape containment (primary + secondary #114 multi-root)
    // ------------------------------------------------------------------
    init_catalog(root_link.c_str());
    char errbuf[256] = {};
    ExtFSMountRootInfo sec_info = {};
    assert(ss_extfs_add_root(sec_root.c_str(), "SecMount", false, &sec_info, errbuf, sizeof(errbuf)));

    const std::string outside_secret = outside + "/secret.txt";
    write_host_file(outside_secret, "OUTSIDE_SECRET");
    const std::string outside_new = outside + "/should_not_exist.txt";
    const std::string outside_dir_new = outside + "/should_not_mkdir";
    if (backend == "macosx") {
        write_host_file(outside_secret + "/..namedfork/rsrc", "OUTSIDE_RSRC");
    } else {
        assert(mkdir((outside + "/.rsrc").c_str(), 0755) == 0);
        assert(mkdir((outside + "/.finf").c_str(), 0755) == 0);
        write_host_file(outside + "/.rsrc/target.txt", "OUTSIDE_RSRC");
        write_host_file(outside + "/.finf/target.txt", "OUTSIDE_FINF_32BYTES_0123456789!");
    }

    auto test_root_symlinks = [&](const char *tag, const std::string &rdir, uint32 r_cnid) {
        assert(symlink(outside_secret.c_str(), (rdir + "/sym_file.txt").c_str()) == 0);
        assert(symlink(outside.c_str(), (rdir + "/sym_dir").c_str()) == 0);
        assert(mkdir((rdir + "/hdir").c_str(), 0755) == 0);
        write_host_file(rdir + "/hdir/target.txt", "inside_data");
        assert(symlink(outside.c_str(), (rdir + "/hdir/.rsrc").c_str()) == 0);
        assert(symlink(outside.c_str(), (rdir + "/hdir/.finf").c_str()) == 0);

        // Open symlink file -> refused
        int16 sref = 0;
        const int16 e_sym_open = open_df(r_cnid, "sym_file.txt", fsRdWrPerm, sref);
        // Open through symlink dir -> refused
        const int16 e_dir_open = open_df(r_cnid, ":sym_dir:secret.txt", fsRdPerm, sref);
        // Create through symlink dir -> refused
        const int16 e_dir_creat = call_with_raw_name(kFSMCreate | kHFSMask, r_cnid, ":sym_dir:should_not_exist.txt", 29);
        const int16 e_dir_mkdir = call_with_raw_name(kFSMDirCreate | kHFSMask, r_cnid, ":sym_dir:should_not_mkdir", 25);
        // GetCatInfo / GetFileInfo on symlink file & dir -> refused
        const int16 e_sym_cat = call_with_raw_name(kFSMGetCatInfo | kHFSMask, r_cnid, "sym_file.txt", 12);
        const int16 e_sym_info = call_with_raw_name(kFSMGetFileInfo | kHFSMask, r_cnid, "sym_file.txt", 12);

        // Resource fork on symlinked file -> refused (must NOT return noErr pseudo-rfork!)
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "sym_file.txt");
        WriteMacInt16(PB + ioTrap, uint16(kHFSMask | 0x000a));
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, r_cnid);
        WriteMacInt8(PB + ioPermssn, fsRdWrPerm);
        const int16 e_sym_rf = ExtFSHFS(VCB_ADDR, kFSMOpenRF | kHFSMask, PB, 0, MY_FSID);

        // Resource fork inside symlinked .rsrc helper dir -> refused (or on macOS namedfork inside normal hdir)
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, ":hdir:target.txt");
        WriteMacInt16(PB + ioTrap, uint16(kHFSMask | 0x000a));
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, r_cnid);
        WriteMacInt8(PB + ioPermssn, fsRdWrPerm);
        const int16 e_rsrc_dir_sym = ExtFSHFS(VCB_ADDR, kFSMOpenRF | kHFSMask, PB, 0, MY_FSID);
        if (backend == "unix") {
            // On Unix, symlinked .rsrc dir must fail (never open outside/.rsrc/target.txt)!
            if (e_rsrc_dir_sym == noErr) {
                const int16 bad_ref = int16(ReadMacInt16(PB + ioRefNum));
                std::memset(memory + PB, 0, 128);
                WriteMacInt16(PB + ioRefNum, uint16(bad_ref));
                ExtFSHFS(VCB_ADDR, kFSMClose, PB, 0, MY_FSID);
            }
        } else {
            // On macOS, even if .rsrc doesn't apply, symlinked .finf must never be written via SetFileInfo
            if (e_rsrc_dir_sym == noErr) {
                const int16 ok_ref = int16(ReadMacInt16(PB + ioRefNum));
                std::memset(memory + PB, 0, 128);
                WriteMacInt16(PB + ioRefNum, uint16(ok_ref));
                ExtFSHFS(VCB_ADDR, kFSMClose, PB, 0, MY_FSID);
            }
        }

        // Also test symlinked .rsrc/<leaf> and .finf/<leaf> directly on Unix
        int16 e_rsrc_leaf_sym = permErr;
        if (backend == "unix") {
            assert(mkdir((rdir + "/hdir2").c_str(), 0755) == 0);
            assert(mkdir((rdir + "/hdir2/.rsrc").c_str(), 0755) == 0);
            assert(mkdir((rdir + "/hdir2/.finf").c_str(), 0755) == 0);
            write_host_file(rdir + "/hdir2/t2.txt", "d");
            assert(symlink((outside + "/.rsrc/target.txt").c_str(), (rdir + "/hdir2/.rsrc/t2.txt").c_str()) == 0);
            assert(symlink((outside + "/.finf/target.txt").c_str(), (rdir + "/hdir2/.finf/t2.txt").c_str()) == 0);
            std::memset(memory + PB, 0, 128);
            put_pname(NAME, ":hdir2:t2.txt");
            WriteMacInt16(PB + ioTrap, uint16(kHFSMask | 0x000a));
            WriteMacInt32(PB + ioNamePtr, NAME);
            WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
            WriteMacInt32(PB + ioDirID, r_cnid);
            WriteMacInt8(PB + ioPermssn, fsRdWrPerm);
            e_rsrc_leaf_sym = ExtFSHFS(VCB_ADDR, kFSMOpenRF | kHFSMask, PB, 0, MY_FSID);
            if (e_rsrc_leaf_sym == noErr) {
                const int16 bad_ref = int16(ReadMacInt16(PB + ioRefNum));
                std::memset(memory + PB, 0, 128);
                WriteMacInt16(PB + ioRefNum, uint16(bad_ref));
                ExtFSHFS(VCB_ADDR, kFSMClose, PB, 0, MY_FSID);
            }
        }

        const bool outside_untouched =
            read_host_file(outside_secret) == "OUTSIDE_SECRET" &&
            access(outside_new.c_str(), F_OK) != 0 &&
            access(outside_dir_new.c_str(), F_OK) != 0;
        const bool helper_ok = (backend == "macosx") || (e_rsrc_dir_sym != noErr && e_rsrc_leaf_sym != noErr);
        const bool all_refused =
            e_sym_open != noErr && e_dir_open != noErr &&
            e_dir_creat != noErr && e_dir_mkdir != noErr &&
            e_sym_cat != noErr && e_sym_info != noErr &&
            e_sym_rf != noErr && helper_ok && outside_untouched;
        report(tag, all_refused,
               "sym_open=" + std::to_string(e_sym_open) + " dir_open=" + std::to_string(e_dir_open) +
               " creat=" + std::to_string(e_dir_creat) + " mkdir=" + std::to_string(e_dir_mkdir) +
               " cat=" + std::to_string(e_sym_cat) + " rf=" + std::to_string(e_sym_rf) +
               " rsrc_dir=" + std::to_string(e_rsrc_dir_sym) + " rsrc_leaf=" + std::to_string(e_rsrc_leaf_sym) +
               " untouched=" + std::to_string(outside_untouched));
    };

    test_root_symlinks("symlink-containment-primary", root_real, ROOT_ID);
    test_root_symlinks("symlink-containment-multiroot", sec_root, sec_info.cnid);

    // ------------------------------------------------------------------
    // 4. Overlong path component assembly bounds
    // ------------------------------------------------------------------
    {
        // Guard against l == 0 underflow at buf[-1] and overflow past MAX_PATH_LENGTH
        struct {
            uint8 pre_canary[16];
            char buf[MAX_PATH_LENGTH];
            uint8 post_canary[64];
        } guarded;
        std::memset(guarded.pre_canary, 0xA5, sizeof(guarded.pre_canary));
        std::memset(guarded.post_canary, 0x5A, sizeof(guarded.post_canary));
        guarded.buf[0] = 0;
        add_path_component(guarded.buf, "hello");
        bool empty_ok = (std::strcmp(guarded.buf, "hello") == 0);
        for (uint8 b : guarded.pre_canary) if (b != 0xA5) empty_ok = false;

        std::memset(guarded.buf, 'x', 900);
        guarded.buf[0] = '/';
        guarded.buf[900] = 0;
        std::string long_comp(200, 'y');
        errno = 0;
        add_path_component(guarded.buf, long_comp.c_str());
        const int add_errno = errno;
        bool no_overflow = true;
        for (uint8 b : guarded.post_canary) if (b != 0x5A) no_overflow = false;
        const bool rejected_overflow = (guarded.buf[0] == 0) && (add_errno == ENAMETOOLONG);
        report("overlong-add-path-component", empty_ok && no_overflow && rejected_overflow,
               "empty=" + std::to_string(empty_ok) + " no_ovf=" + std::to_string(no_overflow) +
               " rej=" + std::to_string(rejected_overflow) + " errno=" + std::to_string(add_errno));

        // Path-based backend helpers with overlong path near MAX_PATH_LENGTH
        std::string long_path = "/" + std::string(MAX_PATH_LENGTH - 3, 'z');
        errno = 0;
        const int rfd = open_rfork(long_path.c_str(), O_RDONLY);
        const int rf_errno = errno;
        errno = 0;
        const bool rem_ok = !extfs_remove(long_path.c_str());
        const int rem_errno = errno;
        report("overlong-backend-helper-bounds",
               rfd < 0 && rem_ok && (backend == "macosx" || (rf_errno == ENAMETOOLONG || rem_errno == ENAMETOOLONG)),
               "rfd=" + std::to_string(rfd) + " rf_errno=" + std::to_string(rf_errno) + " rem_errno=" + std::to_string(rem_errno));
    }

    // ------------------------------------------------------------------
    // 5. Positive controls on primary (symlinked root) and secondary multi-root
    // ------------------------------------------------------------------
    auto positive_roundtrip = [&](const char *tag, uint32 dir_id) {
        const int16 ec = call_with_raw_name(kFSMCreate | kHFSMask, dir_id, "pos.txt", 7);
        int16 ref = 0;
        const int16 eo = open_df(dir_id, "pos.txt", fsRdWrPerm, ref);
        bool io_ok = false;
        if (eo == noErr) {
            std::memset(memory + PB, 0, 128);
            std::memcpy(memory + BUF, "HELLO_EXTFS", 11);
            WriteMacInt16(PB + ioRefNum, uint16(ref));
            WriteMacInt32(PB + ioBuffer, BUF);
            WriteMacInt32(PB + ioReqCount, 11);
            WriteMacInt16(PB + ioPosMode, fsFromStart);
            const int16 ew = ExtFSHFS(VCB_ADDR, kFSMWrite, PB, 0, MY_FSID);

            std::memset(memory + PB, 0, 128);
            std::memset(memory + BUF, 0, 32);
            WriteMacInt16(PB + ioRefNum, uint16(ref));
            WriteMacInt32(PB + ioBuffer, BUF);
            WriteMacInt32(PB + ioReqCount, 11);
            WriteMacInt16(PB + ioPosMode, fsFromStart);
            const int16 er = ExtFSHFS(VCB_ADDR, kFSMRead, PB, 0, MY_FSID);
            const bool data_match = (std::memcmp(memory + BUF, "HELLO_EXTFS", 11) == 0);

            std::memset(memory + PB, 0, 128);
            WriteMacInt16(PB + ioRefNum, uint16(ref));
            const int16 ecl = ExtFSHFS(VCB_ADDR, kFSMClose, PB, 0, MY_FSID);
            io_ok = (ew == noErr && er == noErr && data_match && ecl == noErr);
        }
        // Also test resource fork open/write/read/close
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "pos.txt");
        WriteMacInt16(PB + ioTrap, uint16(kHFSMask | 0x000a));
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, dir_id);
        WriteMacInt8(PB + ioPermssn, fsRdWrPerm);
        const int16 eorf = ExtFSHFS(VCB_ADDR, kFSMOpenRF | kHFSMask, PB, 0, MY_FSID);
        bool rf_ok = false;
        if (eorf == noErr) {
            const int16 rref = int16(ReadMacInt16(PB + ioRefNum));
            std::memset(memory + PB, 0, 128);
            std::memcpy(memory + BUF, "RSRC_OK", 7);
            WriteMacInt16(PB + ioRefNum, uint16(rref));
            WriteMacInt32(PB + ioBuffer, BUF);
            WriteMacInt32(PB + ioReqCount, 7);
            WriteMacInt16(PB + ioPosMode, fsFromStart);
            const int16 ewr = ExtFSHFS(VCB_ADDR, kFSMWrite, PB, 0, MY_FSID);

            std::memset(memory + PB, 0, 128);
            std::memset(memory + BUF, 0, 16);
            WriteMacInt16(PB + ioRefNum, uint16(rref));
            WriteMacInt32(PB + ioBuffer, BUF);
            WriteMacInt32(PB + ioReqCount, 7);
            WriteMacInt16(PB + ioPosMode, fsFromStart);
            const int16 errd = ExtFSHFS(VCB_ADDR, kFSMRead, PB, 0, MY_FSID);
            const bool rf_data = (std::memcmp(memory + BUF, "RSRC_OK", 7) == 0);

            std::memset(memory + PB, 0, 128);
            WriteMacInt16(PB + ioRefNum, uint16(rref));
            const int16 ercl = ExtFSHFS(VCB_ADDR, kFSMClose, PB, 0, MY_FSID);
            rf_ok = (ewr == noErr && errd == noErr && rf_data && ercl == noErr);
        }
        // Rename & delete positive control
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "pos.txt");
        put_pname(NAME2, "pos2.txt");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt32(PB + ioMisc, NAME2);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, dir_id);
        const int16 eren = ExtFSHFS(VCB_ADDR, kFSMRename | kHFSMask, PB, 0, MY_FSID);
        const int16 edel = call_with_raw_name(kFSMDelete | kHFSMask, dir_id, "pos2.txt", 8);

        report(tag, ec == noErr && eo == noErr && io_ok && eorf == noErr && rf_ok && eren == noErr && edel == noErr,
               "ec=" + std::to_string(ec) + " eo=" + std::to_string(eo) + " io=" + std::to_string(io_ok) +
               " rf=" + std::to_string(rf_ok) + " ren=" + std::to_string(eren) + " del=" + std::to_string(edel));
    };

    positive_roundtrip("positive-primary-symlinked-root", ROOT_ID);
    positive_roundtrip("positive-secondary-multiroot", sec_info.cnid);

    // ------------------------------------------------------------------
    // 6. Snapshot CNID restore hardening (WP-1)
    // ------------------------------------------------------------------
    {
        struct TestCnidEntry {
            uint32 id;
            uint32 pid;
            std::string name;
            uint32 mflags;
            std::string mount_root;
        };
        auto build_cnid_v2 = [&](uint32 next_v, uint32 root_flags, const std::vector<TestCnidEntry> &entries) {
            std::vector<uint8> buf(65536, 0);
            size_t pos = 0;
            extfs_put_u32(buf.data(), &pos, 2u);
            extfs_put_u32(buf.data(), &pos, fs_data);
            extfs_put_u32(buf.data(), &pos, uint32(drive_number));
            extfs_put_u32(buf.data(), &pos, next_v);
            extfs_put_u32(buf.data(), &pos, uint32(entries.size()));
            extfs_put_u32(buf.data(), &pos, root_flags);
            for (const TestCnidEntry &e : entries) {
                extfs_put_u32(buf.data(), &pos, e.id);
                extfs_put_u32(buf.data(), &pos, e.pid);
                extfs_put_u64(buf.data(), &pos, 0);
                extfs_put_u32(buf.data(), &pos, 0);
                extfs_put_u32(buf.data(), &pos, uint32(e.name.size()));
                if (!e.name.empty()) {
                    std::memcpy(buf.data() + pos, e.name.data(), e.name.size());
                    pos += e.name.size();
                }
                uint8 gname[32] = {};
                std::memcpy(gname, e.name.data(), std::min(e.name.size(), size_t(31)));
                std::memcpy(buf.data() + pos, gname, 32u);
                pos += 32u;
                extfs_put_u32(buf.data(), &pos, e.mflags);
                extfs_put_u32(buf.data(), &pos, uint32(e.mount_root.size()));
                if (!e.mount_root.empty()) {
                    std::memcpy(buf.data() + pos, e.mount_root.data(), e.mount_root.size());
                    pos += e.mount_root.size();
                }
            }
            buf.resize(pos);
            return buf;
        };

        const std::string ro_root = base + "/ro_root";
        assert(mkdir(ro_root.c_str(), 0755) == 0);
        ExtFSMountRootInfo ro_info = {};
        assert(ss_extfs_add_root(ro_root.c_str(), "RoMount", true, &ro_info, errbuf, sizeof(errbuf)));

        // 6a. Unauthorized host path in snapshot CNID fails closed without clearing live roots.
        const auto bad_unauth = build_cnid_v2(ro_info.cnid + 10u, 0u, {
            {sec_info.cnid, ROOT_ID, "SecMount", 0u, sec_info.path},
            {ro_info.cnid + 1u, ROOT_ID, "Hijack", 0u, outside},
        });
        const bool unauth_rejected = !ss_extfs_load_cnids(bad_unauth.data(), bad_unauth.size());
        const bool live_preserved_after_unauth =
            (find_fsitem_by_id(sec_info.cnid) != nullptr) && (find_fsitem_by_id(ro_info.cnid) != nullptr);
        const auto bad_missing = build_cnid_v2(ro_info.cnid + 10u, 0u, {
            {ro_info.cnid + 1u, ROOT_ID, "Missing", 0u, base + "/nonexistent_root"},
        });
        const bool missing_rejected = !ss_extfs_load_cnids(bad_missing.data(), bad_missing.size());
        report("cnid-restore-unauthorized-root", unauth_rejected && missing_rejected && live_preserved_after_unauth,
               "unauth_rej=" + std::to_string(unauth_rejected) + " missing_rej=" + std::to_string(missing_rejected) +
               " preserved=" + std::to_string(live_preserved_after_unauth));

        // 6b. Snapshot mflags=0 cannot clear read-only bit on a host read-only share.
        const auto ro_downgrade_attempt = build_cnid_v2(ro_info.cnid + 10u, 0u, {
            {sec_info.cnid, ROOT_ID, "SecMount", 0u, sec_info.path},
            {ro_info.cnid, ROOT_ID, "RoMount", 0u, ro_info.path},
        });
        const bool ro_load_ok = ss_extfs_load_cnids(ro_downgrade_attempt.data(), ro_downgrade_attempt.size());
        FSItem *restored_ro = find_fsitem_by_id(ro_info.cnid);
        FSItem *restored_sec = find_fsitem_by_id(sec_info.cnid);
        const int16 ro_creat_err = call_with_raw_name(kFSMCreate | kHFSMask, ro_info.cnid, "blocked.txt", 11);
        report("cnid-restore-monotonic-readonly",
               ro_load_ok && restored_ro != nullptr && restored_ro->mount_read_only &&
               extfs_item_is_read_only(restored_ro) && ro_creat_err == wPrErr &&
               restored_sec != nullptr && !restored_sec->mount_read_only,
               "ok=" + std::to_string(ro_load_ok) +
               " ro=" + std::to_string(restored_ro ? restored_ro->mount_read_only : 0) +
               " creat_err=" + std::to_string(ro_creat_err));

        // 6c. Parent-tree cycles (self-loop, 2-node cycle, tail-into-cycle) fail closed in bounded time.
        const auto self_loop = build_cnid_v2(500u, 0u, {
            {400u, 400u, "self", 0u, ""},
        });
        const auto two_cycle = build_cnid_v2(500u, 0u, {
            {401u, 402u, "cycA", 0u, ""},
            {402u, 401u, "cycB", 0u, ""},
        });
        const auto tail_cycle = build_cnid_v2(500u, 0u, {
            {403u, 401u, "tail", 0u, ""},
            {401u, 402u, "cycA", 0u, ""},
            {402u, 401u, "cycB", 0u, ""},
        });
        const bool self_rej = !ss_extfs_load_cnids(self_loop.data(), self_loop.size());
        const bool two_rej = !ss_extfs_load_cnids(two_cycle.data(), two_cycle.size());
        const bool tail_rej = !ss_extfs_load_cnids(tail_cycle.data(), tail_cycle.size());
        const bool live_preserved_after_cycle = (find_fsitem_by_id(ro_info.cnid) != nullptr);
        report("cnid-restore-rejects-cycles", self_rej && two_rej && tail_rej && live_preserved_after_cycle,
               "self=" + std::to_string(self_rej) + " two=" + std::to_string(two_rej) +
               " tail=" + std::to_string(tail_rej) + " preserved=" + std::to_string(live_preserved_after_cycle));

        // 6d. Out-of-order child-before-parent CNID stream indexes children identically to parent-first.
        assert(mkdir((root_real + "/ood_dir").c_str(), 0755) == 0);
        write_host_file(root_real + "/ood_dir/ood_file.txt", "ood_payload");
        const auto parent_first = build_cnid_v2(600u, 0u, {
            {sec_info.cnid, ROOT_ID, "SecMount", 0u, sec_info.path},
            {ro_info.cnid, ROOT_ID, "RoMount", 1u, ro_info.path},
            {500u, ROOT_ID, "ood_dir", 0u, ""},
            {501u, 500u, "ood_file.txt", 0u, ""},
        });
        const auto child_first = build_cnid_v2(600u, 0u, {
            {501u, 500u, "ood_file.txt", 0u, ""},
            {500u, ROOT_ID, "ood_dir", 0u, ""},
            {sec_info.cnid, ROOT_ID, "SecMount", 0u, sec_info.path},
            {ro_info.cnid, ROOT_ID, "RoMount", 1u, ro_info.path},
        });
        const bool pf_ok = ss_extfs_load_cnids(parent_first.data(), parent_first.size());
        FSItem *pf_dir = find_fsitem_by_id(500u);
        FSItem *pf_child = find_fsitem_by_id(501u);
        const bool pf_idx_ok = pf_ok && pf_dir && pf_child &&
            g_host_child_index[pf_dir]["ood_file.txt"] == pf_child &&
            g_guest_child_index[pf_dir][extfs_fold_mac_name("ood_file.txt")] == pf_child;

        const bool cf_ok = ss_extfs_load_cnids(child_first.data(), child_first.size());
        FSItem *cf_dir = find_fsitem_by_id(500u);
        FSItem *cf_child = find_fsitem_by_id(501u);
        const bool cf_idx_ok = cf_ok && cf_dir && cf_child &&
            cf_child->parent == cf_dir &&
            g_host_child_index[cf_dir]["ood_file.txt"] == cf_child &&
            g_guest_child_index[cf_dir][extfs_fold_mac_name("ood_file.txt")] == cf_child &&
            find_fsitem("ood_file.txt", cf_dir) == cf_child &&
            find_fsitem_guest("ood_file.txt", cf_dir, false) == cf_child;
        report("cnid-restore-out-of-order-child-index", pf_idx_ok && cf_idx_ok,
               "pf=" + std::to_string(pf_idx_ok) + " cf=" + std::to_string(cf_idx_ok));

        // 6e. next_v < fsUsrCNID (count == 0) and next_v <= max_id (count > 0) fail closed without wiping live roots.
        const auto bad_next_le_max = build_cnid_v2(ro_info.cnid, 0u, {
            {sec_info.cnid, ROOT_ID, "SecMount", 0u, sec_info.path},
            {ro_info.cnid, ROOT_ID, "RoMount", 1u, ro_info.path},
        });
        const auto bad_next_lt_usr_2 = build_cnid_v2(2u, 0u, {});
        const auto bad_next_lt_usr_0 = build_cnid_v2(0u, 0u, {});
        const bool next_le_max_rej = !ss_extfs_load_cnids(bad_next_le_max.data(), bad_next_le_max.size());
        const bool next_lt_usr_2_rej = !ss_extfs_load_cnids(bad_next_lt_usr_2.data(), bad_next_lt_usr_2.size());
        const bool next_lt_usr_0_rej = !ss_extfs_load_cnids(bad_next_lt_usr_0.data(), bad_next_lt_usr_0.size());
        const bool live_preserved_after_next =
            (find_fsitem_by_id(sec_info.cnid) != nullptr) && (find_fsitem_by_id(ro_info.cnid) != nullptr);
        report("cnid-restore-rejects-bad-next-cnid",
               next_le_max_rej && next_lt_usr_2_rej && next_lt_usr_0_rej && live_preserved_after_next,
               "le_max=" + std::to_string(next_le_max_rej) + " lt2=" + std::to_string(next_lt_usr_2_rej) +
               " lt0=" + std::to_string(next_lt_usr_0_rej) + " preserved=" + std::to_string(live_preserved_after_next));
    }

    std::fprintf(log_file, "SUMMARY failures=%d\n", failures);
    std::fflush(log_file);
    return failures ? 1 : 0;
}
'''


class ExtFSSecurityTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which('c++') or shutil.which('g++') or shutil.which('clang++')
        if cxx is None:
            raise unittest.SkipTest('no C++ compiler on PATH')
        cls.cxx = cxx
        cls.scratch = tempfile.TemporaryDirectory(prefix='extfs-security-')
        cls.addClassCleanup(cls.scratch.cleanup)
        cls.inc = Path(cls.scratch.name) / 'inc'
        cls.inc.mkdir(exist_ok=True)
        (cls.inc / 'sysdeps.h').write_text(
            '#pragma once\n'
            '#include <cstdint>\n'
            '#include <cstring>\n'
            '#include <ctime>\n'
            '#include <fcntl.h>\n'
            '#include <sys/types.h>\n'
            'using uint8 = uint8_t;\n'
            'using uint16 = uint16_t;\n'
            'using uint32 = uint32_t;\n'
            'using uint64 = uint64_t;\n'
            'using int16 = int16_t;\n'
            'using int32 = int32_t;\n'
            'using int64 = int64_t;\n'
            'using uintptr = uintptr_t;\n'
            '#define MACOS_UTIL_H\n'
            '#define FOURCC(a,b,c,d) ((uint32(a) << 24) | (uint32(b) << 16) | (uint32(c) << 8) | uint32(d))\n'
            'extern uint8 ReadMacInt8(uint32);\n'
            'extern void WriteMacInt8(uint32, uint8);\n'
            'extern uint16 ReadMacInt16(uint32);\n'
            'extern void WriteMacInt16(uint32, uint16);\n'
            'extern uint32 ReadMacInt32(uint32);\n'
            'extern void WriteMacInt32(uint32, uint32);\n'
            'extern time_t MacTimeToTime(uint32);\n'
            'extern uint32 TimeToMacTime(time_t);\n'
            'extern void Mac_memset(uint32, int, size_t);\n',
            encoding='utf-8',
        )
        (cls.inc / 'debug.h').write_text('#pragma once\n#define D(x)\n', encoding='utf-8')
        (cls.inc / 'prefs.h').write_text(
            '#pragma once\n'
            'extern const char *PrefsFindString(const char *name, int index = 0);\n'
            'extern int32 PrefsFindInt32(const char *name);\n',
            encoding='utf-8',
        )
        cls.extfs_unix_copy = Path(cls.scratch.name) / 'extfs_unix.cpp'
        shutil.copy2(ROOT / 'SheepShaver/src/Unix/extfs_unix.cpp', cls.extfs_unix_copy)

        source = (ROOT / 'SheepShaver/src/extfs.cpp').read_text(encoding='latin-1')
        state, bodies = extract_extfs_sources(source)
        cpp_text = HARNESS_HEAD.replace('@STATE@', state).replace('@BODIES@', bodies)
        cls.cpp = Path(cls.scratch.name) / 'security_harness.cpp'
        cls.cpp.write_text(cpp_text, encoding='latin-1')

        cls.unix_bin = Path(cls.scratch.name) / 'security_unix'
        comp_unix = subprocess.run(
            [cxx, '-O1', '-g', '-std=c++17', '-Wall', '-Wextra',
             '-Wno-unused-function', '-Wno-unused-parameter',
             '-I', str(cls.inc), '-I', str(ROOT / 'SheepShaver/src/include'),
             str(cls.cpp), str(cls.extfs_unix_copy),
             '-o', str(cls.unix_bin)],
            capture_output=True, text=True, timeout=120,
        )
        if comp_unix.returncode:
            raise AssertionError(comp_unix.stdout + comp_unix.stderr)

        if sys.platform == 'darwin':
            cls.mac_bin = Path(cls.scratch.name) / 'security_macosx'
            comp_mac = subprocess.run(
                [cxx, '-O1', '-g', '-std=c++17', '-Wall', '-Wextra',
                 '-Wno-unused-function', '-Wno-unused-parameter',
                 '-Wno-deprecated-declarations',
                 '-I', str(cls.inc), '-I', str(ROOT / 'SheepShaver/src/include'),
                 '-I', str(ROOT / 'SheepShaver/src/include'),
                 str(cls.cpp), str(ROOT / 'SheepShaver/src/MacOSX/extfs_macosx.cpp'),
                 '-framework', 'CoreFoundation', '-o', str(cls.mac_bin)],
                capture_output=True, text=True, timeout=120,
            )
            if comp_mac.returncode:
                raise AssertionError(comp_mac.stdout + comp_mac.stderr)

    def _run_suite(self, binary, backend_name):
        root = Path(self.scratch.name) / f'run_{backend_name}'
        root.mkdir(exist_ok=True)
        res = subprocess.run([str(binary), str(root), backend_name],
                             capture_output=True, text=True, timeout=60)
        failed = [l for l in res.stdout.splitlines() if ' FAIL' in l]
        self.assertEqual(res.returncode, 0, '\n'.join(failed) + '\n' + res.stdout + res.stderr)

    def test_unix_backend_security(self):
        self._run_suite(self.unix_bin, 'unix')

    @unittest.skipUnless(sys.platform == 'darwin', 'requires macOS')
    def test_macosx_backend_security(self):
        self._run_suite(self.mac_bin, 'macosx')

    @unittest.skipUnless(sys.platform == 'darwin', 'requires macOS')
    def test_macjapanese_names(self):
        for mode in ('japanese', 'japanese-reverse'):
            with self.subTest(mode=mode):
                self._run_suite(self.mac_bin, mode)


if __name__ == '__main__':
    unittest.main()
