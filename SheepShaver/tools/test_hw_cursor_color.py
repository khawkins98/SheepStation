#!/usr/bin/env python3
"""Offline C++ unit tests for L4 32x32 & 1-8-bit indexed-colour hardware cursors.

Exercises the actual production C++ logic extracted from:
  - SheepShaver/src/include/video.h (VideoCursorImage)
  - SheepShaver/src/video.cpp (cscSetHardwareCursor / cscDrawHardwareCursor)
  - shared/SDL/video_sdl3.cpp (MagCursor, ATI cursor overlay, hotspot/blank helpers)
  - SheepShaver/src/Unix/vm_snapshot_runtime.cpp (kHleDrivers pre-L4 & L4 restore)
"""

from __future__ import annotations

import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile
import unittest

TOOLS_DIR = Path(__file__).resolve().parent
SHEEPSHAVER_DIR = TOOLS_DIR.parent
REPO_ROOT = SHEEPSHAVER_DIR.parent
VIDEO_H = SHEEPSHAVER_DIR / "src" / "include" / "video.h"
VIDEO_DEFS_H = SHEEPSHAVER_DIR / "src" / "include" / "video_defs.h"
VIDEO_CPP = SHEEPSHAVER_DIR / "src" / "video.cpp"
VIDEO_SDL3_CPP = REPO_ROOT / "shared" / "SDL" / "video_sdl3.cpp"
SNAPSHOT_RT_CPP = SHEEPSHAVER_DIR / "src" / "Unix" / "vm_snapshot_runtime.cpp"
SNAPSHOT_CPP = SHEEPSHAVER_DIR / "src" / "machine" / "vm_snapshot.cpp"
SRC_INCLUDE = SHEEPSHAVER_DIR / "src" / "include"
SHARED_INCLUDE = REPO_ROOT / "shared" / "include"


def _cxx() -> list[str]:
    env = os.environ.get("CXX")
    if env:
        return shlex.split(env)
    for name in ("clang++", "c++", "g++"):
        if shutil.which(name):
            return [name]
    raise AssertionError("No C++ compiler found")


def _sdl3_cflags(test: unittest.TestCase) -> list[str]:
    pkg_cfg = shutil.which("pkg-config")
    if pkg_cfg:
        has_sdl3 = subprocess.run(
            [pkg_cfg, "--exists", "sdl3"],
            capture_output=True, text=True, timeout=30,
        )
        if has_sdl3.returncode == 0:
            flags = subprocess.run(
                [pkg_cfg, "--cflags", "sdl3"],
                capture_output=True, text=True, timeout=30, check=True,
            )
            return shlex.split(flags.stdout)
    homebrew_inc = Path("/opt/homebrew/include")
    if (homebrew_inc / "SDL3" / "SDL.h").exists():
        return ["-I", str(homebrew_inc)]
    test.skipTest("UNMEASURED: SDL3 headers not installed")
    return []


def extract_brace_block(source: str, start_marker: str) -> str:
    idx = source.index(start_marker)
    brace = source.index("{", idx)
    depth = 0
    in_str = None
    in_line_comment = False
    in_block_comment = False
    i = brace
    n = len(source)
    while i < n:
        c = source[i]
        nxt = source[i + 1] if i + 1 < n else ""
        if in_line_comment:
            if c == "\n":
                in_line_comment = False
        elif in_block_comment:
            if c == "*" and nxt == "/":
                in_block_comment = False
                i += 1
        elif in_str:
            if c == "\\":
                i += 1
            elif c == in_str:
                in_str = None
        else:
            if c == "/" and nxt == "/":
                in_line_comment = True
                i += 1
            elif c == "/" and nxt == "*":
                in_block_comment = True
                i += 1
            elif c in ('"', "'"):
                in_str = c
            elif c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
                if depth == 0:
                    return source[idx : i + 1]
        i += 1
    raise AssertionError(f"unterminated block for {start_marker!r}")


def extract_video_cursor_core(video_h: str, video_cpp: str) -> str:
    """Extract VideoCursorImage, hwc counters, helper, and VideoControl cursor arms."""
    parts = []
    if "struct VideoCursorImage" in video_h:
        parts.append("enum { NS_HW_CURSOR_MAX_DIM = 32 };")
        parts.append(extract_brace_block(video_h, "struct VideoCursorImage") + ";")
    else:
        parts.append("""
enum { NS_HW_CURSOR_MAX_DIM = 32 };
struct VideoCursorImage {
    uint32 width;
    uint32 height;
    uint32 hot_x;
    uint32 hot_y;
    bool valid;
    bool has_invert;
    uint32 pixels[NS_HW_CURSOR_MAX_DIM * NS_HW_CURSOR_MAX_DIM];
    uint8 invert_mask[NS_HW_CURSOR_MAX_DIM * 4];
};
""")
    parts.append("uint8 MacCursor[68] = {16, 1};")
    parts.append("VideoCursorImage MacCursorImage = {};")
    parts.append("static std::mutex s_cursor_state_mutex;")
    if "void VideoSnapshotCursorState(" in video_cpp:
        parts.append(extract_brace_block(video_cpp, "void VideoSnapshotCursorState("))
    if "void VideoCommitCursorState(" in video_cpp:
        parts.append(extract_brace_block(video_cpp, "void VideoCommitCursorState("))

    hwc_start = video_cpp.index("static uint64 hwc_set_calls = 0;")
    hwc_end = video_cpp.index("static int16 VideoControl(", hwc_start)
    parts.append(video_cpp[hwc_start:hwc_end])

    if "static bool decode_hardware_cursor(" in video_cpp:
        parts.append(extract_brace_block(video_cpp, "static bool decode_hardware_cursor("))

    ctl_body = extract_brace_block(video_cpp, "static int16 VideoControl(")
    set_arm = extract_brace_block(ctl_body, "case cscSetHardwareCursor:")
    draw_arm = extract_brace_block(ctl_body, "case cscDrawHardwareCursor:")
    # Drop #if defined(USE_SDL3) wrapper around video_set_cursor_position if present
    draw_arm = draw_arm.replace("#if defined(USE_SDL3)\n", "").replace("#endif\n", "")

    parts.append(f"""
static int16 TestVideoControlCursor(int16 code, uint32 param, VidLocals *csSave)
{{
    switch (code) {{
        {set_arm}
        {draw_arm}
        default: return controlErr;
    }}
}}
""")
    return "\n".join(parts)


VIDEO_HARNESS_PRE = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <algorithm>

typedef uint8_t uint8;
typedef int8_t int8;
typedef uint16_t uint16;
typedef int16_t int16;
typedef uint32_t uint32;
typedef int32_t int32;
typedef uint64_t uint64;
typedef int64_t int64;
typedef uintptr_t uintptr;

#define D(x) do {} while (0)
#define bug(...) do {} while (0)
#define controlErr (-17)
#define noErr 0
#define NS_HLE_SITE(s) 0

enum {
    cscSetHardwareCursor = 22,
    cscDrawHardwareCursor = 23,
};
enum {
    ciMajorVersion = 0,
    ciMinorVersion = 2,
    ciCursorPixMap = 4,
    ciCursorBitMask = 8
};
enum {
    csCursorX = 0,
    csCursorY = 4,
    csCursorVisible = 8,
    csCursorSet = 12
};

struct VidLocals {
    bool cursorHardware;
    int32 cursorX;
    int32 cursorY;
    uint32 cursorVisible;
    uint32 cursorSet;
    bool cursorHotFlag;
    uint8 cursorHotX;
    uint8 cursorHotY;
};

static uint8 g_ram[65536];
static const uint32 RAM_BASE = 0x10000000u;
static const uint32 RAM_SIZE = sizeof(g_ram);
static bool g_unmapped_page[16] = {};
static bool g_can_change_cursor = true;
static uint32 g_video_set_cursor_calls = 0;
static uint32 g_cursor_pos_calls = 0;
static int g_last_pos_x = 0, g_last_pos_y = 0;
static bool g_last_pos_vis = false;

static bool addr_ok(uint32 addr, uint32 len) {
    if (len == 0) return true;
    if (addr < RAM_BASE) return false;
    uint64 off = (uint64)addr - RAM_BASE;
    if (off + len > RAM_SIZE) return false;
    for (uint64 p = off >> 12; p <= (off + len - 1) >> 12; ++p) {
        if (g_unmapped_page[p]) return false;
    }
    return true;
}

static bool hle_guest_fields_ok(int, uint32 addr, uint32 len) {
    return addr_ok(addr, len);
}

static uint8 *hle_guest_span(int, uint32 addr, uint32 len) {
    if (len == 0 || !addr_ok(addr, len)) return NULL;
    return g_ram + (addr - RAM_BASE);
}

