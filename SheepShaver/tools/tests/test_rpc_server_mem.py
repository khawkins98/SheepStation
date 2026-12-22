#!/usr/bin/env python3
"""Offline unit and source-extraction tests for RPC guest-memory guards (#3732)."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

TOOLS_DIR = Path(__file__).resolve().parents[1]
UNIX_DIR = TOOLS_DIR.parent / "src" / "Unix"
RPC_SERVER_CPP = UNIX_DIR / "rpc_server.cpp"


CPP_HARNESS_HEAD = r'''
#include "rpc_mem_guard.h"
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

struct MockArchState {
    uint64_t gen;
};

static uint8_t phys_mem[0x100000];   // 1 MiB mock physical RAM
static uint8_t low_alias[0x3000];    // mock S1a low-memory alias
static uint8_t rom_mem[0x10000];     // 64 KiB mock ROM
static uint8_t sheepmem[0x4000];     // 16 KiB mock SheepMem
static uint8_t kdata_mem[0x2000];    // 8 KiB mock KernelData
static uint8_t arena_mem[0x4000];    // 16 KiB mock PK arena

static uint64_t mock_gen = 1;
static int mock_churn_countdown = 0; // if > 0, bump mock_gen inside arch_state_matches
static bool mock_fail_match_always = false;
static unsigned mock_matches = 0;
static unsigned mock_low_reads = 0;
static unsigned mock_phys_reads = 0;
static int mock_xlate_mode = 0; // 0 = map 0x10000->0x50000, 0x11000->0x20000; 1 = refuse >=0x11000
static uint32_t mock_mmio_addr = 0xffffffffu;
static uint32_t mock_mmio_len = 0;
static bool mock_arch_translate_outside_ram = false;

static bool mock_is_mmio(uint32_t addr, uint32_t len) {
    if (mock_mmio_len == 0) return false;
    uint64_t a0 = addr, a1 = (uint64_t)addr + len;
    uint64_t m0 = mock_mmio_addr, m1 = (uint64_t)mock_mmio_addr + mock_mmio_len;
    return a0 < m1 && m0 < a1;
}

static bool mock_pk_range_mapped(uint32_t addr, uint32_t len) {
    if (rpc_span_inside(0u, 0x40000u, addr, len)) return true;
    if (rpc_span_inside(0x50000000u, sizeof(rom_mem), addr, len)) return true;
    if (rpc_span_inside(0x68000000u, sizeof(arena_mem), addr, len)) return true;
    if (rpc_span_inside(0x68ffe000u, sizeof(kdata_mem), addr, len)) return true;
    return false;
}

static int mock_xlate_pa(uint32_t ea, uint32_t *pa) {
    if (ea < 0x3000u) return 0;
    if (mock_xlate_mode == 1 && ea >= 0x11000u) return -1;
    if (mock_xlate_mode == 2 && (ea & ~0xFFFu) == 0x11000u) return -1;
    const uint32_t page = ea & ~0xFFFu;
    const uint32_t off = ea & 0xFFFu;
    if (page == 0x10000u) { *pa = 0x50000u | off; return 1; }
    if (page == 0x11000u) { *pa = 0x20000u | off; return 1; }
    if (page == 0x03000u) { *pa = 0x04000u | off; return 1; }
    if (page == 0x12000u) { *pa = 0x60000u | off; return 1; }
    return -1;
}

static bool mock_translate_arch_data(uint32_t ea, uint32_t *pa) {
    if (mock_arch_translate_outside_ram) {
        *pa = 0x20000000u + (ea & 0xFFFu);
        return true;
    }
    const uint32_t page = ea & ~0xFFFu;
    const uint32_t off = ea & 0xFFFu;
    if (page == 0x10000u) { *pa = 0x30000u | off; return true; }
    if (page == 0x11000u) { *pa = 0x40000u | off; return true; }
    return false;
}

static bool mock_try_arch(void *buf) {
    auto *st = (MockArchState *)buf;
    st->gen = mock_gen;
    return true;
}

static bool mock_match_arch(const void *buf) {
    const auto *st = (const MockArchState *)buf;
    ++mock_matches;
    if (mock_fail_match_always) return false;
    if (mock_churn_countdown > 0) {
        --mock_churn_countdown;
        ++mock_gen;
        // Simulate overwriting the frame cleanly on the final consistent generation.
        phys_mem[0x50000] = 0x42;
    }
    return st->gen == mock_gen;
}

static bool mock_read_phys(uint32_t pa, uint32_t len, uint8_t *out) {
    ++mock_phys_reads;
    if (rpc_span_inside(0u, sizeof(phys_mem), pa, len)) {
        memcpy(out, phys_mem + pa, len);
        return true;
    }
    if (rpc_span_inside(0x50000000u, sizeof(rom_mem), pa, len)) {
        memcpy(out, rom_mem + (pa - 0x50000000u), len);
        return true;
    }
    if (rpc_span_inside(0x51000000u, sizeof(sheepmem), pa, len)) {
        memcpy(out, sheepmem + (pa - 0x51000000u), len);
        return true;
    }
    if (rpc_span_inside(0x68ffe000u, sizeof(kdata_mem), pa, len)) {
        memcpy(out, kdata_mem + (pa - 0x68ffe000u), len);
        return true;
    }
    if (rpc_span_inside(0x68000000u, sizeof(arena_mem), pa, len)) {
        memcpy(out, arena_mem + (pa - 0x68000000u), len);
        return true;
    }
    return false;
}

static bool mock_read_low(uint32_t ea, uint32_t len, uint8_t *out) {
    ++mock_low_reads;
    if (ea + len <= sizeof(low_alias)) {
        memcpy(out, low_alias + ea, len);
        return true;
    }
    return false;
}

static RpcMemGuardState base_state() {
    RpcMemGuardState st = {};
    st.ram_base = 0u;
    st.ram_size = sizeof(phys_mem); // 1 MiB (< 32 MiB)
    st.rom_base = 0x50000000u;
    st.rom_area_size = sizeof(rom_mem);
    st.sheepmem_base = 0x51000000u;
    st.sheepmem_size = sizeof(sheepmem);
    st.kernel_data_base = 0x68ffe000u;
    st.kernel_data2_base = 0x5fffe000u;
    st.kernel_area_size = sizeof(kdata_mem);
    st.is_newworld = true;
    return st;
}

static RpcMemGuardOps base_ops() {
    RpcMemGuardOps ops = {};
    ops.is_mmio = mock_is_mmio;
    ops.pk_range_mapped = mock_pk_range_mapped;
    ops.xlate_host_thread_pa = mock_xlate_pa;
    ops.translate_arch_data = mock_translate_arch_data;
    ops.try_arch_state = mock_try_arch;
    ops.arch_state_matches = mock_match_arch;
    ops.read_phys_bytes = mock_read_phys;
    ops.read_low_bytes = mock_read_low;
    return ops;
}
'''


CPP_POLICY_TESTS = CPP_HARNESS_HEAD + r'''
int main() {
    RpcMemGuardOps ops = base_ops();
    uint8_t buf[8192];

    // 1. Wraparound & zero-length checks
    {
        RpcMemGuardState st = base_state();
        assert(!rpc_guard_read_bytes<MockArchState>(st, ops, 0xFFFFFFF0u, 0x20u, buf));
        assert(rpc_guard_read_bytes<MockArchState>(st, ops, 0x1000u, 0u, nullptr));
        assert(!rpc_guard_is_mapped<MockArchState>(st, ops, 0x1000u, 0u));
        assert(!rpc_guard_is_mapped<MockArchState>(st, ops, 0xFFFFFFF0u, 0x20u));
    }

    // 2. Blind [0, 0x2000000) and 0xFF000000.. are NOT admitted when RAM < 32 MiB or unmapped
    {
        RpcMemGuardState st = base_state();
        // RAM is 1 MiB (0x100000); 0x01000000 must be refused!
        assert(!rpc_guard_read_bytes<MockArchState>(st, ops, 0x01000000u, 4u, buf));
        assert(!rpc_guard_read_bytes<MockArchState>(st, ops, 0xFF000000u, 4u, buf));
        st.dr_alias_24bit_mapped = true;
        // Still requires read_phys_bytes to back it (fails closed if not in phys_mem).
        assert(rpc_guard_is_mapped<MockArchState>(st, ops, 0xFF000000u, 4u));
        // Under XLATE armed, 0xFF000000 is refused by xlate_host_thread_pa (-1).
        st.xlate_armed = true;
        assert(!rpc_guard_is_mapped<MockArchState>(st, ops, 0xFF000000u, 4u));
        assert(!rpc_guard_read_bytes<MockArchState>(st, ops, 0xFF000000u, 4u, buf));
    }

    // 3. SheepMem, ROM, KernelData coverage (even with Coherent XLATE armed)
    {
        RpcMemGuardState st = base_state();
        st.xlate_armed = true;
        st.paged_mmu_enabled = true;
        sheepmem[0x10] = 0xAA; sheepmem[0x11] = 0xBB;
        rom_mem[0x20] = 0xCC;
        kdata_mem[0x30] = 0xDD;
        assert(rpc_guard_read_bytes<MockArchState>(st, ops, 0x51000010u, 2u, buf));
        assert(buf[0] == 0xAA && buf[1] == 0xBB);
        assert(rpc_guard_read_bytes<MockArchState>(st, ops, 0x50000020u, 1u, buf));
        assert(buf[0] == 0xCC);
        assert(rpc_guard_read_bytes<MockArchState>(st, ops, 0x68ffe030u, 1u, buf));
        assert(buf[0] == 0xDD);
    }

    // 4. NewClassic PkGuestRangeMapped delegation & refusal of NewWorld windows
    {
        RpcMemGuardState st = base_state();
        st.is_newworld = false;
        st.is_newclassic = true;
        st.ram_size = 0x40000u; // 256 KiB
        arena_mem[0x100] = 0x77;
        assert(rpc_guard_read_bytes<MockArchState>(st, ops, 0x68000100u, 1u, buf));
        assert(buf[0] == 0x77);
        // Outside RAM/DT/arena/kdata -> refused even if < 32 MiB
        assert(!rpc_guard_read_bytes<MockArchState>(st, ops, 0x00100000u, 4u, buf));
        assert(!rpc_guard_read_bytes<MockArchState>(st, ops, 0xFF000000u, 4u, buf));
    }

    // 5. Coherent VM-on discontiguous multi-page read & partial-page refusal on page 2
    {
        RpcMemGuardState st = base_state();
        st.xlate_armed = true;
        st.paged_mmu_enabled = true;
        mock_xlate_mode = 0;
        phys_mem[0x50FFFu] = 0x11;
        phys_mem[0x20000u] = 0x22;
        phys_mem[0x20001u] = 0x33;
        assert(rpc_guard_read_bytes<MockArchState>(st, ops, 0x10FFFu, 3u, buf));
        assert(buf[0] == 0x11 && buf[1] == 0x22 && buf[2] == 0x33);

        // Page 2 refused -> whole read fails closed with zero flat fallback
        mock_xlate_mode = 1;
        const unsigned prev_low = mock_low_reads;
        assert(!rpc_guard_read_bytes<MockArchState>(st, ops, 0x10FFFu, 3u, buf));
        assert(mock_low_reads == prev_low);
    }

    // 6. Span crossing 0x2fff -> 0x3001 splits at page boundary
    {
        RpcMemGuardState st = base_state();
        st.xlate_armed = true;
        st.paged_mmu_enabled = true;
        mock_xlate_mode = 0;
        low_alias[0x2FFFu] = 0x5A;
        phys_mem[0x04000u] = 0xA5;
        assert(rpc_guard_read_bytes<MockArchState>(st, ops, 0x2FFFu, 2u, buf));
        assert(buf[0] == 0x5A && buf[1] == 0xA5);
    }

    // 7. Generation-mismatch retry & bounded refusal
    {
        RpcMemGuardState st = base_state();
        st.xlate_armed = true;
        st.paged_mmu_enabled = true;
        mock_xlate_mode = 0;
        phys_mem[0x50000u] = 0x13;
        mock_churn_countdown = 1; // mismatch once, then succeed with updated 0x42
        assert(rpc_guard_read_bytes<MockArchState>(st, ops, 0x10000u, 1u, buf));
        assert(buf[0] == 0x42);

        mock_fail_match_always = true; // Coherent lane retains 12 bounded attempts.
        const unsigned before_matches = mock_matches;
        assert(!rpc_guard_read_bytes<MockArchState>(st, ops, 0x10000u, 1u, buf));
        assert(mock_matches - before_matches == 12);
        mock_fail_match_always = false;
        // A resolver's low-alias answer is insufficient without caller-owned backing.
        st.ram_size = 0;
        st.lowmem_aperture_size = 0;
        const unsigned before_low = mock_low_reads;
        assert(!rpc_guard_read_bytes<MockArchState>(st, ops, 0x1000u, 2u, buf));
        assert(mock_low_reads == before_low);
    }

    // 8. Non-XLATE data_translation_on path & PA-bounds check
    {
        RpcMemGuardState st = base_state();
        st.xlate_armed = false;
        st.data_translation_on = true;
        st.paged_mmu_enabled = true;
        phys_mem[0x30000u] = 0x9E;
        assert(rpc_guard_read_bytes<MockArchState>(st, ops, 0x10000u, 1u, buf));
        assert(buf[0] == 0x9E);

        mock_arch_translate_outside_ram = true;
        assert(!rpc_guard_read_bytes<MockArchState>(st, ops, 0x10000u, 1u, buf));
        mock_arch_translate_outside_ram = false;
    }

    // 9. MMIO span refusal (EA and translated PA)
    {
        RpcMemGuardState st = base_state();
        mock_mmio_addr = 0x10004u;
        mock_mmio_len = 0x10u;
        assert(!rpc_guard_read_bytes<MockArchState>(st, ops, 0x10000u, 8u, buf));
        st.xlate_armed = true;
        mock_mmio_addr = 0x50000u; // translated PA is MMIO
        mock_mmio_len = 0x10u;
        assert(!rpc_guard_read_bytes<MockArchState>(st, ops, 0x10000u, 4u, buf));
        mock_mmio_len = 0;
    }

    // 10. mem_search bounds alignment without wraparound
    {
        uint64_t s = 0, e = 0;
        rpc_mem_search_bounds(0xFFFFFFFDu, 0xFFFFFFFFu, 0u, 0x100000u, &s, &e);
        assert(s == 0x100000000ULL && s >= e);
        rpc_mem_search_bounds(0u, 0u, 0x1000u, 0x2000u, &s, &e);
        assert(s == 0x1000ULL && e == 0x3000ULL);
    }

    // 11. rpc_guard_find_vcb_for_drive under Coherent VM-on (paged + page-straddling VCB)
    {
        auto write_be16 = [](uint8_t *p, uint16_t v) {
            p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)(v & 0xFFu);
        };
        auto write_be32 = [](uint8_t *p, uint32_t v) {
            p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
            p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)(v & 0xFFu);
        };
        auto write_vcb = [&](uint8_t *dst, uint32_t next, uint16_t sig, int16_t drv, const char *vn) {
            memset(dst, 0, 0x4cu);
            write_be32(dst + 0x00, next);
            write_be16(dst + 0x08, sig);
            size_t len = strlen(vn);
            dst[0x2c] = (uint8_t)len;
            memcpy(dst + 0x2d, vn, len);
            write_be16(dst + 0x48, (uint16_t)drv);
        };

        RpcMemGuardState st = base_state();
        st.xlate_armed = true;
        st.paged_mmu_enabled = true;
        mock_xlate_mode = 0; // 0x10000->0x50000, 0x11000->0x20000, 0x12000->0x60000
        char name[32] = "";

        // Head == 0 in S1a lowmem -> fail closed as UNREADABLE
        write_be32(low_alias + 0x0358u, 0u);
        assert(rpc_guard_find_vcb_for_drive<MockArchState>(st, ops, 2, name, sizeof name) == RPC_VCB_UNREADABLE);

        // Chain: node1 at 0x10000 (PA 0x50000, drive 8 'BD') -> node2 straddling 0x10FE0..0x1102C
        // across 0x50FE0 and 0x20000 (drive 2 'H+' 'WorkDisk1') -> 0
        write_be32(low_alias + 0x0358u, 0x10000u);
        write_vcb(phys_mem + 0x50000u, 0x10FE0u, 0x4244u, 8, "untitled");
        uint8_t vcb2[0x4cu];
        write_vcb(vcb2, 0u, 0x482bu, 2, "WorkDisk1");
        memcpy(phys_mem + 0x50FE0u, vcb2, 0x20u);
        memcpy(phys_mem + 0x20000u, vcb2 + 0x20u, 0x4cu - 0x20u);

        assert(rpc_guard_find_vcb_for_drive<MockArchState>(st, ops, 2, name, sizeof name) == RPC_VCB_FOUND);
        assert(strcmp(name, "WorkDisk1") == 0);
        assert(rpc_guard_find_vcb_for_drive<MockArchState>(st, ops, 9, name, sizeof name) == RPC_VCB_NOT_FOUND);
        assert(name[0] == 0);

        // Unmapped tail page makes missing drive UNREADABLE rather than NOT_FOUND
        mock_xlate_mode = 1; // >= 0x11000 refused
        assert(rpc_guard_find_vcb_for_drive<MockArchState>(st, ops, 2, name, sizeof name) == RPC_VCB_UNREADABLE);

        // Cycle of self-links terminates as UNREADABLE
        mock_xlate_mode = 0;
        write_vcb(phys_mem + 0x50000u, 0x10000u, 0x4244u, 8, "untitled");
        assert(rpc_guard_find_vcb_for_drive<MockArchState>(st, ops, 2, name, sizeof name) == RPC_VCB_UNREADABLE);
    }

    printf("PASS policy_tests\n");
    return 0;
}
'''


def extract_rpc_mem_handlers(src: str) -> str:
    start = src.index("static int ns_rpc_handle_read_memory(rpc_connection_t *conn)")
    end = src.index("\n}\n", start) + 3
    read_mem = src[start:end]

    s_start = src.index("static int ns_rpc_handle_mem_search(rpc_connection_t *conn)")
    s_end = src.index("\n}\n", s_start) + 3
    mem_search = src[s_start:s_end]

    j_start = src.index("static int ns_rpc_handle_mem_read_json(rpc_connection_t *conn)")
    j_end = src.index("\n}\n", j_start) + 3
    mem_json = src[j_start:j_end]

    return read_mem + "\n" + mem_search + "\n" + mem_json


class RpcServerMemTest(unittest.TestCase):
    def compile_and_run(self, source: str, label: str) -> str:
        with tempfile.TemporaryDirectory(prefix=f"ns3732-{label}-") as tmp:
            cpp_path = Path(tmp) / "test.cpp"
            bin_path = Path(tmp) / "test"
            cpp_path.write_text(source)
            cmd = [
                os.environ.get("CXX", "c++"),
                "-std=c++17", "-Wall", "-Wextra", "-Werror",
                "-I", str(UNIX_DIR),
                str(cpp_path), "-o", str(bin_path),
            ]
            comp = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(comp.returncode, 0, comp.stderr)
            run = subprocess.run([str(bin_path)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            return run.stdout

    def test_pure_guard_policy_and_vm_translation(self):
        out = self.compile_and_run(CPP_POLICY_TESTS, "policy")
        self.assertIn("PASS policy_tests", out)

    def test_extracted_rpc_handlers_fail_closed_without_disconnecting(self):
        src = RPC_SERVER_CPP.read_text()
        self.assertNotIn("Mac2HostAddr(", src)
        handlers = extract_rpc_mem_handlers(src)

        harness = CPP_HARNESS_HEAD + r'''
#include <cstdarg>
#include <string>

struct rpc_connection_t { int dummy; };
enum {
    RPC_ERROR_NO_ERROR = 0,
    RPC_ERROR_GENERIC = -1000,
    RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH = -1006,
    RPC_TYPE_INVALID = 0,
    RPC_TYPE_CHAR = -2000,
    RPC_TYPE_UINT32 = -2003,
    RPC_TYPE_STRING = -2004,
    RPC_TYPE_ARRAY = -2005,
};

static uint32_t g_arg_u32[3];
static int g_reply_kind = -1;
static int g_reply_array_len = -1;
static std::vector<uint8_t> g_reply_bytes;
static std::string g_reply_str;
static RpcMemGuardState g_state;

static int rpc_method_get_args(rpc_connection_t *conn, ...) {
    va_list ap;
    va_start(ap, conn);
    int idx = 0;
    for (;;) {
        int tag = va_arg(ap, int);
        if (tag == RPC_TYPE_INVALID) break;
        assert(tag == RPC_TYPE_UINT32);
        uint32_t *out = va_arg(ap, uint32_t *);
        *out = g_arg_u32[idx++];
    }
    va_end(ap);
    return 0;
}

static int rpc_method_send_reply(rpc_connection_t *conn, ...) {
    va_list ap;
    va_start(ap, conn);
    int tag = va_arg(ap, int);
    g_reply_kind = tag;
    if (tag == RPC_TYPE_INVALID) {
        g_reply_array_len = -1;
        g_reply_bytes.clear();
        g_reply_str.clear();
    } else if (tag == RPC_TYPE_ARRAY) {
        int elem = va_arg(ap, int);
        int len = va_arg(ap, int);
        const uint8_t *ptr = va_arg(ap, const uint8_t *);
        int end_tag = va_arg(ap, int);
        assert(elem == RPC_TYPE_CHAR);
        assert(end_tag == RPC_TYPE_INVALID);
        g_reply_array_len = len;
        g_reply_bytes.assign(ptr ? ptr : (const uint8_t *)"", ptr ? ptr + len : (const uint8_t *)"");
    } else if (tag == RPC_TYPE_STRING) {
        const char *s = va_arg(ap, const char *);
        int end_tag = va_arg(ap, int);
        assert(end_tag == RPC_TYPE_INVALID);
        g_reply_str = s ? s : "";
    } else {
        assert(false && "unexpected reply tag");
    }
    va_end(ap);
    return 0;
}

static uint32_t RAMBase = 0u, RAMSize = sizeof(phys_mem);

static bool ns_rpc_read_guest_bytes(uint32_t addr, uint32_t len, uint8_t *out) {
    return rpc_guard_read_bytes<MockArchState>(g_state, base_ops(), addr, len, out);
}

static bool ns_rpc_read_guest_u32(uint32_t addr, uint32_t *out_word) {
    return rpc_guard_read_u32<MockArchState>(g_state, base_ops(), addr, out_word);
}
''' + handlers + r'''
int main() {
    rpc_connection_t conn = {1};
    g_state = base_state();
    g_state.xlate_armed = true;
    g_state.paged_mmu_enabled = true;

    // 1. read_memory len == 0 -> empty array, RPC_ERROR_NO_ERROR
    g_arg_u32[0] = 0x10000u;
    g_arg_u32[1] = 0u;
    assert(ns_rpc_handle_read_memory(&conn) == RPC_ERROR_NO_ERROR);
    assert(g_reply_kind == RPC_TYPE_ARRAY && g_reply_array_len == 0);

    // 2. read_memory valid discontiguous VM-on span
    mock_xlate_mode = 0;
    phys_mem[0x50FFFu] = 0xAB;
    phys_mem[0x20000u] = 0xCD;
    g_arg_u32[0] = 0x10FFFu;
    g_arg_u32[1] = 2u;
    assert(ns_rpc_handle_read_memory(&conn) == RPC_ERROR_NO_ERROR);
    assert(g_reply_kind == RPC_TYPE_ARRAY && g_reply_array_len == 2);
    assert(g_reply_bytes[0] == 0xAB && g_reply_bytes[1] == 0xCD);

    // 3. read_memory partial-page refusal -> RPC_TYPE_INVALID reply AND RPC_ERROR_NO_ERROR (never disconnect!)
    mock_xlate_mode = 1;
    g_arg_u32[0] = 0x10FFFu;
    g_arg_u32[1] = 2u;
    assert(ns_rpc_handle_read_memory(&conn) == RPC_ERROR_NO_ERROR);
    assert(g_reply_kind == RPC_TYPE_INVALID);

    // 4. mem_search page-skip across refused middle page [0x10000, 0x13000)
    mock_xlate_mode = 2; // 0x10000->0x50000, 0x11000->refused (-1), 0x12000->0x60000
    g_state.xlate_armed = true;
    phys_mem[0x50004u] = 0xDE; phys_mem[0x50005u] = 0xAD;
    phys_mem[0x50006u] = 0xBE; phys_mem[0x50007u] = 0xEF;
    phys_mem[0x60008u] = 0xDE; phys_mem[0x60009u] = 0xAD;
    phys_mem[0x6000Au] = 0xBE; phys_mem[0x6000Bu] = 0xEF;
    g_arg_u32[0] = 0xDEADBEEFu;
    g_arg_u32[1] = 0x10000u;
    g_arg_u32[2] = 0x13000u;
    assert(ns_rpc_handle_mem_search(&conn) == RPC_ERROR_NO_ERROR);
    assert(g_reply_kind == RPC_TYPE_STRING);
    assert(g_reply_str.find("\"0x00010004\"") != std::string::npos);
    assert(g_reply_str.find("\"0x00012008\"") != std::string::npos);
    assert(g_reply_str.find("\"count\":2") != std::string::npos);

    // 5. mem_search with start >= end -> 0 matches cleanly (including wraparound start)
    g_arg_u32[0] = 0xDEADBEEFu;
    g_arg_u32[1] = 0xFFFFFFFDu;
    g_arg_u32[2] = 0xFFFFFFFFu;
    assert(ns_rpc_handle_mem_search(&conn) == RPC_ERROR_NO_ERROR);
    assert(g_reply_str.find("\"count\":0") != std::string::npos);

    // 6. mem_read_json emits 0xDEADC0DE on refused/unmapped words and guards 32-bit wrap
    mock_xlate_mode = 1; // 0x10FFC->0x50FFC (last byte 0xAB), 0x11000 refused
    g_arg_u32[0] = 0x10FFCu;
    g_arg_u32[1] = 8u;
    assert(ns_rpc_handle_mem_read_json(&conn) == RPC_ERROR_NO_ERROR);
    assert(g_reply_str.find("\"hex\":\"000000ab deadc0de\"") != std::string::npos);

    g_arg_u32[0] = 0xFFFFFFFCu;
    g_arg_u32[1] = 8u;
    assert(ns_rpc_handle_mem_read_json(&conn) == RPC_ERROR_NO_ERROR);
    assert(g_reply_str.find("\"hex\":\"deadc0de deadc0de\"") != std::string::npos);

    printf("PASS extracted_handlers\n");
    return 0;
}
'''
        out = self.compile_and_run(harness, "handlers")
        self.assertIn("PASS extracted_handlers", out)


if __name__ == "__main__":
    unittest.main()
