#!/usr/bin/env python3
"""Offline contract and characterization tests for SheepShaver/src/sony.cpp.

Compiles the real production SheepShaver/src/sony.cpp verbatim against minimal
guest-memory, Device Manager, and host-file stubs on disposable in-memory/temp
backing images covering 400, 800, 720, and 1,440 KiB floppy sizes.

Clean-room contract inspired by the problem statement in issue #205 Section 5
(no donor code copied).

What this proves:
  1. Current sony.cpp Status 6, Status 8 (DrvSts), and Status 10 reports across
     400, 800, 720, and 1,440 KiB disposable images are explicitly pinned:
     today sony.cpp always advertises 2,880 sectors (0xd2120050) and SuperDrive
     MFM 1.44 MiB flags (0xfffffffe) regardless of backing image size.
  2. Last-sector reads succeed on all four sizes; reads past EOF return readErr
     on short images (400/800/720 KiB) and paramErr on 1,440 KiB.
  3. Write bounds reject writes beyond max(image_size, 2880*512) with paramErr
     and reject read-only writes with wPrErr without mutating backing bytes.
     Short images (400/800/720 KiB) currently admit writes up to 1,440 KiB
     (explicitly documented in sony.cpp:362-364).
  4. Eject (Control 7) and remount (SonyMountVolume) refresh dsDiskInPlace and
     dsWriteProt, and SonyPrime re-queries SysGetFileSize above 1,440 KiB so
     Prime does not retain a stale cached image size. Status 6/8/10 remain
     pinned at 1.44 MiB.
  5. Source-mutation negative controls confirm each guard is actually exercised.
  6. On macOS SysAddFloppyPrefs() adds no host device, and the driver opens
     nothing and still starts when no floppy is configured.

What remains UNMEASURED here:
  - Live Mac OS 9.2.2 Finder floppy mounting, Disk First Aid / Erase Disk
    formatting, and real .Sony driver queue interaction inside a booted guest.
"""
from __future__ import annotations

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
SONY_CPP = ROOT / "SheepShaver/src/sony.cpp"
SYS_UNIX_CPP = ROOT / "SheepShaver/src/Unix/sys_unix.cpp"
INCLUDE_DIR = ROOT / "SheepShaver/src/include"


STUB_HEADERS = {
    "sysdeps.h": r"""
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef uint64_t uint64;
typedef int16_t int16;
typedef int32_t int32;
typedef int64_t loff_t;
""",
    "debug.h": r"""
#pragma once
#define D(x) do { } while (0)
""",
    "cpu_emulation.h": r"""
#pragma once
#include "sysdeps.h"
struct M68kRegisters {
    uint32 d[8];
    uint32 a[8];
};
uint8 ReadMacInt8(uint32 addr);
uint16 ReadMacInt16(uint32 addr);
uint32 ReadMacInt32(uint32 addr);
void WriteMacInt8(uint32 addr, uint8 val);
void WriteMacInt16(uint32 addr, uint16 val);
void WriteMacInt32(uint32 addr, uint32 val);
void Mac2Mac_memcpy(uint32 dest, uint32 src, uint32 length);
void Execute68kTrap(uint16 trap, M68kRegisters *r);
""",
    "main.h": r"""
#pragma once
""",
    "rom_patches.h": r"""
#pragma once
void PatchAfterStartup(void);
""",
    "prefs.h": r"""
#pragma once
const char *PrefsFindString(const char *name, int index = 0);
""",
    "sys.h": r"""
#pragma once
#include "sysdeps.h"
void SysAddFloppyPrefs(void);
void *Sys_open(const char *name, bool read_only);
void Sys_close(void *arg);
size_t Sys_read(void *arg, void *buffer, loff_t offset, size_t length);
size_t Sys_write(void *arg, void *buffer, loff_t offset, size_t length);
loff_t SysGetFileSize(void *arg);
void SysEject(void *arg);
bool SysFormat(void *arg);
bool SysIsReadOnly(void *arg);
bool SysIsDiskInserted(void *arg);
""",
    "hle_prime_buffer.h": r"""
#pragma once
#include "sysdeps.h"
#define NS_PRIME_SITE(x) 0
void *hle_prime_buffer(int site, uint32 addr, uint32 len);
""",
    "hle_guest_guard.h": r"""
#pragma once
#include "sysdeps.h"
#define NS_HLE_SITE(x) 0
void *hle_guest_span(int site, uint32 addr, uint32 len);
bool hle_guest_fields_ok(int site, uint32 addr, uint32 len);
""",
    "macos_util.h": r"""
#pragma once
#include "sysdeps.h"
enum {
    noErr = 0,
    controlErr = -17,
    statusErr = -18,
    readErr = -19,
    writErr = -20,
    wPrErr = -44,
    paramErr = -50,
    nsDrvErr = -56,
    offLinErr = -65,
};
enum {
    aRdCmd = 2,
    aWrCmd = 3,
    sony = 0,
};
enum {
    ioTrap = 6,
    ioVRefNum = 22,
    ioBuffer = 32,
    ioReqCount = 36,
    ioActCount = 40,
    csCode = 26,
    csParam = 28,
};
enum {
    dsWriteProt = 2,
    dsDiskInPlace = 3,
    dsInstalled = 4,
    dsSides = 5,
    dsQLink = 6,
    dsQType = 10,
    dsTwoSideFmt = 18,
    dsNewIntf = 19,
    dsMFMDrive = 22,
    dsMFMDisk = 23,
    dsTwoMegFmt = 24,
    SIZEOF_DrvSts = 30,
};
enum {
    dCtlFlags = 4,
    dCtlQHdr = 6,
    dCtlPosition = 16,
    qFlags = 0,
};
int16 FindFreeDriveNumber(int num);
""",
}


