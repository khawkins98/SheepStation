"""Host-compiled catalog, FSM dispatch, and filename tests for shared/extfs.cpp.

Extracts the real FSItem catalog, pathname resolution, and HFS dispatch
handlers verbatim from shared/extfs.cpp and executes them against a flat
guest-memory and File Manager utility double on an owned scratch directory.
No ROM, emulator binary, GUI, or disk image is required.
"""
from pathlib import Path
import re
import shutil
import subprocess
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


def extract_catalog_sources(source):
    # Extract verbatim helpers and handlers from shared/extfs.cpp.
    # Optional functions (added across Wave 3D sub-slices) are included when
    # present so the same test harness can demonstrate pre-fix RED failures.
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
    ]
    optional_signatures = [
        'static bool extfs_raw_mac_component_ok(',
        'static bool extfs_guest_component_ok(',
        'static bool extfs_host_component_ok(',
        'static const char *extfs_item_host_root(',
        'static int extfs_open_dir_anchored(',
        'static int extfs_open_parent_anchored(',
        'static int extfs_open_strict_parent_anchored(',
        'static inline void extfs_handle_bump_gen(',
        'static uint32 extfs_handle_alloc(',
        'static int extfs_handle_lookup(',
        'static bool extfs_handle_close(',
        'static void extfs_handle_table_reset(',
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
        'static void extfs_set_err(',
        'static std::string extfs_sanitize_mount_label(',
        'static void extfs_fill_root_info(',
        'static bool extfs_canonical_dir(',
        'bool ss_extfs_has_roots(',
        'bool ss_extfs_is_mounted(',
        'bool ss_extfs_is_virtual_root(',
        'const char *ss_extfs_primary_path(',
        'size_t ss_extfs_list_roots(',
        'size_t ss_extfs_get_snapshot(',
        'bool ss_extfs_add_root(',
        'bool ss_extfs_remove_root(',
    ]
    chunks = []
    for sig in signatures:
        chunks.append(extract_fn(source, sig))
    for sig in optional_signatures:
        if sig in source:
            chunks.append(extract_fn(source, sig))
    for struct_sig in ('struct ExtfsVmHoldGuard {', 'struct ExtFSDirCache {', 'struct crtimebuf {'):
        for m in re.finditer(r'^' + re.escape(struct_sig), source, re.M):
            chunks.append((m.start(), source[m.start():block(source, m.start())] + ';'))
    chunks.sort()
    bodies = '\n\n'.join(text for _, text in chunks)

    bodies = bodies.replace(
        'return extfs_open_parent_anchored(item, leaf_buf, leaf_cap);',
        'if (parent_error && !strcmp(item->name, "sub")) { errno = parent_error; return -1; }'
        'return extfs_open_parent_anchored(item, leaf_buf, leaf_cap);')

    # Note: fs_get_vol_info gained a `uint32 vcb` parameter in Wave 3D.2.
    m_volinfo = re.search(r'static int16 fs_get_vol_info\(([^)]*)\)', source)
    has_vcb_volinfo = 'vcb' in m_volinfo.group(1)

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
    ]
    if 'g_mount_roots' in source:
        state_lines.extend([
            'static bool g_virtual_root_mode = false;',
            'static time_t g_extfs_root_virtual_mtime = 0;',
            'static std::recursive_mutex g_extfs_mutex;',
            'static std::vector<FSItem *> g_mount_roots;',
            'static std::unordered_map<uint32, int32> g_mount_open_handles;',
            'static std::unordered_map<uint32, uint32> g_open_fcb_mount;',
        ])
    if 'g_cnid_index' in source:
        state_lines.extend([
            'struct ExtFSDirCache;',
            'static std::unordered_map<uint32, FSItem *> g_cnid_index;',
            'static std::unordered_map<FSItem *, std::unordered_map<std::string, FSItem *> > g_host_child_index;',
            'static std::unordered_map<FSItem *, std::unordered_map<std::string, FSItem *> > g_guest_child_index;',
            'static std::unordered_map<FSItem *, ExtFSDirCache> g_dir_cache;',
        ])
    if 'g_extfs_handles' in source:
        state_lines.extend([
            'static constexpr uint32 EXTFS_MAX_OPEN_HANDLES = 1024u;',
            'struct ExtFSHandleSlot { int fd; uint32 cnid; uint32 generation; bool in_use; bool is_pseudo_rfork; };',
            'static ExtFSHandleSlot g_extfs_handles[EXTFS_MAX_OPEN_HANDLES] = {};',
        ])
    enum_start = source.index('enum {\n\tfsCommProcStub')
    enum_text = source[enum_start:source.index('};', enum_start) + 2]
    state_lines.append(enum_text)
    table = source.index('static const uint16 extfs_locate_fcb_stub_words[]')
    state_lines.append(source[table:source.index('static void extfs_init_locate_fcb_stub(', table)])
    return '\n'.join(state_lines), bodies, has_vcb_volinfo


