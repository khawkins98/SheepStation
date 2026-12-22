#!/usr/bin/env python3
"""Red/regression test for AudioGetInfo('cmfa') (siCompressionFactor) in shared/audio.cpp.

Exercises the actual audio_info_extent(), AudioGetInfo(), and AudioDispatch() bodies
from shared/audio.cpp when AudioStatus.mixer == 0 and AudioStatus.mixer != 0,
including #1967 guest-bounds refusal.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
INC = ROOT / "SheepShaver/src/include"
AUDIO_CPP = ROOT / "SheepShaver/src/audio.cpp"
AUDIO_DEFS_H = ROOT / "SheepShaver/src/include/audio_defs.h"


def function(source, signature):
    start = source.index(signature)
    brace = source.index("{", start)
    end, depth = brace + 1, 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def extract_audio_defs(text):
    start = text.index("// Error codes")
    end = text.index("#endif")
    return text[start:end]


PRELUDE = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include "hle_guest_span.h"

using uint8=uint8_t; using uint16=uint16_t; using uint32=uint32_t;
using int16=int16_t; using int32=int32_t;
#define FOURCC(a,b,c,d) ((uint32(a)<<24)|(uint32(b)<<16)|(uint32(c)<<8)|uint32(d))
#define D(x) do {} while(0)
#define M68K_RTS 0x4e75
#define ROMTYPE_NEWWORLD 4
#define NS_HLE_SITE(name) NS_HLE_SITE_##name

/* ACTUAL_AUDIO_DEFS */

enum { noErr = 0, paramErr = -50, memFullErr = -108, openErr = -200 };
enum {
    adatDelegateCall = 0, adatOpenMixer = 14, adatCloseMixer = 36,
    adatGetInfo = 54, adatSetInfo = 78, adatPlaySourceBuffer = 102,
    adatGetSourceData = 126, adatStartSource = 146, adatData = 168,
    adatMixer = 196, adatStreamInfo = 200, SIZEOF_adat = 204
};

static unsigned checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(2); } } while (0)

static struct {
    uint32 sample_rate, sample_size, channels, mixer;
    int num_sources;
} AudioStatus = { 44100u << 16, 16, 2, 0, 0 };

static std::vector<uint32> audio_sample_rates{44100u << 16};
static std::vector<uint16> audio_sample_sizes{16};
static std::vector<uint8> audio_channel_counts{2};
static bool audio_open = true;
static int audio_frames_per_block = 1024;
static uint32 audio_component_flags = 0;
static uint32 audio_data = 0x1000;
static int open_count = 0;
static bool AudioAvailable = false;
static int ROMType = ROMTYPE_NEWWORLD;

static uint8 guest_mem[0x4000];
static uint32 denied_addr = 0xffffffffu;
static unsigned delegate_calls = 0;

struct M68kRegisters { uint32 a[8], d[8]; };
static void Execute68kTrap(uint16, M68kRegisters *) {}
static void Execute68k(uint32, M68kRegisters *r) {
    ++delegate_calls;
    r->d[0] = (uint32)badComponentSelector;
}
static void QuitEmulator() {}
static void audio_enter_stream() {}
static void audio_exit_stream() {}
static void audio_start_native_stream() {}
static void audio_stop_native_stream() {}
static bool audio_get_speaker_mute() { return false; }
static uint32 audio_get_speaker_volume() { return 0x01000100; }
static bool audio_get_main_mute() { return false; }
static uint32 audio_get_main_volume() { return 0x01000100; }
static bool audio_set_sample_size(int) { return true; }
static bool audio_set_sample_rate(int) { return true; }
static bool audio_set_channels(int) { return true; }
static void audio_set_speaker_mute(bool) {}
static void audio_set_speaker_volume(uint32) {}
static void audio_set_main_mute(bool) {}
static void audio_set_main_volume(uint32) {}

static bool hle_guest_fields_ok(int, uint32 addr, uint32 len) {
    if (len == 0) return true;
    if (addr < 0x100 || addr + len > sizeof(guest_mem)) return false;
    if (denied_addr >= addr && denied_addr < addr + len) return false;
    return true;
}

#define VMGB_ACCESS_READ 1
#define VMGB_ACCESS_WRITE 2
#define VMGB_ACCESS_READWRITE 3
static bool hle_guest_fields_ok_access(int site, uint32 addr, uint32 len, int) {
    return hle_guest_fields_ok(site, addr, len);
}

static uint8 ReadMacInt8(uint32 a) { CHECK(a < sizeof(guest_mem)); return guest_mem[a]; }
static uint16 ReadMacInt16(uint32 a) { return (uint16(ReadMacInt8(a)) << 8) | ReadMacInt8(a + 1); }
static uint32 ReadMacInt32(uint32 a) { return (uint32(ReadMacInt16(a)) << 16) | ReadMacInt16(a + 2); }
static void WriteMacInt16(uint32 a, uint16 v) { CHECK(a + 2 <= sizeof(guest_mem)); guest_mem[a] = v >> 8; guest_mem[a + 1] = v; }
static void WriteMacInt32(uint32 a, uint32 v) { CHECK(a + 4 <= sizeof(guest_mem)); guest_mem[a] = v >> 24; guest_mem[a + 1] = v >> 16; guest_mem[a + 2] = v >> 8; guest_mem[a + 3] = v; }

static bool audio_info_list_block(uint32, uint32, uint32 *) { return false; }
static int32 AudioSetInfo(uint32, uint32, uint32) { return 0; }
'''

MAIN = r'''
static int32 call_get_info(uint32 info_ptr, uint32 selector, uint32 source_id) {
    const uint32 params = 0x2000;
    WriteMacInt16(params + cp_what, (uint16)kSoundComponentGetInfoSelect);
    WriteMacInt32(params + cp_params + 0, info_ptr);
    WriteMacInt32(params + cp_params + 4, selector);
    WriteMacInt32(params + cp_params + 8, source_id);
    return AudioDispatch(params, 0);
}

int main() {
    const uint32 info_ptr = 0x2200;
    const uint32 cmfa = FOURCC('c','m','f','a');

    // 1. AudioStatus.mixer == 0, 16-bit stereo: must return noErr + 20-byte CompressionInfo.
    AudioStatus.mixer = 0;
    AudioStatus.sample_size = 16;
    AudioStatus.channels = 2;
    memset(guest_mem + info_ptr, 0xaa, 32);
    int32 rc = call_get_info(info_ptr, cmfa, 0);
    printf("CMFA-16BIT-STEREO rc=%d recordSize=%u compressionID=%u\n",
           rc, ReadMacInt32(info_ptr + 0), ReadMacInt16(info_ptr + 8));
    CHECK(rc == noErr);
    CHECK(ReadMacInt32(info_ptr + 0) == 20u);                       // recordSize
    CHECK(ReadMacInt32(info_ptr + 4) == FOURCC('t','w','o','s'));   // format
    CHECK(ReadMacInt16(info_ptr + 8) == 0u);                        // compressionID (notCompressed)
    CHECK(ReadMacInt16(info_ptr + 10) == 1u);                       // samplesPerPacket
    CHECK(ReadMacInt16(info_ptr + 12) == 2u);                       // bytesPerPacket
    CHECK(ReadMacInt16(info_ptr + 14) == 4u);                       // bytesPerFrame
    CHECK(ReadMacInt16(info_ptr + 16) == 2u);                       // bytesPerSample
    CHECK(ReadMacInt16(info_ptr + 18) == 0u);                       // futureUse1
    CHECK(guest_mem[info_ptr + 20] == 0xaa);                        // must not overrun past 20 bytes

    // 2. 8-bit mono check.
    AudioStatus.sample_size = 8;
    AudioStatus.channels = 1;
    rc = call_get_info(info_ptr, cmfa, 0);
    CHECK(rc == noErr);
    CHECK(ReadMacInt32(info_ptr + 0) == 20u);
    CHECK(ReadMacInt32(info_ptr + 4) == FOURCC('r','a','w',' '));
    CHECK(ReadMacInt16(info_ptr + 8) == 0u);
    CHECK(ReadMacInt16(info_ptr + 10) == 1u);
    CHECK(ReadMacInt16(info_ptr + 12) == 1u);
    CHECK(ReadMacInt16(info_ptr + 14) == 1u);
    CHECK(ReadMacInt16(info_ptr + 16) == 1u);
    CHECK(ReadMacInt16(info_ptr + 18) == 0u);

    // 3. AudioStatus.mixer != 0 must still answer 'cmfa' directly without delegating.
    AudioStatus.mixer = 0x1234;
    delegate_calls = 0;
    rc = call_get_info(info_ptr, cmfa, 0);
    CHECK(rc == noErr);
    CHECK(delegate_calls == 0);

    // 4. Unlisted selector still delegates / returns badComponentSelector when mixer == 0.
    AudioStatus.mixer = 0;
    rc = call_get_info(info_ptr, FOURCC('x','x','x','x'), 0);
    CHECK(rc == badComponentSelector);

    // 5. #1967 guest-bounds refusal at byte 19 of the 20-byte CompressionInfo writes nothing.
    memset(guest_mem + info_ptr, 0x55, 20);
    denied_addr = info_ptr + 19;
    rc = call_get_info(info_ptr, cmfa, 0);
    CHECK(rc == paramErr);
    for (int i = 0; i < 20; ++i)
        CHECK(guest_mem[info_ptr + i] == 0x55);
    denied_addr = 0xffffffffu;

    printf("AUDIO-CMFA checks=%u PASS\n", checks);
    return 0;
}
'''


def execute(audio_src):
    with tempfile.TemporaryDirectory(prefix="audio-cmfa-") as directory:
        path = Path(directory)
        cpp = (
            PRELUDE.replace("/* ACTUAL_AUDIO_DEFS */", extract_audio_defs(AUDIO_DEFS_H.read_text()))
            + function(audio_src, "static uint32 audio_info_extent(") + "\n\n"
            + function(audio_src, "static int32 AudioGetInfo(") + "\n\n"
            + function(audio_src, "static uint32 audio_dispatch_arg_bytes(") + "\n\n"
            + function(audio_src, "int32 AudioDispatch(") + "\n\n"
            + MAIN
        )
        (path / "test.cpp").write_text(cpp)
        build = subprocess.run(
            [os.environ.get("CXX", "c++"), "-std=c++17",
             "-I", str(INC), "-I", str(ROOT / "SheepShaver/src/include"),
             str(path / "test.cpp"), "-o", str(path / "test")],
            capture_output=True, text=True, timeout=60,
        )
        if build.returncode:
            raise AssertionError(build.stderr)
        return subprocess.run([str(path / "test")], capture_output=True, text=True, timeout=30)


class AudioCmfaTest(unittest.TestCase):
    def test_cmfa_compression_info(self):
        run = execute(AUDIO_CPP.read_text())
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        print(run.stdout.strip())


if __name__ == "__main__":
    unittest.main()