HARNESS_CPP = r"""
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "sysdeps.h"
#include "cpu_emulation.h"
#include "macos_util.h"
#include "sony.h"
#include "sys.h"

static constexpr uint32 kMemSize = 4u * 1024u * 1024u;
static std::vector<uint8> g_mem(kMemSize, 0);
static uint32 g_alloc = 0x10000;

uint8 ReadMacInt8(uint32 a) { assert(a < kMemSize); return g_mem[a]; }
uint16 ReadMacInt16(uint32 a) { return (uint16(ReadMacInt8(a)) << 8) | ReadMacInt8(a + 1); }
uint32 ReadMacInt32(uint32 a) { return (uint32(ReadMacInt16(a)) << 16) | ReadMacInt16(a + 2); }
void WriteMacInt8(uint32 a, uint8 v) { assert(a < kMemSize); g_mem[a] = v; }
void WriteMacInt16(uint32 a, uint16 v) { WriteMacInt8(a, uint8(v >> 8)); WriteMacInt8(a + 1, uint8(v)); }
void WriteMacInt32(uint32 a, uint32 v) { WriteMacInt16(a, uint16(v >> 16)); WriteMacInt16(a + 2, uint16(v)); }
void Mac2Mac_memcpy(uint32 dest, uint32 src, uint32 length) {
    assert(uint64(dest) + length <= kMemSize && uint64(src) + length <= kMemSize);
    std::memmove(g_mem.data() + dest, g_mem.data() + src, length);
}

static bool g_fail_guest_buf = false;
void *hle_prime_buffer(int, uint32 addr, uint32 len) {
    if (g_fail_guest_buf || uint64(addr) + len > kMemSize)
        return nullptr;
    return g_mem.data() + addr;
}
void *hle_guest_span(int, uint32 addr, uint32 len) {
    if (g_fail_guest_buf || uint64(addr) + len > kMemSize)
        return nullptr;
    return g_mem.data() + addr;
}
bool hle_guest_fields_ok(int, uint32 addr, uint32 len) {
    if (g_fail_guest_buf || uint64(addr) + len > kMemSize)
        return false;
    return true;
}

static int g_next_drive = 1;
int16 FindFreeDriveNumber(int num) {
    return (num > g_next_drive) ? int16(num) : int16(g_next_drive++);
}
void PatchAfterStartup(void) {}

struct FakeFloppy {
    std::vector<uint8> data;
    bool inserted = true;
    bool read_only = false;
    int eject_calls = 0;
    int format_calls = 0;
    int size_queries = 0;
};

static FakeFloppy g_floppy;
static bool g_pref_given = false;
static std::string g_pref_value;

const char *PrefsFindString(const char *name, int index) {
    if (std::strcmp(name, "floppy") == 0 && index == 0 && g_pref_given)
        return g_pref_value.c_str();
    return nullptr;
}
void SysAddFloppyPrefs(void) {}
static int g_open_calls = 0;
void *Sys_open(const char *, bool ro) {
    g_open_calls++;
    g_floppy.read_only = ro;
    return &g_floppy;
}
void Sys_close(void *) {}
size_t Sys_read(void *arg, void *buffer, loff_t offset, size_t length) {
    auto *f = static_cast<FakeFloppy *>(arg);
    if (!f->inserted || offset < 0 || uint64(offset) >= f->data.size())
        return 0;
    size_t avail = f->data.size() - size_t(offset);
    size_t take = (length < avail) ? length : avail;
    std::memcpy(buffer, f->data.data() + offset, take);
    return take;
}
size_t Sys_write(void *arg, void *buffer, loff_t offset, size_t length) {
    auto *f = static_cast<FakeFloppy *>(arg);
    if (!f->inserted || f->read_only || offset < 0)
        return 0;
    size_t end = size_t(offset) + length;
    if (end > f->data.size())
        f->data.resize(end, 0);
    std::memcpy(f->data.data() + offset, buffer, length);
    return length;
}
loff_t SysGetFileSize(void *arg) {
    auto *f = static_cast<FakeFloppy *>(arg);
    f->size_queries++;
    return loff_t(f->data.size());
}
void SysEject(void *arg) {
    auto *f = static_cast<FakeFloppy *>(arg);
    f->eject_calls++;
    f->inserted = false;
}
bool SysFormat(void *arg) {
    auto *f = static_cast<FakeFloppy *>(arg);
    f->format_calls++;
    return f->inserted && !f->read_only;
}
bool SysIsReadOnly(void *arg) { return static_cast<FakeFloppy *>(arg)->read_only; }
bool SysIsDiskInserted(void *arg) { return static_cast<FakeFloppy *>(arg)->inserted; }

static int g_events = 0;
void Execute68kTrap(uint16 trap, M68kRegisters *r) {
    if (trap == 0xa71e) { // NewPtrSysClear
        uint32 sz = r->d[0];
        uint32 ptr = g_alloc;
        g_alloc += (sz + 15u) & ~15u;
        std::memset(g_mem.data() + ptr, 0, sz);
        r->a[0] = ptr;
    } else if (trap == 0xa04e) { // AddDrive
        // No-op in offline unit harness.
    } else if (trap == 0xa02f) { // PostEvent
        g_events++;
    } else {
        std::fprintf(stderr, "unexpected trap 0x%04x\n", trap);
        std::abort();
    }
}

static uint32 kPB = 0x1000;
static uint32 kDCE = 0x2000;
static uint32 kFMT = 0x3000;
static uint32 kBUF = 0x4000;

static void init_image(size_t kib) {
    size_t bytes = kib * 1024u;
    g_floppy.data.assign(bytes, 0);
    size_t sectors = bytes / 512u;
    for (size_t s = 0; s < sectors; ++s) {
        g_floppy.data[s * 512u] = uint8(s & 0xff);
        g_floppy.data[s * 512u + 1] = uint8((s >> 8) & 0xff);
        g_floppy.data[s * 512u + 511] = uint8((s ^ 0x5a) & 0xff);
    }
    g_floppy.inserted = true;
    g_floppy.read_only = false;
    g_floppy.eject_calls = 0;
    g_floppy.format_calls = 0;
    g_floppy.size_queries = 0;
}

static int16 do_prime(uint16 drive, uint16 trap, uint32 pos, uint32 len, uint32 buf = kBUF) {
    std::memset(g_mem.data() + kPB, 0, 64);
    WriteMacInt16(kPB + ioVRefNum, drive);
    WriteMacInt16(kPB + ioTrap, trap);
    WriteMacInt32(kPB + ioBuffer, buf);
    WriteMacInt32(kPB + ioReqCount, len);
    WriteMacInt32(kDCE + dCtlPosition, pos);
    return SonyPrime(kPB, kDCE);
}

static int16 do_status(uint16 drive, uint16 code, uint32 param_u32 = 0, uint16 param_u16 = 0) {
    std::memset(g_mem.data() + kPB, 0, 64);
    WriteMacInt16(kPB + ioVRefNum, drive);
    WriteMacInt16(kPB + csCode, code);
    if (code == 6) {
        WriteMacInt16(kPB + csParam, param_u16);
        WriteMacInt32(kPB + csParam + 2, param_u32);
    }
    return SonyStatus(kPB, kDCE);
}

static int16 do_control(uint16 drive, uint16 code) {
    std::memset(g_mem.data() + kPB, 0, 64);
    WriteMacInt16(kPB + ioVRefNum, drive);
    WriteMacInt16(kPB + csCode, code);
    return SonyControl(kPB, kDCE);
}

int main(int argc, char **argv) {
    assert(argc >= 2);
    std::string mode = argv[1];
    size_t kib = (argc >= 3) ? size_t(std::strtoul(argv[2], nullptr, 10)) : 1440u;

    // Seed unit table so SonyOpen can copy refnum -5 to -2.
    WriteMacInt32(0x11c, 0x0800);
    WriteMacInt32(0x0800 + 16, 0xbeef0005);

    if (mode == "no_floppy") {
        SonyInit();
        assert(g_open_calls == 0);
        assert(SonyOpen(kPB, kDCE) == noErr);
        assert(do_control(1, 65) == noErr); // accRun with an empty drive list
        SonyInterrupt();
        assert(g_events == 0);
        assert(do_prime(1, aRdCmd, 0, 512) == nsDrvErr);
        SonyExit();
        std::printf("NO_FLOPPY_OK\n");
        return 0;
    }

    init_image(kib);
    g_pref_given = true;
    g_pref_value = "synthetic-floppy.dsk";
    SonyInit();
    assert(SonyOpen(kPB, kDCE) == noErr);
    assert(do_control(1, 65) == noErr); // accRun enables SonyInterrupt / mount events
    g_events = 0;

    if (mode == "report") {
        // Status 6 (format list)
        std::memset(g_mem.data() + kFMT, 0xaa, 16);
        int16 s6 = do_status(1, 6, kFMT, 1);
        uint16 fmt_count = ReadMacInt16(kPB + csParam);
        uint32 fmt_sectors = ReadMacInt32(kFMT);
        uint32 fmt_flags = ReadMacInt32(kFMT + 4);
        // Status 8 (DrvSts): sony.cpp copies 22 bytes (offsets 0..21); bytes 22..24
        // (dsMFMDrive/dsMFMDisk/dsTwoMegFmt) are outside that 22-byte copy and are
        // surfaced through Status 10 instead.
        int16 s8 = do_status(1, 8);
        uint8 sides = ReadMacInt8(kPB + csParam + dsSides);
        uint8 two_side = ReadMacInt8(kPB + csParam + dsTwoSideFmt);
        uint8 new_intf = ReadMacInt8(kPB + csParam + dsNewIntf);
        uint8 in_place = ReadMacInt8(kPB + csParam + dsDiskInPlace);
        // Status 10 (disk type and MFM info): reads info->status + dsMFMDrive (bytes 22..24) | 0xfe.
        int16 s10 = do_status(1, 10);
        uint32 s10_val = ReadMacInt32(kPB + csParam);
        std::printf("S6 err=%d count=%u sectors=%u flags=0x%08x\n", s6, fmt_count, fmt_sectors, fmt_flags);
        std::printf("S8 err=%d sides=0x%02x twoSide=0x%02x newIntf=0x%02x inPlace=%u\n",
                    s8, sides, two_side, new_intf, in_place);
        std::printf("S10 err=%d val=0x%08x\n", s10, s10_val);
        // Last-sector read and one-sector-past-EOF read
        size_t bytes = kib * 1024u;
        size_t last_sec = (bytes / 512u) - 1u;
        std::memset(g_mem.data() + kBUF, 0, 512);
        int16 r_last = do_prime(1, aRdCmd, uint32(last_sec * 512u), 512);
        uint32 act_last = ReadMacInt32(kPB + ioActCount);
        uint8 m0 = ReadMacInt8(kBUF), m1 = ReadMacInt8(kBUF + 1), m511 = ReadMacInt8(kBUF + 511);
        int16 r_past = do_prime(1, aRdCmd, uint32(bytes), 512);
        std::printf("READ_LAST err=%d act=%u marker=%02x,%02x,%02x\n",
                    r_last, act_last, m0, m1, m511);
        std::printf("READ_PAST err=%d act=%u\n", r_past, ReadMacInt32(kPB + ioActCount));
        // Write bounds check: past advertised 1440K must ALWAYS be refused with paramErr.
        size_t before = g_floppy.data.size();
        std::memset(g_mem.data() + kBUF, 0xee, 512);
        int16 w_beyond_adv = do_prime(1, aWrCmd, 2880u * 512u, 512);
        size_t after_beyond_adv = g_floppy.data.size();
        std::printf("WRITE_PAST_ADV err=%d grew=%d\n", w_beyond_adv, after_beyond_adv != before ? 1 : 0);
        // Write past actual EOF on short images (currently admitted up to 2880*512 per sony.cpp:362-364).
        if (bytes < 2880u * 512u) {
            int16 w_eof = do_prime(1, aWrCmd, uint32(bytes), 512);
            std::printf("WRITE_AT_EOF err=%d old=%zu new=%zu\n", w_eof, before, g_floppy.data.size());
        }
        // Unaligned request must return paramErr.
        int16 r_unaligned = do_prime(1, aRdCmd, 1, 512);
        std::printf("READ_UNALIGNED err=%d\n", r_unaligned);
    } else if (mode == "readonly") {
        g_floppy.read_only = true;
        assert(SonyMountVolume(&g_floppy));
        int16 s8 = do_status(1, 8);
        assert(s8 == noErr);
        assert(ReadMacInt8(kPB + csParam + dsWriteProt) == 0xff);
        std::memset(g_mem.data() + kBUF, 0x77, 512);
        int16 w_ro = do_prime(1, aWrCmd, 0, 512);
        assert(w_ro == wPrErr);
        assert(g_floppy.data[0] == 0x00); // untouched
        assert(do_control(1, 6) == wPrErr); // format refused on write-protected floppy
        std::printf("READONLY_OK\n");
    } else if (mode == "eject_remount") {
        // Format the writable disposable image once, then access it so
        // dsDiskInPlace transitions 1 -> 2.
        assert(do_control(1, 6) == noErr);
        assert(g_floppy.format_calls == 1);
        assert(do_prime(1, aRdCmd, 0, 512) == noErr);
        assert(do_status(1, 8) == noErr);
        assert(ReadMacInt8(kPB + csParam + dsDiskInPlace) == 2);
        // Eject clears dsDiskInPlace and refuses I/O with offLinErr.
        assert(do_control(1, 7) == noErr);
        assert(g_floppy.eject_calls == 1);
        assert(do_status(1, 8) == noErr);
        assert(ReadMacInt8(kPB + csParam + dsDiskInPlace) == 0);
        assert(do_prime(1, aRdCmd, 0, 512) == offLinErr);
        // Swap backing image from 1440 KiB -> 2048 KiB (larger than advertised 1440 KiB)
        // and mark read-only, then remount.
        init_image(2048u);
        g_floppy.read_only = true;
        assert(SonyMountVolume(&g_floppy));
        SonyInterrupt();
        assert(g_events == 1);
        assert(do_status(1, 8) == noErr);
        assert(ReadMacInt8(kPB + csParam + dsDiskInPlace) == 1);
        assert(ReadMacInt8(kPB + csParam + dsWriteProt) == 0xff);
        // Prime must re-query SysGetFileSize and admit the new last sector (4095).
        int16 r_new_last = do_prime(1, aRdCmd, 4095u * 512u, 512);
        assert(r_new_last == noErr);
        assert(g_floppy.size_queries >= 1);
        // Read past 2048 KiB must fail with paramErr.
        assert(do_prime(1, aRdCmd, 4096u * 512u, 512) == paramErr);
        // Now eject and shrink to 800 KiB writable: Prime must refuse past 1440 KiB,
        // and read at 800 KiB must return readErr (no stale 2048 KiB cache).
        assert(do_control(1, 7) == noErr);
        init_image(800u);
        assert(SonyMountVolume(&g_floppy));
        assert(do_status(1, 8) == noErr);
        assert(ReadMacInt8(kPB + csParam + dsWriteProt) == 0x00);
        assert(do_prime(1, aRdCmd, 4095u * 512u, 512) == paramErr);
        assert(do_prime(1, aRdCmd, 1600u * 512u, 512) == readErr);
        // Status 6 and Status 10 remain pinned at hardcoded 1.44 MiB geometry.
        assert(do_status(1, 6, kFMT, 1) == noErr);
        assert(ReadMacInt32(kFMT) == 2880u);
        assert(ReadMacInt32(kFMT + 4) == 0xd2120050u);
        assert(do_status(1, 10) == noErr);
        assert(ReadMacInt32(kPB + csParam) == 0xfffffffeu);
        std::printf("EJECT_REMOUNT_OK\n");
    } else if (mode == "guest_guard") {
        g_fail_guest_buf = true;
        assert(do_status(1, 6, kFMT, 1) == paramErr);
        assert(do_prime(1, aRdCmd, 0, 512) == paramErr);
        std::printf("GUEST_GUARD_OK\n");
    } else {
        std::fprintf(stderr, "unknown mode: %s\n", mode.c_str());
        return 2;
    }

    SonyExit();
    return 0;
}
"""


