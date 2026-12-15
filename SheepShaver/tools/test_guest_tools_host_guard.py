#!/usr/bin/env python3
"""Offline unit tests for Guest Tools host-presence guard and testbench_bridge.h."""

import subprocess
import tempfile
import unittest
from pathlib import Path


TOOLS = Path(__file__).resolve().parent
SHAVER = TOOLS.parent
LAUNCHER = TOOLS / "guest-tools-launcher"
TESTBENCH_BRIDGE = SHAVER / "src" / "include" / "testbench_bridge.h"


HOST_GUARD_HARNESS = r"""
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint16_t UInt16;
typedef uint32_t UInt32;
typedef unsigned char Boolean;
typedef unsigned char Str255[256];
typedef void *UniversalProcPtr;
typedef UInt32 ProcInfoType;

enum {
    kCStackBased = 1,
    kFourByteCode = 3
};

static UInt32 g_lowmem_2860 = 0;
static UInt32 g_lowmem_2864 = 0;
static unsigned g_call_universal_proc_calls = 0;
static UInt32 g_fake_nonce_regs[4] = {0, 0, 0, 0};
static UInt32 g_fake_report_d0 = 0;
static char g_last_msg[256] = "";

static UInt32 test_read_lowmem32(UInt32 addr) {
    if (addr == 0x2860u) return g_lowmem_2860;
    if (addr == 0x2864u) return g_lowmem_2864;
    return 0u;
}
#define GT_READ_LOWMEM32(addr) test_read_lowmem32((UInt32)(addr))
#define TESTBENCH_NO_FILESYSTEM 1
#define TESTBENCH_DISABLE_STATIC_ASSERTS 1

static void MakeDataExecutable(void *p, unsigned long l) { (void)p; (void)l; }

/* Fail loudly if CallUniversalProc is ever reached without the host signature. */
static UInt32 CallUniversalProc(UniversalProcPtr u, ProcInfoType i, ...) {
    (void)u; (void)i;
    assert(g_lowmem_2860 == 0x53485354u && g_lowmem_2864 == 0x42616168u);
    ++g_call_universal_proc_calls;
    if (i == 0x000003f1u) {
        va_list ap;
        va_start(ap, i);
        const unsigned char *pstr = va_arg(ap, const unsigned char *);
        UInt32 *out_regs = va_arg(ap, UInt32 *);
        va_end(ap);
        size_t len = pstr[0];
        memcpy(g_last_msg, pstr + 1, len);
        g_last_msg[len] = '\0';
        if (strcmp(g_last_msg, "[SHEEPSTATION-TESTBENCH]nonce") == 0) {
            memcpy(out_regs, g_fake_nonce_regs, sizeof(g_fake_nonce_regs));
            return g_fake_nonce_regs[0];
        }
        out_regs[0] = g_fake_report_d0;
        out_regs[1] = out_regs[2] = out_regs[3] = 0u;
        return out_regs[0];
    }
    return 0x4E534F4Bu;
}
"""

