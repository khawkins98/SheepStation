#!/usr/bin/env python3
"""Offline tests for the host webcam / vdig bridge, VM-on HLE spans, and metadata contracts."""

import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
INC = ROOT / "SheepShaver/src/include"
WEBCAM_CPP = ROOT / "SheepShaver/src/webcam.cpp"
HLE_SPAN_CPP = ROOT / "SheepShaver/src/machine/hle_guest_span.cpp"


STUB_HEADERS = {
    "sysdeps.h": r"""#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using uint8 = uint8_t;
using uint16 = uint16_t;
using uint32 = uint32_t;
using uint64 = uint64_t;
using int8 = int8_t;
using int16 = int16_t;
using int32 = int32_t;
using int64 = int64_t;
""",
    "cpu_emulation.h": r"""#pragma once
#include <cstdint>
inline uint8_t *Mac2HostAddr(uint32_t) { return nullptr; }
""",
    "prefs.h": r"""#pragma once
extern bool PrefsFindBool(const char *name);
extern const char *PrefsFindString(const char *name, int index = 0);
""",
}


CPP_HARNESS = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "sysdeps.h"
#include "prefs.h"
#include "cpu_emulation.h"
#include "vm_guest_buffer.h"
#include "hle_guest_span.h"
#include "hle_guest_guard.h"
#include "webcam.h"

namespace {

bool g_pref_camera = false;
std::string g_pref_device;

// Guest pages live at intentionally non-contiguous host allocations so any
// multi-page flat dereference across a 4 KiB boundary is refused with
// VMGB_REFUSED_DISCONTIGUOUS, proving webcam.cpp uses 4 KiB page chunking.
struct PageSlot {
    uint8_t bytes[4096];
};
std::map<uint32_t, PageSlot> g_pages;
uint32_t g_refuse_from_page = 0xffffffffu;
uint32_t g_writes_recorded = 0;

void clear_guest_pages() {
    g_pages.clear();
    g_refuse_from_page = 0xffffffffu;
    g_writes_recorded = 0;
}

void map_guest_pages(uint32_t start_page, uint32_t count, uint8_t fill) {
    for (uint32_t i = 0; i < count; ++i) {
        PageSlot &slot = g_pages[start_page + i];
        std::memset(slot.bytes, fill, sizeof(slot.bytes));
    }
}

uint32_t read_guest_be32(uint32_t ea) {
    uint8_t b[4] = {};
    for (uint32_t i = 0; i < 4; ++i) {
        int reason = 0;
        uint32_t pa = 0;
        int arch = -1;
        uint8_t *p = vm_guest_buffer_host_access_ex(ea + i, 1, VMGB_ACCESS_READ, &reason, &pa, &arch);
        assert(p != nullptr);
        b[i] = *p;
    }
    return (static_cast<uint32_t>(b[0]) << 24) |
           (static_cast<uint32_t>(b[1]) << 16) |
           (static_cast<uint32_t>(b[2]) << 8) |
           static_cast<uint32_t>(b[3]);
}

uint8_t read_guest_u8(uint32_t ea) {
    int reason = 0;
    uint32_t pa = 0;
    int arch = -1;
    uint8_t *p = vm_guest_buffer_host_access_ex(ea, 1, VMGB_ACCESS_READ, &reason, &pa, &arch);
    assert(p != nullptr);
    return *p;
}

uint64_t fnv1a_guest(uint32_t base, uint32_t rowbytes, uint16_t width, uint16_t height, uint32_t bpp) {
    uint64_t h = 14695981039346656037ULL;
    const uint32_t payload = static_cast<uint32_t>(width) * bpp;
    for (uint16_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < payload; ++x) {
            h ^= read_guest_u8(base + static_cast<uint32_t>(y) * rowbytes + x);
            h *= 1099511628211ULL;
        }
    }
    return h;
}

void write_grab_req(uint32_t req_ea, uint32_t dst_ea, uint32_t rowbytes,
                    uint16_t width, uint16_t height, uint32_t fmt) {
    for (uint32_t off = 0; off < 24; off += 4) {
        uint32_t word = 0;
        if (off == 0) word = dst_ea;
        else if (off == 4) word = rowbytes;
        else if (off == 8) word = (static_cast<uint32_t>(width) << 16) | height;
        else if (off == 12) word = fmt;
        for (uint32_t b = 0; b < 4; ++b) {
            int reason = 0;
            uint32_t pa = 0;
            int arch = -1;
            uint8_t *p = vm_guest_buffer_host_access_ex(req_ea + off + b, 1, VMGB_ACCESS_WRITE, &reason, &pa, &arch);
            assert(p != nullptr);
            *p = static_cast<uint8_t>((word >> (24 - b * 8)) & 0xffu);
        }
    }
}

} // namespace