def _find_cxx() -> str:
    for cand in ("c++", "g++", "clang++"):
        path = shutil.which(cand)
        if path:
            return path
    raise unittest.SkipTest("no C++ compiler on PATH")


def _compile_sony(workdir: Path, sony_source: str, name: str = "sony_harness") -> Path:
    inc = workdir / "inc"
    inc.mkdir(parents=True, exist_ok=True)
    for fname, body in STUB_HEADERS.items():
        (inc / fname).write_text(body, encoding="utf-8")
    sony_copy = workdir / f"{name}_sony.cpp"
    sony_copy.write_text(sony_source, encoding="utf-8")
    harness = workdir / f"{name}.cpp"
    harness.write_text(HARNESS_CPP, encoding="utf-8")
    exe = workdir / name
    proc = subprocess.run(
        [
            _find_cxx(),
            "-std=c++11",
            "-Wall",
            "-Wno-unused-parameter",
            f"-I{inc}",
            f"-I{INCLUDE_DIR}",
            str(sony_copy),
            str(harness),
            "-o",
            str(exe),
        ],
        capture_output=True,
        text=True,
        timeout=60,
    )
    if proc.returncode != 0:
        raise AssertionError(f"compile failed:\n{proc.stderr}")
    return exe


# Stands in for the host scan so a reintroduced call is counted, not just unlinked.
HOST_SCAN_HARNESS = r"""
extern "C" int printf(const char *, ...);
static void PrefsAddString(const char *key, const char *value) { printf("%s %s\n", key, value); }
void DarwinAddFloppyPrefs(void) { PrefsAddString("floppy", "/dev/disk99"); }
@FUNCTION@
int main() { SysAddFloppyPrefs(); return 0; }
"""