[[maybe_unused]] static uint8 ReadMacInt8(uint32 addr) {
    assert(addr_ok(addr, 1));
    return g_ram[addr - RAM_BASE];
}
static uint16 ReadMacInt16(uint32 addr) {
    assert(addr_ok(addr, 2));
    uint32 off = addr - RAM_BASE;
    return (uint16)((g_ram[off] << 8) | g_ram[off + 1]);
}
static uint32 ReadMacInt32(uint32 addr) {
    assert(addr_ok(addr, 4));
    uint32 off = addr - RAM_BASE;
    return ((uint32)g_ram[off] << 24) | ((uint32)g_ram[off + 1] << 16) |
           ((uint32)g_ram[off + 2] << 8) | g_ram[off + 3];
}
[[maybe_unused]] static void WriteMacInt8(uint32 addr, uint8 v) {
    assert(addr_ok(addr, 1));
    g_ram[addr - RAM_BASE] = v;
}
static void WriteMacInt16(uint32 addr, uint16 v) {
    assert(addr_ok(addr, 2));
    uint32 off = addr - RAM_BASE;
    g_ram[off] = (uint8)(v >> 8);
    g_ram[off + 1] = (uint8)(v & 0xff);
}
static void WriteMacInt32(uint32 addr, uint32 v) {
    assert(addr_ok(addr, 4));
    uint32 off = addr - RAM_BASE;
    g_ram[off] = (uint8)(v >> 24);
    g_ram[off + 1] = (uint8)((v >> 16) & 0xff);
    g_ram[off + 2] = (uint8)((v >> 8) & 0xff);
    g_ram[off + 3] = (uint8)(v & 0xff);
}
static bool video_can_change_cursor(void) { return g_can_change_cursor; }
static void video_set_cursor(void) { g_video_set_cursor_calls++; }
static void video_set_cursor_position(int x, int y, bool vis) {
    g_cursor_pos_calls++;
    g_last_pos_x = x;
    g_last_pos_y = y;
    g_last_pos_vis = vis;
}
'''

VIDEO_HARNESS_MAIN = r'''
static void reset_guest() {
    std::memset(g_ram, 0, sizeof(g_ram));
    std::memset(g_unmapped_page, 0, sizeof(g_unmapped_page));
    std::memset(MacCursor, 0, sizeof(MacCursor));
    MacCursor[0] = 16;
    MacCursor[1] = 1;
    std::memset(&MacCursorImage, 0, sizeof(MacCursorImage));
    g_can_change_cursor = true;
    g_video_set_cursor_calls = 0;
}

static void setup_bw_cursor(uint32 param_addr, uint32 cursor_addr, uint32 pmh, uint32 pm,
                            uint32 bmh, uint32 bm, uint32 img_addr, uint32 mask_addr,
                            const uint8 *img, const uint8 *mask) {
    WriteMacInt32(param_addr, cursor_addr);
    WriteMacInt16(cursor_addr + ciMajorVersion, 1);
    WriteMacInt16(cursor_addr + ciMinorVersion, 0);
    WriteMacInt32(cursor_addr + ciCursorPixMap, pmh);
    WriteMacInt32(cursor_addr + ciCursorBitMask, bmh);
    WriteMacInt32(pmh, pm);
    WriteMacInt32(bmh, bm);
    WriteMacInt32(pm + 0, img_addr);
    WriteMacInt16(pm + 4, 2); // B&W: bit 15 clear, rowBytes = 2
    WriteMacInt32(bm + 0, mask_addr);
    WriteMacInt16(bm + 4, 2);
    std::memcpy(g_ram + (img_addr - RAM_BASE), img, 32);
    std::memcpy(g_ram + (mask_addr - RAM_BASE), mask, 32);
}

static void setup_color_cursor(uint32 param_addr, uint32 cursor_addr, uint32 pmh, uint32 pm,
                               uint32 bmh, uint32 bm, uint32 cth, uint32 ctab,
                               uint32 img_addr, uint32 mask_addr,
                               int w, int h, int depth, uint16 row_bytes, uint16 mask_rb,
                               uint16 ct_flags, int ct_entries, const uint16 *ct_vals,
                               const uint32 *ct_rgb, const uint8 *img, const uint8 *mask) {
    WriteMacInt32(param_addr, cursor_addr);
    WriteMacInt16(cursor_addr + ciMajorVersion, 1);
    WriteMacInt16(cursor_addr + ciMinorVersion, 0);
    WriteMacInt32(cursor_addr + ciCursorPixMap, pmh);
    WriteMacInt32(cursor_addr + ciCursorBitMask, bmh);
    WriteMacInt32(pmh, pm);
    WriteMacInt32(bmh, bm);
    WriteMacInt32(pm + 0, img_addr);
    WriteMacInt16(pm + 4, (uint16)(0x8000u | row_bytes));
    WriteMacInt16(pm + 6, 0);
    WriteMacInt16(pm + 8, 0);
    WriteMacInt16(pm + 10, (uint16)h);
    WriteMacInt16(pm + 12, (uint16)w);
    WriteMacInt16(pm + 30, 0); // chunky indexed
    WriteMacInt16(pm + 32, (uint16)depth);
    WriteMacInt32(pm + 42, cth);
    WriteMacInt32(bm + 0, mask_addr);
    WriteMacInt16(bm + 4, mask_rb);
    WriteMacInt32(cth, ctab);
    WriteMacInt32(ctab + 0, 1); // ctSeed
    WriteMacInt16(ctab + 4, ct_flags);
    WriteMacInt16(ctab + 6, (uint16)(ct_entries - 1));
    for (int i = 0; i < ct_entries; ++i) {
        uint32 e = ctab + 8 + (uint32)i * 8u;
        WriteMacInt16(e + 0, ct_vals[i]);
        uint8 r = (uint8)((ct_rgb[i] >> 16) & 0xff);
        uint8 g = (uint8)((ct_rgb[i] >> 8) & 0xff);
        uint8 b = (uint8)(ct_rgb[i] & 0xff);
        WriteMacInt16(e + 2, (uint16)((r << 8) | r));
        WriteMacInt16(e + 4, (uint16)((g << 8) | g));
        WriteMacInt16(e + 6, (uint16)((b << 8) | b));
    }
    std::memcpy(g_ram + (img_addr - RAM_BASE), img, (size_t)row_bytes * (size_t)h);
    std::memcpy(g_ram + (mask_addr - RAM_BASE), mask, (size_t)mask_rb * (size_t)h);
}

static void draw_cursor(VidLocals &loc, uint32 param_addr, int32 x, int32 y, uint32 vis) {
    WriteMacInt32(param_addr + csCursorX, (uint32)x);
    WriteMacInt32(param_addr + csCursorY, (uint32)y);
    WriteMacInt32(param_addr + csCursorVisible, vis);
    assert(TestVideoControlCursor(cscDrawHardwareCursor, param_addr, &loc) == noErr);
}