bool PrefsFindBool(const char *name) {
    if (std::strcmp(name, "camera") == 0)
        return g_pref_camera;
    return false;
}

const char *PrefsFindString(const char *name, int index) {
    if (index == 0 && std::strcmp(name, "cameradevice") == 0 && !g_pref_device.empty())
        return g_pref_device.c_str();
    return nullptr;
}

extern "C" const char *vm_guest_buffer_reason_name(int r) {
    static const char *names[] = {
        "host-region", "translated", "zero-len", "wrap", "mmio",
        "mmu-inactive", "dr-off", "no-translation", "discontiguous", "phys-unbacked",
        "flat-no-mmu", "invalid-intent", "rom-write",
    };
    return (r >= 0 && r < VMGB_REASON_COUNT) ? names[r] : "unknown";
}

extern "C" uint8_t *vm_guest_buffer_host_access_ex(uint32_t guest_addr, uint32_t length, int access,
                                                    int *reason, uint32_t *pa, int *arch) {
    if (pa) *pa = 0;
    if (arch) *arch = 1;
    if (length == 0) {
        if (reason) *reason = VMGB_REFUSED_ZERO_LEN;
        return nullptr;
    }
    if (static_cast<uint64_t>(guest_addr) + length > 0x100000000ULL) {
        if (reason) *reason = VMGB_REFUSED_WRAP;
        return nullptr;
    }
    if (guest_addr == 0) {
        if (reason) *reason = VMGB_REFUSED_NO_TRANSLATION;
        return nullptr;
    }
    const uint32_t first_page = guest_addr >> 12;
    const uint32_t last_page = (guest_addr + length - 1u) >> 12;
    if (first_page != last_page) {
        if (reason) *reason = VMGB_REFUSED_DISCONTIGUOUS;
        return nullptr;
    }
    if (first_page >= g_refuse_from_page) {
        if (reason) *reason = VMGB_REFUSED_NO_TRANSLATION;
        return nullptr;
    }
    auto it = g_pages.find(first_page);
    if (it == g_pages.end()) {
        if (reason) *reason = VMGB_REFUSED_NO_TRANSLATION;
        return nullptr;
    }
    if (pa) *pa = guest_addr;
    if (reason) *reason = VMGB_SERVED_TRANSLATED;
    if (access == VMGB_ACCESS_WRITE || access == VMGB_ACCESS_READWRITE)
        g_writes_recorded++;
    return it->second.bytes + (guest_addr & 0xfffu);
}

extern "C" uint8_t *vm_guest_buffer_host_ex(uint32_t guest_addr, uint32_t length, int *reason,
                                            uint32_t *pa, int *arch) {
    return vm_guest_buffer_host_access_ex(guest_addr, length, VMGB_ACCESS_READWRITE, reason, pa, arch);
}

uint32_t RAMBase = 0;
uint32_t RAMSize = 0x01000000u;
extern "C" int ns_m18_hle_guest_buffer_xlate_on(void) { return 1; }

