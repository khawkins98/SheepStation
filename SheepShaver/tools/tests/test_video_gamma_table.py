#!/usr/bin/env python3
"""Run the production set_gamma() on synthetic guest gamma tables (#314).

The host copy of the table was read from gFormulaData + gFormulaSize. gFormulaSize is the header
offset of the formula size (4), not the size, so every table was read four entries late and black
was presented as the fifth entry.
"""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_hle_guest_span import function_body

SRC = Path(__file__).resolve().parents[2] / 'src'

HARNESS = r"""
#include <cstdint>
#include <cstdio>
#include <cstring>
typedef uint8_t uint8; typedef int16_t int16; typedef uint16_t uint16; typedef uint32_t uint32;
enum { noErr = 0, paramErr = -50, memFullErr = -108 };
enum { gVersion = 0, gType = 2, gFormulaSize = 4, gChanCnt = 6, gDataCnt = 8, gDataWidth = 10,
       gFormulaData = 12, SIZEOF_GammaTbl = 12 };
struct rgb_color { uint8 red, green, blue, alpha; };
struct VidLocals { uint32 gammaTable, maxGammaTableSize; };
static rgb_color mac_gamma[256];
static uint8 mem[0x8000];
static uint32 ReadMacInt8(uint32 a) { return mem[a]; }
static uint32 ReadMacInt16(uint32 a) { return mem[a] << 8 | mem[a + 1]; }
static void WriteMacInt8(uint32 a, uint32 v) { mem[a] = v; }
static void WriteMacInt16(uint32 a, uint32 v) { mem[a] = v >> 8; mem[a + 1] = v; }
static void Mac2Mac_memcpy(uint32 d, uint32 s, size_t n) { memmove(mem + d, mem + s, n); }
#define NS_HLE_SITE(x) 0
static bool hle_guest_fields_ok(int, uint32, uint32) { return true; }
static uint8 *hle_guest_span(int, uint32 a, uint32) { return mem + a; }
static bool allocate_gamma_table(VidLocals *v, uint32) { v->gammaTable = 0x4000; return true; }
static int16 gamma_table_unresolved(VidLocals *) { return paramErr; }
static uint8 max(uint32 a, uint32 b) { return a > b ? a : b; }
static int published;
static void video_set_gamma(int n) { published = n; }
static int regammas;
static void regamma_indexed_palette(const VidLocals *) { regammas++; }
static int16 set_gamma(VidLocals *csSave, uint32 gamma) @BODY@

static int run(int formula_size, int channels)
{
    memset(mem, 0xee, sizeof(mem));
    const uint32 t = 0x1000;
    WriteMacInt16(t + gVersion, 0); WriteMacInt16(t + gType, 0);
    WriteMacInt16(t + gFormulaSize, formula_size); WriteMacInt16(t + gChanCnt, channels);
    WriteMacInt16(t + gDataCnt, 256); WriteMacInt16(t + gDataWidth, 8);
    const uint32 data = t + gFormulaData + formula_size;
    for (int c = 0; c < channels; c++)
        for (int i = 0; i < 256; i++) mem[data + c * 256 + i] = i / (c + 1);
    VidLocals v = {};
    regammas = 0;
    if (set_gamma(&v, t) != noErr || published != 256 || regammas != 1) return 1;
    for (int i = 0; i < 256; i++) {
        const int g = channels == 3 ? i / 2 : i, b = channels == 3 ? i / 3 : i;
        if (mac_gamma[i].red != i || mac_gamma[i].green != g || mac_gamma[i].blue != b) {
            printf("formula=%d channels=%d entry=%d got %d/%d/%d\n", formula_size, channels, i,
                   mac_gamma[i].red, mac_gamma[i].green, mac_gamma[i].blue);
            return 1;
        }
    }
    return 0;
}
int main() { return run(0, 1) | run(0, 3) | run(6, 1) | run(6, 3); }
"""


REGAMMA = r"""
#include <cstdint>
#include <cstdio>
typedef uint8_t uint8;
struct rgb_color { uint8 red, green, blue, alpha; };
struct VidLocals { int saveMode; };
static rgb_color mac_gamma[256], mac_pal[256], pal_source[256], pal_applied[256];
static bool pal_known[256];
static bool IsDirectMode(int mode) { return mode >= 0x84; }
static int sent;
static void video_set_palette() { sent++; }
static void regamma_indexed_palette(const VidLocals *csSave) @BODY@
#define CHECK(c) if (!(c)) { printf("line %d: %s\n", __LINE__, #c); return 1; }
int main() {
    pal_known[7] = pal_known[8] = true;
    mac_gamma[0] = {9, 9, 9, 0};            // entry 0 was never set by the guest
    pal_source[7] = {200, 100, 50, 0}; mac_pal[7] = pal_applied[7] = {220, 140, 90, 0};
    pal_source[8] = {200, 100, 50, 0}; pal_applied[8] = {220, 140, 90, 0};
    mac_pal[8] = {1, 2, 3, 0};      // restored from a snapshot: source unknown
    VidLocals direct = {0x85}, indexed = {0x83};
    regamma_indexed_palette(&direct);
    CHECK(sent == 0 && mac_pal[7].red == 220);
    regamma_indexed_palette(&indexed);      // fade to black by gamma alone
    CHECK(sent == 1 && mac_pal[7].red == 0 && mac_pal[7].green == 0 && mac_pal[7].blue == 0);
    CHECK(mac_pal[8].red == 1 && mac_pal[8].blue == 3 && mac_pal[0].red == 0);
    for (int i = 0; i < 256; i++) mac_gamma[i] = {(uint8)i, (uint8)i, (uint8)i, 0};
    regamma_indexed_palette(&indexed);      // and back
    CHECK(mac_pal[7].red == 200 && mac_pal[7].green == 100 && mac_pal[7].blue == 50);
    return 0;
}
"""