HOST_GUARD_TEST_MAIN = r"""
#include "testbench_report.h"

static UInt32 simulate_settings_invoke_bridge(UInt32 out_regs[4]) {
    out_regs[0] = out_regs[1] = out_regs[2] = out_regs[3] = 0u;
    if (!gt_host_present()) return 0u;
    Str255 pstr;
    gt_cstr_to_pstr("[SHEEPSTATION-SETTINGS]status", pstr);
    return CallUniversalProc((UniversalProcPtr)0x1, kTbProcInfo, pstr, out_regs);
}

int main(void) {
    char nonce[64];
    UInt32 regs[4];

    /* 1. Real Mac / QEMU / DingusPPC / stock SheepShaver: zeroed 0x2860/0x2864 -> MUST NOT invoke 0xfe67. */
    g_lowmem_2860 = 0u;
    g_lowmem_2864 = 0u;
    assert(!gt_host_present());
    assert(!tb_query_nonce(nonce, sizeof(nonce)));
    assert(!tb_report(0u, "abc"));
    assert(simulate_settings_invoke_bridge(regs) == 0u);
    assert(g_call_universal_proc_calls == 0u);

    /* 2. Partial signature ('SHST' at 0x2860 without 'Baah' at 0x2864) -> MUST NOT invoke 0xfe67. */
    g_lowmem_2860 = 0x53485354u;
    g_lowmem_2864 = 0u;
    assert(!gt_host_present());
    assert(!tb_query_nonce(nonce, sizeof(nonce)));
    assert(!tb_report(0u, "abc"));
    assert(simulate_settings_invoke_bridge(regs) == 0u);
    assert(g_call_universal_proc_calls == 0u);

    /* 3. Foreign value at 0x2864 -> MUST NOT invoke 0xfe67. */
    g_lowmem_2860 = 0x53485354u;
    g_lowmem_2864 = 0x4E4F5045u;
    assert(!gt_host_present());
    assert(!tb_report(0u, "abc"));
    assert(g_call_universal_proc_calls == 0u);

    /* 4. Valid SheepStation ('SHST' at 0x2860 + 'Baah' at 0x2864) -> proceeds cleanly and decodes nonce. */
    g_lowmem_2860 = 0x53485354u;
    g_lowmem_2864 = 0x42616168u;
    assert(gt_host_present());
    g_fake_nonce_regs[0] = kTbMagicHeader | 6u;
    g_fake_nonce_regs[1] = 0x61626331u; /* "abc1" */
    g_fake_nonce_regs[2] = 0x32330000u; /* "23" */
    assert(tb_query_nonce(nonce, sizeof(nonce)));
    assert(strcmp(nonce, "abc123") == 0);
    g_fake_report_d0 = 1u;
    assert(tb_report(7u, nonce));
    assert(strcmp(g_last_msg, "[SHEEPSTATION-TESTBENCH]rc=7 nonce=abc123") == 0);
    assert(g_call_universal_proc_calls == 2u);

    /* 5. Guest Tools installed-version formatter clamps bounds and formats canonical key=val pairs. */
    char gt_buf[96];
    assert(gt_format_guest_tools_installed(gt_buf, sizeof(gt_buf), 7UL, 1u, 0u) > 0);
    assert(strcmp(gt_buf, "[SHEEPSTATION-SETTINGS]guest-tools-installed disc=7 cert=1 tz=0") == 0);
    assert(gt_format_guest_tools_installed(gt_buf, sizeof(gt_buf), 0UL, 0u, 1u) > 0);
    assert(strcmp(gt_buf, "[SHEEPSTATION-SETTINGS]guest-tools-installed disc=0 cert=0 tz=1") == 0);
    assert(gt_format_guest_tools_installed(gt_buf, sizeof(gt_buf), 99999UL, 1u, 1u) > 0);
    assert(strcmp(gt_buf, "[SHEEPSTATION-SETTINGS]guest-tools-installed disc=65535 cert=1 tz=1") == 0);
    assert(gt_format_guest_tools_installed(gt_buf, 16, 7UL, 1u, 1u) == 0);

    printf("PASS guest_tools_host_guard\n");
    return 0;
}
"""


TESTBENCH_BRIDGE_TEST_C = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "testbench_bridge.h"