int main() {
    reset_guest();
    VidLocals loc = {};
    loc.cursorHardware = true;
    const uint32 P = RAM_BASE + 0x100;
    const uint32 DP = RAM_BASE + 0x140;
    const uint32 C = RAM_BASE + 0x200;
    const uint32 PMH = RAM_BASE + 0x240, PM = RAM_BASE + 0x280;
    const uint32 BMH = RAM_BASE + 0x300, BM = RAM_BASE + 0x340;
    const uint32 CTH = RAM_BASE + 0x380, CTAB = RAM_BASE + 0x400;
    const uint32 IMG = RAM_BASE + 0x1000, MSK = RAM_BASE + 0x2000;

    // 1. Positive 16x16 1-bit B&W arrow cursor (with one XOR invert pixel at (15,0)).
    static const uint8 arrow[32] = {
        0x00, 0x01, 0x40, 0x00, 0x60, 0x00, 0x70, 0x00, 0x78, 0x00, 0x7C, 0x00, 0x7E, 0x00, 0x7F, 0x00,
        0x7F, 0x80, 0x7C, 0x00, 0x6C, 0x00, 0x46, 0x00, 0x06, 0x00, 0x03, 0x00, 0x03, 0x00, 0x00, 0x00,
    };
    static const uint8 arrow_mask[32] = {
        0xC0, 0x00, 0xE0, 0x00, 0xF0, 0x00, 0xF8, 0x00, 0xFC, 0x00, 0xFE, 0x00, 0xFF, 0x00, 0xFF, 0x80,
        0xFF, 0xC0, 0xFE, 0x00, 0xFE, 0x00, 0xCF, 0x00, 0x07, 0x80, 0x03, 0x80, 0x03, 0x80, 0x00, 0x00,
    };
    setup_bw_cursor(P, C, PMH, PM, BMH, BM, IMG, MSK, arrow, arrow_mask);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == noErr);
    assert(std::memcmp(MacCursor + 4, arrow, 32) == 0);
    assert(std::memcmp(MacCursor + 36, arrow_mask, 32) == 0);
    assert(MacCursorImage.valid);
    assert(MacCursorImage.width == 16 && MacCursorImage.height == 16);
    assert(MacCursorImage.pixels[0] == 0xffffffffu); // mask=1, ink=0 -> white
    assert(MacCursorImage.pixels[1 * 16 + 1] == 0xff000000u); // mask=1, ink=1 -> black
    assert(MacCursorImage.pixels[2] == 0x00000000u); // mask=0, ink=0 -> transparent
    assert(MacCursorImage.has_invert);
    assert((MacCursorImage.invert_mask[0 * 4 + 1] & 0x01u) != 0); // (15,0) is invert
    assert(hwc_set_ok == 1);

    // 2. Positive 32x32 8-bit indexed color cursor (with ctFlags=0 and hotspot (24,29)).
    uint8 img32[32 * 32] = {};
    uint8 msk32[32 * 4] = {};
    // Pixel (0,0) -> value 0 (white, mask=0 -> transparent)
    // Pixel (1,0) -> value 3 (red 0x112233, mask=1 -> opaque 0xff112233)
    // Pixel (2,0) -> value 5 (green 0x445566, mask=0 -> invert!)
    // Pixel (31,31) -> value 7 (blue 0x778899, mask=1 -> opaque 0xff778899)
    img32[0] = 0;
    img32[1] = 3;
    img32[2] = 5;
    img32[31 * 32 + 31] = 7;
    msk32[0] |= 0x40u; // x=1 opaque
    msk32[31 * 4 + 3] |= 0x01u; // x=31, y=31 opaque
    const uint16 vals8[4] = {0, 3, 5, 7};
    const uint32 rgbs8[4] = {0xffffffu, 0x112233u, 0x445566u, 0x778899u};
    draw_cursor(loc, DP, 100, 100, 0);
    loc.cursorHotX = 1; loc.cursorHotY = 1;
    setup_color_cursor(P, C, PMH, PM, BMH, BM, CTH, CTAB, IMG, MSK,
                       32, 32, 8, 32, 4, 0x0000u, 4, vals8, rgbs8, img32, msk32);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == noErr);
    assert(MacCursorImage.valid);
    assert(MacCursorImage.width == 32 && MacCursorImage.height == 32);
    assert(MacCursorImage.pixels[0] == 0x00000000u);
    assert(MacCursorImage.pixels[1] == 0xff112233u);
    assert(MacCursorImage.pixels[2] == 0xff000000u);
    assert(MacCursorImage.pixels[31 * 32 + 31] == 0xff778899u);
    assert(MacCursorImage.has_invert);
    assert((MacCursorImage.invert_mask[0] & 0x20u) != 0); // x=2, y=0
    // MacCursor[4..67] stayed intact (still holds the 16x16 B&W arrow)
    assert(std::memcmp(MacCursor + 4, arrow, 32) == 0);
    // Infer hotspot (24, 29) across DrawHardwareCursor (delta = -23, -28)
    draw_cursor(loc, DP, 77, 72, 1);
    assert(loc.cursorHotX == 24 && loc.cursorHotY == 29);
    assert(MacCursorImage.hot_x == 24 && MacCursorImage.hot_y == 29);
    assert(MacCursor[2] <= 15 && MacCursor[3] <= 15); // MacCursor[2..3] never > 15

    // 3. 32x32 1-bit, 2-bit, and 4-bit indexed color cursors (ctFlags=0x8000 device table, padded rowBytes).
    const uint16 vals_dev[16] = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
    const uint32 rgbs_dev[16] = {
        0xffffff, 0x102030, 0xabcdef, 0xfedcba, 0x111111, 0x222222, 0x333333, 0x444444,
        0x555555, 0x666666, 0x777777, 0x888888, 0x999999, 0xaaaaaa, 0xbbbbbb, 0xcccccc
    };
    // 1-bit 32x32 (padded rowBytes = 8)
    uint8 img1[32 * 8] = {};
    img1[0] = 0x80u; // x=0 -> index 1
    uint8 msk1[32 * 4] = {};
    msk1[0] = 0x80u;
    setup_color_cursor(P, C, PMH, PM, BMH, BM, CTH, CTAB, IMG, MSK,
                       32, 32, 1, 8, 4, 0x8000u, 2, vals_dev, rgbs_dev, img1, msk1);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == noErr);
    assert(MacCursorImage.pixels[0] == 0xff102030u);
    assert(MacCursorImage.pixels[1] == 0x00000000u);

    // 2-bit 32x32 (rowBytes = 8)
    uint8 img2[32 * 8] = {};
    img2[0] = (1u << 6) | (2u << 4) | (3u << 2) | 0u;
    msk1[0] = 0xf0u;
    setup_color_cursor(P, C, PMH, PM, BMH, BM, CTH, CTAB, IMG, MSK,
                       32, 32, 2, 8, 4, 0x8000u, 4, vals_dev, rgbs_dev, img2, msk1);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == noErr);
    assert(MacCursorImage.pixels[0] == 0xff102030u);
    assert(MacCursorImage.pixels[1] == 0xffabcdefu);
    assert(MacCursorImage.pixels[2] == 0xfffedcbau);
    assert(MacCursorImage.pixels[3] == 0xffffffffu);

    // 4-bit 16x16 (rowBytes = 8)
    uint8 img4[16 * 8] = {};
    img4[0] = (0xau << 4) | 0x3u;
    uint8 msk4[16 * 2] = {};
    msk4[0] = 0xc0u;
    setup_color_cursor(P, C, PMH, PM, BMH, BM, CTH, CTAB, IMG, MSK,
                       16, 16, 4, 8, 2, 0x8000u, 16, vals_dev, rgbs_dev, img4, msk4);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == noErr);
    assert(MacCursorImage.width == 16 && MacCursorImage.height == 16);
    assert(MacCursorImage.pixels[0] == 0xff777777u);
    assert(MacCursorImage.pixels[1] == 0xfffedcbau);

    // Switching back to 16x16 B&W arrow after color cursor must trigger video_set_cursor()!
    uint32 prev_vsc = g_video_set_cursor_calls;
    setup_bw_cursor(P, C, PMH, PM, BMH, BM, IMG, MSK, arrow, arrow_mask);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == noErr);
    assert(g_video_set_cursor_calls == prev_vsc + 1);

    // 4. Rejection & OOB tests.
    // 4a. Null handles / baseAddrs
    WriteMacInt32(C + ciCursorPixMap, 0);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == controlErr);
    assert(hwc_rej_no_pixmap >= 1);
    setup_bw_cursor(P, C, PMH, PM, BMH, BM, IMG, MSK, arrow, arrow_mask);
    WriteMacInt32(PM + 0, 0);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == controlErr);
    setup_bw_cursor(P, C, PMH, PM, BMH, BM, IMG, MSK, arrow, arrow_mask);
    WriteMacInt32(C + ciCursorBitMask, 0);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == controlErr);
    assert(hwc_rej_no_mask >= 1);

    // 4b. Invalid dimensions (0x0, 33x32, negative right<left)
    uint8 img33[33 * 32] = {};
    uint8 msk33[5 * 32] = {};
    setup_color_cursor(P, C, PMH, PM, BMH, BM, CTH, CTAB, IMG, MSK,
                       33, 32, 8, 33, 5, 0x8000u, 4, vals_dev, rgbs_dev, img33, msk33);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == controlErr);
    assert(hwc_rej_dims >= 1);
    WriteMacInt16(PM + 12, 0); // w = 0
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == controlErr);

    // 4c. Invalid depth (16bpp direct, pixelType=16, 3bpp)
    setup_color_cursor(P, C, PMH, PM, BMH, BM, CTH, CTAB, IMG, MSK,
                       16, 16, 16, 32, 2, 0x8000u, 4, vals_dev, rgbs_dev, img32, msk32);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == controlErr);
    assert(hwc_rej_depth >= 1);
    WriteMacInt16(PM + 30, 16);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == controlErr);
    WriteMacInt16(PM + 30, 0);
    WriteMacInt16(PM + 32, 3);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == controlErr);

    // 4d. Invalid rowBytes / maskRowBytes
    setup_color_cursor(P, C, PMH, PM, BMH, BM, CTH, CTAB, IMG, MSK,
                       32, 32, 8, 16, 4, 0x8000u, 4, vals_dev, rgbs_dev, img32, msk32);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == controlErr);
    assert(hwc_rej_rowbytes >= 1);

    // 4e. Missing / invalid CTabHandle & missing pixel index
    setup_color_cursor(P, C, PMH, PM, BMH, BM, CTH, CTAB, IMG, MSK,
                       16, 16, 8, 16, 2, 0x0000u, 1, vals8, rgbs8, img32, msk32);
    // img32[1] == 3, not in 1-entry table {0}
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == controlErr);
    assert(hwc_rej_ctab >= 1);
    WriteMacInt32(PM + 42, 0);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == controlErr);

    // 4f. OOB / unmapped page on image span, ctab, pixmap
    setup_color_cursor(P, C, PMH, PM, BMH, BM, CTH, CTAB, IMG, MSK,
                       32, 32, 8, 32, 4, 0x8000u, 4, vals_dev, rgbs_dev, img32, msk32);
    g_unmapped_page[(IMG - RAM_BASE) >> 12] = true;
    uint64 prev_unres = hwc_rej_unresolved;
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == controlErr);
    assert(hwc_rej_unresolved == prev_unres + 1);
    g_unmapped_page[(IMG - RAM_BASE) >> 12] = false;
    // Truncated ColorTable right at end of RAM
    WriteMacInt32(CTH, RAM_BASE + RAM_SIZE - 10);
    assert(TestVideoControlCursor(cscSetHardwareCursor, P, &loc) == controlErr);
    assert(hwc_rej_unresolved == prev_unres + 2);

    std::printf("PASS video_cursor_decode\n");
    return 0;
}
'''


def extract_sdl3_cursor_core(video_h: str, video_sdl3_cpp: str) -> str:
    parts = []
    if "struct VideoCursorImage" in video_h:
        parts.append("enum { NS_HW_CURSOR_MAX_DIM = 32 };")
        parts.append(extract_brace_block(video_h, "struct VideoCursorImage") + ";")
    else:
        parts.append("""
enum { NS_HW_CURSOR_MAX_DIM = 32 };
struct VideoCursorImage {
    uint32 width;
    uint32 height;
    uint32 hot_x;
    uint32 hot_y;
    bool valid;
    bool has_invert;
    uint32 pixels[NS_HW_CURSOR_MAX_DIM * NS_HW_CURSOR_MAX_DIM];
    uint8 invert_mask[NS_HW_CURSOR_MAX_DIM * 4];
};
""")
    parts.append("uint8 MacCursor[68] = {16, 1};")
    parts.append("VideoCursorImage MacCursorImage = {};")
    parts.append("""
static void VideoSnapshotCursorState(VideoCursorImage *out_image, uint8 *out_mac_cursor68) {
    if (out_image)
        *out_image = MacCursorImage;
    if (out_mac_cursor68)
        std::memcpy(out_mac_cursor68, MacCursor, sizeof(MacCursor));
}
""")
    for helper_sig in (
        "static bool cursor_image_is_blank(",
        "static void cursor_image_hotspot(",
        "static void cursor_image_dimensions(",
    ):
        if helper_sig in video_sdl3_cpp:
            parts.append(extract_brace_block(video_sdl3_cpp, helper_sig))
    parts.append(extract_brace_block(video_sdl3_cpp, "static bool mac_cursor_is_blank("))
    parts.append(extract_brace_block(video_sdl3_cpp, "static void mac_cursor_hotspot("))
    if "static void mac_cursor_dimensions(" in video_sdl3_cpp:
        parts.append(extract_brace_block(video_sdl3_cpp, "static void mac_cursor_dimensions("))
    if "static void ati_compose_cursor_overlay(" in video_sdl3_cpp:
        parts.append(extract_brace_block(video_sdl3_cpp, "static void ati_compose_cursor_overlay("))
    mag_start = video_sdl3_cpp.index("static void MagBits(")
    mag_fn = extract_brace_block(video_sdl3_cpp, "static SDL_Cursor *MagCursor(")
    mag_end = video_sdl3_cpp.index(mag_fn, mag_start) + len(mag_fn)
    parts.append(video_sdl3_cpp[mag_start:mag_end])
    return "\n".join(parts)


SDL3_HARNESS_PRE = r'''
#include <SDL3/SDL.h>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef uint64_t uint64;