int main() {
    unsetenv("NS_WEBCAM");
    unsetenv("NS_WEBCAM_TEST_PATTERN");
    clear_guest_pages();

    // Map guest pages for request struct across a page boundary (0x1FF4..0x200B)
    // and destination frame across multiple pages (0x10FF0..0x20000).
    map_guest_pages(0x0001u, 2, 0xaa);
    map_guest_pages(0x0010u, 16, 0xaa);

    const uint32_t kReqEa = 0x1ff4u; // crosses 0x2000 boundary!
    const uint32_t kDstEa = 0x10ff0u; // crosses 0x11000.. boundaries!

    // 1. Default-OFF gating.
    g_pref_camera = false;
    g_pref_device.clear();
    WebcamInit();
    assert(!WebcamFeatureEnabled());
    uint32_t d0 = 0, d1 = 0, d2 = 0, d3 = 0;
    assert(webcam_handle_guest_fline(NS_WEBCAM_OP_QUERY, 0, &d0, &d1, &d2, &d3));
    assert(d0 == NS_GUEST_WEBCAM_REPLY_OK);
    assert(d1 == 0u);

    assert(webcam_handle_guest_fline(NS_WEBCAM_OP_OPEN, 0, &d0, &d1, &d2, &d3));
    assert(d0 == 0u);

    write_grab_req(kReqEa, kDstEa, 64 * 4, 64, 48, NS_WEBCAM_FMT_ARGB32);
    const uint32_t writes_before_disabled_grab = g_writes_recorded;
    assert(webcam_handle_guest_fline(NS_WEBCAM_OP_GRAB, kReqEa, &d0, &d1, &d2, &d3));
    assert(d0 == 0u);
    assert(g_writes_recorded == writes_before_disabled_grab);
    assert(read_guest_u8(kDstEa) == 0xaa);
    WebcamExit();

    // 2. Runtime enable with __test_pattern__ across ARGB32, RGB555, and 2vuy.
    assert(webcam_set_runtime_capture(true, NS_WEBCAM_TEST_PATTERN_DEVICE));
    assert(WebcamFeatureEnabled());
    assert(webcam_handle_guest_fline(NS_WEBCAM_OP_QUERY, 0, &d0, &d1, &d2, &d3));
    assert(d0 == NS_GUEST_WEBCAM_REPLY_OK && d1 == 1u && d3 == 1u);

    assert(webcam_handle_guest_fline(NS_WEBCAM_OP_OPEN, 0, &d0, &d1, &d2, &d3));
    assert(d0 == NS_GUEST_WEBCAM_REPLY_OK);
    assert(d1 == ((320u << 16) | 240u));
    assert(d2 == 1u);

    bool enabled = false, active = false;
    char dev_buf[128] = {};
    webcam_get_runtime_capture(&enabled, &active, dev_buf, sizeof(dev_buf));
    assert(enabled && active);
    assert(std::strcmp(dev_buf, NS_WEBCAM_TEST_PATTERN_DEVICE) == 0);

    // Grab two ARGB32 frames with page-crossing request & destination buffer.
    write_grab_req(kReqEa, kDstEa, 64 * 4, 64, 48, NS_WEBCAM_FMT_ARGB32);
    assert(webcam_handle_guest_fline(NS_WEBCAM_OP_GRAB, kReqEa, &d0, &d1, &d2, &d3));
    assert(d0 == NS_GUEST_WEBCAM_REPLY_OK && d1 == 1u);
    assert(read_guest_be32(kReqEa + 16u) == 1u);
    assert(read_guest_u8(kDstEa) == 0xffu); // alpha byte in big-endian ARGB
    assert(read_guest_u8(kDstEa + 64u * 48u * 4u) == 0xaa); // sentinel untouched
    const uint64_t h1 = fnv1a_guest(kDstEa, 64 * 4, 64, 48, 4);

    assert(webcam_handle_guest_fline(NS_WEBCAM_OP_GRAB, kReqEa, &d0, &d1, &d2, &d3));
    assert(d0 == NS_GUEST_WEBCAM_REPLY_OK && d1 == 2u);
    const uint64_t h2 = fnv1a_guest(kDstEa, 64 * 4, 64, 48, 4);
    assert(h1 != h2);

    // RGB555 ('555B')
    map_guest_pages(0x0010u, 16, 0x55);
    write_grab_req(kReqEa, kDstEa, 64 * 2, 64, 48, NS_WEBCAM_FMT_RGB555);
    assert(webcam_handle_guest_fline(NS_WEBCAM_OP_GRAB, kReqEa, &d0, &d1, &d2, &d3));
    assert(d0 == NS_GUEST_WEBCAM_REPLY_OK);
    assert(read_guest_u8(kDstEa + 64u * 48u * 2u) == 0x55);

    // UYVY ('2vuy')
    map_guest_pages(0x0010u, 16, 0x77);
    write_grab_req(kReqEa, kDstEa, 64 * 2, 64, 48, NS_WEBCAM_FMT_2VUY);
    assert(webcam_handle_guest_fline(NS_WEBCAM_OP_GRAB, kReqEa, &d0, &d1, &d2, &d3));
    assert(d0 == NS_GUEST_WEBCAM_REPLY_OK);
    assert(read_guest_u8(kDstEa + 64u * 48u * 2u) == 0x77);

    // 3. Invalid dims, odd width for 2vuy, undersized rowBytes, and refused HLE sites.
    map_guest_pages(0x0010u, 16, 0x33);
    struct BadCase { uint32_t rb; uint16_t w; uint16_t h; uint32_t fmt; };
    const BadCase bad_cases[] = {
        { 64 * 4,   0,   0, NS_WEBCAM_FMT_ARGB32 },
        { 800 * 4, 800, 600, NS_WEBCAM_FMT_ARGB32 },
        { 19 * 2,  19,  24, NS_WEBCAM_FMT_2VUY },
        { 64 * 4 - 1, 64, 48, NS_WEBCAM_FMT_ARGB32 },
    };
    for (const BadCase &bc : bad_cases) {
        write_grab_req(kReqEa, kDstEa, bc.rb, bc.w, bc.h, bc.fmt);
        const uint32_t wb = g_writes_recorded;
        assert(webcam_handle_guest_fline(NS_WEBCAM_OP_GRAB, kReqEa, &d0, &d1, &d2, &d3));
        assert(d0 == 0u);
        assert(g_writes_recorded == wb);
        assert(read_guest_u8(kDstEa) == 0x33);
    }

    // Refused NS_HLE_SITE_WEBCAM_PARAM (request page refused)
    write_grab_req(kReqEa, kDstEa, 64 * 4, 64, 48, NS_WEBCAM_FMT_ARGB32);
    g_refuse_from_page = 0x0002u; // second half of kReqEa refused
    assert(webcam_handle_guest_fline(NS_WEBCAM_OP_GRAB, kReqEa, &d0, &d1, &d2, &d3));
    assert(d0 == 0u);
    g_refuse_from_page = 0xffffffffu;

    // Refused NS_HLE_SITE_WEBCAM_BUF (destination page refused partway through):
    // preflight ensures zero bytes in guest RAM (destination buffer or tail) are modified.
    map_guest_pages(0x0010u, 16, 0x44);
    write_grab_req(kReqEa, kDstEa, 64 * 4, 64, 48, NS_WEBCAM_FMT_ARGB32);
    const uint32_t prev_seq = read_guest_be32(kReqEa + 16u);
    const uint64_t dst_hash_before = fnv1a_guest(kDstEa, 64 * 4, 64, 48, 4);
    g_refuse_from_page = 0x0012u;
    assert(webcam_handle_guest_fline(NS_WEBCAM_OP_GRAB, kReqEa, &d0, &d1, &d2, &d3));
    assert(d0 == 0u);
    g_refuse_from_page = 0xffffffffu;
    assert(fnv1a_guest(kDstEa, 64 * 4, 64, 48, 4) == dst_hash_before);
    assert(read_guest_be32(kReqEa + 16u) == prev_seq);

    // 4. Runtime disable & close immediately clear active state.
    assert(webcam_set_runtime_capture(false, NS_WEBCAM_TEST_PATTERN_DEVICE));
    webcam_get_runtime_capture(&enabled, &active, dev_buf, sizeof(dev_buf));
    assert(!enabled && !active);
    assert(webcam_handle_guest_fline(NS_WEBCAM_OP_GRAB, kReqEa, &d0, &d1, &d2, &d3));
    assert(d0 == 0u);

    assert(webcam_set_runtime_capture(true, NS_WEBCAM_TEST_PATTERN_DEVICE));
    assert(webcam_handle_guest_fline(NS_WEBCAM_OP_CLOSE, 0, &d0, &d1, &d2, &d3));
    assert(d0 == NS_GUEST_WEBCAM_REPLY_OK);
    webcam_get_runtime_capture(&enabled, &active, dev_buf, sizeof(dev_buf));
    assert(enabled && !active);
    WebcamExit();

    // 5. Env-gated startup test pattern.
    setenv("NS_WEBCAM", "1", 1);
    setenv("NS_WEBCAM_TEST_PATTERN", "1", 1);
    g_pref_camera = false;
    g_pref_device.clear();
    WebcamInit();
    assert(WebcamFeatureEnabled());
    assert(webcam_handle_guest_fline(NS_WEBCAM_OP_OPEN, 0, &d0, &d1, &d2, &d3));
    assert(d0 == NS_GUEST_WEBCAM_REPLY_OK && d2 == 1u);
    WebcamExit();
    unsetenv("NS_WEBCAM");
    unsetenv("NS_WEBCAM_TEST_PATTERN");

    std::printf("ALL_WEBCAM_VDIG_CPP_TESTS_PASSED\n");
    return 0;
}
"""


class WebcamVdigTests(unittest.TestCase):
    def test_webcam_cpp_and_hle_span_contracts(self):
        cxx = os.environ.get("CXX") or shutil.which("c++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no C++ compiler found")

        with tempfile.TemporaryDirectory() as tmpdir:
            tmp = Path(tmpdir)
            stub_dir = tmp / "stubs"
            stub_dir.mkdir()
            for name, content in STUB_HEADERS.items():
                (stub_dir / name).write_text(content)

            main_cpp = tmp / "harness.cpp"
            main_cpp.write_text(CPP_HARNESS)
            binary = tmp / "test_webcam_vdig"

            cmd = [
                cxx,
                "-std=c++17",
                "-DSHEEPSHAVER",
                "-O2",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(stub_dir),
                "-I",
                str(INC),
                str(main_cpp),
                str(WEBCAM_CPP),
                str(HLE_SPAN_CPP),
                "-o",
                str(binary),
            ]
            subprocess.run(cmd, check=True, timeout=60)
            res = subprocess.run([str(binary)], check=True, capture_output=True, text=True, timeout=30)
            self.assertIn("ALL_WEBCAM_VDIG_CPP_TESTS_PASSED", res.stdout)

    def test_guest_tools_and_rpc_and_diagnostics_contracts(self):
        manifest = json.loads((ROOT / "SheepShaver/tools/guest-tools/guest-tools.json").read_text())
        self.assertGreaterEqual(manifest["disc_version"], 14)
        comp_ids = {c["id"] for c in manifest["components"]}
        self.assertIn("webcam", comp_ids)
        webcam_comp = next(c for c in manifest["components"] if c["id"] == "webcam")
        artifact_ids = [item["artifact"] for item in webcam_comp["files"] if "artifact" in item]
        self.assertEqual(artifact_ids, ["setup-webcam", "webcam-extension"])

        disc_py = (ROOT / "SheepShaver/tools/make-guest-tools-disc.py").read_text()
        self.assertIn('"setup-webcam"', disc_py)
        self.assertIn('"webcam-extension"', disc_py)

        rpc_cpp = (ROOT / "SheepShaver/src/Unix/rpc_server.cpp").read_text()
        self.assertIn(r',\"camera_active\":', rpc_cpp)
        self.assertIn("webcam_set_runtime_capture", rpc_cpp)
        self.assertIn("webcam_get_runtime_capture", rpc_cpp)

        rpc_rs = (ROOT / "SheepStation/src-tauri/src/rpc_client.rs").read_text()
        self.assertIn("pub camera_active: bool", rpc_rs)

        ipc_ts = (ROOT / "SheepStation/src/shared/ipc-types.ts").read_text()
        self.assertIn("camera_active?: boolean", ipc_ts)

        yaml_text = (ROOT / "SheepShaver/docs/diagnostics/instruments.yaml").read_text()
        self.assertIn('name: "NS_WEBCAM"\n', yaml_text)
        self.assertIn('name: "NS_WEBCAM_TEST_PATTERN"\n', yaml_text)

        glue_cpp = (ROOT / "SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp").read_text()
        self.assertIn("NS_GUEST_WEBCAM_OPCODE", glue_cpp)
        self.assertIn("NS_GUEST_WEBCAM_MAGIC", glue_cpp)
        self.assertIn("webcam_handle_guest_fline", glue_cpp)

        # Verify Apple's classic QuickTime vdig component selector IDs in Retro68 PPC source.
        vdig_ppc = (ROOT / "SheepShaver/tools/guest-tools-launcher/webcam-vdig/webcam_vdig_ppc.c").read_text()
        for sym, val in [
            ("kVDGetMaxSrcRectSelect", "0x0001"),
            ("kVDGetActiveSrcRectSelect", "0x0002"),
            ("kVDSetDigitizerRectSelect", "0x0003"),
            ("kVDGetDigitizerRectSelect", "0x0004"),
            ("kVDGrabOneFrameSelect", "0x0016"),
            ("kVDGetDigitizerInfoSelect", "0x0019"),
            ("kVDGetCurrentFlagsSelect", "0x001A"),
            ("kVDSetPlayThruDestinationSelect", "0x002D"),
            ("kVDSetPlayThruOnOffSelect", "0x002E"),
            ("kVDSetCompressionSelect", "0x0044"),
            ("kVDCompressOneFrameAsyncSelect", "0x0045"),
            ("kVDCompressDoneSelect", "0x0046"),
            ("kVDReleaseCompressBufferSelect", "0x0047"),
            ("kVDGetCompressionTypesSelect", "0x004B"),
            ("kVDGetDataRateSelect", "0x004E"),
            ("kVDGetInputNameSelect", "0x005C"),
            ("kVDGetDeviceNameAndFlagsSelect", "0x005E"),
        ]:
            self.assertRegex(vdig_ppc, rf"\b{sym}\s*=\s*{val}\b")


if __name__ == "__main__":
    unittest.main()