class HostFloppyScanTest(unittest.TestCase):
    """A guest must not open host media that nobody configured for it."""

    def test_macos_adds_no_host_device(self) -> None:
        source = SYS_UNIX_CPP.read_text(encoding="utf-8")
        start = source.index("void SysAddFloppyPrefs(void)\n{")
        function = source[start:source.index("\n}\n", start) + 3]
        for defines in ([], ["-DHAVE_FRAMEWORK_COREFOUNDATION"]):
            with self.subTest(defines=defines), tempfile.TemporaryDirectory() as tmp:
                harness = Path(tmp) / "scan.cpp"
                harness.write_text(HOST_SCAN_HARNESS.replace("@FUNCTION@", function), encoding="utf-8")
                exe = Path(tmp) / "scan"
                # Select the macOS branch on any host; the harness includes no headers.
                built = subprocess.run(
                    [_find_cxx(), "-w", "-U__linux__", "-U__NetBSD__", "-D__APPLE__=1", "-D__MACH__=1",
                     *defines, str(harness), "-o", str(exe)],
                    capture_output=True, text=True, timeout=60,
                )
                self.assertEqual(built.returncode, 0, built.stderr)
                res = subprocess.run([str(exe)], capture_output=True, text=True, timeout=15)
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertEqual(res.stdout, "")


class SonyFloppyGeometryTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls._tmp = tempfile.TemporaryDirectory(prefix="ss-sony-geometry-")
        cls.workdir = Path(cls._tmp.name)
        cls.sony_src = SONY_CPP.read_text(encoding="utf-8")
        cls.exe = _compile_sony(cls.workdir, cls.sony_src)

    @classmethod
    def tearDownClass(cls) -> None:
        cls._tmp.cleanup()

    def _run(self, *args: str, exe: Path | None = None) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [str(exe or self.exe), *args],
            capture_output=True,
            text=True,
            timeout=15,
        )

    def test_status_6_8_10_last_sector_and_write_bounds_across_four_sizes(self) -> None:
        for kib in (400, 800, 720, 1440):
            with self.subTest(kib=kib):
                res = self._run("report", str(kib))
                self.assertEqual(res.returncode, 0, res.stderr)
                lines = dict(line.split(" ", 1) for line in res.stdout.strip().splitlines())
                # Observational pin: sony.cpp currently hardcodes 2880 sectors / 1.44 MiB MFM.
                self.assertEqual(lines["S6"], "err=0 count=1 sectors=2880 flags=0xd2120050")
                self.assertEqual(
                    lines["S8"],
                    "err=0 sides=0xff twoSide=0xff newIntf=0xff inPlace=1",
                )
                self.assertEqual(lines["S10"], "err=0 val=0xfffffffe")

                last_sec = (kib * 1024 // 512) - 1
                want_marker = f"{last_sec & 0xff:02x},{(last_sec >> 8) & 0xff:02x},{(last_sec ^ 0x5a) & 0xff:02x}"
                self.assertEqual(lines["READ_LAST"], f"err=0 act=512 marker={want_marker}")
                if kib == 1440:
                    self.assertEqual(lines["READ_PAST"], "err=-50 act=0")  # paramErr
                else:
                    self.assertEqual(lines["READ_PAST"], "err=-19 act=0")  # readErr
                    # Documented sony.cpp:362-364 behavior: short images admit writes up to 1440 KiB.
                    self.assertEqual(
                        lines["WRITE_AT_EOF"],
                        f"err=0 old={kib * 1024} new={kib * 1024 + 512}",
                    )
                self.assertEqual(lines["WRITE_PAST_ADV"], "err=-50 grew=0")  # paramErr, no growth
                self.assertEqual(lines["READ_UNALIGNED"], "err=-50")

    def test_driver_starts_with_no_floppy_configured(self) -> None:
        res = self._run("no_floppy")
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("NO_FLOPPY_OK", res.stdout)

    def test_readonly_mount_refuses_writes_and_format(self) -> None:
        res = self._run("readonly", "1440")
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("READONLY_OK", res.stdout)

    def test_eject_and_remount_refresh_state_and_avoid_stale_prime_size(self) -> None:
        res = self._run("eject_remount", "1440")
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("EJECT_REMOUNT_OK", res.stdout)

    def test_guest_buffer_guards_refuse_before_access(self) -> None:
        res = self._run("guest_guard", "1440")
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("GUEST_GUARD_OK", res.stdout)

    def test_mutations_on_sony_guards_are_killed(self) -> None:
        mutations = [
            (
                "drop-write-bounds",
                "if (!prime_range_ok(position, length, limit))",
                "if (false)",
                ("report", "1440"),
                lambda r: r.returncode == 0 and "WRITE_PAST_ADV err=0 grew=1" in r.stdout,
            ),
            (
                "drop-readonly-guard",
                "if (info->read_only)\n\t\t\treturn set_dsk_err(wPrErr);",
                "if (false)\n\t\t\treturn set_dsk_err(wPrErr);",
                ("readonly", "1440"),
                lambda r: r.returncode != 0,
            ),
            (
                "drop-eject-offline-flag",
                "WriteMacInt8(info->status + dsDiskInPlace, 0);",
                "/* mutant: keep disk marked in place */",
                ("eject_remount", "1440"),
                lambda r: r.returncode != 0,
            ),
            (
                "drop-mount-writeprot-refresh",
                "info->read_only = SysIsReadOnly(info->fh);",
                "/* mutant: keep stale read_only */",
                ("readonly", "1440"),
                lambda r: r.returncode != 0,
            ),
        ]
        for label, old, new, args, is_killed in mutations:
            with self.subTest(mutant=label):
                self.assertEqual(self.sony_src.count(old), 1, f"anchor not unique for {label}")
                mut_exe = _compile_sony(self.workdir, self.sony_src.replace(old, new, 1), name=f"mut_{label.replace('-', '_')}")
                res = self._run(*args, exe=mut_exe)
                self.assertTrue(
                    is_killed(res),
                    f"mutant {label} survived (rc={res.returncode}):\n{res.stdout}\n{res.stderr}",
                )


if __name__ == "__main__":
    unittest.main()
