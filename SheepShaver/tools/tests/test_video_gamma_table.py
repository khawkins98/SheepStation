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
    if (set_gamma(&v, t) != noErr || published != 256) return 1;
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


def run_harness(body):
    cxx = shutil.which('c++') or shutil.which('g++') or shutil.which('clang++')
    if cxx is None:
        raise unittest.SkipTest('no C++ compiler')
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = Path(tmp) / 't.cpp', Path(tmp) / 't'
        src.write_text(HARNESS.replace('@BODY@', body))
        subprocess.run([cxx, '-std=c++17', '-w', '-o', str(exe), str(src)], check=True)
        return subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)


class GammaTable(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        body = function_body((SRC / 'video.cpp').read_text(errors='replace'), 'set_gamma')
        cls.body = body if body.lstrip().startswith('{') else '{' + body + '}'

    def test_every_entry_lands_on_its_own_level(self):
        r = run_harness(self.body)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_reading_the_offset_constant_is_caught(self):
        good = 'csSave->gammaTable + gFormulaData + formula_size;'
        self.assertIn(good, self.body)
        r = run_harness(self.body.replace(good, 'csSave->gammaTable + gFormulaData + gFormulaSize;'))
        self.assertNotEqual(r.returncode, 0)


if __name__ == '__main__':
    unittest.main()