int main(void) {
    NsTestbenchDecision d;
    const char *msg;

    /* Unrelated DebugStr is NOT ours. */
    msg = "[SHEEPSTATION-SETTINGS]status";
    d = ns_testbench_parse_and_decide(msg, strlen(msg), "1", "abc");
    assert(d.kind == NS_TB_NOT_OURS);

    /* Disabled when NS_TESTBENCH is unset / 0 / anything other than "1". */
    msg = "[SHEEPSTATION-TESTBENCH]rc=0 nonce=abc";
    assert(ns_testbench_parse_and_decide(msg, strlen(msg), NULL, "abc").kind == NS_TB_IGNORED);
    assert(ns_testbench_parse_and_decide(msg, strlen(msg), "0", "abc").kind == NS_TB_IGNORED);
    assert(ns_testbench_parse_and_decide(msg, strlen(msg), "true", "abc").kind == NS_TB_IGNORED);

    /* Enabled: valid rc 0..49 with matching nonce. */
    d = ns_testbench_parse_and_decide(msg, strlen(msg), "1", "abc");
    assert(d.kind == NS_TB_REPORT && d.rc == 0u && strcmp(d.nonce, "abc") == 0 && d.regs[0] == 1u);

    msg = "[SHEEPSTATION-TESTBENCH]rc=49 nonce=run_49-X";
    d = ns_testbench_parse_and_decide(msg, strlen(msg), "1", "run_49-X");
    assert(d.kind == NS_TB_REPORT && d.rc == 49u && strcmp(d.nonce, "run_49-X") == 0);

    /* Nonce mismatch refused. */
    d = ns_testbench_parse_and_decide(msg, strlen(msg), "1", "other");
    assert(d.kind == NS_TB_NONCE_MISMATCH);

    /* Malformed payloads refused. */
    const char *bad[] = {
        "[SHEEPSTATION-TESTBENCH]rc=50 nonce=abc",
        "[SHEEPSTATION-TESTBENCH]rc=-1 nonce=abc",
        "[SHEEPSTATION-TESTBENCH]rc=00 nonce=abc",
        "[SHEEPSTATION-TESTBENCH]rc=0 nonce=",
        "[SHEEPSTATION-TESTBENCH]rc=0 nonce=a b",
        "[SHEEPSTATION-TESTBENCH]rc=0",
        "[SHEEPSTATION-TESTBENCH]junk",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        d = ns_testbench_parse_and_decide(bad[i], strlen(bad[i]), "1", NULL);
        assert(d.kind == NS_TB_MALFORMED);
    }

    /* Nonce query packs up to 12 bytes into d0..d3 with zero guest RAM writes. */
    msg = "[SHEEPSTATION-TESTBENCH]nonce";
    d = ns_testbench_parse_and_decide(msg, strlen(msg), "1", "0123456789ab");
    assert(d.kind == NS_TB_NONCE_QUERY);
    assert(d.regs[0] == (NS_TB_MAGIC_HEADER | 12u));
    assert(d.regs[1] == 0x30313233u);
    assert(d.regs[2] == 0x34353637u);
    assert(d.regs[3] == 0x38396162u);

    printf("PASS testbench_bridge\n");
    return 0;
}
"""


class GuestToolsHostGuardTest(unittest.TestCase):
    def test_source_files_invoke_host_guard_before_0xfe67_and_0xfe7f(self):
        for rel, sym in (
            ("sheepstation_settings.c", "gt_host_present()"),
            ("get_classic_software.c", "gt_host_present()"),
            ("setup_hibernate.c", "gt_host_present()"),
            ("setup_webcam.c", "gt_host_present()"),
            ("testbench_report.h", "gt_host_present()"),
            ("guest_tools_common.h", "gt_host_present()"),
            ("setup_guest_tools.c", "gt_emit_guest_tools_installed"),
            ("install_certificate.c", "gt_emit_guest_tools_installed"),
            ("set_time_zone.c", "gt_emit_guest_tools_installed"),
            ("hibernate-init/hibernate_init.c", "0x53485354"),
            ("webcam-vdig/webcam_init.c", "0x53485354"),
        ):
            text = (LAUNCHER / rel).read_text(encoding="utf-8")
            self.assertIn(sym, text, f"{rel} missing host-presence guard {sym}")

    def test_offline_guard_refuses_without_signature_and_testbench_bridge(self):
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            stub = tdir / "Multiverse.h"
            stub.write_text("#ifndef MULTIVERSE_H\n#define MULTIVERSE_H\n#endif\n", encoding="utf-8")

            guard_src = tdir / "guard_test.c"
            guard_src.write_text(HOST_GUARD_HARNESS + HOST_GUARD_TEST_MAIN, encoding="utf-8")
            guard_bin = tdir / "guard_test"
            comp1 = subprocess.run(
                ["cc", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                 "-I", str(tdir), "-I", str(LAUNCHER),
                 str(guard_src), "-o", str(guard_bin)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp1.returncode, 0, comp1.stdout + comp1.stderr)
            run1 = subprocess.run([str(guard_bin)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run1.returncode, 0, run1.stdout + run1.stderr)
            self.assertIn("PASS guest_tools_host_guard", run1.stdout)

            tb_src = tdir / "tb_bridge_test.c"
            tb_src.write_text(TESTBENCH_BRIDGE_TEST_C, encoding="utf-8")
            tb_bin = tdir / "tb_bridge_test"
            comp2 = subprocess.run(
                ["cc", "-Wall", "-Wextra", "-Werror",
                 "-I", str(TESTBENCH_BRIDGE.parent),
                 str(tb_src), "-o", str(tb_bin)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp2.returncode, 0, comp2.stdout + comp2.stderr)
            run2 = subprocess.run([str(tb_bin)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run2.returncode, 0, run2.stdout + run2.stderr)
            self.assertIn("PASS testbench_bridge", run2.stdout)


if __name__ == "__main__":
    unittest.main()
