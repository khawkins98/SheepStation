"""Round-trip timezone/DST and guest-set date tests for macos_util.cpp & extfs.

Tier 3 port of regression harness structure from upstream cat7/macemu-cat7,
file tools/timeconv/test_timeconv.cpp, revision e4af3fa079
(GPL-2.0-or-later). Local adaptation: ported into unittest harness testing
both TimeToMacTime/MacTimeToTime round-trip across timezones and APFS
fs_set_file_info/fs_set_cat_info date preservation on macOS.

Verifies:
1. MacTimeToTime() is the inverse of TimeToMacTime() across time zones
   including TZ=Europe/Amsterdam (historical 1904 offset vs modern CET/CEST)
   and DST transitions, as well as yearofs/dayofs prefs.
2. On macOS APFS, guest-set creation/modification dates via PBSetFInfo /
   PBSetCatInfo update native host crtime/mtime without drifting on repeated
   DST-transition hours when written back unchanged.
"""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
FIXTURE_INC = Path(__file__).resolve().parents[1] / 'extfs-metadata-fixture'


def extract_fn(source, signature):
    start = source.index(signature)
    opening = source.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


TIMECONV_HARNESS = r'''
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

typedef uint32_t uint32;
typedef int32_t int32;
static int32 yearofs = 0, dayofs = 0;
static int32 PrefsFindInt32(const char *name)
{
    return std::strcmp(name, "yearofs") == 0 ? yearofs : std::strcmp(name, "dayofs") == 0 ? dayofs : 0;
}
#define D(x)
#define DEBUG 0

@TIME_FUNCS@

static int failures = 0;
#define CHECK(cond, ...) do { \
    if (!(cond)) { \
        if (failures++ < 10) { \
            std::printf("FAIL: "); \
            std::printf(__VA_ARGS__); \
            std::printf("\n"); \
        } \
    } \
} while (0)

static bool leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static uint32 mac_local(int y, int mon, int d, int h, int mi, int s)
{
    long days = 0;
    for (int yy = 1904; yy < y; ++yy) days += leap(yy) ? 366 : 365;
    static const int mdays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    for (int m = 1; m < mon; ++m) days += mdays[m - 1] + (m == 2 && leap(y));
    days += d - 1;
    return uint32(((days * 24 + h) * 60 + mi) * 60 + s);
}

int main(int argc, char **argv)
{
    const char *zone = argc > 1 ? argv[1] : "";
    if (*zone) setenv("TZ", zone, 1);
    tzset();

    int repeated = 0;
    for (time_t t = 631152000; t < 2145916800; t += 3600 + 17) {
        uint32 m = TimeToMacTime(t);
        time_t back = MacTimeToTime(m);
        CHECK(back != -1, "MacTimeToTime(%u) failed", m);
        CHECK(TimeToMacTime(back) == m, "t=%ld: Mac %u -> %ld -> Mac %u", (long)t, m, (long)back, TimeToMacTime(back));
        if (back != t) {
            ++repeated;
            CHECK(std::labs((long)(back - t)) <= 3600, "t=%ld came back as %ld", (long)t, (long)back);
        }
    }

    static const int dates[][6] = {
        {2026, 1, 15, 12, 0, 0}, {2026, 7, 15, 14, 30, 5}, {1999, 12, 31, 23, 59, 59},
        {2000, 2, 29, 0, 0, 0}, {1985, 6, 1, 8, 0, 0}, {2036, 3, 1, 1, 2, 3},
    };
    for (unsigned i = 0; i < sizeof(dates) / sizeof(dates[0]); ++i) {
        const int *d = dates[i];
        uint32 m = mac_local(d[0], d[1], d[2], d[3], d[4], d[5]);
        time_t t = MacTimeToTime(m);
        struct tm *l = localtime(&t);
        CHECK(l && l->tm_year + 1900 == d[0] && l->tm_mon + 1 == d[1] && l->tm_mday == d[2] &&
              l->tm_hour == d[3] && l->tm_min == d[4] && l->tm_sec == d[5],
              "%04d-%02d-%02d %02d:%02d:%02d local mismatch", d[0], d[1], d[2], d[3], d[4], d[5]);
        CHECK(TimeToMacTime(t) == m, "Mac date of %04d-%02d-%02d changed", d[0], d[1], d[2]);
    }

    yearofs = -10; dayofs = 3;
    for (time_t t = 946684800; t < 1893456000; t += 86400 * 7 + 3600 + 13) {
        uint32 m = TimeToMacTime(t);
        time_t back = MacTimeToTime(m);
        CHECK(TimeToMacTime(back) == m, "offsets: t=%ld: Mac %u -> %ld -> Mac %u", (long)t, m, (long)back, TimeToMacTime(back));
        CHECK(std::labs((long)(back - t)) <= 3600 + 86400, "offsets: t=%ld came back as %ld", (long)t, (long)back);
    }
    yearofs = dayofs = 0;
    std::printf("ZONE %s %s repeated=%d failures=%d\n", *zone ? zone : "(system)", failures ? "FAIL" : "PASS", repeated, failures);
    return failures ? 1 : 0;
}
'''