struct StubDriver { int VIDEO_MODE_X = 800, VIDEO_MODE_Y = 600; };
static StubDriver g_drv;
static StubDriver *drv = &g_drv;
static SDL_Window *sdl_window = nullptr;

// Intercept SDL_GetWindowSize, SDL_CreateColorCursor, and SDL_CreateCursor so we can
// inspect exact SDL_Surface ARGB32 pixels and clamped hotspots headlessly.
static int g_win_w = 800, g_win_h = 600;
static int g_color_cursor_calls = 0;
static int g_mono_cursor_calls = 0;
static int g_last_cur_w = 0, g_last_cur_h = 0, g_last_hot_x = -1, g_last_hot_y = -1;
static uint32_t g_last_surface_px[64 * 64] = {};

static bool test_GetWindowSize(SDL_Window *, int *w, int *h) { *w = g_win_w; *h = g_win_h; return true; }
static SDL_Cursor *test_CreateColorCursor(SDL_Surface *s, int hx, int hy) {
    assert(s != nullptr);
    assert(hx >= 0 && hx < s->w);
    assert(hy >= 0 && hy < s->h);
    g_color_cursor_calls++;
    g_last_cur_w = s->w;
    g_last_cur_h = s->h;
    g_last_hot_x = hx;
    g_last_hot_y = hy;
    for (int y = 0; y < s->h && y < 64; ++y) {
        const uint32_t *row = (const uint32_t *)((const uint8_t *)s->pixels + y * s->pitch);
        for (int x = 0; x < s->w && x < 64; ++x)
            g_last_surface_px[y * 64 + x] = row[x];
    }
    return (SDL_Cursor *)(uintptr_t)0x1234u;
}
static SDL_Cursor *test_CreateCursor(const Uint8 *, const Uint8 *, int w, int h, int hx, int hy) {
    assert(hx >= 0 && hx < w);
    assert(hy >= 0 && hy < h);
    g_mono_cursor_calls++;
    g_last_cur_w = w;
    g_last_cur_h = h;
    g_last_hot_x = hx;
    g_last_hot_y = hy;
    return (SDL_Cursor *)(uintptr_t)0x5678u;
}
static SDL_Surface *test_CreateSurface(int w, int h, SDL_PixelFormat fmt) {
    SDL_Surface *s = (SDL_Surface *)std::calloc(1, sizeof(SDL_Surface));
    assert(s != nullptr);
    s->w = w;
    s->h = h;
    s->format = fmt;
    s->pitch = w * (int)sizeof(uint32_t);
    s->pixels = std::calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    assert(s->pixels != nullptr);
    return s;
}
static void test_DestroySurface(SDL_Surface *s) {
    if (!s) return;
    std::free(s->pixels);
    std::free(s);
}
static void *test_SDL_calloc(size_t n, size_t sz) { return std::calloc(n, sz); }
static void test_SDL_free(void *p) { std::free(p); }
#define SDL_GetWindowSize test_GetWindowSize
#define SDL_CreateColorCursor test_CreateColorCursor
#define SDL_CreateCursor test_CreateCursor
#define SDL_CreateSurface test_CreateSurface
#define SDL_DestroySurface test_DestroySurface
#define SDL_calloc test_SDL_calloc
#define SDL_free test_SDL_free

