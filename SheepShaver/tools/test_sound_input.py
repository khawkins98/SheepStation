#!/usr/bin/env python3
"""Offline tests for .AppleSoundInput driver, VM-on span safety, and Media RPC 69/70."""

import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
INC = ROOT / "SheepShaver/src/include"
AUDIO_CPP = ROOT / "shared/audio.cpp"
AUDIO_DEFS_H = ROOT / "shared/include/audio_defs.h"
RSRC_CPP = ROOT / "SheepShaver/src/rsrc_patches.cpp"


def slice_between(text: str, start_marker: str, end_marker: str | None = None) -> str:
    start = text.index(start_marker)
    if end_marker is None:
        return text[start:]
    end = text.index(end_marker, start)
    return text[start:end]


CPP_HARNESS = r'''
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "hle_guest_span.h"

using uint8 = uint8_t;
using uint16 = uint16_t;
using uint32 = uint32_t;
using uint64 = uint64_t;
using int8 = int8_t;
using int16 = int16_t;
using int32 = int32_t;

#define FOURCC(a,b,c,d) ((uint32(a)<<24)|(uint32(b)<<16)|(uint32(c)<<8)|uint32(d))
#define D(x) do {} while(0)
#define NS_HLE_SITE(s) NS_HLE_SITE_##s

/* ACTUAL_AUDIO_DEFS */

enum { noErr = 0, paramErr = -50, memFullErr = -108, INTFLAG_SOUNDIN = 256 };
enum { dtQType = 7, qType = 4, dtAddr = 8, dtParam = 12, ioBuffer = 32, ioReqCount = 36, ioActCount = 40, SIZEOF_IOParam = 50, csCode = 26, csParam = 28 };
enum { VMGB_ACCESS_UNKNOWN = 0, VMGB_ACCESS_READ, VMGB_ACCESS_WRITE, VMGB_ACCESS_READWRITE };

static uint8 g_guest[65536];
static bool g_refuse_buf = false;
static bool g_refuse_info_buf = false;
static bool g_refuse_info_list = false;
static bool g_fail_master_ptr_zero = false;
static bool g_pref_soundin = false;
static int g_new_handles = 0;
static int g_disposed_handles = 0;
static int g_dt_install_count = 0;
static uint32 g_last_dt = 0;
static uint32 g_irq_flags = 0;
static uint32 g_trigger_irq_count = 0;

static const uint8 CDROMIcon[258] = {1, 2, 3, 4};

struct M68kRegisters { uint32 d[8]; uint32 a[8]; };

static inline uint16 ReadMacInt16(uint32 a) {
    return (uint16)((g_guest[a] << 8) | g_guest[a + 1]);
}
static inline uint32 ReadMacInt32(uint32 a) {
    return ((uint32)g_guest[a] << 24) | ((uint32)g_guest[a + 1] << 16) |
           ((uint32)g_guest[a + 2] << 8) | (uint32)g_guest[a + 3];
}
static inline void WriteMacInt16(uint32 a, uint16 v) {
    g_guest[a] = (uint8)(v >> 8);
    g_guest[a + 1] = (uint8)(v & 0xff);
}
static inline void WriteMacInt32(uint32 a, uint32 v) {
    g_guest[a] = (uint8)(v >> 24);
    g_guest[a + 1] = (uint8)(v >> 16);
    g_guest[a + 2] = (uint8)(v >> 8);
    g_guest[a + 3] = (uint8)(v & 0xff);
}

static bool PrefsFindBool(const char *k) {
    return strcmp(k, "soundin") == 0 ? g_pref_soundin : false;
}
static int32 PrefsFindInt32(const char *k) {
    return strcmp(k, "soundingain") == 0 ? 100 : 0;
}

static uint32 g_next_alloc = 0x4000;
static void Execute68kTrap(uint16 trap, M68kRegisters *r) {
    if (trap == 0xa71e) { // NewPtrSysClear
        r->a[0] = g_next_alloc;
        memset(g_guest + g_next_alloc, 0, r->d[0]);
        g_next_alloc += 0x100;
    } else if (trap == 0xa01f) { // DisposePtr
    } else if (trap == 0xa122) { // NewHandle
        g_new_handles++;
        uint32 h = g_next_alloc;
        uint32 blk = g_next_alloc + 0x20;
        g_next_alloc += 0x200;
        WriteMacInt32(h, g_fail_master_ptr_zero ? 0 : blk);
        r->a[0] = h;
    } else if (trap == 0xa023) { // DisposeHandle
        g_disposed_handles++;
    } else if (trap == 0xa082) { // DTInstall
        g_dt_install_count++;
        g_last_dt = r->a[0];
    }
}

static void SetInterruptFlag(uint32 f) { g_irq_flags |= f; }
static void TriggerInterrupt(void) { g_trigger_irq_count++; }

static inline bool hle_guest_fields_ok_access(int site, uint32 addr, uint32 len, int) {
    if (site == NS_HLE_SITE_SOUNDIN_INFO_LIST && g_refuse_info_list)
        return false;
    return addr + len <= sizeof(g_guest);
}

static inline uint8 *hle_guest_span_access(int site, uint32 addr, uint32 len, int) {
    if (site == NS_HLE_SITE_SOUNDIN_BUF && g_refuse_buf)
        return nullptr;
    if (site == NS_HLE_SITE_SOUNDIN_INFO_BUF && g_refuse_info_buf)
        return nullptr;
    if (site == NS_HLE_SITE_SOUNDIN_INFO_LIST && g_refuse_info_list)
        return nullptr;
    if (addr + len > sizeof(g_guest))
        return nullptr;
    return g_guest + addr;
}

struct audio_in_backend {
    bool (*start)(int rate, int bits, int channels, bool is_signed);
    void (*stop)(void);
    bool (*is_running)(void);
    uint32 (*available)(void);
    uint32 (*read)(uint8 *buf, uint32 len);
    void (*clear)(void);
    void (*set_gain)(float gain);
};
extern const audio_in_backend *AudioInBackend;

static bool g_runtime_mic_enabled = false;
static bool g_tone_running = false;
static int g_tone_rate = 22254;
static int g_tone_bits = 8;
static int g_tone_channels = 1;
static double g_tone_phase = 0.0;

static void audio_in_get_runtime_capture(bool *mic_enabled, bool *mic_active,
                                         char *, size_t, bool *, char *, size_t) {
    if (mic_enabled) *mic_enabled = g_runtime_mic_enabled;
    if (mic_active) *mic_active = g_runtime_mic_enabled && g_tone_running;
}

static bool test_start(int rate, int bits, int ch, bool) {
    if (!g_runtime_mic_enabled) return false;
    g_tone_rate = rate;
    g_tone_bits = bits;
    g_tone_channels = ch;
    g_tone_running = true;
    return true;
}
static void test_stop(void) { g_tone_running = false; }
static bool test_is_running(void) { return g_runtime_mic_enabled && g_tone_running; }
static uint32 test_available(void) { return g_tone_running ? 4096 : 0; }
static uint32 test_read(uint8 *buf, uint32 len) {
    if (!g_runtime_mic_enabled || !g_tone_running) return 0;
    uint32 frame = (uint32)((g_tone_bits / 8) * g_tone_channels);
    uint32 frames = len / frame;
    double step = 440.0 / (double)g_tone_rate;
    uint32 out = 0;
    for (uint32 i = 0; i < frames; i++) {
        double s = sin(g_tone_phase * 2.0 * M_PI) * 0.5;
        g_tone_phase += step;
        if (g_tone_phase >= 1.0) g_tone_phase -= 1.0;
        if (g_tone_bits == 16) {
            int16 v = (int16)lround(s * 32767.0);
            for (int c = 0; c < g_tone_channels; c++) {
                buf[out++] = (uint8)(v >> 8);
                buf[out++] = (uint8)(v & 0xff);
            }
        } else {
            uint8 v = (uint8)lround(s * 127.0 + 128.0);
            for (int c = 0; c < g_tone_channels; c++) buf[out++] = v;
        }
    }
    return out;
}
static void test_clear(void) { g_tone_phase = 0.0; }
static void test_set_gain(float) {}
static const audio_in_backend g_tone_backend = {
    test_start, test_stop, test_is_running, test_available, test_read, test_clear, test_set_gain
};

/* ACTUAL_SOUNDIN_IMPL */

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(2); } } while (0)

int main() {
    AudioInBackend = &g_tone_backend;
    g_pref_soundin = true;
    g_runtime_mic_enabled = true;

    const uint32 pb = 0x1000;
    CHECK(SoundInOpen(pb, 0x200) == noErr);

    // Connected status = 1 when enabled.
    WriteMacInt16(pb + csCode, 2);
    WriteMacInt32(pb + csParam, siDeviceConnected);
    CHECK(SoundInStatus(pb, 0x200) == noErr);
    CHECK(ReadMacInt16(pb + csParam + 4) == 1);

    // 16-bit recording produces non-zero big-endian PCM and finishes via DTInstall.
    WriteMacInt16(pb + csCode, 2);
    WriteMacInt32(pb + csParam, siSampleSize);
    WriteMacInt16(pb + csParam + 4, 16);
    CHECK(SoundInControl(pb, 0x200) == noErr);

    const uint32 rec_buf = 0x2000;
    const uint32 rec_bytes = 512;
    memset(g_guest + rec_buf, 0, rec_bytes);
    WriteMacInt32(pb + ioBuffer, rec_buf);
    WriteMacInt32(pb + ioReqCount, rec_bytes);
    WriteMacInt32(pb + ioActCount, 999);
    CHECK(SoundInPrime(pb, 0x200) == 1);
    SoundInInterrupt();
    CHECK(ReadMacInt32(pb + ioActCount) == rec_bytes);
    CHECK(g_dt_install_count == 1);
    CHECK((int32)ReadMacInt32(g_last_dt + sidtResult) == noErr);
    bool nonzero = false;
    for (uint32 i = 0; i < rec_bytes; i++) {
        if (g_guest[rec_buf + i] != 0) nonzero = true;
    }
    CHECK(nonzero);

    // Runtime disable returns noHardwareErr and disconnects siDeviceConnected.
    g_runtime_mic_enabled = false;
    WriteMacInt16(pb + csCode, 2);
    WriteMacInt32(pb + csParam, siDeviceConnected);
    CHECK(SoundInStatus(pb, 0x200) == noErr);
    CHECK(ReadMacInt16(pb + csParam + 4) == 0);
    CHECK(SoundInPrime(pb, 0x200) == noHardwareErr);

    // Refused guest spans return paramErr without writing out of bounds or leaking Handles.
    g_runtime_mic_enabled = true;
    g_refuse_info_buf = true;
    WriteMacInt16(pb + csCode, 2);
    WriteMacInt32(pb + csParam, siDeviceName);
    WriteMacInt32(pb + csParam + 4, 0x3000);
    CHECK(SoundInStatus(pb, 0x200) == paramErr);
    g_refuse_info_buf = false;

    int handles_before = g_new_handles;
    int disposed_before = g_disposed_handles;
    g_refuse_info_list = true;
    WriteMacInt16(pb + csCode, 2);
    WriteMacInt32(pb + csParam, siSampleRateAvailable);
    CHECK(SoundInStatus(pb, 0x200) == paramErr);
    CHECK(g_new_handles == handles_before + 1);
    CHECK(g_disposed_handles == disposed_before + 1);
    g_refuse_info_list = false;

    g_refuse_buf = true;
    WriteMacInt32(pb + ioBuffer, rec_buf);
    WriteMacInt32(pb + ioReqCount, rec_bytes);
    CHECK(SoundInPrime(pb, 0x200) == 1);
    SoundInInterrupt();
    CHECK((int32)ReadMacInt32(g_last_dt + sidtResult) == paramErr);
    g_refuse_buf = false;

    // Blocking #1: siDeviceName with null bufferptr (0) must return paramErr
    // and never overwrite low-memory 0x0000..0x0008.
    memset(g_guest, 0xaa, 16);
    WriteMacInt16(pb + csCode, 2);
    WriteMacInt32(pb + csParam, siDeviceName);
    WriteMacInt32(pb + csParam + 4, 0);
    CHECK(SoundInStatus(pb, 0x200) == paramErr);
    CHECK(g_guest[0] == 0xaa && g_guest[8] == 0xaa);

    // Blocking #2: null Handle master pointer (sp == 0) must dispose handle and
    // return paramErr without writing low-memory 0x0000.
    handles_before = g_new_handles;
    disposed_before = g_disposed_handles;
    g_fail_master_ptr_zero = true;
    WriteMacInt16(pb + csCode, 2);
    WriteMacInt32(pb + csParam, siSampleRateAvailable);
    CHECK(SoundInStatus(pb, 0x200) == paramErr);
    CHECK(g_guest[0] == 0xaa);
    CHECK(g_new_handles == handles_before + 1);
    CHECK(g_disposed_handles == disposed_before + 1);
    g_fail_master_ptr_zero = false;

    // Blocking #3: unaligned ioReqCount (e.g. 5 bytes on 16-bit mono frame=2)
    // must complete cleanly rather than wedging read_pending forever.
    memset(g_guest + rec_buf, 0, rec_bytes);
    WriteMacInt32(pb + ioBuffer, rec_buf);
    WriteMacInt32(pb + ioReqCount, 5);
    int dt_before = g_dt_install_count;
    CHECK(SoundInPrime(pb, 0x200) == 1);
    SoundInInterrupt();
    CHECK(g_dt_install_count == dt_before + 1);
    CHECK(ReadMacInt32(pb + ioActCount) == 4);

    // Blocking #4: paused recording must drain bounded host slice and exit cleanly
    // (must not spin forever under synchronous test tone).
    WriteMacInt16(pb + csCode, 2);
    WriteMacInt32(pb + csParam, siPauseRecording);
    WriteMacInt16(pb + csParam + 4, 1);
    CHECK(SoundInControl(pb, 0x200) == noErr);
    WriteMacInt32(pb + ioBuffer, rec_buf);
    WriteMacInt32(pb + ioReqCount, 128);
    dt_before = g_dt_install_count;
    CHECK(SoundInPrime(pb, 0x200) == 1);
    SoundInInterrupt();
    CHECK(g_dt_install_count == dt_before); // stays cleanly paused without hanging
    WriteMacInt16(pb + csCode, 1); // KillIO
    CHECK(SoundInControl(pb, 0x200) == noErr);
    WriteMacInt16(pb + csCode, 2);
    WriteMacInt32(pb + csParam, siPauseRecording);
    WriteMacInt16(pb + csParam + 4, 0);
    CHECK(SoundInControl(pb, 0x200) == noErr);

    // Blocking #5: wanted == 0 completes without leaving device running.
    WriteMacInt32(pb + ioReqCount, 0);
    CHECK(SoundInPrime(pb, 0x200) == 1);
    CHECK(!test_is_running());

    // Blocking #6: meter on -> external RPC disable stops backend -> re-enable restarts
    // on SoundInPrime; siInitializeDriver clears meter and stops active capture.
    WriteMacInt16(pb + csCode, 2);
    WriteMacInt32(pb + csParam, siLevelMeterOnOff);
    WriteMacInt16(pb + csParam + 4, 1);
    CHECK(SoundInControl(pb, 0x200) == noErr);
    CHECK(test_is_running());
    test_stop(); // simulate RPC disable stopping stream while meter_on == true
    CHECK(!test_is_running());
    WriteMacInt32(pb + ioBuffer, rec_buf);
    WriteMacInt32(pb + ioReqCount, 64);
    CHECK(SoundInPrime(pb, 0x200) == 1);
    CHECK(test_is_running()); // reconciled against backend->is_running() and restarted!
    SoundInInterrupt();
    WriteMacInt16(pb + csCode, 2);
    WriteMacInt32(pb + csParam, siInitializeDriver);
    CHECK(SoundInControl(pb, 0x200) == noErr);
    CHECK(!test_is_running());

    CHECK(SoundInClose(pb, 0x200) == noErr);
    SoundInReset();
    return 0;
}
'''