EXTFS_DATES_HARNESS = r'''
#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <string>
#include <sys/attr.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

using uint8 = uint8_t;
using uint16 = uint16_t;
using uint32 = uint32_t;
using uint64 = uint64_t;
using int16 = int16_t;
using int32 = int32_t;
using int64 = int64_t;

#define MACOS_UTIL_H
#define FOURCC(a,b,c,d) ((uint32(a) << 24) | (uint32(b) << 16) | (uint32(c) << 8) | uint32(d))
#include "extfs_defs.h"
#include "extfs.h"
#include "prefs.h"

#define D(x)
#define DEBUG 0

enum {
    noErr = 0, fnfErr = -43, paramErr = -50, bdNamErr = -37, dirNFErr = -120,
    permErr = -54, dupFNErr = -48, fBsyErr = -47, dskFulErr = -34, wPrErr = -44,
    tmfoErr = -42, memFullErr = -108, ioErr = -36
};
enum { ioNamePtr = 18 };
enum { VMGB_ACCESS_READ = 1, VMGB_ACCESS_WRITE = 2 };
#define EXTFS_SITE(x) 0

static const char *extfs_root = nullptr;
const char *PrefsFindString(const char *name, int index)
{
    return (std::strcmp(name, "extfs") == 0 && index == 0) ? extfs_root : nullptr;
}
int32 PrefsFindInt32(const char *) { return 0; }

static uint8 memory[4096];
uint8 ReadMacInt8(uint32 a) { assert(a < sizeof(memory)); return memory[a]; }
void WriteMacInt8(uint32 a, uint8 v) { assert(a < sizeof(memory)); memory[a] = v; }
static uint16 ReadMacInt16(uint32 a) { return uint16(ReadMacInt8(a) << 8 | ReadMacInt8(a + 1)); }
static uint32 ReadMacInt32(uint32 a) { return uint32(ReadMacInt16(a)) << 16 | ReadMacInt16(a + 2); }
static void WriteMacInt16(uint32 a, uint16 v) { WriteMacInt8(a, uint8(v >> 8)); WriteMacInt8(a + 1, uint8(v)); }
static void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, uint16(v >> 16)); WriteMacInt16(a + 2, uint16(v)); }
static bool extfs_fields_ok(int, uint32 a, uint32 n, int) { return uint64(a) + n <= sizeof(memory); }

@TIME_FUNCS@

struct FSItem { uint32 id; uint32 parent_id; FSItem *parent; char guest_name[32]; };
static FSItem file_item{42, 2, nullptr, "dated.txt"};
static char full_path[MAX_PATH_LENGTH];
static int16 get_item_and_path(uint32, uint32, FSItem *&out, bool = false, bool = true)
{
    std::snprintf(full_path, sizeof(full_path), "%s/dated.txt", extfs_root);
    out = &file_item;
    return noErr;
}
static int extfs_open_parent_anchored(FSItem *, char *leaf_buf, size_t leaf_cap)
{
    std::snprintf(leaf_buf, leaf_cap, "dated.txt");
    return open(extfs_root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}
static void retire_fsitem(FSItem *) {}
static int16 errno2oserr(void) { return ioErr; }
static bool extfs_finfo_blocks_ok(uint32 finfo, uint32 fxinfo, int access)
{
    return extfs_fields_ok(0, finfo, SIZEOF_FInfo, access) &&
           (fxinfo == 0 || extfs_fields_ok(0, fxinfo, SIZEOF_FXInfo, access));
}
static bool g_virtual_root_mode = false;
static bool extfs_item_is_read_only(FSItem *) { return false; }

@SET_FUNCS@

struct DatesBuf {
    u_int32_t length;
    struct timespec crtime;
    struct timespec modtime;
} __attribute__((aligned(4), packed));

static DatesBuf read_host_dates(const char *path)
{
    struct attrlist al{};
    al.bitmapcount = ATTR_BIT_MAP_COUNT;
    al.commonattr = ATTR_CMN_CRTIME | ATTR_CMN_MODTIME;
    DatesBuf db{};
    assert(getattrlist(path, &al, &db, sizeof(db), FSOPT_NOFOLLOW) == 0);
    return db;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    setenv("TZ", "Europe/Amsterdam", 1);
    tzset();

    extfs_root = argv[1];
    struct statfs fs{};
    assert(statfs(extfs_root, &fs) == 0);
    if (std::strcmp(fs.f_fstypename, "apfs") != 0) {
        std::printf("UNMEASURED: requires APFS (found %s)\n", fs.f_fstypename);
        return 77;
    }

    extfs_init();
    const std::string p = std::string(extfs_root) + "/dated.txt";
    FILE *f = std::fopen(p.c_str(), "wb");
    assert(f);
    std::fputs("hello", f);
    std::fclose(f);

    // Target dates: 2020-07-15 12:34:56 CEST (crtime) and 2021-01-10 08:00:00 CET (modtime).
    struct tm t_cr{}; t_cr.tm_year = 120; t_cr.tm_mon = 6; t_cr.tm_mday = 15; t_cr.tm_hour = 12; t_cr.tm_min = 34; t_cr.tm_sec = 56; t_cr.tm_isdst = -1;
    struct tm t_md{}; t_md.tm_year = 121; t_md.tm_mon = 0; t_md.tm_mday = 10; t_md.tm_hour = 8; t_md.tm_min = 0; t_md.tm_sec = 0; t_md.tm_isdst = -1;
    const time_t want_cr = mktime(&t_cr);
    const time_t want_md = mktime(&t_md);
    const uint32 mac_cr = TimeToMacTime(want_cr);
    const uint32 mac_md = TimeToMacTime(want_md);

    constexpr uint32 PB = 0x100;
    std::memset(memory + PB, 0, 128);
    WriteMacInt32(PB + ioFlCrDat, mac_cr);
    WriteMacInt32(PB + ioFlMdDat, mac_md);
    int16 err = fs_set_file_info(PB, 0);
    assert(err == noErr);

    DatesBuf got1 = read_host_dates(p.c_str());
    int failures = 0;
    if (got1.crtime.tv_sec != want_cr || got1.modtime.tv_sec != want_md) {
        std::printf("CASE setfinfo-updates-dates FAIL got_cr=%ld want_cr=%ld got_md=%ld want_md=%ld\n",
                    (long)got1.crtime.tv_sec, (long)want_cr, (long)got1.modtime.tv_sec, (long)want_md);
        ++failures;
    } else {
        std::printf("CASE setfinfo-updates-dates PASS\n");
    }

    // Re-writing unchanged dates during the DST fall-back repeated hour
    // (Europe/Amsterdam 2026-10-25 02:30:00 CEST, first occurrence) must not drift modtime.
    struct tm t_dst{}; t_dst.tm_year = 126; t_dst.tm_mon = 9; t_dst.tm_mday = 25; t_dst.tm_hour = 2; t_dst.tm_min = 30; t_dst.tm_sec = 0; t_dst.tm_isdst = 1;
    const time_t dst_first = mktime(&t_dst);
    struct attrlist al{}; al.bitmapcount = ATTR_BIT_MAP_COUNT; al.commonattr = ATTR_CMN_MODTIME;
    struct timespec ts{dst_first, 0};
    assert(setattrlist(p.c_str(), &al, &ts, sizeof(ts), FSOPT_NOFOLLOW) == 0);

    std::memset(memory + PB, 0, 128);
    WriteMacInt32(PB + ioFlCrDat, mac_cr);
    WriteMacInt32(PB + ioFlMdDat, TimeToMacTime(dst_first));
    assert(fs_set_cat_info(PB) == noErr);
    DatesBuf got2 = read_host_dates(p.c_str());
    if (got2.modtime.tv_sec != dst_first) {
        std::printf("CASE setcatinfo-dst-repeated-hour-no-drift FAIL got=%ld want=%ld\n",
                    (long)got2.modtime.tv_sec, (long)dst_first);
        ++failures;
    } else {
        std::printf("CASE setcatinfo-dst-repeated-hour-no-drift PASS\n");
    }

    extfs_exit();
    return failures ? 1 : 0;
}
'''