static inline uint32_t ati_surface_rgba8888_to_argb8888(uint32_t rgba) {
    return (rgba >> 8) | (rgba << 24);
}
'''

SDL3_HARNESS_MAIN = r'''
int main() {
    // Require the L4 helpers and 32x32 overlay support to exist.
    std::memset(MacCursor, 0, sizeof(MacCursor));
    MacCursor[0] = 16; MacCursor[1] = 1;
    std::memset(&MacCursorImage, 0, sizeof(MacCursorImage));

    // 1. 32x32 color cursor via MagCursor -> SDL_CreateColorCursor with clamped hotspot.
    MacCursorImage.valid = true;
    MacCursorImage.width = 32;
    MacCursorImage.height = 32;
    MacCursorImage.hot_x = 99; // out-of-range must be clamped to 31
    MacCursorImage.hot_y = 25;
    MacCursorImage.pixels[0] = 0xffaa5500u;
    MacCursorImage.pixels[31 * 32 + 31] = 0xff00ff88u;
    int hx = -1, hy = -1;
    mac_cursor_hotspot(hx, hy);
    assert(hx == 31 && hy == 25);
    assert(!mac_cursor_is_blank());
    int dw = 0, dh = 0;
    mac_cursor_dimensions(dw, dh);
    assert(dw == 32 && dh == 32);

    g_win_w = 800; g_win_h = 600;
    SDL_Cursor *cur = MagCursor(true);
    assert(cur != nullptr);
    assert(g_color_cursor_calls == 1 && g_mono_cursor_calls == 0);
    assert(g_last_cur_w == 32 && g_last_cur_h == 32);
    assert(g_last_hot_x == 31 && g_last_hot_y == 25);
    assert(g_last_surface_px[0] == 0xffaa5500u);
    assert(g_last_surface_px[31 * 64 + 31] == 0xff00ff88u);

    // 2. ATI software cursor overlay compositing for 32x32 color + invert + edge clipping.
    MacCursorImage.hot_x = 4;
    MacCursorImage.hot_y = 4;
    MacCursorImage.has_invert = true;
    MacCursorImage.pixels[5 * 32 + 5] = 0xff000000u;
    MacCursorImage.invert_mask[5 * 4 + (5 >> 3)] |= (uint8)(0x80u >> (5 & 7));

    uint32_t fb[64 * 64];
    for (int i = 0; i < 64 * 64; ++i)
        fb[i] = 0x102030ffu; // RGBA8888: R=0x10, G=0x20, B=0x30, A=0xff -> ARGB 0xff102030
    SDL_Surface fake_surface = {};
    fake_surface.w = 64;
    fake_surface.h = 64;
    fake_surface.pitch = 64 * sizeof(uint32_t);
    fake_surface.pixels = fb;

    uint32_t overlay[32 * 32] = {};
    int out_w = 0, out_h = 0, draw_x = 0, draw_y = 0;
    ati_compose_cursor_overlay(&fake_surface, 10, 10, overlay, &out_w, &out_h, &draw_x, &draw_y);
    assert(out_w == 32 && out_h == 32);
    assert(draw_x == 6 && draw_y == 6);
    assert(overlay[0] == 0xffaa5500u);
    assert(overlay[1] == 0x00000000u);
    assert(overlay[5 * 32 + 5] == ((~0xff102030u) | 0xff000000u));
    assert(overlay[31 * 32 + 31] == 0xff00ff88u);

    // 3. Pre-L4 fallback (!MacCursorImage.valid) uses MacCursor[68] 16x16.
    std::memset(&MacCursorImage, 0, sizeof(MacCursorImage));
    MacCursor[2] = 2; MacCursor[3] = 3;
    MacCursor[4] = 0x80u; MacCursor[36] = 0xc0u;
    cur = MagCursor(true);
    assert(cur != nullptr);
    assert(g_mono_cursor_calls == 1);
    assert(g_last_cur_w == 16 && g_last_cur_h == 16);
    assert(g_last_hot_x == 2 && g_last_hot_y == 3);

    std::printf("PASS sdl3_cursor_render\n");
    return 0;
}
'''


def extract_snapshot_cursor_core(video_h: str, snapshot_rt_cpp: str) -> str:
    parts = []
    if "struct VideoCursorImage" in video_h:
        parts.append("enum { NS_HW_CURSOR_MAX_DIM = 32 };")
        parts.append(extract_brace_block(video_h, "struct VideoCursorImage") + ";")
    else:
        parts.append("""
enum { NS_HW_CURSOR_MAX_DIM = 32 };
struct VideoCursorImage {
    uint32 width;
    uint32 height;
    uint32 hot_x;
    uint32 hot_y;
    bool valid;
    bool has_invert;
    uint32 pixels[NS_HW_CURSOR_MAX_DIM * NS_HW_CURSOR_MAX_DIM];
    uint8 invert_mask[NS_HW_CURSOR_MAX_DIM * 4];
};
""")
    parts.append("""
static VideoCursorImage MacCursorImage = {};
static uint8 MacCursor[68] = {16, 1};
static void VideoSnapshotCursorState(VideoCursorImage *out_image, uint8 *out_mac_cursor68) {
    if (out_image)
        *out_image = MacCursorImage;
    if (out_mac_cursor68)
        std::memcpy(out_mac_cursor68, MacCursor, sizeof(MacCursor));
}
static void VideoCommitCursorState(const VideoCursorImage &image, const uint8 *mac_cursor68) {
    if (mac_cursor68)
        std::memcpy(MacCursor, mac_cursor68, sizeof(MacCursor));
    MacCursorImage = image;
}
""")
    parts.append(extract_brace_block(snapshot_rt_cpp, "static bool SerializeHleDriversSection("))
    parts.append(extract_brace_block(snapshot_rt_cpp, "static bool RestoreHleDriversSection("))
    return "\n".join(parts)


SNAPSHOT_HARNESS_PRE = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

typedef uint8_t uint8;
typedef int8_t int8;
typedef uint16_t uint16;
typedef int16_t int16;
typedef uint32_t uint32;
typedef int32_t int32;
typedef uint64_t uint64;

#include "vm_snapshot.h"
#include "device_state_codec.h"
using namespace vm_snapshot;

#define NS_VMODES_CAPACITY 256
enum { DIS_INVALID = 0, DIS_WINDOW = 2 };
struct VideoInfo { int viType; uint32 viRowBytes; uint16 viXsize, viYsize; uint32 viAppleMode, viAppleID; };
struct rgb_color { uint8 red, green, blue; };
struct VidLocals {
    uint16 saveMode; uint32 saveData; uint16 savePage; uint32 saveBaseAddr;
    uint32 gammaTable; uint32 maxGammaTableSize; uint32 saveVidParms;
    bool luminanceMapping; bool cursorHardware; int32 cursorX, cursorY;
    uint32 cursorVisible, cursorSet; bool cursorHotFlag; uint8 cursorHotX, cursorHotY;
    uint32 vslServiceID; bool interruptsEnabled; uint32 regEntryID;
};
struct AudioStatusT { uint32 sample_rate, sample_size, channels, mixer; int32 num_sources; };
static VideoInfo VModes[NS_VMODES_CAPACITY] = {{DIS_WINDOW, 3200, 800, 600, 0x85, 0x83}, {DIS_INVALID, 0, 0, 0, 0, 0}};
static int cur_mode = 0;
static uint32 screen_base = 0x50000000u;
static bool video_activated = true;
static int display_type = DIS_WINDOW;
static rgb_color mac_pal[256] = {};
static rgb_color mac_gamma[256] = {};
static VidLocals *private_data = nullptr;
static AudioStatusT AudioStatus = {44100, 16, 2, 0, 0};
static uint32 audio_data = 0;
static bool audio_open = false;
static bool ether_driver_opened = false;
static std::vector<uint32> audio_sample_rates = {44100};
static std::vector<uint32> audio_sample_sizes = {16};
static std::vector<uint32> audio_channel_counts = {2};
static struct {
    bool (*emu_lowmem_is_coherent)() = nullptr;
    uint64 (*emu_lowmem_base)() = nullptr;
    bool (*s1_low_armed)() = nullptr;
} g_host;
static std::string NormalizedNetworkMode() { return "none"; }
static void EtherGetMacAddress(uint8 *m) { std::memset(m, 0, 6); }
static bool EtherSaveSnapshotState(uint8 *, size_t, size_t *out) { *out = 0; return true; }
static bool EtherLoadSnapshotState(const uint8 *, size_t, const uint8 *) { return true; }
static void EtherSetMacAddress(const uint8 *) {}
static bool VideoSaveNdrvSnapshotState(uint8 *, size_t, size_t *out) { *out = 0; return true; }
static bool VideoLoadNdrvSnapshotState(const uint8 *, size_t) { return true; }
static bool VideoSwitchToCurrentModeForSnapshot() { return true; }
static void video_set_palette() {}
static void video_set_gamma(int) {}
static bool video_can_change_cursor() { return true; }
static uint32 g_snapshot_set_cursor_calls = 0;
static void video_set_cursor() { g_snapshot_set_cursor_calls++; }
static bool ss_extfs_save_cnids(uint8 *, size_t, size_t *out) { *out = 0; return true; }
static bool ss_extfs_load_cnids(const uint8 *, size_t) { return true; }
static bool PrefsFindBool(const char *) { return true; }
static bool audio_get_main_mute() { return false; }
static uint32 audio_get_main_volume() { return 0; }
static bool audio_get_speaker_mute() { return false; }
static uint32 audio_get_speaker_volume() { return 0; }
static void audio_set_sample_rate(int) {}
static void audio_set_sample_size(int) {}
static void audio_set_channels(int) {}
static void audio_set_main_mute(bool) {}
static void audio_set_main_volume(uint32) {}
static void audio_set_speaker_mute(bool) {}
static void audio_set_speaker_volume(uint32) {}
static void AudioExit() {}
'''