class TestSoundInputAndMediaCapture(unittest.TestCase):
    def test_audio_cpp_soundin_vm_safety_and_test_tone(self):
        audio_defs = slice_between(AUDIO_DEFS_H.read_text(), "// Error codes", "#endif")
        soundin_impl = slice_between(
            AUDIO_CPP.read_text(),
            "const audio_in_backend *AudioInBackend = NULL;",
        )
        src = (
            CPP_HARNESS
            .replace("/* ACTUAL_AUDIO_DEFS */", audio_defs)
            .replace("/* ACTUAL_SOUNDIN_IMPL */", soundin_impl)
        )
        cxx = shutil.which("clang++") or shutil.which("g++")
        self.assertIsNotNone(cxx, "C++ compiler required")
        with tempfile.TemporaryDirectory(prefix="ss-soundin-") as td:
            cpp_path = Path(td) / "test_soundin.cpp"
            bin_path = Path(td) / "test_soundin"
            cpp_path.write_text(src)
            subprocess.run(
                [cxx, "-std=c++17", "-O2", "-I", str(INC), str(cpp_path), "-o", str(bin_path)],
                check=True,
                timeout=30,
            )
            subprocess.run([str(bin_path)], check=True, timeout=30)

    def test_rsrc_patches_matches_drvr_id_4_and_stays_opt_in(self):
        rsrc = RSRC_CPP.read_text()
        self.assertIn('SoundInFeatureEnabled()', rsrc)
        self.assertIn('".AppleSoundInput"', rsrc)
        self.assertIn('[SOUNDIN] Patched DRVR .AppleSoundInput', rsrc)
        self.assertIn('[SOUNDIN] Patched named DRVR .AppleSoundInput', rsrc)
        # Length check on header_size stays intact before memcpy.
        self.assertIn('if (header_size >= sizeof(sound_input_driver))', rsrc)

    def test_rpc_method_ids_and_entitlement_isolation(self):
        rpc_h = (ROOT / "shared/Unix/rpc.h").read_text()
        rpc_srv = (ROOT / "SheepShaver/src/Unix/rpc_server.cpp").read_text()
        rpc_cli = (ROOT / "SheepStation/src-tauri/src/rpc_client.rs").read_text()
        self.assertRegex(rpc_h, r"RPC_METHOD_SET_MEDIA_CAPTURE\s*=\s*69")
        self.assertRegex(rpc_h, r"RPC_METHOD_GET_MEDIA_CAPTURE\s*=\s*70")
        self.assertRegex(rpc_cli, r"pub const METHOD_SET_MEDIA_CAPTURE:\s*i32\s*=\s*69;")
        self.assertRegex(rpc_cli, r"pub const METHOD_GET_MEDIA_CAPTURE:\s*i32\s*=\s*70;")
        self.assertIn("{ RPC_METHOD_SET_MEDIA_CAPTURE, ns_rpc_handle_set_media_capture },", rpc_srv)
        self.assertIn("{ RPC_METHOD_GET_MEDIA_CAPTURE, ns_rpc_handle_get_media_capture },", rpc_srv)

        outer_ents = plistlib.loads((ROOT / "SheepStation/src-tauri/SheepStation.entitlements").read_bytes())
        self.assertTrue(outer_ents.get("com.apple.security.device.audio-input"))
        self.assertTrue(outer_ents.get("com.apple.security.device.camera"))
        self.assertNotIn("com.apple.security.cs.allow-jit", outer_ents)
        self.assertNotIn("com.apple.security.cs.allow-unsigned-executable-memory", outer_ents)


if __name__ == "__main__":
    unittest.main()