SELECT = r"""
#include <cstdint>
#include <cstdio>
#include "sdl3_gamma_lut.h"
typedef uint16_t uint16;
#define SHEEPSHAVER 1
struct Mode { int viAppleMode; };
struct Driver { Mode mode; };
static Driver display, *drv;
static bool IsDirectMode(const Mode &m) { return m.viAppleMode >= 0x84; }
static uint16 last_gamma_red[256], last_gamma_green[256], last_gamma_blue[256];
static bool s_last_gamma_valid;
static Sdl3GammaLut s_gamma_lut = sdl3_gamma_lut_identity();
static void apply_gamma_ramp_locked(void) @BODY@
#define CHECK(c) if (!(c)) { printf("line %d: %s\n", __LINE__, #c); return 1; }
int main() {
    drv = &display;
    apply_gamma_ramp_locked();
    CHECK(!s_gamma_lut.non_identity);       // no guest table yet, or an ATI adapter
    for (int i = 0; i < 256; i++) last_gamma_red[i] = last_gamma_green[i] = last_gamma_blue[i] = i / 2 << 8;
    s_last_gamma_valid = true;
    const auto &curve = sdl3_rage128_output_curve();
    for (int mode = 0x80; mode <= 0x85; mode++) {
        display.mode.viAppleMode = mode;
        apply_gamma_ramp_locked();
        for (int i = 0; i < 256; i++)
            CHECK(s_gamma_lut.r[i] == curve[mode >= 0x84 ? i / 2 : i]);
    }
    return 0;
}
"""


def run_harness(body, harness=HARNESS):
    cxx = shutil.which('c++') or shutil.which('g++') or shutil.which('clang++')
    if cxx is None:
        raise unittest.SkipTest('no C++ compiler')
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = Path(tmp) / 't.cpp', Path(tmp) / 't'
        src.write_text(harness.replace('@BODY@', body))
        subprocess.run([cxx, '-std=c++17', '-w', '-I', str(SRC / 'include'), '-o', str(exe), str(src)], check=True, timeout=120)
        return subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)


def braced(path, name):
    body = function_body((SRC / path).read_text(errors='replace'), name)
    return body if body.lstrip().startswith('{') else '{' + body + '}'


class GammaTable(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.body = braced('video.cpp', 'set_gamma')

    def test_every_entry_lands_on_its_own_level(self):
        r = run_harness(self.body)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_gamma_change_alone_reaches_an_indexed_palette(self):
        r = run_harness(braced('video.cpp', 'regamma_indexed_palette'), REGAMMA)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_set_entries_records_each_color_before_and_after_gamma(self):
        """Indexed and sequential forms alike, or a gamma-only fade skips their entries."""
        text = (SRC / 'video.cpp').read_text(errors='replace')
        arm = text[text.index('// Set palette\n'):text.index('case cscSetGamma: {')]
        for branch in (arm[:arm.index('// Sequential')], arm[arm.index('// Sequential'):]):
            order = [branch.index(t) for t in (
                'luminanceMapping', 'pal_source[entry].red = red;', 'pal_source[entry].green = green;',
                'pal_source[entry].blue = blue;', 'if (do_gamma)', '(*d_pal).blue = blue;',
                'pal_applied[entry] = *d_pal;', 'pal_known[entry] = true;')]
            self.assertEqual(order, sorted(order))

    def test_curve_covers_every_depth_and_ramp_only_direct_ones(self):
        r = run_harness(braced('SDL/video_sdl3.cpp', 'apply_gamma_ramp_locked'), SELECT)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_snapshot_restore_skips_the_empty_ati_table(self):
        text = (SRC / 'Unix/vm_snapshot_runtime.cpp').read_text()
        self.assertRegex(text, r'adapter != "r100" && adapter != "rage128"\)\s*video_set_gamma\(256\);')
        self.assertEqual(text.count('video_set_gamma('), 1)

    def test_reading_the_offset_constant_is_caught(self):
        good = 'csSave->gammaTable + gFormulaData + formula_size;'
        self.assertIn(good, self.body)
        r = run_harness(self.body.replace(good, 'csSave->gammaTable + gFormulaData + gFormulaSize;'))
        self.assertNotEqual(r.returncode, 0)


if __name__ == '__main__':
    unittest.main()