SNAPSHOT_HARNESS_MAIN = r'''
static std::vector<uint8_t> build_pre_l4_hle_payload(uint32_t ver, const uint8_t *cursor68) {
    ByteWriter bw;
    bw.WriteU32LE(ver);
    bw.WriteU32LE(0u); // cur_mode
    bw.WriteU32LE(0x50000000u); // screen_base
    bw.WriteU8(1u); // video_activated
    bw.WriteU32LE(DIS_WINDOW);
    for (int i = 0; i < 256 * 3; ++i) bw.WriteU8(0);
    for (int i = 0; i < 256 * 3; ++i) bw.WriteU8(0);
    bw.WriteBytes(cursor68, 68);
    bw.WriteU8(0u); // has_priv
    // Audio
    bw.WriteU32LE(44100u); bw.WriteU32LE(16u); bw.WriteU32LE(2u); bw.WriteU32LE(0u); bw.WriteU32LE(0u);
    bw.WriteU8(0u); bw.WriteU32LE(0u); bw.WriteU8(0u); bw.WriteU32LE(0u); bw.WriteU32LE(0u); bw.WriteU8(0u);
    // Ether + lowmem
    uint8 mac[6] = {};
    bw.WriteBytes(mac, 6);
    bw.WriteString("none");
    bw.WriteU8(0u); bw.WriteU8(0u); bw.WriteU8(0u);
    if (ver >= 2u) {
        bw.WriteU32LE(0u); bw.WriteU32LE(0u); bw.WriteU32LE(0u); bw.WriteU32LE(0u);
    }
    return bw.TakeBytes();
}

int main() {
    // 1. Pre-L4 v1 and v2 snapshot payloads restore cleanly, keep MacCursor[68], clear MacCursorImage.
    uint8 old_cur[68] = {16, 1, 5, 7};
    for (int i = 4; i < 68; ++i) old_cur[i] = (uint8)(i ^ 0x5au);

    for (uint32_t ver : {1u, 2u}) {
        MacCursorImage.valid = true;
        MacCursorImage.width = 32;
        MacCursorImage.height = 32;
        MacCursorImage.pixels[0] = 0xdeadbeefu;
        std::memset(MacCursor, 0, sizeof(MacCursor));
        TlvSection sec(SectionId::kHleDrivers, 1u, build_pre_l4_hle_payload(ver, old_cur));
        bool emu_split = false, s1_armed = false;
        std::vector<uint8_t> s1a_tail;
        std::string err;
        assert(RestoreHleDriversSection(sec, &emu_split, &s1_armed, &s1a_tail, nullptr, &err));
        assert(std::memcmp(MacCursor, old_cur, sizeof(MacCursor)) == 0);
        assert(!MacCursorImage.valid);
    }

    // 2. L4 round-trip saves & restores both MacCursor[68] and 32x32 color MacCursorImage.
    MacCursorImage.valid = true;
    MacCursorImage.width = 32;
    MacCursorImage.height = 32;
    MacCursorImage.hot_x = 27;
    MacCursorImage.hot_y = 19;
    MacCursorImage.has_invert = true;
    std::memset(MacCursorImage.invert_mask, 0, sizeof(MacCursorImage.invert_mask));
    MacCursorImage.invert_mask[10 * 4 + 2] = 0x55u;
    for (int i = 0; i < 32 * 32; ++i)
        MacCursorImage.pixels[i] = 0xff000000u | (uint32_t)(i * 0x010101u);

    std::vector<uint8_t> l4_bytes;
    std::string err;
    assert(SerializeHleDriversSection(&l4_bytes, &err));
    // Verify ver >= 3 in serialized stream and MacCursor[68] preserved verbatim.
    assert(l4_bytes.size() > 4 && l4_bytes[0] >= 3u);

    const VideoCursorImage expected_img = MacCursorImage;
    std::memset(MacCursor, 0, sizeof(MacCursor));
    std::memset(&MacCursorImage, 0, sizeof(MacCursorImage));

    TlvSection l4_sec(SectionId::kHleDrivers, 1u, l4_bytes);
    bool emu_split = false, s1_armed = false;
    std::vector<uint8_t> s1a_tail;
    assert(RestoreHleDriversSection(l4_sec, &emu_split, &s1_armed, &s1a_tail, nullptr, &err));
    assert(std::memcmp(MacCursor, old_cur, sizeof(MacCursor)) == 0);
    assert(MacCursorImage.valid);
    assert(MacCursorImage.width == 32 && MacCursorImage.height == 32);
    assert(MacCursorImage.hot_x == 27 && MacCursorImage.hot_y == 19);
    assert(MacCursorImage.has_invert);
    assert(std::memcmp(MacCursorImage.invert_mask, expected_img.invert_mask, 32 * 4) == 0);
    assert(std::memcmp(MacCursorImage.pixels, expected_img.pixels, sizeof(expected_img.pixels)) == 0);

    // 3. Truncated L4 cursor tail fails closed without clobbering live state.
    std::vector<uint8_t> bad_bytes = l4_bytes;
    bad_bytes.resize(bad_bytes.size() - 5);
    TlvSection bad_sec(SectionId::kHleDrivers, 1u, bad_bytes);
    assert(!RestoreHleDriversSection(bad_sec, &emu_split, &s1_armed, &s1a_tail, nullptr, &err));
    assert(MacCursorImage.width == 32 && MacCursorImage.hot_x == 27);

    std::printf("PASS snapshot_cursor_compat\n");
    return 0;
}
'''