class ExtFSDatesTest(unittest.TestCase):
    def test_time_roundtrip_timezones(self):
        cxx = shutil.which('c++') or shutil.which('g++') or shutil.which('clang++')
        if cxx is None:
            self.skipTest('no C++ compiler on PATH')
        macos_util = (ROOT / 'SheepShaver/src/macos_util.cpp').read_text(encoding='latin-1')
        time_funcs = (extract_fn(macos_util, 'uint32 TimeToMacTime(') + '\n\n' +
                      extract_fn(macos_util, 'time_t MacTimeToTime('))
        with tempfile.TemporaryDirectory(prefix='extfs-timeconv-') as d:
            cpp = Path(d) / 'timeconv.cpp'
            exe = Path(d) / 'timeconv'
            cpp.write_text(TIMECONV_HARNESS.replace('@TIME_FUNCS@', time_funcs))
            subprocess.run([cxx, '-O1', '-Wall', '-Wextra', str(cpp), '-o', str(exe)],
                           check=True, capture_output=True, text=True, timeout=60)
            zones = ['Europe/Amsterdam', 'UTC', 'Europe/Berlin', 'Europe/London',
                     'America/New_York', 'Asia/Tokyo', 'Asia/Kolkata']
            for z in zones:
                res = subprocess.run([str(exe), z], capture_output=True, text=True, timeout=30)
                self.assertEqual(res.returncode, 0, f'TZ={z}:\n{res.stdout}{res.stderr}')

    @unittest.skipUnless(sys.platform == 'darwin', 'UNMEASURED: requires macOS and APFS')
    def test_guest_set_dates_apfs(self):
        cxx = shutil.which('c++') or shutil.which('g++') or shutil.which('clang++')
        if cxx is None:
            self.skipTest('no C++ compiler on PATH')
        macos_util = (ROOT / 'SheepShaver/src/macos_util.cpp').read_text(encoding='latin-1')
        time_funcs = (extract_fn(macos_util, 'uint32 TimeToMacTime(') + '\n\n' +
                      extract_fn(macos_util, 'time_t MacTimeToTime('))
        extfs_src = (ROOT / 'SheepShaver/src/extfs.cpp').read_text(encoding='latin-1')
        set_funcs = (extract_fn(extfs_src, 'static int16 fs_set_file_info(') + '\n\n' +
                     extract_fn(extfs_src, 'static int16 fs_set_cat_info('))
        with tempfile.TemporaryDirectory(prefix='extfs-dates-apfs-') as d:
            cpp = Path(d) / 'dates.cpp'
            exe = Path(d) / 'dates'
            root = Path(d) / 'root'
            root.mkdir()
            cpp.write_text(EXTFS_DATES_HARNESS.replace('@TIME_FUNCS@', time_funcs)
                                              .replace('@SET_FUNCS@', set_funcs))
            subprocess.run(
                [cxx, '-std=c++17', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-deprecated-declarations',
                 '-I', str(FIXTURE_INC), '-I', str(ROOT / 'SheepShaver/src/include'),
                 '-I', str(ROOT / 'SheepShaver/src/include'),
                 str(cpp), str(ROOT / 'SheepShaver/src/MacOSX/extfs_macosx.cpp'),
                 '-framework', 'CoreFoundation', '-o', str(exe)],
                check=True, capture_output=True, text=True, timeout=120)
            res = subprocess.run([str(exe), str(root)], capture_output=True, text=True, timeout=30)
            if res.returncode == 77:
                self.skipTest(res.stdout.strip())
            self.assertEqual(res.returncode, 0, res.stdout + res.stderr)


if __name__ == '__main__':
    unittest.main()