HARNESS_HEAD = r'''
#include <algorithm>
#include <cassert>
#include <chrono>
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
    SPEC_VREF = 0, SPEC_PARID = 2, SPEC_NAME = 6, SPEC_SIZE = 70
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
static uint16 ReadMacInt16(uint32 a) { return uint16(ReadMacInt8(a) << 8 | ReadMacInt8(a + 1)); }
static uint32 ReadMacInt32(uint32 a) { return uint32(ReadMacInt16(a)) << 16 | ReadMacInt16(a + 2); }
static void WriteMacInt16(uint32 a, uint16 v) { WriteMacInt8(a, uint8(v >> 8)); WriteMacInt8(a + 1, uint8(v)); }
static void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, uint16(v >> 16)); WriteMacInt16(a + 2, uint16(v)); }
static uint8 *Mac2HostAddr(uint32 a) { assert(a < MEM_SIZE); return memory + a; }
static bool extfs_fields_ok(int, uint32 a, uint32 n, int) { return uint64(a) + n <= MEM_SIZE; }

static uint32 TimeToMacTime(time_t v) { return uint32(v); }
static uint32 get_creation_time(const char *) { return 0; }
static uint32 get_creation_time_at(int, const char *) { return 0; }
#define save_trace_current 0
static struct { int host_path_class(const char *, const char *) { return 0; } } save_trace;
static void save_trace_field(const char *, int64_t, int64_t = 0, int64_t = 0, int64_t = 0) {}
void ss_extfs_note_handle_open(void) {}
void ss_extfs_note_handle_close(void) {}
void ss_extfs_reset_open_handles(void) {}

static int32 PrefsFindInt32(const char *) { return 0; }
const char *host_encoding_to_macroman(const char *s) { return s; }
const char *macroman_to_host_encoding(const char *s) { return s; }
void add_path_component(char *path, const char *comp) {
    size_t l = std::strlen(path);
    if (l > 0 && l < MAX_PATH_LENGTH - 1 && path[l - 1] != '/') {
        path[l++] = '/';
        path[l] = 0;
    }
    strlcat(path, comp, MAX_PATH_LENGTH);
}
void get_finfo(const char *, uint32 finfo, uint32 fxinfo, bool) {
    for (uint32 i = 0; i < 16; ++i) WriteMacInt8(finfo + i, 0);
    if (fxinfo) for (uint32 i = 0; i < 16; ++i) WriteMacInt8(fxinfo + i, 0);
}
void set_finfo(const char *, uint32, uint32, bool) {}
void extfs_set_dates(const char *, uint32, uint32) {}
int64_t get_rfork_size(const char *) { return 0; }
int open_rfork(const char *, int) { return -1; }
void close_rfork(const char *, int) {}
void get_finfo_at(int, const char *, uint32 finfo, uint32 fxinfo, bool) {
    for (uint32 i = 0; i < 16; ++i) WriteMacInt8(finfo + i, 0);
    if (fxinfo) for (uint32 i = 0; i < 16; ++i) WriteMacInt8(fxinfo + i, 0);
}
void set_finfo_at(int, const char *, uint32, uint32, bool) {}
void extfs_set_dates_at(int, const char *, uint32, uint32) {}
int64_t get_rfork_size_at(int, const char *) { return 0; }
int open_rfork_at(int, const char *, int) { errno = ENOTSUP; return -1; }
ssize_t extfs_read(int fd, void *buf, size_t len) { return read(fd, buf, len); }
ssize_t extfs_write(int fd, void *buf, size_t len) { return write(fd, buf, len); }
bool extfs_remove(const char *p) {
    if (remove(p) == 0) return true;
    if (errno == EISDIR || errno == ENOTEMPTY) return rmdir(p) == 0;
    return false;
}
bool extfs_remove_at(int parent_fd, const char *leaf) {
    struct stat st;
    if (fstatat(parent_fd, leaf, &st, AT_SYMLINK_NOFOLLOW) < 0)
        return false;
    if (S_ISDIR(st.st_mode))
        return unlinkat(parent_fd, leaf, AT_REMOVEDIR) == 0;
    return unlinkat(parent_fd, leaf, 0) == 0;
}
bool extfs_rename(const char *o, const char *n) { return rename(o, n) == 0; }
bool extfs_rename_at(int old_parent_fd, const char *old_leaf, int new_parent_fd, const char *new_leaf) {
    return renameat(old_parent_fd, old_leaf, new_parent_fd, new_leaf) == 0;
}

struct M68kRegisters { uint32 d[8] = {}, a[8] = {}; };
static void Execute68k(uint32 pc, M68kRegisters *r);
static void Execute68kTrap(uint16, M68kRegisters *) {}

@STATE@
// Inject errors only at the leaf so the parent opens and lookup still run.
static int parent_error, leaf_error;
static bool fail_create_open, fail_leaf_stat, fail_mkdir;
#define openat(fd, name, flags, ...) \
    (fail_create_open && ((flags) & O_CREAT) ? (errno = EMFILE, -1) : \
     openat(fd, name, flags, ##__VA_ARGS__))
#define mkdirat(fd, name, mode) (fail_mkdir ? (errno = EACCES, -1) : mkdirat(fd, name, mode))
#define fstatat(fd, name, st, flags) \
    ((fail_leaf_stat || leaf_error) && !strcmp(name, "sub") ? (errno = leaf_error ? leaf_error : EIO, -1) : fstatat(fd, name, st, flags))
@BODIES@
#undef openat
#undef fstatat
#undef mkdirat

// ---- Minimal File Manager utility double ----
static constexpr uint32 VCB_ADDR = 0x6000;
static constexpr int16 VOL_VREF = -5;
static constexpr uint32 FCB_BASE = 0x9000;
static constexpr int MAX_FCBS = 16;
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
        // If name starts with "Unix:" treat as full pathname.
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
            start = 4; // point to ':'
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
        // Locate open FCB matching VCB + cnid
        const uint32 vcb = ReadMacInt32(r->a[0] ? 0 : 0);
        (void)vcb;
        // Not driven via raw 68k stack in this double; scan FCB table directly.
        // Note: fsLocateFCB is called with r->a[0]=vcb, r->d[0]=cnid.
        const uint32 target_vcb = r->a[0];
        const uint32 target_cnid = r->d[0];
        r->d[2] = 0x55464c43; // 'UFLC'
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
    fs_data = 0x10000;
    extfs_delete_mount.epoch = 1;
    extfs_delete_mount.vcb = VCB_ADDR;
    extfs_delete_mount.vref = VOL_VREF;
    extfs_delete_mount.drive = drive_number;
    std::memset(memory + VCB_ADDR, 0, SIZEOF_VCB);
    WriteMacInt16(VCB_ADDR + vcbSigWord, 0x4244);
    WriteMacInt16(VCB_ADDR + vcbDrvNum, uint16(drive_number));
    WriteMacInt16(VCB_ADDR + vcbFSID, uint16(MY_FSID));
    WriteMacInt16(VCB_ADDR + vcbVRefNum, uint16(VOL_VREF));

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
#ifdef EXTFS_HAS_INDEXES
    extfs_index_clear(true);
#endif
}

static constexpr uint32 PB = 0x1000, NAME = 0x2000, SPEC = 0x2400;
static int failures = 0;
static void report(const char *name, bool ok, const std::string &detail = "")
{
    std::printf("CASE %s %s%s%s\n", name, ok ? "PASS" : "FAIL", detail.empty() ? "" : " ", detail.c_str());
    if (!ok) ++failures;
}
static void put_pname(uint32 a, const char *s)
{
    const size_t n = std::strlen(s);
    assert(n < 256);
    WriteMacInt8(a, uint8(n));
    for (size_t i = 0; i < n; ++i) WriteMacInt8(a + 1 + i, uint8(s[i]));
}
static std::string get_pname(uint32 a)
{
    const uint8 n = ReadMacInt8(a);
    std::string s(n, '\0');
    for (uint8 i = 0; i < n; ++i) s[i] = char(ReadMacInt8(a + 1 + i));
    return s;
}
static void make_file(const std::string &rel, const char *data = "hello")
{
    std::string p = std::string(RootPath) + "/" + rel;
    FILE *f = std::fopen(p.c_str(), "wb");
    assert(f);
    std::fputs(data, f);
    std::fclose(f);
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    init_catalog(argv[1]);
    if (argc >= 3 && std::string(argv[2]) == "--bench10k") {
        std::string bdir = std::string(RootPath) + "/bench10k";
        assert(mkdir(bdir.c_str(), 0755) == 0);
        constexpr int N = 10000;
        for (int i = 0; i < N; ++i) {
            char fn[64];
            std::snprintf(fn, sizeof(fn), "bench10k/file_%05d.txt", i);
            std::string p = std::string(RootPath) + "/" + fn;
            int fd = open(p.c_str(), O_CREAT | O_WRONLY, 0644);
            assert(fd >= 0);
            close(fd);
        }
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, ":bench10k");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        assert(ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID) == noErr);
        const uint32 bdir_id = ReadMacInt32(PB + ioDirID);

        using clk = std::chrono::steady_clock;
        auto t0 = clk::now();
        std::vector<uint32> cnids;
        cnids.reserve(N);
        for (int16 idx = 1; idx <= N; ++idx) {
            std::memset(memory + PB, 0, 128);
            WriteMacInt32(PB + ioNamePtr, NAME);
            WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
            WriteMacInt32(PB + ioDirID, bdir_id);
            WriteMacInt16(PB + ioFDirIndex, idx);
            assert(ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID) == noErr);
            cnids.push_back(ReadMacInt32(PB + ioDirID));
        }
        auto t1 = clk::now();
        for (int i = 0; i < N; ++i) {
            char fn[64];
            std::snprintf(fn, sizeof(fn), "file_%05d.txt", i);
            std::memset(memory + PB, 0, 128);
            put_pname(NAME, fn);
            WriteMacInt32(PB + ioNamePtr, NAME);
            WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
            WriteMacInt32(PB + ioDirID, bdir_id);
            assert(ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID) == noErr);
        }
        auto t2 = clk::now();
        for (int i = 0; i < N; ++i) {
            assert(find_fsitem_by_id(cnids[i]) != NULL);
        }
        auto t3 = clk::now();
        const double enum_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        const double lookup_name_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
        const double lookup_cnid_ms = std::chrono::duration<double, std::milli>(t3 - t2).count();
        std::printf("BENCH10K n=%d enum_ms=%.2f lookup_name_ms=%.2f lookup_cnid_ms=%.2f\n",
                    N, enum_ms, lookup_name_ms, lookup_cnid_ms);
        return 0;
    }

    if (argc >= 3 && std::string(argv[2]) == "--macemu297") {
        // Pre-/post-fix File Manager edge-case journeys from cebix/macemu#297 (Alexei Svitkine / asvitkine).
        auto get_cat_info = [&](uint32 dir_id, const char *name, uint32 &out_cnid, uint32 &out_parid) -> int16 {
            std::memset(memory + PB, 0, 128);
            put_pname(NAME, name);
            WriteMacInt32(PB + ioNamePtr, NAME);
            WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
            WriteMacInt32(PB + ioDirID, dir_id);
            int16 e = ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID);
            out_cnid = ReadMacInt32(PB + ioDirID);
            out_parid = ReadMacInt32(PB + ioFlParID);
            return e;
        };

        // 1. Case-insensitive lookup (file & subdirectory path) without duplicate CNIDs.
        std::string cdir = std::string(RootPath) + "/CaseSub";
        assert(mkdir(cdir.c_str(), 0755) == 0);
        make_file("CaseSub/MixedCase.txt", "case1");
        uint32 c1 = 0, p1 = 0, c2 = 0, p2 = 0, c3 = 0, p3 = 0;
        int16 e1 = get_cat_info(ROOT_ID, "casesub:mixedcase.txt", c1, p1);
        int16 e2 = get_cat_info(ROOT_ID, "CASESUB:MIXEDCASE.TXT", c2, p2);
        int16 e3 = get_cat_info(ROOT_ID, "CaseSub:MixedCase.txt", c3, p3);
        report("macemu297-case-insensitive-lookup",
               e1 == noErr && e2 == noErr && e3 == noErr && c1 >= 10 && c1 == c2 && c2 == c3 && p1 == p3,
               "e=(" + std::to_string(e1) + "," + std::to_string(e2) + "," + std::to_string(e3) +
               ") c=(" + std::to_string(c1) + "," + std::to_string(c2) + "," + std::to_string(c3) + ")");

        // 2. Rename folder in place: preserves folder CNID, child CNID, child parent_id, retires old name.
        std::string rdir = std::string(RootPath) + "/RenSrc";
        assert(mkdir(rdir.c_str(), 0755) == 0);
        make_file("RenSrc/Child.txt", "kid");
        uint32 r_dir_cnid = 0, r_dir_par = 0, r_kid_cnid = 0, r_kid_par = 0;
        assert(get_cat_info(ROOT_ID, "RenSrc", r_dir_cnid, r_dir_par) == noErr);
        assert(get_cat_info(r_dir_cnid, "Child.txt", r_kid_cnid, r_kid_par) == noErr);
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "RenSrc");
        put_pname(NAME + 128, "RenDst");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        WriteMacInt32(PB + ioMisc, NAME + 128);
        int16 e_ren = ExtFSHFS(VCB_ADDR, kFSMRename | kHFSMask, PB, 0, MY_FSID);
        uint32 after_dir = 0, after_dir_par = 0, after_kid = 0, after_kid_par = 0, old_cnid = 0, old_par = 0;
        int16 e_new = get_cat_info(ROOT_ID, "RenDst", after_dir, after_dir_par);
        int16 e_kid = get_cat_info(ROOT_ID, "RenDst:Child.txt", after_kid, after_kid_par);
        int16 e_old = get_cat_info(ROOT_ID, "RenSrc", old_cnid, old_par);
        report("macemu297-rename-preserves-cnid-and-child-parent",
               e_ren == noErr && e_new == noErr && e_kid == noErr && e_old == fnfErr &&
               after_dir == r_dir_cnid && after_kid == r_kid_cnid && after_kid_par == r_dir_cnid,
               "ren=" + std::to_string(e_ren) + " new=" + std::to_string(e_new) +
               " kid=" + std::to_string(e_kid) + " old=" + std::to_string(e_old) +
               " dir=(" + std::to_string(r_dir_cnid) + "->" + std::to_string(after_dir) + ")" +
               " kid_par=" + std::to_string(after_kid_par));

        // 3. Case-only rename on the same item must succeed and preserve CNID.
        make_file("AlphaCase.txt", "alpha");
        uint32 ac1 = 0, ap1 = 0, ac2 = 0, ap2 = 0;
        assert(get_cat_info(ROOT_ID, "AlphaCase.txt", ac1, ap1) == noErr);
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "AlphaCase.txt");
        put_pname(NAME + 128, "ALPHACASE.TXT");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        WriteMacInt32(PB + ioMisc, NAME + 128);
        int16 e_cren = ExtFSHFS(VCB_ADDR, kFSMRename | kHFSMask, PB, 0, MY_FSID);
        int16 e_cget = get_cat_info(ROOT_ID, "ALPHACASE.TXT", ac2, ap2);
        report("macemu297-case-only-rename",
               e_cren == noErr && e_cget == noErr && ac2 == ac1,
               "cren=" + std::to_string(e_cren) + " cnid=(" + std::to_string(ac1) + "->" + std::to_string(ac2) + ")");

        // 4. CatMove preserves CNID & child parent_id, retires old path, and rejects self/descendant cycles.
        assert(mkdir((std::string(RootPath) + "/MoveSrc").c_str(), 0755) == 0);
        assert(mkdir((std::string(RootPath) + "/MoveSrc/Sub").c_str(), 0755) == 0);
        assert(mkdir((std::string(RootPath) + "/MoveDst").c_str(), 0755) == 0);
        make_file("MoveSrc/Sub/Leaf.txt", "leaf");
        uint32 ms_id = 0, ms_p = 0, md_id = 0, md_p = 0, leaf_id = 0, leaf_p = 0;
        assert(get_cat_info(ROOT_ID, "MoveSrc:Sub", ms_id, ms_p) == noErr);
        assert(get_cat_info(ROOT_ID, "MoveDst", md_id, md_p) == noErr);
        assert(get_cat_info(ms_id, "Leaf.txt", leaf_id, leaf_p) == noErr);
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "Sub");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, find_fsitem_by_id(ms_id)->parent_id);
        WriteMacInt32(PB + ioNewName, 0);
        WriteMacInt32(PB + ioNewDirID, md_id);
        int16 e_mov = ExtFSHFS(VCB_ADDR, kFSMCatMove, PB, 0, MY_FSID);
        uint32 am_id = 0, am_p = 0, al_id = 0, al_p = 0, om_id = 0, om_p = 0;
        int16 e_am = get_cat_info(ROOT_ID, "MoveDst:Sub", am_id, am_p);
        int16 e_al = get_cat_info(ROOT_ID, "MoveDst:Sub:Leaf.txt", al_id, al_p);
        int16 e_om = get_cat_info(ROOT_ID, "MoveSrc:Sub", om_id, om_p);
        // Self/descendant cycle: MoveDst into MoveDst:Sub -> badMovErr
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "MoveDst");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        WriteMacInt32(PB + ioNewName, 0);
        WriteMacInt32(PB + ioNewDirID, ms_id);
        int16 e_cyc = ExtFSHFS(VCB_ADDR, kFSMCatMove, PB, 0, MY_FSID);
        report("macemu297-catmove-preserves-cnid-and-cycle-guard",
               e_mov == noErr && e_am == noErr && e_al == noErr && e_om == fnfErr &&
               am_id == ms_id && am_p == md_id && al_id == leaf_id && al_p == ms_id &&
               e_cyc == badMovErr,
               "mov=" + std::to_string(e_mov) + " om=" + std::to_string(e_om) +
               " am_id=(" + std::to_string(ms_id) + "->" + std::to_string(am_id) + ")" +
               " al_p=" + std::to_string(al_p) + " cyc=" + std::to_string(e_cyc));

        // 5. Delete root & non-empty dir -> fBsyErr; delete empty dir -> noErr.
        assert(mkdir((std::string(RootPath) + "/BusyDir").c_str(), 0755) == 0);
        make_file("BusyDir/Inside.txt", "keep");
        assert(mkdir((std::string(RootPath) + "/EmptyDir").c_str(), 0755) == 0);
        std::memset(memory + PB, 0, 128);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        int16 e_del_root = ExtFSHFS(VCB_ADDR, kFSMDelete | kHFSMask, PB, 0, MY_FSID);
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "BusyDir");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        int16 e_del_busy = ExtFSHFS(VCB_ADDR, kFSMDelete | kHFSMask, PB, 0, MY_FSID);
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "EmptyDir");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        int16 e_del_empty = ExtFSHFS(VCB_ADDR, kFSMDelete | kHFSMask, PB, 0, MY_FSID);
        report("macemu297-delete-root-and-nonempty-fbsyerr",
               e_del_root == fBsyErr && e_del_busy == fBsyErr && e_del_empty == noErr,
               "root=" + std::to_string(e_del_root) + " busy=" + std::to_string(e_del_busy) +
               " empty=" + std::to_string(e_del_empty));

        // 6. Missing lookup must not allocate phantom CNIDs.
        const uint32 cnid_before = next_cnid;
        for (int k = 0; k < 5; ++k) {
            uint32 mc = 0, mp = 0;
            char miss[48];
            std::snprintf(miss, sizeof(miss), "Phantom_%d.txt", k);
            assert(get_cat_info(ROOT_ID, miss, mc, mp) == fnfErr);
        }
        const uint32 cnid_after = next_cnid;
        report("macemu297-missing-lookup-no-phantom-cnid",
               cnid_after == cnid_before,
               "before=" + std::to_string(cnid_before) + " after=" + std::to_string(cnid_after));

        // 7. Read-only FCB rejects PBWrite with wrPermErr.
        make_file("ReadOnlyTest.txt", "12345");
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "ReadOnlyTest.txt");
        WriteMacInt16(PB + ioTrap, uint16(kHFSMask | 0x001a));
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        WriteMacInt8(PB + ioPermssn, fsRdPerm);
        int16 e_rop = ExtFSHFS(VCB_ADDR, kFSMOpenDF, PB, 0, MY_FSID);
        int16 rref = int16(ReadMacInt16(PB + ioRefNum));
        std::memset(memory + PB, 0, 128);
        WriteMacInt16(PB + ioRefNum, uint16(rref));
        WriteMacInt32(PB + ioBuffer, 0x4000);
        WriteMacInt32(PB + ioReqCount, 3);
        int16 e_rwr = ExtFSHFS(VCB_ADDR, kFSMWrite, PB, 0, MY_FSID);
        std::memset(memory + PB, 0, 128);
        WriteMacInt16(PB + ioRefNum, uint16(rref));
        ExtFSHFS(VCB_ADDR, kFSMClose, PB, 0, MY_FSID);
        report("macemu297-readonly-fcb-write-wrpermerr",
               e_rop == noErr && e_rwr == wrPermErr,
               "open=" + std::to_string(e_rop) + " write=" + std::to_string(e_rwr));

        // 8. PBXGetVolInfo returns ioVTotalBytes/ioVFreeBytes properly.
        std::memset(memory + PB, 0, 192);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        int16 e_xvi = ExtFSHFS(VCB_ADDR, kFSMXGetVolInfo, PB, 0, MY_FSID);
        const uint32 total_lo = ReadMacInt32(PB + ioVTotalBytes + 4);
        report("macemu297-xgetvolinfo",
               e_xvi == noErr && total_lo != 0,
               "err=" + std::to_string(e_xvi) + " total_lo=" + std::to_string(total_lo));

        // 9. Cold case-differing lookup BEFORE directory enumeration must register canonical
        //    on-disk casing so later ioFDirIndex enumeration returns the SAME CNID (no duplicate).
        assert(mkdir((std::string(RootPath) + "/ColdCaseDir").c_str(), 0755) == 0);
        make_file("ColdCaseDir/CanonicalLeaf.txt", "canon");
        uint32 cold_c = 0, cold_p = 0;
        int16 e_cold = get_cat_info(ROOT_ID, "coldcasedir:canonicalleaf.txt", cold_c, cold_p);
        uint32 dir_c = 0, dir_p = 0;
        assert(get_cat_info(ROOT_ID, "ColdCaseDir", dir_c, dir_p) == noErr);
        std::memset(memory + PB, 0, 128);
        std::memset(memory + NAME, 0, 64);
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, dir_c);
        WriteMacInt16(PB + ioFDirIndex, 1);
        int16 e_enum = ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID);
        const uint32 enum_c = ReadMacInt32(PB + ioDirID);
        const std::string enum_name = get_pname(NAME);
        report("macemu297-cold-case-lookup-before-enum-no-dup-cnid",
               e_cold == noErr && e_enum == noErr && cold_c == enum_c && enum_name == "CanonicalLeaf.txt",
               "cold=" + std::to_string(cold_c) + " enum=" + std::to_string(enum_c) + " name=" + enum_name);

        std::printf("SUMMARY failures=%d\n", failures);
        return failures ? 1 : 0;
    }

    if (argc >= 3 && std::string(argv[2]) == "--live-cnids") {
        // Live shared-folder CNID-preservation invariant test (NewSheep#3735 req).
        auto get_cat_info = [&](uint32 dir_id, const char *name, uint32 &out_cnid, uint32 &out_parid) -> int16 {
            std::memset(memory + PB, 0, 128);
            put_pname(NAME, name);
            WriteMacInt32(PB + ioNamePtr, NAME);
            WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
            WriteMacInt32(PB + ioDirID, dir_id);
            int16 e = ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID);
            out_cnid = ReadMacInt32(PB + ioDirID);
            out_parid = ReadMacInt32(PB + ioFlParID);
            return e;
        };

        assert(mkdir((std::string(RootPath) + "/SurvivingRoot").c_str(), 0755) == 0);
        assert(mkdir((std::string(RootPath) + "/SurvivingRoot/Sub").c_str(), 0755) == 0);
        make_file("SurvivingRoot/Sub/Keep.txt", "keep");

        uint32 a_root_id = 0, a_sub_id = 0, a_file_id = 0, tmp_par = 0;
        assert(get_cat_info(ROOT_ID, "SurvivingRoot", a_root_id, tmp_par) == noErr);
        assert(get_cat_info(a_root_id, "Sub", a_sub_id, tmp_par) == noErr);
        assert(get_cat_info(a_sub_id, "Keep.txt", a_file_id, tmp_par) == noErr);

        // Simulate adding a second live shared-folder root while Finder holds RootA CNIDs.
        assert(mkdir((std::string(RootPath) + "/LiveAddedRoot").c_str(), 0755) == 0);
        make_file("LiveAddedRoot/Added.txt", "added");
        uint32 b_root_id = 0, b_file_id = 0;
        assert(get_cat_info(ROOT_ID, "LiveAddedRoot", b_root_id, tmp_par) == noErr);
        assert(get_cat_info(b_root_id, "Added.txt", b_file_id, tmp_par) == noErr);

        const bool add_distinct = (b_root_id > a_file_id) && (b_file_id > b_root_id) &&
            find_fsitem_by_id(a_root_id) && find_fsitem_by_id(a_sub_id) && find_fsitem_by_id(a_file_id);

        // Simulate live removal of LiveAddedRoot: retire only RootB's subtree.
        FSItem *b_root_item = find_fsitem_by_id(b_root_id);
        assert(b_root_item != NULL);
        const uint32 next_before_remove = next_cnid;
        retire_fsitem(b_root_item);

        const bool b_retired = (find_fsitem_by_id(b_root_id) == NULL) && (find_fsitem_by_id(b_file_id) == NULL);
        uint32 chk_a_root = 0, chk_a_sub = 0, chk_a_file = 0, chk_par = 0;
        const bool a_intact =
            (get_cat_info(ROOT_ID, "SurvivingRoot", chk_a_root, chk_par) == noErr && chk_a_root == a_root_id) &&
            (get_cat_info(ROOT_ID, "SurvivingRoot:Sub", chk_a_sub, chk_par) == noErr && chk_a_sub == a_sub_id && chk_par == a_root_id) &&
            (get_cat_info(ROOT_ID, "SurvivingRoot:Sub:Keep.txt", chk_a_file, chk_par) == noErr && chk_a_file == a_file_id && chk_par == a_sub_id);

        // Subsequent file creation must allocate monotonically and never reuse retired CNIDs.
        make_file("SurvivingRoot/PostRemoval.txt", "post");
        uint32 post_id = 0;
        assert(get_cat_info(a_root_id, "PostRemoval.txt", post_id, chk_par) == noErr);
        const bool monotonic_no_reuse = (post_id >= next_before_remove) && (post_id != b_root_id) && (post_id != b_file_id);

        // Snapshot save/load round-trip preserves surviving CNIDs, parent links, and next_cnid.
        const uint32 saved_next = next_cnid;
        size_t need = 0;
        assert(!ss_extfs_save_cnids(nullptr, 0, &need) && need > 20);
        std::vector<uint8> snap(need);
        assert(ss_extfs_save_cnids(snap.data(), snap.size(), &need));
        assert(ss_extfs_load_cnids(snap.data(), need));
        FSItem *r_file = find_fsitem_by_id(a_file_id);
        FSItem *r_sub = find_fsitem_by_id(a_sub_id);
        FSItem *r_post = find_fsitem_by_id(post_id);
        const bool snap_ok = (next_cnid == saved_next) &&
            r_sub && r_sub->parent_id == a_root_id &&
            r_file && r_file->parent_id == a_sub_id && r_file->parent == r_sub &&
            r_post && r_post->parent_id == a_root_id &&
            find_fsitem_by_id(b_root_id) == NULL && find_fsitem_by_id(b_file_id) == NULL;

        RootPath[0] = 0;
        ready = true;
        assert(ss_extfs_load_cnids(snap.data(), need));
        assert(!ready && !g_extfs_volume_mounted);

        report("live-root-add-remove-preserves-cnids",
               add_distinct && b_retired && a_intact && monotonic_no_reuse && snap_ok,
               "add=" + std::to_string(add_distinct) + " ret=" + std::to_string(b_retired) +
               " intact=" + std::to_string(a_intact) + " mono=" + std::to_string(monotonic_no_reuse) +
               " snap=" + std::to_string(snap_ok));

        std::printf("SUMMARY failures=%d\n", failures);
        return failures ? 1 : 0;
    }

    if (argc >= 3 && std::string(argv[2]) == "--multiroot") {
        const std::string base(RootPath);
        const std::string primary = base + "/primary";
        const std::string extra_rw = base + "/extra_rw";
        const std::string extra_ro = base + "/extra_ro";
        const std::string same_name_dir = base + "/colliding_src";
        const std::string primary_sub = primary + "/Shared";
        assert(mkdir(primary.c_str(), 0755) == 0);
        assert(mkdir(primary_sub.c_str(), 0755) == 0);
        assert(mkdir(extra_rw.c_str(), 0755) == 0);
        assert(mkdir(extra_ro.c_str(), 0755) == 0);
        assert(mkdir(same_name_dir.c_str(), 0755) == 0);

        auto touch_path = [](const std::string &p, const char *body) {
            FILE *f = std::fopen(p.c_str(), "wb");
            assert(f != nullptr);
            std::fwrite(body, 1, std::strlen(body), f);
            std::fclose(f);
        };
        touch_path(primary_sub + "/PrimaryOnly.txt", "primary-child");
        touch_path(extra_rw + "/RWFile.txt", "rw-data");
        touch_path(extra_ro + "/ROFile.txt", "ro-data");
        touch_path(same_name_dir + "/MountedSameName.txt", "same-name");

        auto reset_env = [&](const char *root_dir) {
            for (FSItem *cur = first_fs_item; cur;) {
                FSItem *nxt = cur->next;
                delete[] cur->name;
                delete[] cur->mount_root_path;
                delete cur;
                cur = nxt;
            }
            first_fs_item = last_fs_item = nullptr;
            extfs_handle_table_reset();
            g_mount_roots.clear();
            g_mount_open_handles.clear();
            g_open_fcb_mount.clear();
            g_virtual_root_mode = (root_dir[0] == 0);
            g_extfs_root_virtual_mtime = 0;
            root_stat = {};
            next_cnid = 16;
            ready = true;
            g_extfs_volume_mounted = (root_dir[0] != 0);
            std::memset(fcb_used, 0, sizeof(fcb_used));
            RootPath[0] = 0;
            if (root_dir[0] != 0) {
                init_catalog(root_dir);
            } else {
                fs_data = 0x10000;
                extfs_delete_mount.epoch = 1;
                extfs_delete_mount.vcb = VCB_ADDR;
                extfs_delete_mount.vref = VOL_VREF;
                extfs_delete_mount.drive = drive_number;
                std::memset(memory + VCB_ADDR, 0, SIZEOF_VCB);
                WriteMacInt16(VCB_ADDR + vcbSigWord, 0x4244);
                WriteMacInt16(VCB_ADDR + vcbDrvNum, uint16(drive_number));
                WriteMacInt16(VCB_ADDR + vcbFSID, uint16(MY_FSID));
                WriteMacInt16(VCB_ADDR + vcbVRefNum, uint16(VOL_VREF));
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
            }
        };

        auto get_cat = [&](uint32 dir_id, const char *name, uint32 &out_cnid, uint32 &out_par) -> int16 {
            std::memset(memory + PB, 0, 128);
            put_pname(NAME, name);
            WriteMacInt32(PB + ioNamePtr, NAME);
            WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
            WriteMacInt32(PB + ioDirID, dir_id);
            int16 e = ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID);
            out_cnid = ReadMacInt32(PB + ioDirID);
            out_par = ReadMacInt32(PB + ioFlParID);
            return e;
        };

        // 1. Mixed primary + RW + RO + colliding-name live mount.
        reset_env(primary.c_str());
        char errbuf[256] = {};
        ExtFSMountRootInfo info_rw = {}, info_ro = {}, info_col = {};
        assert(ss_extfs_add_root(extra_rw.c_str(), "WorkRW", false, &info_rw, errbuf, sizeof(errbuf)));
        assert(ss_extfs_add_root(extra_ro.c_str(), "ReadOnlyVault", true, &info_ro, errbuf, sizeof(errbuf)));
        // Duplicate / primary collision refusal
        assert(!ss_extfs_add_root(primary.c_str(), "DupPrimary", false, nullptr, errbuf, sizeof(errbuf)));
        assert(!ss_extfs_add_root(extra_rw.c_str(), "DupExtra", false, nullptr, errbuf, sizeof(errbuf)));
        // Adding a mount named "Shared" while primary already has subfolder "Shared" must preserve primary's plain name and deduplicate the mount root.
        assert(ss_extfs_add_root(same_name_dir.c_str(), "Shared", false, &info_col, errbuf, sizeof(errbuf)));
        const bool disambig_ok = (std::string(info_col.name) != "Shared") && (std::strncmp(info_col.name, "Shared#", 7) == 0);
        uint32 prim_sub_cnid = 0, tmp_par = 0;
        assert(get_cat(ROOT_ID, "Shared", prim_sub_cnid, tmp_par) == noErr);
        uint32 col_child_cnid = 0;
        assert(get_cat(info_col.cnid, "MountedSameName.txt", col_child_cnid, tmp_par) == noErr && tmp_par == info_col.cnid);

        // Enumerate ROOT_ID: must contain primary "Shared" + WorkRW + ReadOnlyVault + Shared#...
        std::vector<std::string> root_names;
        for (int16 idx = 1; ; ++idx) {
            std::memset(memory + PB, 0, 128);
            std::memset(memory + NAME, 0, 128);
            WriteMacInt32(PB + ioNamePtr, NAME);
            WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
            WriteMacInt32(PB + ioDirID, ROOT_ID);
            WriteMacInt16(PB + ioFDirIndex, idx);
            int16 ee = ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID);
            if (ee == fnfErr) break;
            assert(ee == noErr);
            root_names.push_back(get_pname(NAME));
        }
        const bool enum_ok =
            std::find(root_names.begin(), root_names.end(), "Shared") != root_names.end() &&
            std::find(root_names.begin(), root_names.end(), "WorkRW") != root_names.end() &&
            std::find(root_names.begin(), root_names.end(), "ReadOnlyVault") != root_names.end() &&
            std::find(root_names.begin(), root_names.end(), std::string(info_col.name)) != root_names.end();
        report("multiroot-enum-and-name-collision", disambig_ok && enum_ok && prim_sub_cnid != info_col.cnid,
               std::string(info_col.name));

        // 2. Read-only enforcement & open-handle refusal on remove_root
        uint32 rw_file_cnid = 0, ro_file_cnid = 0;
        assert(get_cat(info_rw.cnid, "RWFile.txt", rw_file_cnid, tmp_par) == noErr);
        assert(get_cat(info_ro.cnid, "ROFile.txt", ro_file_cnid, tmp_par) == noErr);

        // Create inside RO mount -> wPrErr / vLckdErr
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "Denied.txt");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, info_ro.cnid);
        int16 e_ro_create = ExtFSHFS(VCB_ADDR, kFSMCreate | kHFSMask, PB, 0, MY_FSID);
        // Open RO file for write -> permErr/wPrErr; read-only -> succeeds and increments open_handles
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "ROFile.txt");
        WriteMacInt16(PB + ioTrap, uint16(kHFSMask | 0x001a));
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, info_ro.cnid);
        WriteMacInt8(PB + ioPermssn, fsWrPerm);
        int16 e_ro_openw = ExtFSHFS(VCB_ADDR, kFSMOpenDF | kHFSMask, PB, 0, MY_FSID);
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "ROFile.txt");
        WriteMacInt16(PB + ioTrap, uint16(kHFSMask | 0x001a));
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, info_ro.cnid);
        WriteMacInt8(PB + ioPermssn, fsRdPerm);
        int16 e_ro_openr = ExtFSHFS(VCB_ADDR, kFSMOpenDF | kHFSMask, PB, 0, MY_FSID);
        assert(e_ro_openr == noErr);
        int16 ro_ref = int16(ReadMacInt16(PB + ioRefNum));

        // Attempting remove_root while open handle exists must fail.
        const bool busy_refused = !ss_extfs_remove_root(extra_ro.c_str(), nullptr, errbuf, sizeof(errbuf));
        std::memset(memory + PB, 0, 128);
        WriteMacInt16(PB + ioRefNum, uint16(ro_ref));
        assert(ExtFSHFS(VCB_ADDR, kFSMClose, PB, 0, MY_FSID) == noErr);

        // Delete / Rename / Cross-mount CatMove protections on mount roots.
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "WorkRW");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        int16 e_del_root = ExtFSHFS(VCB_ADDR, kFSMDelete | kHFSMask, PB, 0, MY_FSID);

        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "WorkRW");
        put_pname(NAME + 64, "RenamedRoot");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt32(PB + ioMisc, NAME + 64);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        int16 e_ren_root = ExtFSHFS(VCB_ADDR, kFSMRename | kHFSMask, PB, 0, MY_FSID);

        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "RWFile.txt");
        put_pname(NAME + 64, "Shared");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt32(PB + ioNewName, NAME + 64);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, info_rw.cnid);
        int16 e_cross_move = ExtFSHFS(VCB_ADDR, kFSMCatMove | kHFSMask, PB, 0, MY_FSID);

        report("multiroot-ro-and-mount-root-protections",
               e_ro_create == wPrErr && e_ro_openw == permErr && e_ro_openr == noErr &&
               busy_refused && e_del_root == fBsyErr && e_ren_root == wPrErr && e_cross_move == badMovErr,
               "create=" + std::to_string(e_ro_create) + " openw=" + std::to_string(e_ro_openw) +
               " del=" + std::to_string(e_del_root) + " ren=" + std::to_string(e_ren_root) +
               " mov=" + std::to_string(e_cross_move));

        // 3. Remove WorkRW -> ReadOnlyVault & RW CNIDs do not collide; surviving root CNID intact; v2 snapshot round-trip
        uint32 removed_cnid = 0;
        assert(ss_extfs_remove_root(extra_rw.c_str(), &removed_cnid, errbuf, sizeof(errbuf)));
        assert(removed_cnid == info_rw.cnid);
        assert(find_fsitem_by_id(info_rw.cnid) == NULL);
        assert(find_fsitem_by_id(rw_file_cnid) == NULL);
        uint32 chk_ro_cnid = 0;
        assert(get_cat(ROOT_ID, "ReadOnlyVault", chk_ro_cnid, tmp_par) == noErr && chk_ro_cnid == info_ro.cnid);

        size_t snap_sz = 0;
        assert(!ss_extfs_save_cnids(nullptr, 0, &snap_sz) && snap_sz > 24);
        std::vector<uint8> v2_snap(snap_sz);
        assert(ss_extfs_save_cnids(v2_snap.data(), v2_snap.size(), &snap_sz));
        size_t chk_pos = 0;
        uint32 chk_ver = 0;
        assert(extfs_get_u32(v2_snap.data(), v2_snap.size(), &chk_pos, &chk_ver) && chk_ver == 2u);
        assert(ss_extfs_load_cnids(v2_snap.data(), snap_sz));
        FSItem *restored_ro = find_fsitem_by_id(info_ro.cnid);
        const bool v2_ok = restored_ro && restored_ro->mount_read_only &&
            restored_ro->mount_root_path && std::string(restored_ro->mount_root_path) == std::string(info_ro.path) &&
            g_mount_roots.size() == 2;
        report("multiroot-remove-and-v2-snapshot", v2_ok, "roots=" + std::to_string(g_mount_roots.size()));

        // Regression tests for Blocking #2 (open file deleted externally then closed),
        // Blocking #4 (reserved/duplicate CNID snapshot refused atomically without wiping catalog),
        // and Nit #6 (create/dir_create colliding with mount root returns dupFNErr without retiring).
        std::vector<uint8> reserved_snap = v2_snap;
        assert(reserved_snap.size() >= 28);
        // Set first record id_v (offset 24..27 in v2 header) to 0 (<= ROOT_ID) regardless of endianness.
        reserved_snap[24] = 0; reserved_snap[25] = 0; reserved_snap[26] = 0; reserved_snap[27] = 0;
        const bool reserved_refused = !ss_extfs_load_cnids(reserved_snap.data(), reserved_snap.size());
        const bool live_intact_after_bad_load = (find_fsitem_by_id(info_ro.cnid) != NULL) && (g_mount_roots.size() == 2);

        std::vector<uint8> trunc_snap = v2_snap;
        trunc_snap.pop_back();
        const bool trunc_refused = !ss_extfs_load_cnids(trunc_snap.data(), trunc_snap.size());
        const bool live_intact_after_trunc = (find_fsitem_by_id(info_ro.cnid) != NULL) && (g_mount_roots.size() == 2);

        // Nit #6: fs_create / fs_dir_create on existing mount root name must return dupFNErr and leave mount alive.
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "ReadOnlyVault");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        int16 e_dup_create = ExtFSHFS(VCB_ADDR, kFSMCreate | kHFSMask, PB, 0, MY_FSID);
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "ReadOnlyVault");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        int16 e_dup_mkdir = ExtFSHFS(VCB_ADDR, kFSMDirCreate | kHFSMask, PB, 0, MY_FSID);

        // Blocking #2: open file under a secondary mount, unlink behind ExtFS + GetCatInfo (retires FSItem),
        // then fs_close must still decrement g_mount_open_handles so ss_extfs_remove_root succeeds.
        const std::string ephem_dir = base + "/ephem_rw";
        assert(mkdir(ephem_dir.c_str(), 0755) == 0);
        const std::string ephem_file = ephem_dir + "/Ephemeral.txt";
        touch_path(ephem_file, "ephem");
        ExtFSMountRootInfo info_ephem = {};
        assert(ss_extfs_add_root(ephem_dir.c_str(), "EphemRW", false, &info_ephem, errbuf, sizeof(errbuf)));
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "Ephemeral.txt");
        WriteMacInt16(PB + ioTrap, uint16(kHFSMask | 0x001a));
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, info_ephem.cnid);
        WriteMacInt8(PB + ioPermssn, fsRdPerm);
        assert(ExtFSHFS(VCB_ADDR, kFSMOpenDF | kHFSMask, PB, 0, MY_FSID) == noErr);
        int16 ephem_ref = int16(ReadMacInt16(PB + ioRefNum));
        assert(unlink(ephem_file.c_str()) == 0);
        uint32 tmp_e_cnid = 0;
        assert(get_cat(info_ephem.cnid, "Ephemeral.txt", tmp_e_cnid, tmp_par) == fnfErr); // retires FSItem while FCB open
        assert(!ss_extfs_remove_root(ephem_dir.c_str(), nullptr, errbuf, sizeof(errbuf))); // still open!
        std::memset(memory + PB, 0, 128);
        WriteMacInt16(PB + ioRefNum, uint16(ephem_ref));
        assert(ExtFSHFS(VCB_ADDR, kFSMClose, PB, 0, MY_FSID) == noErr);
        const bool remove_after_retired_close = ss_extfs_remove_root(ephem_dir.c_str(), nullptr, errbuf, sizeof(errbuf));
        report("multiroot-redteam-regressions",
               reserved_refused && live_intact_after_bad_load &&
               trunc_refused && live_intact_after_trunc &&
               e_dup_create == dupFNErr && e_dup_mkdir == dupFNErr &&
               remove_after_retired_close && find_fsitem_by_id(info_ro.cnid) != NULL,
               "res=" + std::to_string(reserved_refused) + " intact=" + std::to_string(live_intact_after_bad_load) +
               " dupc=" + std::to_string(e_dup_create) + " rem=" + std::to_string(remove_after_retired_close));

        // 4. Virtual Container Mode (RootPath == ""): empty -> 1st mount -> indexable, write on virtual root denied
        reset_env("");
        assert(!ss_extfs_has_roots());
        std::memset(memory + PB, 0, 128);
        std::memset(memory + NAME, 0, 128);
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        WriteMacInt16(PB + ioFDirIndex, 1);
        const int16 e_vempty = ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID);

        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "DeniedOnVirtualRoot.txt");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        const int16 e_vcreate = ExtFSHFS(VCB_ADDR, kFSMCreate | kHFSMask, PB, 0, MY_FSID);

        assert(ss_extfs_add_root(extra_rw.c_str(), "VirtualChild", false, &info_rw, errbuf, sizeof(errbuf)));
        assert(ss_extfs_has_roots() && ss_extfs_is_virtual_root());
        std::memset(memory + PB, 0, 128);
        std::memset(memory + NAME, 0, 128);
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        WriteMacInt16(PB + ioFDirIndex, 1);
        const int16 e_vpop = ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID);
        const std::string vname = get_pname(NAME);
        report("virtual-container-root-mode",
               e_vempty == fnfErr && e_vcreate == wPrErr && e_vpop == noErr && vname == "VirtualChild",
               "vempty=" + std::to_string(e_vempty) + " vcreate=" + std::to_string(e_vcreate) + " name=" + vname);

        std::printf("SUMMARY failures=%d\n", failures);
        return failures ? 1 : 0;
    }

    if (argc >= 3 && std::string(argv[2]) == "--apfs-create-rename") {
        auto get_cat_info = [&](uint32 dir_id, const char *name, uint32 &out_cnid, uint32 &out_parid) -> int16 {
            std::memset(memory + PB, 0, 128);
            put_pname(NAME, name);
            WriteMacInt32(PB + ioNamePtr, NAME);
            WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
            WriteMacInt32(PB + ioDirID, dir_id);
            int16 e = ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID);
            out_cnid = ReadMacInt32(PB + ioDirID);
            out_parid = ReadMacInt32(PB + ioFlParID);
            return e;
        };

        // (g1) fs_create on existing file returns dupFNErr without clobbering or retiring CNID.
        make_file("excl_existing.txt", "keep");
        uint32 ex_cnid = 0, ex_par = 0;
        assert(get_cat_info(ROOT_ID, "excl_existing.txt", ex_cnid, ex_par) == noErr);
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "excl_existing.txt");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        int16 e_dup = ExtFSHFS(VCB_ADDR, kFSMCreate | kHFSMask, PB, 0, MY_FSID);
        FILE *fchk = std::fopen((std::string(RootPath) + "/excl_existing.txt").c_str(), "rb");
        char buf[16] = {};
        size_t nread = fchk ? std::fread(buf, 1, sizeof(buf) - 1, fchk) : 0;
        if (fchk) std::fclose(fchk);
        report("create-excl-existing-file-dupfnerr",
               e_dup == dupFNErr && nread == 4 && std::strcmp(buf, "keep") == 0 &&
               find_fsitem_by_id(ex_cnid) != NULL,
               "err=" + std::to_string(e_dup));

        // (g2) fs_create with O_CREAT|O_EXCL refuses dangling symlinks instead of creating target.
        const std::string broken_create_target = std::string(RootPath) + "/broken_create_target";
        const std::string broken_create_link = std::string(RootPath) + "/broken_create_link.txt";
        assert(symlink("broken_create_target", broken_create_link.c_str()) == 0);
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "broken_create_link.txt");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        int16 e_link = ExtFSHFS(VCB_ADDR, kFSMCreate | kHFSMask, PB, 0, MY_FSID);
        const bool target_absent = (access(broken_create_target.c_str(), F_OK) != 0);
        report("create-excl-broken-symlink-dupfnerr",
               e_link == dupFNErr && target_absent,
               "err=" + std::to_string(e_link) + " target_absent=" + std::to_string(target_absent));

        // (h1) Case-only rename (foo.txt -> FOO.TXT) succeeds on case-insensitive APFS
        //      and preserves CNID and contents without spurious dupFNErr.
        make_file("foo.txt", "case-data");
        uint32 foo_cnid = 0, foo_par = 0;
        assert(get_cat_info(ROOT_ID, "foo.txt", foo_cnid, foo_par) == noErr);
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "foo.txt");
        put_pname(NAME + 128, "FOO.TXT");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        WriteMacInt32(PB + ioMisc, NAME + 128);
        int16 e_case = ExtFSHFS(VCB_ADDR, kFSMRename | kHFSMask, PB, 0, MY_FSID);
        uint32 after_cnid = 0, after_par = 0;
        int16 e_get_upper = get_cat_info(ROOT_ID, "FOO.TXT", after_cnid, after_par);
        bool saw_upper_entry = false;
        if (DIR *d = opendir(RootPath)) {
            while (struct dirent *de = readdir(d)) {
                if (std::strcmp(de->d_name, "FOO.TXT") == 0)
                    saw_upper_entry = true;
            }
            closedir(d);
        }
        report("rename-case-only-apfs-no-dupfnerr",
               e_case == noErr && e_get_upper == noErr && after_cnid == foo_cnid && saw_upper_entry,
               "err=" + std::to_string(e_case) + " saw_upper=" + std::to_string(saw_upper_entry));

        // (h2) Rename onto a distinct existing file returns dupFNErr.
        make_file("bar.txt", "bar");
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "FOO.TXT");
        put_pname(NAME + 128, "bar.txt");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        WriteMacInt32(PB + ioMisc, NAME + 128);
        int16 e_distinct = ExtFSHFS(VCB_ADDR, kFSMRename | kHFSMask, PB, 0, MY_FSID);
        report("rename-distinct-file-dupfnerr",
               e_distinct == dupFNErr,
               "err=" + std::to_string(e_distinct));

        // (h3) Rename onto a broken symlink must return dupFNErr (lstat detects link entry).
        const std::string broken_ren_link = std::string(RootPath) + "/broken_ren_link.txt";
        assert(symlink("broken_ren_target", broken_ren_link.c_str()) == 0);
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "FOO.TXT");
        put_pname(NAME + 128, "broken_ren_link.txt");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        WriteMacInt32(PB + ioMisc, NAME + 128);
        int16 e_ren_link = ExtFSHFS(VCB_ADDR, kFSMRename | kHFSMask, PB, 0, MY_FSID);
        struct stat lst{};
        const bool link_still_symlink = (lstat(broken_ren_link.c_str(), &lst) == 0 && S_ISLNK(lst.st_mode));
        report("rename-onto-broken-symlink-dupfnerr",
               e_ren_link == dupFNErr && link_still_symlink,
               "err=" + std::to_string(e_ren_link) + " still_link=" + std::to_string(link_still_symlink));

        // (h4) Rename between two distinct symlinks sharing a target must return dupFNErr (lstat vs stat).
        make_file("shared_target.txt", "shared");
        assert(symlink("shared_target.txt", (std::string(RootPath) + "/sym_a.txt").c_str()) == 0);
        assert(symlink("shared_target.txt", (std::string(RootPath) + "/sym_b.txt").c_str()) == 0);
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "sym_a.txt");
        put_pname(NAME + 128, "sym_b.txt");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        WriteMacInt32(PB + ioMisc, NAME + 128);
        int16 e_sym_dup = ExtFSHFS(VCB_ADDR, kFSMRename | kHFSMask, PB, 0, MY_FSID);
        report("rename-distinct-symlinks-same-target-dupfnerr",
               e_sym_dup == dupFNErr,
               "err=" + std::to_string(e_sym_dup));

        std::printf("SUMMARY failures=%d\n", failures);
        return failures ? 1 : 0;
    }

    // Create directory and file on host.
    std::string sub_path = std::string(RootPath) + "/sub";
    assert(mkdir(sub_path.c_str(), 0755) == 0);
    make_file("sub/doc.txt", "abc");

    // Resolve subdir CNID via kFSMGetCatInfo.
    std::memset(memory + PB, 0, 128);
    put_pname(NAME, ":sub");
    WriteMacInt32(PB + ioNamePtr, NAME);
    WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
    WriteMacInt32(PB + ioDirID, ROOT_ID);
    int16 err = ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID);
    assert(err == noErr);
    const uint32 sub_id = ReadMacInt32(PB + ioDirID);
    assert(sub_id >= 16);

    // 1. kFSMOpenDF: Mac OS 9 FSM strips kHFSMask from selectCode while ioTrap carries kHFSMask.
    std::memset(memory + PB, 0, 128);
    put_pname(NAME, "doc.txt");
    WriteMacInt16(PB + ioTrap, uint16(kHFSMask | 0x001a));
    WriteMacInt32(PB + ioNamePtr, NAME);
    WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
    WriteMacInt32(PB + ioDirID, sub_id);
    WriteMacInt8(PB + ioPermssn, fsRdPerm);
    err = ExtFSHFS(VCB_ADDR, kFSMOpenDF, PB, 0, MY_FSID);
    const int16 open_ref = int16(ReadMacInt16(PB + ioRefNum));
    report("opendf-selectcode-no-hfsmask-iotrap-hfs", err == noErr && open_ref > 0,
           "err=" + std::to_string(err) + " ref=" + std::to_string(open_ref));
    if (err == noErr) {
        std::memset(memory + PB, 0, 128);
        WriteMacInt16(PB + ioRefNum, uint16(open_ref));
        assert(ExtFSHFS(VCB_ADDR, kFSMClose, PB, 0, MY_FSID) == noErr);
    }

    // 2. kFSMMakeFSSpec: existing file, existing dir, non-existent file (fnfErr + spec filled), missing parent (dirNFErr).
    std::memset(memory + PB, 0, 128);
    std::memset(memory + SPEC, 0xAA, SPEC_SIZE);
    put_pname(NAME, "doc.txt");
    WriteMacInt32(PB + ioNamePtr, NAME);
    WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
    WriteMacInt32(PB + ioDirID, sub_id);
    WriteMacInt32(PB + ioMisc, SPEC);
    err = ExtFSHFS(VCB_ADDR, kFSMMakeFSSpec, PB, 0, MY_FSID);
    report("makefsspec-existing-file",
           err == noErr && int16(ReadMacInt16(SPEC + SPEC_VREF)) == VOL_VREF &&
           ReadMacInt32(SPEC + SPEC_PARID) == sub_id && get_pname(SPEC + SPEC_NAME) == "doc.txt",
           "err=" + std::to_string(err));

    std::memset(memory + PB, 0, 128);
    std::memset(memory + SPEC, 0xAA, SPEC_SIZE);
    put_pname(NAME, "newfile.txt");
    WriteMacInt32(PB + ioNamePtr, NAME);
    WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
    WriteMacInt32(PB + ioDirID, sub_id);
    WriteMacInt32(PB + ioMisc, SPEC);
    const uint32 cnid_before_miss = next_cnid;
    err = ExtFSHFS(VCB_ADDR, kFSMMakeFSSpec, PB, 0, MY_FSID);
    report("makefsspec-missing-file-returns-fnferr-and-spec",
           err == fnfErr && int16(ReadMacInt16(SPEC + SPEC_VREF)) == VOL_VREF &&
           ReadMacInt32(SPEC + SPEC_PARID) == sub_id && get_pname(SPEC + SPEC_NAME) == "newfile.txt" &&
           find_fsitem_by_id(cnid_before_miss) == NULL,
           "err=" + std::to_string(err));

    std::memset(memory + PB, 0, 128);
    std::memset(memory + SPEC, 0xAA, SPEC_SIZE);
    put_pname(NAME, ":nosuchdir:newfile.txt");
    WriteMacInt32(PB + ioNamePtr, NAME);
    WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
    WriteMacInt32(PB + ioDirID, ROOT_ID);
    WriteMacInt32(PB + ioMisc, SPEC);
    const uint32 cnid_before_dirnf = next_cnid;
    err = ExtFSHFS(VCB_ADDR, kFSMMakeFSSpec, PB, 0, MY_FSID);
    report("makefsspec-missing-parent-returns-dirnferr",
           err == dirNFErr && find_fsitem_by_id(cnid_before_dirnf) == NULL &&
           find_fsitem_by_id(cnid_before_dirnf + 1) == NULL,
           "err=" + std::to_string(err));

    // 3. fs_get_vol_info sets ioVSigWord = 0x4244 and ioVRefNum = vcb->vcbVRefNum.
    std::memset(memory + PB, 0, 128);
    WriteMacInt16(PB + ioVRefNum, 0);
    WriteMacInt16(PB + ioVSigWord, 0);
    err = ExtFSHFS(VCB_ADDR, kFSMGetVolInfo | kHFSMask, PB, 0, MY_FSID);
    report("getvolinfo-sigword-and-vref",
           err == noErr && ReadMacInt16(PB + ioVSigWord) == 0x4244 &&
           int16(ReadMacInt16(PB + ioVRefNum)) == VOL_VREF,
           "err=" + std::to_string(err) + " sig=" + std::to_string(ReadMacInt16(PB + ioVSigWord)) +
           " vref=" + std::to_string(int16(ReadMacInt16(PB + ioVRefNum))));

    // 4. errno2oserr: errno == 0 must not return noErr; ENOTDIR/ENAMETOOLONG/EINVAL/ENFILE mapped.
    errno = 0; const int16 e0 = errno2oserr();
    errno = ENOTDIR; const int16 e_notdir = errno2oserr();
    errno = ENAMETOOLONG; const int16 e_nametoolong = errno2oserr();
    errno = EINVAL; const int16 e_inval = errno2oserr();
    errno = ENFILE; const int16 e_nfile = errno2oserr();
    report("errno2oserr-mappings",
           e0 == ioErr && e_notdir == dirNFErr && e_nametoolong == bdNamErr &&
           e_inval == paramErr && e_nfile == tmfoErr,
           "e0=" + std::to_string(e0) + " notdir=" + std::to_string(e_notdir));

    // 5. retire_fsitem on delete and missing stat.
    make_file("sub/todelete.txt", "bye");
    std::memset(memory + PB, 0, 128);
    put_pname(NAME, "todelete.txt");
    WriteMacInt32(PB + ioNamePtr, NAME);
    WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
    WriteMacInt32(PB + ioDirID, sub_id);
    assert(ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID) == noErr);
    const uint32 del_id = ReadMacInt32(PB + ioDirID);
    assert(find_fsitem_by_id(del_id) != NULL);

    std::memset(memory + PB, 0, 128);
    put_pname(NAME, "todelete.txt");
    WriteMacInt32(PB + ioNamePtr, NAME);
    WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
    WriteMacInt32(PB + ioDirID, sub_id);
    err = ExtFSHFS(VCB_ADDR, kFSMDelete | kHFSMask, PB, 0, MY_FSID);
    report("delete-retires-fsitem", err == noErr && find_fsitem_by_id(del_id) == NULL,
           "err=" + std::to_string(err) + " still_present=" + std::to_string(find_fsitem_by_id(del_id) != NULL));

    // Unlink file on host behind ExtFS's back; GetCatInfo must retire the stale FSItem.
    make_file("sub/vanished.txt", "poof");
    std::memset(memory + PB, 0, 128);
    put_pname(NAME, "vanished.txt");
    WriteMacInt32(PB + ioNamePtr, NAME);
    WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
    WriteMacInt32(PB + ioDirID, sub_id);
    assert(ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID) == noErr);
    const uint32 van_id = ReadMacInt32(PB + ioDirID);
    assert(unlink((sub_path + "/vanished.txt").c_str()) == 0);
    std::memset(memory + PB, 0, 128);
    put_pname(NAME, "vanished.txt");
    WriteMacInt32(PB + ioNamePtr, NAME);
    WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
    WriteMacInt32(PB + ioDirID, sub_id);
    err = ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID);
    report("missing-stat-retires-fsitem", err == fnfErr && find_fsitem_by_id(van_id) == NULL,
           "err=" + std::to_string(err) + " still_present=" + std::to_string(find_fsitem_by_id(van_id) != NULL));

    // A cached folder and its descendants must survive transient leaf errors.
    {
        FSItem *doc = find_fsitem_guest("doc.txt", find_fsitem_by_id(sub_id), false);
        assert(doc);
        const uint32 doc_id = doc->id;
        make_file("source", "unchanged");
        for (int fault : {EMFILE, ENOENT, EACCES, EIO}) {
            parent_error = (fault == EMFILE || fault == ENOENT) ? fault : 0;
            leaf_error = parent_error ? 0 : fault;
            std::memset(memory + PB, 0, 128);
            put_pname(NAME, "source");
            put_pname(NAME + 128, "sub");
            WriteMacInt32(PB + ioNamePtr, NAME);
            WriteMacInt32(PB + ioMisc, NAME + 128);
            WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
            WriteMacInt32(PB + ioDirID, ROOT_ID);
            assert(ExtFSHFS(VCB_ADDR, kFSMRename | kHFSMask, PB, 0, MY_FSID) == ioErr);
            assert(find_fsitem_by_id(sub_id) && find_fsitem_by_id(doc_id) == doc);
            assert(doc->parent == find_fsitem_by_id(sub_id));
        }
        parent_error = leaf_error = 0;
        assert(unlink((std::string(RootPath) + "/source").c_str()) == 0);
        auto create_sub = [&](int selector) {
            std::memset(memory + PB, 0, 128);
            put_pname(NAME, "sub");
            WriteMacInt32(PB + ioNamePtr, NAME);
            WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
            WriteMacInt32(PB + ioDirID, ROOT_ID);
            return ExtFSHFS(VCB_ADDR, selector | kHFSMask, PB, 0, MY_FSID);
        };
        fail_create_open = true;
        const int16 exhausted = create_sub(kFSMCreate);
        fail_leaf_stat = true;
        const int16 uncertain = create_sub(kFSMCreate);
        fail_create_open = false;
        fail_mkdir = true;
        const int16 denied = create_sub(kFSMDirCreate);
        fail_mkdir = false;
        const int16 duplicate = create_sub(kFSMDirCreate);
        fail_leaf_stat = false;
        report("create-failure-preserves-subtree",
               exhausted == tmfoErr && uncertain == tmfoErr && denied == permErr && duplicate == dupFNErr &&
               find_fsitem_by_id(sub_id) && find_fsitem_by_id(doc_id),
               "open=" + std::to_string(exhausted) + " uncertain=" + std::to_string(uncertain) +
               " denied=" + std::to_string(denied) + " mkdir=" + std::to_string(duplicate));
    }

    // Failed fs_create / fs_dir_create (EACCES) must retire any newly allocated FSItem.
    if (geteuid() != 0) {
        std::string ro_path = std::string(RootPath) + "/ro_create";
        assert(mkdir(ro_path.c_str(), 0755) == 0);
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, ":ro_create");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ROOT_ID);
        assert(ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID) == noErr);
        const uint32 ro_id = ReadMacInt32(PB + ioDirID);
        FSItem *ro_item = find_fsitem_by_id(ro_id);
        assert(ro_item != NULL);
        assert(chmod(ro_path.c_str(), 0555) == 0);

        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "denied_file.txt");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ro_id);
        const int16 cerr = ExtFSHFS(VCB_ADDR, kFSMCreate | kHFSMask, PB, 0, MY_FSID);

        std::memset(memory + PB, 0, 128);
        put_pname(NAME, "denied_dir");
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, ro_id);
        const int16 derr = ExtFSHFS(VCB_ADDR, kFSMDirCreate | kHFSMask, PB, 0, MY_FSID);

        const bool file_retired = (find_fsitem_guest("denied_file.txt", ro_item, false) == NULL);
        const bool dir_retired = (find_fsitem_guest("denied_dir", ro_item, false) == NULL);
        chmod(ro_path.c_str(), 0755);
        report("create-failure-retires-fsitem",
               cerr != noErr && derr != noErr && file_retired && dir_retired,
               "cerr=" + std::to_string(cerr) + " derr=" + std::to_string(derr) +
               " file_retired=" + std::to_string(file_retired) +
               " dir_retired=" + std::to_string(dir_retired));
    } else {
        report("create-failure-retires-fsitem", true, "skipped-as-root");
    }

    // 6. >31-byte filename collisions must yield distinct <=31-byte guest names that open their own host files.
    std::string col_path = std::string(RootPath) + "/col";
    assert(mkdir(col_path.c_str(), 0755) == 0);
    make_file("col/exact_31_byte_name_0123456789ab", "exact31");
    make_file("col/exact_31_byte_name_0123456789ab_extra.txt", "extra");
    make_file("col/alpha_long_prefix_0123456789_first_file.txt", "first");
    make_file("col/alpha_long_prefix_0123456789_second_file.txt", "second");

    std::memset(memory + PB, 0, 128);
    put_pname(NAME, ":col");
    WriteMacInt32(PB + ioNamePtr, NAME);
    WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
    WriteMacInt32(PB + ioDirID, ROOT_ID);
    assert(ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID) == noErr);
    const uint32 col_id = ReadMacInt32(PB + ioDirID);

    std::vector<std::pair<std::string, uint32>> col_entries;
    for (int16 idx = 1; ; ++idx) {
        std::memset(memory + PB, 0, 128);
        std::memset(memory + NAME, 0, 256);
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, col_id);
        WriteMacInt16(PB + ioFDirIndex, idx);
        err = ExtFSHFS(VCB_ADDR, kFSMGetCatInfo | kHFSMask, PB, 0, MY_FSID);
        if (err == fnfErr) break;
        assert(err == noErr);
        col_entries.push_back({get_pname(NAME), ReadMacInt32(PB + ioDirID)});
    }
    bool all_unique = (col_entries.size() == 4);
    bool exact_kept = false;
    std::vector<std::string> payloads;
    for (size_t i = 0; i < col_entries.size(); ++i) {
        if (col_entries[i].first.size() > 31) all_unique = false;
        if (col_entries[i].first == "exact_31_byte_name_0123456789ab") exact_kept = true;
        for (size_t j = i + 1; j < col_entries.size(); ++j) {
            if (strcasecmp(col_entries[i].first.c_str(), col_entries[j].first.c_str()) == 0)
                all_unique = false;
        }
        // Lookup by guest_name and read content via OpenDF + Read + Close.
        std::memset(memory + PB, 0, 128);
        put_pname(NAME, col_entries[i].first.c_str());
        WriteMacInt16(PB + ioTrap, uint16(kHFSMask | 0x001a));
        WriteMacInt32(PB + ioNamePtr, NAME);
        WriteMacInt16(PB + ioVRefNum, uint16(VOL_VREF));
        WriteMacInt32(PB + ioDirID, col_id);
        WriteMacInt8(PB + ioPermssn, fsRdPerm);
        if (ExtFSHFS(VCB_ADDR, kFSMOpenDF, PB, 0, MY_FSID) == noErr) {
            const int16 rref = int16(ReadMacInt16(PB + ioRefNum));
            std::memset(memory + PB, 0, 128);
            std::memset(memory + 0x4000, 0, 64);
            WriteMacInt16(PB + ioRefNum, uint16(rref));
            WriteMacInt32(PB + ioBuffer, 0x4000);
            WriteMacInt32(PB + ioReqCount, 32);
            ExtFSHFS(VCB_ADDR, kFSMRead, PB, 0, MY_FSID);
            const uint32 got = ReadMacInt32(PB + ioActCount);
            payloads.emplace_back(reinterpret_cast<const char *>(memory + 0x4000), got);
            std::memset(memory + PB, 0, 128);
            WriteMacInt16(PB + ioRefNum, uint16(rref));
            ExtFSHFS(VCB_ADDR, kFSMClose, PB, 0, MY_FSID);
        }
    }
    std::sort(payloads.begin(), payloads.end());
    const std::vector<std::string> want_payloads = {"exact31", "extra", "first", "second"};
    report("unique-31byte-mac-names", all_unique && exact_kept && payloads == want_payloads,
           "count=" + std::to_string(col_entries.size()) + " exact=" + std::to_string(exact_kept) +
           " payloads=" + std::to_string(payloads.size()));

    std::printf("SUMMARY failures=%d\n", failures);
    return failures ? 1 : 0;
}
'''


class ExtFSCatalogTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which('c++') or shutil.which('g++') or shutil.which('clang++')
        if cxx is None:
            raise unittest.SkipTest('no C++ compiler on PATH')
        cls.scratch = tempfile.TemporaryDirectory(prefix='extfs-catalog-')
        cls.addClassCleanup(cls.scratch.cleanup)
        source = (ROOT / 'SheepShaver/src/extfs.cpp').read_text(encoding='latin-1')
        state, bodies, has_vcb_volinfo = extract_catalog_sources(source)
        # Keep compatibility with pre-fix tree if testing red-first.
        _ = has_vcb_volinfo
        cpp_text = HARNESS_HEAD.replace('@STATE@', state).replace('@BODIES@', bodies)
        if 'g_cnid_index' in source:
            cpp_text = '#define EXTFS_HAS_INDEXES 1\n' + cpp_text
        cpp = Path(cls.scratch.name) / 'catalog.cpp'
        cpp.write_text(cpp_text, encoding='latin-1')
        cls.binary = Path(cls.scratch.name) / 'catalog'
        compiled = subprocess.run(
            [cxx, '-O2', '-std=c++17', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-unused-parameter',
             '-I', str(ROOT / 'SheepShaver/src/include'), '-I', str(ROOT / 'SheepShaver/src/include'),
             str(cpp), '-o', str(cls.binary)],
            capture_output=True, text=True, timeout=120)
        if compiled.returncode:
            raise AssertionError(compiled.stdout + compiled.stderr)

    def test_catalog_and_fsm_selectors(self):
        root = Path(self.scratch.name) / 'root'
        root.mkdir(exist_ok=True)
        res = subprocess.run([str(self.binary), str(root)], capture_output=True, text=True, timeout=60)
        cases = dict(re.findall(r'^CASE (\S+) (PASS|FAIL)', res.stdout, re.M))
        failed = [l for l in res.stdout.splitlines() if ' FAIL' in l]
        self.assertEqual(res.returncode, 0, '\n'.join(failed) + res.stderr)
        for name in (
            'opendf-selectcode-no-hfsmask-iotrap-hfs',
            'makefsspec-existing-file',
            'makefsspec-missing-file-returns-fnferr-and-spec',
            'makefsspec-missing-parent-returns-dirnferr',
            'getvolinfo-sigword-and-vref',
            'errno2oserr-mappings',
            'delete-retires-fsitem',
            'missing-stat-retires-fsitem',
            'create-failure-retires-fsitem',
            'create-failure-preserves-subtree',
            'unique-31byte-mac-names',
        ):
            self.assertEqual(cases.get(name), 'PASS', name)

    def test_macemu297_journeys(self):
        root = Path(self.scratch.name) / 'root297'
        root.mkdir(exist_ok=True)
        res = subprocess.run([str(self.binary), str(root), '--macemu297'], capture_output=True, text=True, timeout=60)
        cases = dict(re.findall(r'^CASE (\S+) (PASS|FAIL)', res.stdout, re.M))
        failed = [l for l in res.stdout.splitlines() if ' FAIL' in l]
        self.assertEqual(res.returncode, 0, '\n'.join(failed) + res.stderr)
        for name in (
            'macemu297-case-insensitive-lookup',
            'macemu297-rename-preserves-cnid-and-child-parent',
            'macemu297-case-only-rename',
            'macemu297-catmove-preserves-cnid-and-cycle-guard',
            'macemu297-delete-root-and-nonempty-fbsyerr',
            'macemu297-missing-lookup-no-phantom-cnid',
            'macemu297-readonly-fcb-write-wrpermerr',
            'macemu297-xgetvolinfo',
            'macemu297-cold-case-lookup-before-enum-no-dup-cnid',
        ):
            self.assertEqual(cases.get(name), 'PASS', name)

    def test_live_root_cnid_preservation(self):
        root = Path(self.scratch.name) / 'root_live_cnids'
        root.mkdir(exist_ok=True)
        res = subprocess.run([str(self.binary), str(root), '--live-cnids'], capture_output=True, text=True, timeout=60)
        cases = dict(re.findall(r'^CASE (\S+) (PASS|FAIL)', res.stdout, re.M))
        failed = [l for l in res.stdout.splitlines() if ' FAIL' in l]
        self.assertEqual(res.returncode, 0, '\n'.join(failed) + res.stderr)
        self.assertEqual(cases.get('live-root-add-remove-preserves-cnids'), 'PASS')

    def test_multiroot_and_virtual_root(self):
        root = Path(self.scratch.name) / 'root_multiroot'
        root.mkdir(exist_ok=True)
        res = subprocess.run([str(self.binary), str(root), '--multiroot'], capture_output=True, text=True, timeout=60)
        cases = dict(re.findall(r'^CASE (\S+) (PASS|FAIL)', res.stdout, re.M))
        failed = [l for l in res.stdout.splitlines() if ' FAIL' in l]
        self.assertEqual(res.returncode, 0, '\n'.join(failed) + res.stderr)
        for name in (
            'multiroot-enum-and-name-collision',
            'multiroot-ro-and-mount-root-protections',
            'multiroot-remove-and-v2-snapshot',
            'multiroot-redteam-regressions',
            'virtual-container-root-mode',
        ):
            self.assertEqual(cases.get(name), 'PASS', name)

    def test_create_excl_and_case_rename(self):
        root = Path(self.scratch.name) / 'root_create_rename'
        root.mkdir(exist_ok=True)
        res = subprocess.run([str(self.binary), str(root), '--apfs-create-rename'], capture_output=True, text=True, timeout=60)
        cases = dict(re.findall(r'^CASE (\S+) (PASS|FAIL)', res.stdout, re.M))
        failed = [l for l in res.stdout.splitlines() if ' FAIL' in l]
        self.assertEqual(res.returncode, 0, '\n'.join(failed) + res.stderr)
        for name in (
            'create-excl-existing-file-dupfnerr',
            'create-excl-broken-symlink-dupfnerr',
            'rename-case-only-apfs-no-dupfnerr',
            'rename-distinct-file-dupfnerr',
            'rename-onto-broken-symlink-dupfnerr',
            'rename-distinct-symlinks-same-target-dupfnerr',
        ):
            self.assertEqual(cases.get(name), 'PASS', name)

    def test_extfs_unix_target_first_helpers(self):
        cxx = shutil.which('c++') or shutil.which('g++') or shutil.which('clang++')
        if cxx is None:
            self.skipTest('no C++ compiler on PATH')
        inc = Path(self.scratch.name) / 'unix_inc'
        inc.mkdir(exist_ok=True)
        (inc / 'sysdeps.h').write_text(
            '#pragma once\n'
            '#include <cstdint>\n'
            '#include <cstring>\n'
            '#include <ctime>\n'
            '#include <fcntl.h>\n'
            '#include <sys/types.h>\n'
            'using uint8 = uint8_t;\n'
            'using uint16 = uint16_t;\n'
            'using uint32 = uint32_t;\n'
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
        (inc / 'debug.h').write_text('#pragma once\n#define D(x)\n', encoding='utf-8')
        extfs_unix_copy = Path(self.scratch.name) / 'extfs_unix.cpp'
        shutil.copy2(ROOT / 'SheepShaver/src/Unix/extfs_unix.cpp', extfs_unix_copy)
        drv = Path(self.scratch.name) / 'unix_driver.cpp'
        drv.write_text(
            '#include <sys/types.h>\n'
            '#include <unistd.h>\n'
            '#include "sysdeps.h"\n'
            '#include "extfs.h"\n'
            '#include <cassert>\n'
            '#include <cstdio>\n'
            '#include <string>\n'
            '#include <sys/stat.h>\n'
            'uint8 ReadMacInt8(uint32) { return 0; }\n'
            'void WriteMacInt8(uint32, uint8) {}\n'
            'uint16 ReadMacInt16(uint32) { return 0; }\n'
            'void WriteMacInt16(uint32, uint16) {}\n'
            'uint32 ReadMacInt32(uint32) { return 0; }\n'
            'void WriteMacInt32(uint32, uint32) {}\n'
            'time_t MacTimeToTime(uint32 v) { return static_cast<time_t>(v); }\n'
            'uint32 TimeToMacTime(time_t v) { return static_cast<uint32>(v); }\n'
            'void Mac_memset(uint32, int, size_t) {}\n'
            'const char *host_encoding_to_macroman(const char *s);\n'
            'const char *macroman_to_host_encoding(const char *s);\n'
            'static void touch(const std::string &p, const char *data) {\n'
            '    FILE *f = std::fopen(p.c_str(), "wb");\n'
            '    assert(f != nullptr);\n'
            '    std::fwrite(data, 1, std::strlen(data), f);\n'
            '    std::fclose(f);\n'
            '}\n'
            'static bool exists(const std::string &p) { return access(p.c_str(), F_OK) == 0; }\n'
            'int main(int argc, char **argv) {\n'
            '    assert(argc == 2);\n'
            '    const std::string root = argv[1];\n'
            '    assert(mkdir((root + "/.finf").c_str(), 0755) == 0);\n'
            '    assert(mkdir((root + "/.rsrc").c_str(), 0755) == 0);\n'
            '    const std::string busy = root + "/busydir";\n'
            '    assert(mkdir(busy.c_str(), 0755) == 0);\n'
            '    assert(mkdir((busy + "/.finf").c_str(), 0755) == 0);\n'
            '    touch(busy + "/keep.txt", "keep");\n'
            '    touch(root + "/.finf/busydir", "finf-busy");\n'
            '    touch(root + "/.rsrc/busydir", "rsrc-busy");\n'
            '    assert(!extfs_remove(busy.c_str()));\n'
            '    assert(exists(busy));\n'
            '    assert(exists(busy + "/.finf"));\n'
            '    assert(exists(root + "/.finf/busydir"));\n'
            '    assert(exists(root + "/.rsrc/busydir"));\n'
            '    assert(unlink((busy + "/keep.txt").c_str()) == 0);\n'
            '    assert(extfs_remove(busy.c_str()));\n'
            '    assert(!exists(busy));\n'
            '    assert(!exists(root + "/.finf/busydir"));\n'
            '    assert(!exists(root + "/.rsrc/busydir"));\n'
            '    const std::string src = root + "/srcfile";\n'
            '    const std::string dst_dir = root + "/nonempty_dst";\n'
            '    assert(mkdir(dst_dir.c_str(), 0755) == 0);\n'
            '    touch(dst_dir + "/inside", "x");\n'
            '    touch(src, "src");\n'
            '    touch(root + "/.finf/srcfile", "finf-src");\n'
            '    touch(root + "/.rsrc/srcfile", "rsrc-src");\n'
            '    assert(!extfs_rename(src.c_str(), dst_dir.c_str()));\n'
            '    assert(exists(src));\n'
            '    assert(exists(root + "/.finf/srcfile"));\n'
            '    assert(exists(root + "/.rsrc/srcfile"));\n'
            '    const std::string sub = root + "/moved";\n'
            '    assert(mkdir(sub.c_str(), 0755) == 0);\n'
            '    const std::string dst = sub + "/dstfile";\n'
            '    assert(extfs_rename(src.c_str(), dst.c_str()));\n'
            '    assert(!exists(src));\n'
            '    assert(exists(dst));\n'
            '    assert(!exists(root + "/.finf/srcfile"));\n'
            '    assert(!exists(root + "/.rsrc/srcfile"));\n'
            '    assert(exists(sub + "/.finf/dstfile"));\n'
            '    assert(exists(sub + "/.rsrc/dstfile"));\n'
            '    return 0;\n'
            '}\n',
            encoding='utf-8',
        )
        bin_path = Path(self.scratch.name) / 'unix_helpers'
        comp = subprocess.run(
            [cxx, '-std=c++17', '-Wall', '-Wextra', '-Wno-unused-parameter',
             '-I', str(inc), '-I', str(ROOT / 'SheepShaver/src/include'),
             str(extfs_unix_copy), str(drv), '-o', str(bin_path)],
            capture_output=True, text=True, timeout=60,
        )
        self.assertEqual(comp.returncode, 0, comp.stdout + comp.stderr)
        unix_root = Path(self.scratch.name) / 'unix_root'
        unix_root.mkdir(exist_ok=True)
        run = subprocess.run([str(bin_path), str(unix_root)], capture_output=True, text=True, timeout=30)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == '__main__':
    unittest.main()