class HwCursorColorTests(unittest.TestCase):
    def _compile_and_run(self, name: str, cpp_source: str, extra_sources: list[Path] | None = None,
                         extra_flags: list[str] | None = None) -> None:
        with tempfile.TemporaryDirectory(prefix=f"{name}-") as td:
            tmpdir = Path(td)
            cpp = tmpdir / f"{name}.cpp"
            exe = tmpdir / name
            cpp.write_text(cpp_source, encoding="utf-8")
            cmd = [
                *_cxx(),
                "-std=c++17",
                "-O1",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsanitize=address,undefined",
                *(extra_flags or []),
                "-I", str(SRC_INCLUDE),
                "-I", str(SHARED_INCLUDE),
                "-o", str(exe),
                str(cpp),
                *(str(p) for p in (extra_sources or [])),
            ]
            cc = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(cc.returncode, 0, f"{name} compile failed:\n{cc.stdout}\n{cc.stderr}")
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, f"{name} failed:\n{run.stdout}\n{run.stderr}")

    def test_video_cursor_decode_and_bounds(self):
        video_h = VIDEO_H.read_text(encoding="utf-8")
        video_cpp = VIDEO_CPP.read_text(encoding="utf-8")
        core = extract_video_cursor_core(video_h, video_cpp)
        self._compile_and_run("video_cursor", VIDEO_HARNESS_PRE + core + VIDEO_HARNESS_MAIN)

    def test_sdl3_color_cursor_and_ati_overlay(self):
        sdl3_cflags = _sdl3_cflags(self)
        video_h = VIDEO_H.read_text(encoding="utf-8")
        sdl3_cpp = VIDEO_SDL3_CPP.read_text(encoding="utf-8")
        self.assertIn("SDL_CreateColorCursor", sdl3_cpp,
                      "video_sdl3.cpp lacks SDL_CreateColorCursor for 32x32/color cursors")
        self.assertIn("ati_compose_cursor_overlay", sdl3_cpp,
                      "video_sdl3.cpp lacks ati_compose_cursor_overlay for 32x32 ATI cursor plane")
        self.assertIn("VideoSnapshotCursorState", sdl3_cpp,
                      "video_sdl3.cpp must snapshot MacCursorImage under mutex")
        vsc_body = extract_brace_block(sdl3_cpp, "void video_set_cursor(")
        self.assertIn("run_sdl_main_sync", vsc_body,
                      "video_set_cursor must hop sdl_cursor updates to the SDL main thread")
        core = extract_sdl3_cursor_core(video_h, sdl3_cpp)
        self._compile_and_run(
            "sdl3_cursor",
            SDL3_HARNESS_PRE + core + SDL3_HARNESS_MAIN,
            extra_flags=sdl3_cflags,
        )

    def test_snapshot_pre_l4_compat_and_l4_roundtrip(self):
        video_h = VIDEO_H.read_text(encoding="utf-8")
        snap_rt = SNAPSHOT_RT_CPP.read_text(encoding="utf-8")
        core = extract_snapshot_cursor_core(video_h, snap_rt)
        self._compile_and_run(
            "snapshot_cursor",
            SNAPSHOT_HARNESS_PRE + core + SNAPSHOT_HARNESS_MAIN,
            extra_sources=[SNAPSHOT_CPP],
        )

    def test_concurrent_cursor_snapshot_tsan_race_free(self):
        sdl3_cflags = _sdl3_cflags(self)
        video_h = VIDEO_H.read_text(encoding="utf-8")
        video_cpp = VIDEO_CPP.read_text(encoding="utf-8")
        sdl3_cpp = VIDEO_SDL3_CPP.read_text(encoding="utf-8")

        sdl3_helpers = "\n".join([
            extract_brace_block(sdl3_cpp, "static bool cursor_image_is_blank("),
            extract_brace_block(sdl3_cpp, "static void cursor_image_hotspot("),
            extract_brace_block(sdl3_cpp, "static void cursor_image_dimensions("),
            extract_brace_block(sdl3_cpp, "static void ati_compose_cursor_overlay("),
        ])
        tsan_pre = r'''
#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
static inline uint32_t ati_surface_rgba8888_to_argb8888(uint32_t rgba) {
    return (rgba >> 8) | (rgba << 24);
}
'''
        tsan_main = r'''
int main() {
    std::memset(MacCursor, 0, sizeof(MacCursor));
    MacCursor[0] = 16; MacCursor[1] = 1;
    std::memset(&MacCursorImage, 0, sizeof(MacCursorImage));

    std::atomic<bool> stop{false};
    auto make_color = [](int dim, uint32_t color, uint32_t hx, uint32_t hy) {
        VideoCursorImage img = {};
        img.valid = true;
        img.width = (uint32_t)dim;
        img.height = (uint32_t)dim;
        img.hot_x = hx;
        img.hot_y = hy;
        img.has_invert = (dim == 32);
        for (int i = 0; i < dim * dim; ++i)
            img.pixels[i] = color;
        if (img.has_invert) {
            img.pixels[0] = 0u;
            img.invert_mask[0] = 0x80u;
        }
        return img;
    };
    const VideoCursorImage img16 = make_color(16, 0xffaa1122u, 3u, 4u);
    const VideoCursorImage img32 = make_color(32, 0xff33cc44u, 27u, 29u);

    std::thread writer([&]() {
        uint8_t bw[68] = {16, 1, 2, 2};
        for (int iter = 0; iter < 5000; ++iter) {
            const bool odd = (iter & 1) != 0;
            std::memset(bw + 4, odd ? 0xff : 0x55, 64);
            bw[2] = odd ? 2 : 12;
            bw[3] = odd ? 2 : 11;
            VideoCommitCursorState(odd ? img32 : img16, bw);
        }
        stop.store(true, std::memory_order_release);
    });

    auto reader_fn = [&]() {
        uint32_t overlay[NS_HW_CURSOR_MAX_DIM * NS_HW_CURSOR_MAX_DIM];
        uint32_t fb[NS_HW_CURSOR_MAX_DIM * NS_HW_CURSOR_MAX_DIM];
        for (int i = 0; i < NS_HW_CURSOR_MAX_DIM * NS_HW_CURSOR_MAX_DIM; ++i)
            fb[i] = 0x102030ffu;
        SDL_Surface surf = {};
        surf.w = NS_HW_CURSOR_MAX_DIM;
        surf.h = NS_HW_CURSOR_MAX_DIM;
        surf.pitch = NS_HW_CURSOR_MAX_DIM * (int)sizeof(uint32_t);
        surf.pixels = fb;

        while (!stop.load(std::memory_order_acquire)) {
            VideoCursorImage snap = {};
            uint8_t bw[68] = {};
            VideoSnapshotCursorState(&snap, bw);
            const bool blank = cursor_image_is_blank(snap, bw);
            int hx = -1, hy = -1, dw = 0, dh = 0;
            cursor_image_hotspot(snap, bw, blank, hx, hy);
            cursor_image_dimensions(snap, blank, dw, dh);
            assert(dw == dh && (dw == 16 || dw == 32));
            if (snap.valid) {
                assert(snap.width == snap.height);
                assert(snap.width == 16u || snap.width == 32u);
                if (snap.width == 16u) {
                    assert(snap.hot_x == 3u && snap.hot_y == 4u && !snap.has_invert);
                    assert(hx == 3 && hy == 4 && snap.pixels[15] == 0xffaa1122u);
                } else {
                    assert(snap.hot_x == 27u && snap.hot_y == 29u && snap.has_invert);
                    assert(hx == 27 && hy == 29 && snap.pixels[32 * 32 - 1] == 0xff33cc44u);
                }
            }
            int ow = 0, oh = 0, dx = 0, dy = 0;
            ati_compose_cursor_overlay(&surf, 20, 20, overlay, &ow, &oh, &dx, &dy);
            assert(ow == oh && (ow == 16 || ow == 32));
        }
    };
    std::thread reader1(reader_fn);
    std::thread reader2(reader_fn);
    writer.join();
    reader1.join();
    reader2.join();
    std::printf("PASS concurrent_cursor_tsan\n");
    return 0;
}
'''
        tsan_src = "\n".join([
            tsan_pre,
            "enum { NS_HW_CURSOR_MAX_DIM = 32 };",
            extract_brace_block(video_h, "struct VideoCursorImage") + ";",
            "static std::mutex s_cursor_state_mutex;",
            "uint8 MacCursor[68] = {16, 1};",
            "VideoCursorImage MacCursorImage = {};",
            extract_brace_block(video_cpp, "void VideoSnapshotCursorState("),
            extract_brace_block(video_cpp, "void VideoCommitCursorState("),
            sdl3_helpers,
            tsan_main,
        ])
        with tempfile.TemporaryDirectory(prefix="cursor_tsan-") as td:
            tmpdir = Path(td)
            cpp = tmpdir / "cursor_tsan.cpp"
            exe = tmpdir / "cursor_tsan"
            cpp.write_text(tsan_src, encoding="utf-8")
            cmd = [
                *_cxx(),
                "-std=c++17",
                "-O1",
                "-g",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsanitize=thread",
                "-pthread",
                *sdl3_cflags,
                "-I", str(SRC_INCLUDE),
                "-I", str(SHARED_INCLUDE),
                "-o", str(exe),
                str(cpp),
            ]
            cc = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(cc.returncode, 0, f"cursor_tsan compile failed:\n{cc.stdout}\n{cc.stderr}")
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, f"cursor_tsan failed:\n{run.stdout}\n{run.stderr}")

    def test_vnc_cursor_concurrent_rebuild_tsan(self):
        vnc_cpp = (REPO_ROOT / "shared" / "SDL" / "vnc_server.cpp").read_text(encoding="utf-8")

        # 1. Source contract: persistent lifecycle mutex exists and protects cursor calls + teardown/setup.
        self.assertIn("vnc_lifecycle_mutex", vnc_cpp, "vnc_server.cpp missing vnc_lifecycle_mutex")
        for fn in (
            "static void vnc_shutdown_server()",
            "static bool vnc_ensure_server(",
            "void VNCServerSetCursorImage(",
            "void VNCServerSetCursorPosition(",
        ):
            self.assertIn("vnc_lifecycle_mutex", extract_brace_block(vnc_cpp, fn), f"{fn} missing vnc_lifecycle_mutex")

        # 2. Extract real lifecycle & cursor functions and stress under TSan.
        extracted = "\n\n".join([
            extract_brace_block(vnc_cpp, "static void vnc_shutdown_server()"),
            extract_brace_block(vnc_cpp, "static void vnc_apply_server_format("),
            extract_brace_block(vnc_cpp, "static bool vnc_resize_in_place("),
            extract_brace_block(vnc_cpp, "static bool vnc_ensure_server("),
            extract_brace_block(vnc_cpp, "void VNCServerShutdown()"),
            extract_brace_block(vnc_cpp, "static inline void vnc_cursor_arm_report("),
            extract_brace_block(vnc_cpp, "static void vnc_mark_cursor_moved("),
            extract_brace_block(vnc_cpp, "void VNCServerSetCursorImage("),
            extract_brace_block(vnc_cpp, "void VNCServerSetCursorPosition("),
        ])

        has_worker_state = "struct VNCWorkerState" in vnc_cpp
        worker_state_decl = extract_brace_block(vnc_cpp, "struct VNCWorkerState") + ";\nstatic VNCWorkerState *vnc_worker_ctx = NULL;\n" if has_worker_state else ""
        counters_block = vnc_cpp[vnc_cpp.index("static uint64_t vnc_cursor_images"):vnc_cpp.index("static void vnc_cursor_report(")] if "static uint64_t vnc_cursor_images" in vnc_cpp else vnc_cpp[vnc_cpp.index("static std::atomic<uint64_t> vnc_cursor_images"):vnc_cpp.index("static void vnc_cursor_report(")]

        tsan_vnc = r'''
#include <arpa/inet.h>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <recursive_mutex_placeholder>
#include <thread>
#include <vector>

#define HAVE_LIBVNCSERVER 1
#define SDL_VERSION_ATLEAST(a,b,c) 0
typedef uint8_t uint8;
typedef uint32_t Uint32;
struct SDL_Rect { int x, y, w, h; };
typedef int VNCSourceByteOrder;
enum { VNC_SOURCE_SURFACE_MASKS = 0 };
enum { KMOD_NONE = 0 };
typedef int SDL_Keymod;
#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif

struct SDL_mutex { std::mutex m; };
struct SDL_cond { std::condition_variable cv; };
struct SDL_Thread { std::thread t; };
static SDL_mutex *SDL_CreateMutex() { return new SDL_mutex(); }
static void SDL_DestroyMutex(SDL_mutex *m) { delete m; }
static int SDL_LockMutex(SDL_mutex *m) { m->m.lock(); return 0; }
static int SDL_UnlockMutex(SDL_mutex *m) { m->m.unlock(); return 0; }
static SDL_cond *SDL_CreateCond() { return new SDL_cond(); }
static void SDL_DestroyCond(SDL_cond *c) { delete c; }
static void SDL_CondSignal(SDL_cond *c) { c->cv.notify_all(); }
static int SDL_CondWaitTimeout(SDL_cond *c, SDL_mutex *m, uint32_t ms) {
    std::unique_lock<std::mutex> lk(m->m, std::adopt_lock);
    c->cv.wait_for(lk, std::chrono::milliseconds(ms));
    lk.release();
    return 0;
}
typedef int (*SDL_ThreadFunction)(void *);
static SDL_Thread *SDL_CreateThread(SDL_ThreadFunction fn, const char *, void *arg) {
    auto *th = new SDL_Thread();
    th->t = std::thread([fn, arg]() { fn(arg); });
    return th;
}
static void SDL_WaitThread(SDL_Thread *th, int *) {
    if (th) { if (th->t.joinable()) th->t.join(); delete th; }
}

#define LOCK(m) (m).lock()
#define UNLOCK(m) (m).unlock()
#define TSIGNAL(c) (c).notify_all()

struct rfbCursor {
    unsigned char *source;
    unsigned char *mask;
    unsigned short width, height, xhot, yhot;
    unsigned short foreRed, foreGreen, foreBlue;
    unsigned short backRed, backGreen, backBlue;
    int cleanup, cleanupSource, cleanupMask, cleanupRichSource;
};
typedef rfbCursor *rfbCursorPtr;

struct rfbClientRec {
    std::mutex updateMutex;
    std::condition_variable updateCond;
    int cursorWasMoved;
};
typedef rfbClientRec *rfbClientPtr;

struct rfbClientIterator {
    rfbClientPtr cl;
    bool done;
};
typedef rfbClientIterator *rfbClientIteratorPtr;

struct rfbServerFormat {
    int bitsPerPixel, depth, bigEndian, trueColour;
    int redMax, greenMax, blueMax, redShift, greenShift, blueShift;
};
struct rfbScreenInfo {
    rfbServerFormat serverFormat;
    int handleEventsEagerly;
    char *desktopName;
    int alwaysShared, autoPort, port;
    uint32_t listenInterface;
    int ipv6port;
    char *frameBuffer;
    void *kbdAddEvent;
    void *ptrAddEvent;
    void *newClientHook;
    void *setXCutText;
    void *displayHook;
    void *displayFinishedHook;
    std::mutex cursorMutex;
    int cursorX, cursorY;
    rfbCursorPtr cursor;
    rfbClientRec fake_client;
};
typedef rfbScreenInfo *rfbScreenInfoPtr;

static rfbScreenInfoPtr rfbGetScreen(int *, char **, int, int, int, int, int) {
    return new rfbScreenInfo{};
}
static void rfbInitServer(rfbScreenInfoPtr) {}
static void rfbShutdownServer(rfbScreenInfoPtr, int) {}
static void rfbScreenCleanup(rfbScreenInfoPtr s) {
    if (s && s->cursor) {
        free(s->cursor->source);
        free(s->cursor->mask);
        free(s->cursor);
    }
    delete s;
}
static void rfbNewFramebuffer(rfbScreenInfoPtr s, char *fb, int, int, int, int, int) { s->frameBuffer = fb; }
static rfbClientIteratorPtr rfbGetClientIterator(rfbScreenInfoPtr s) {
    auto *it = new rfbClientIterator{s ? &s->fake_client : nullptr, false};
    return it;
}
static rfbClientPtr rfbClientIteratorNext(rfbClientIteratorPtr it) {
    if (!it || it->done) return nullptr;
    it->done = true;
    return it->cl;
}
static void rfbReleaseClientIterator(rfbClientIteratorPtr it) { delete it; }
static void rfbSetTranslateFunction(rfbClientPtr) {}
static void rfbMarkRectAsModified(rfbScreenInfoPtr s, int, int, int, int) {
    volatile char *p = s->frameBuffer;
    (void)p;
}
static void rfbSetCursor(rfbScreenInfoPtr s, rfbCursorPtr c) {
    if (s->cursor) {
        free(s->cursor->source);
        free(s->cursor->mask);
        free(s->cursor);
    }
    s->cursor = c;
}

static bool vnc_enabled = true;
static int vnc_port = 5900;
static rfbScreenInfoPtr vnc_server = NULL;
static SDL_Keymod vnc_mod_state = KMOD_NONE;
static std::vector<uint8_t> vnc_framebuffer;
static std::vector<uint8_t> vnc_snapshot;
static int vnc_width = 0, vnc_height = 0;
static int vnc_pointer_x = 0, vnc_pointer_y = 0, vnc_pointer_buttons = 0;
static SDL_Thread *vnc_thread = NULL;
static SDL_mutex *vnc_mutex = NULL;
static SDL_mutex *vnc_server_mutex = NULL;
static uint64_t vnc_resize_generation = 0;
static SDL_cond *vnc_cond = NULL;
static std::atomic<bool> vnc_thread_quit{false};
static int vnc_snapshot_pitch = 0, vnc_snapshot_bpp = 0;
static bool vnc_pending_frame = false;
static SDL_Rect vnc_pending_rect = {0, 0, 0, 0};
static bool vnc_full_update_pending = false;
static uint64_t vnc_published_refresh_generation = 0;
static bool vnc_frame_lifecycle_enabled = false;
static struct {} vnc_qemu_extension;
static void *vnc_keyboard_callback = nullptr;
static void *vnc_pointer_callback = nullptr;
static void *vnc_frame_new_client = nullptr;
static void *vnc_frame_cut_text = nullptr;
static void *vnc_frame_display = nullptr;
static void *vnc_frame_display_finished = nullptr;
static void vnc_frame_lifecycle_init() {}
static void rfbRegisterProtocolExtension(void *) {}
static void vnc_cursor_report(void) {}
'''
        tsan_vnc = tsan_vnc.replace("#include <recursive_mutex_placeholder>\n", "")
        if "static std::recursive_mutex vnc_reconfig_mutex;" in vnc_cpp:
            tsan_vnc += "static std::recursive_mutex vnc_reconfig_mutex;\n"
        if "static std::mutex vnc_lifecycle_mutex;" in vnc_cpp:
            tsan_vnc += "static std::mutex vnc_lifecycle_mutex;\n"
        tsan_vnc += worker_state_decl + counters_block + r'''
static void vnc_cursor_arm_report(void);
static int vnc_thread_func(void *arg) {
'''
        if has_worker_state:
            tsan_vnc += r'''
    VNCWorkerState *ctx = static_cast<VNCWorkerState *>(arg);
    SDL_mutex *w_mutex = ctx->mutex;
    SDL_mutex *w_server_mutex = ctx->server_mutex;
    SDL_cond *w_cond = ctx->cond;
    rfbScreenInfoPtr w_server = ctx->server;
    while (!vnc_thread_quit.load(std::memory_order_acquire)) {
        SDL_LockMutex(w_mutex);
        if (!vnc_thread_quit.load(std::memory_order_relaxed))
            SDL_CondWaitTimeout(w_cond, w_mutex, 2);
        SDL_UnlockMutex(w_mutex);
        if (w_server_mutex) SDL_LockMutex(w_server_mutex);
        rfbMarkRectAsModified(w_server, 0, 0, 1, 1);
        if (w_server_mutex) SDL_UnlockMutex(w_server_mutex);
    }
    return 0;
}
'''
        else:
            tsan_vnc += r'''
    (void)arg;
    while (!vnc_thread_quit.load(std::memory_order_acquire)) {
        SDL_LockMutex(vnc_mutex);
        if (!vnc_thread_quit.load(std::memory_order_relaxed))
            SDL_CondWaitTimeout(vnc_cond, vnc_mutex, 2);
        SDL_UnlockMutex(vnc_mutex);
        if (vnc_server_mutex) SDL_LockMutex(vnc_server_mutex);
        rfbMarkRectAsModified(vnc_server, 0, 0, 1, 1);
        if (vnc_server_mutex) SDL_UnlockMutex(vnc_server_mutex);
    }
    return 0;
}
'''
        tsan_vnc += extracted + r'''
int main() {
    std::atomic<bool> stop{false};
    uint8_t img[32] = {0xff};
    uint8_t msk[32] = {0xff};

    std::thread cursor_img([&]() {
        while (!stop.load(std::memory_order_acquire)) {
            VNCServerSetCursorImage(img, msk, 16, 16, 1, 1);
        }
    });
    std::thread cursor_pos([&]() {
        for (int i = 0; !stop.load(std::memory_order_acquire); ++i) {
            VNCServerSetCursorPosition(i & 255, i & 255, (i & 1) == 0);
        }
    });
    for (int iter = 0; iter < 40; ++iter) {
        int bpp = (iter & 1) ? 4 : 2;
        assert(vnc_ensure_server(64, 64, bpp, 64 * bpp));
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if ((iter % 5) == 0)
            VNCServerShutdown();
    }
    VNCServerShutdown();
    stop.store(true, std::memory_order_release);
    cursor_img.join();
    cursor_pos.join();
    std::printf("PASS vnc_cursor_rebuild_tsan\n");
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix="vnc_cursor_tsan-") as td:
            tmpdir = Path(td)
            cpp = tmpdir / "vnc_cursor_tsan.cpp"
            exe = tmpdir / "vnc_cursor_tsan"
            cpp.write_text(tsan_vnc, encoding="utf-8")
            cmd = [
                *_cxx(),
                "-std=c++17",
                "-O1",
                "-g",
                "-fsanitize=thread",
                "-pthread",
                "-o", str(exe),
                str(cpp),
            ]
            cc = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(cc.returncode, 0, f"vnc_cursor_tsan compile failed:\n{cc.stdout}\n{cc.stderr}")
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, f"vnc_cursor_tsan failed:\n{run.stdout}\n{run.stderr}")
            self.assertIn("PASS vnc_cursor_rebuild_tsan", run.stdout)


if __name__ == "__main__":
    unittest.main()
