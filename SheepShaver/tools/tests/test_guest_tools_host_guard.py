#!/usr/bin/env python3
"""Offline unit tests for Guest Tools host-presence guard and testbench_bridge.h."""

import re
import subprocess
import tempfile
import unittest
from pathlib import Path


TOOLS = Path(__file__).resolve().parents[1]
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
    def test_source_files_invoke_boot_volume_writable_guard(self):
        for rel in (
            "install_certificate.c",
            "setup_hibernate.c",
            "setup_pointer.c",
            "setup_webcam.c",
            "setup_printer.c",
            "setup_agent.c",
            "sheepstation_settings.c",
            "get_classic_software.c",
            "setup_guest_tools.c",
        ):
            text = (LAUNCHER / rel).read_text(encoding="utf-8")
            self.assertIn("gt_boot_volume_is_writable()", text,
                          f"{rel} missing gt_boot_volume_is_writable() guard")

    def test_source_files_invoke_host_guard_before_0xfe67_and_0xfe7f(self):
        for rel, sym in (
            ("sheepstation_settings.c", "gt_host_present()"),
            ("get_classic_software.c", "gt_host_present()"),
            ("setup_hibernate.c", "gt_host_present()"),
            ("setup_webcam.c", "gt_host_present()"),
            ("setup_pointer.c", "gt_host_present()"),
            ("setup_agent.c", "gt_host_present()"),
            ("sheepstation_agent.c", "gt_host_present()"),
            ("testbench_report.h", "gt_host_present()"),
            ("guest_tools_common.h", "gt_host_present()"),
            ("setup_guest_tools.c", "gt_emit_guest_tools_installed"),
            ("install_certificate.c", "gt_emit_guest_tools_installed"),
            ("hibernate-init/hibernate_init.c", "0x53485354"),
            ("webcam-vdig/webcam_init.c", "0x53485354"),
            ("pointer-init/pointer_init.c", "0x53485354"),
        ):
            text = (LAUNCHER / rel).read_text(encoding="utf-8")
            self.assertIn(sym, text, f"{rel} missing host-presence guard {sym}")

    def test_agent_never_touches_an_ejected_disk(self):
        """Seen live: reading, opening or searching a disk that is ejected but still on the desktop
        stopped the Mac behind a request to insert it. Only the volume list is safe before the check."""
        text = (LAUNCHER / "sheepstation_agent.c").read_text(encoding="utf-8")

        def body(start):
            rest = text[text.index(start):]
            return rest[:rest.index("\n}\n")]

        def disk_calls(code):
            return re.findall(r"\b((?:PB|FS|gt_find)\w+)\(", code)

        self.assertEqual(disk_calls(body("static OSErr find_volume(")), ["PBHGetVInfoSync"])
        checks = {
            "static OSErr find_local_volume(": ("if (gt_is_ejected(&pb)) return volOffLinErr;", []),
            "static Boolean find_app_by_creator(": ("if (gt_is_ejected(&vp)) continue;", ["PBHGetVInfoSync"]),
            "    /* Catalog search across mounted": ("if (gt_is_ejected(&vp)) continue;", ["PBHGetVInfoSync"]),
            "    if (flags == kGaOpenDoc) {": ("gt_is_ejected(&volume)) {\n            return volOffLinErr;", []),
        }
        for start, (check, allowed) in checks.items():
            code = body(start)
            self.assertEqual(code.count(check), 1, start)
            before, after = code.split(check)
            self.assertEqual(disk_calls(before), allowed, start)
            self.assertTrue(disk_calls(after), start)
        read = body("static OSErr handle_read_verb(")
        self.assertEqual(disk_calls(read[:read.index("find_local_volume(")]), [])
        # sheepstation_agent.c uses shared gt_is_ejected() rather than defining its own copy.
        self.assertNotIn("is_ejected(", re.sub(r"\bgt_is_ejected\(", "", text))

    def test_ejected_is_told_from_a_disk_without_a_drive(self):
        text = (LAUNCHER / "guest_tools_common.h").read_text(encoding="utf-8")
        rule = re.search(r"static inline Boolean gt_is_ejected\(.*?return (.*?);", text, re.S).group(1)
        program = """
            #include <assert.h>
            typedef struct { struct { short ioVDrvInfo, ioVDRefNum, ioVFSID; } volumeParam; } HParamBlockRec;
            static int gt_is_ejected(const HParamBlockRec *pb) { return %s; }
            static int t(short drv, short dref, short fs) { HParamBlockRec p = {{drv, dref, fs}}; return gt_is_ejected(&p); }
            int main(void) {
                assert(!t(4, -65, 0));      /* in its drive, seen live */
                assert(t(0, 4, 0));         /* ejected, seen live */
                assert(t(0, -4, 0));        /* taken offline */
                assert(!t(1, -63, 25185));  /* Shared Folders, seen live */
                assert(!t(0, -50, 26985));  /* a server without a drive */
                assert(!t(0, 0, 26985));
                assert(t(0, 4, 18504));     /* an ejected foreign disc */
                return 0;
            }""" % rule
        with tempfile.TemporaryDirectory() as tmp:
            source, binary = Path(tmp) / "t.c", Path(tmp) / "t"
            source.write_text(program, encoding="utf-8")
            subprocess.run(["cc", "-o", str(binary), str(source)], check=True, timeout=60)
            subprocess.run([str(binary)], check=True, timeout=10)

    def test_gt_find_app_skips_ejected_disks(self):
        """#392: Install Certificate uses gt_find_app; ejected discs must be skipped before
        Desktop DB or PBCatSearch touches them so Mac OS does not prompt to reinsert them."""
        text = (LAUNCHER / "guest_tools_common.h").read_text(encoding="utf-8")
        ejected_fn = re.search(
            r"static inline Boolean gt_is_ejected\(const HParamBlockRec \*pb\)\n\{.*?\n\}",
            text, re.S,
        )
        find_fn = re.search(
            r"static inline Boolean gt_find_app\(OSType creator, FSSpec \*out\)\n\{.*?\n\}",
            text, re.S,
        )
        self.assertIsNotNone(ejected_fn)
        self.assertIsNotNone(find_fn)
        find_code = find_fn.group(0)
        find_body = find_code[find_code.index("{"):]
        check = "if (gt_is_ejected(&vp)) continue;"
        self.assertEqual(find_body.count(check), 1)
        before, after = find_body.split(check)
        self.assertEqual(re.findall(r"\b((?:PB|FS|gt_find)\w+)\(", before), ["PBHGetVInfoSync"])
        self.assertEqual(
            re.findall(r"\b((?:PB|FS|gt_find)\w+)\(", after),
            ["gt_find_in_desktop_db", "gt_find_by_catalog_search"],
        )

        program = f"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef unsigned char Boolean;
typedef int16_t OSErr;
typedef uint32_t OSType;
typedef unsigned char *StringPtr;
typedef unsigned char Str255[256];
typedef struct {{ short vRefNum; long parID; Str255 name; }} FSSpec;
typedef struct {{
    struct {{
        StringPtr ioNamePtr;
        short ioVRefNum;
        short ioVolIndex;
        short ioVDrvInfo;
        short ioVDRefNum;
        short ioVFSID;
    }} volumeParam;
}} HParamBlockRec;
enum {{ noErr = 0, nsvErr = -35 }};

typedef struct {{
    short vref;
    short drv;
    short dref;
    short fsid;
    bool in_dtdb;
    bool in_cat;
}} MockVol;

static const MockVol g_vols[] = {{
    {{ -10, 0,   4,     0, true,  true }}, /* ejected local disk: must never be searched */
    {{ -11, 0,   4, 18504, true,  true }}, /* ejected foreign disc: must never be searched */
    {{ -12, 0, -50, 26985, false, false }}, /* server without a drive: searched, no match */
    {{ -13, 4, -65,     0, false, false }}, /* mounted disk without match */
    {{ -14, 4, -66,     0, false, true }}, /* mounted disk matched via catalog search */
}};
static unsigned g_vinfo_calls = 0;
static unsigned g_dt_calls[5];
static unsigned g_cat_calls[5];

static OSErr PBHGetVInfoSync(HParamBlockRec *pb) {{
    ++g_vinfo_calls;
    short idx = pb->volumeParam.ioVolIndex;
    if (idx < 1 || (size_t)idx > sizeof(g_vols) / sizeof(g_vols[0])) return nsvErr;
    const MockVol *v = &g_vols[idx - 1];
    pb->volumeParam.ioVRefNum = v->vref;
    pb->volumeParam.ioVDrvInfo = v->drv;
    pb->volumeParam.ioVDRefNum = v->dref;
    pb->volumeParam.ioVFSID = v->fsid;
    return noErr;
}}

static int vol_slot(short vref) {{
    for (size_t i = 0; i < sizeof(g_vols) / sizeof(g_vols[0]); ++i) {{
        if (g_vols[i].vref == vref) return (int)i;
    }}
    return -1;
}}

static Boolean gt_find_in_desktop_db(short vRefNum, OSType creator, FSSpec *out) {{
    (void)creator;
    int slot = vol_slot(vRefNum);
    assert(slot >= 0);
    assert(slot != 0 && slot != 1); /* ejected discs must be skipped before Desktop DB */
    ++g_dt_calls[slot];
    if (g_vols[slot].in_dtdb) {{
        out->vRefNum = vRefNum;
        return true;
    }}
    return false;
}}

static Boolean gt_find_by_catalog_search(short vRefNum, OSType creator, FSSpec *out) {{
    (void)creator;
    int slot = vol_slot(vRefNum);
    assert(slot >= 0);
    assert(slot != 0 && slot != 1); /* ejected discs must be skipped before PBCatSearch */
    ++g_cat_calls[slot];
    if (g_vols[slot].in_cat) {{
        out->vRefNum = vRefNum;
        return true;
    }}
    return false;
}}

{ejected_fn.group(0)}

{find_code}

int main(void) {{
    FSSpec out;
    memset(&out, 0, sizeof out);

    assert(!gt_find_app(0x4d4f5353u, NULL));
    assert(g_vinfo_calls == 0);

    assert(gt_find_app(0x4d4f5353u, &out));
    assert(out.vRefNum == -14);
    assert(g_dt_calls[0] == 0 && g_cat_calls[0] == 0);
    assert(g_dt_calls[1] == 0 && g_cat_calls[1] == 0);
    assert(g_dt_calls[2] == 1 && g_cat_calls[2] == 1);
    assert(g_dt_calls[3] == 1 && g_cat_calls[3] == 1);
    assert(g_dt_calls[4] == 1 && g_cat_calls[4] == 1);
    return 0;
}}
"""
        with tempfile.TemporaryDirectory() as tmp:
            source, binary = Path(tmp) / "find_app_test.c", Path(tmp) / "find_app_test"
            source.write_text(program, encoding="utf-8")
            comp = subprocess.run(
                ["cc", "-Wall", "-Wextra", "-Werror", str(source), "-o", str(binary)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp.returncode, 0, comp.stdout + comp.stderr)
            subprocess.run([str(binary)], check=True, timeout=10)

    def test_agent_reports_exactly_the_verbs_it_handles(self):
        text = (LAUNCHER / "sheepstation_agent.c").read_text(encoding="utf-8")
        optional = re.compile(r"#ifdef (?:NS_FINDER_SELECTION_SPIKE|NS_GUEST_AGENT_TEST_VERB)\n.*?#endif\n", re.S)
        standard = optional.sub("", text)
        self.assertNotIn("TestWork", re.sub(r"kGaVerbTestWork = 23U,", "", standard))
        cmake = (LAUNCHER / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertRegex(cmake, r'option\(NS_GUEST_AGENT_TEST_VERB "[^"]*" OFF\)')
        for build, source in (("standard", standard), ("all options", text)):
            handled = set(re.findall(r"case (kGaVerb\w+):", source))
            reported = set(re.findall(r"1UL << (kGaVerb\w+)", source))
            self.assertGreaterEqual(len(handled), 4, build)
            self.assertEqual(reported, handled, build)
        # The mark the engine looks for, and the plain poll that RC4 and earlier need.
        engine = (SHAVER / "src" / "guest_agent_bridge.h").read_text(encoding="utf-8")
        self.assertIn("kGaPollCaps = 0x43000000UL", text)
        self.assertRegex(engine, r"NS_GA_POLL_CAPS\s+= 0x43000000u")
        self.assertRegex(text, r"kGaPollCaps, poll_cmd, regs\);\s+if \(regs\[0\] == kGaResultRejected\)"
                               r"\s+call_0xfe67\([^;]*kGaBufMaxLen, 0UL, poll_cmd, regs\);")

    def test_agent_run_script_guardrails_and_resources(self):
        agent_c = (LAUNCHER / "sheepstation_agent.c").read_text(encoding="utf-8")
        agent_r = (LAUNCHER / "sheepstation_agent.r").read_text(encoding="utf-8")
        cmake = (LAUNCHER / "CMakeLists.txt").read_text(encoding="utf-8")

        # 2 MB preferred and minimum partition size; no link-time AppleScriptLib dependency.
        self.assertRegex(agent_r, r"2048 \* 1024,\s*2048 \* 1024\s*\};")
        self.assertNotIn("AppleScriptLib", cmake)

        # 256 KB stack reserved before MaxApplZone().
        main_body = agent_c[agent_c.index("int main(void)"):]
        self.assertLess(main_body.index("SetApplLimit("), main_body.index("MaxApplZone("))
        self.assertIn("kGaStackReserveBytes = 262144L", agent_c)

        # fetch_content is available in standard builds (outside NS_GUEST_AGENT_TEST_VERB).
        optional = re.compile(r"#ifdef (?:NS_FINDER_SELECTION_SPIKE|NS_GUEST_AGENT_TEST_VERB)\n.*?#endif\n", re.S)
        standard = optional.sub("", agent_c)
        self.assertIn("static OSErr fetch_content(", standard)
        self.assertIn("kGaVerbRunScript = 7U", standard)

        # Per-script OSA component lifecycle, CurResFile restore, memory floors, and send/quit guards.
        for needle in (
            '"\\pAppleScriptLib"',
            "GetSharedLibrary(",
            "FindSymbol(",
            "OpenDefaultComponent(",
            "CloseComponent(",
            "CurResFile()",
            "UseResFile(",
            "kGaMinStartFreeMem = 1048576UL",
            "kGaMinRunFreeMem = 262144UL",
            "kGaMaxScriptSource = 16384U",
            "kGaMaxScriptResult = 32768U",
            "kGaScriptGraceTicks = 30UL",
            "in_osa_send == 0UL",
            "longjmp(g_script_jmp, 1)",
            "ev_class == kGaSysEventSuite && ev_id == kGaAERunScript",
            "source == kAESameProcess",
            "hdr[0] = 'N';",
        ):
            self.assertIn(needle, standard)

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

    def test_setup_guest_tools_update_mechanics(self):
        setup_src = (LAUNCHER / "setup_guest_tools.c").read_text(encoding="utf-8")
        self.assertIn("FlushVol", setup_src)
        self.assertIn("0f2112f4686204bd01d5a381d0adaee706b013ab", setup_src)

        host_test = r"""
#define SETUP_GUEST_TOOLS_HOST_TEST 1
#define GUEST_TOOLS_COMMON_H 1
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UInt8;
typedef uint16_t UInt16;
typedef uint32_t UInt32;
typedef int16_t SInt16;
typedef int32_t SInt32;
typedef unsigned char Boolean;
typedef unsigned char Str255[256];
typedef int16_t OSErr;
typedef uint32_t OSType;
typedef uint32_t ResType;
typedef int32_t Size;
typedef int16_t ScriptCode;
#define GT_READ_LOWMEM32(addr) (0u)
#include "gt_host_guard.h"
#include "setup_guest_tools.c"

static OSErr g_mock_publish_err = 0;
static unsigned g_mock_publish_calls = 0;
static unsigned g_mock_emit_calls = 0;
static unsigned g_mock_alert_calls = 0;
static OSErr g_mock_alert_err = 0;

static OSErr mock_publish(long disc_version, const char *tools_digest, const char *display_sig) {
    (void)disc_version; (void)tools_digest; (void)display_sig;
    ++g_mock_publish_calls;
    return g_mock_publish_err;
}

static Boolean mock_emit(unsigned long disc_version, Boolean cert, Boolean tz) {
    (void)disc_version; (void)cert; (void)tz;
    ++g_mock_emit_calls;
    return true;
}

static void mock_alert(OSErr err) {
    ++g_mock_alert_calls;
    g_mock_alert_err = err;
}

int main(void) {
    char buf[512];
    WizardManifest m;
    ToolsReceipt rcpt;

    /* 1. Wizard index parsing with TOOLS_DIGEST= and legacy index without TOOLS_DIGEST= */
    snprintf(buf, sizeof buf,
        "SHEEPSTATION-WIZARD/1\rDISC_VERSION=11\rTOOLS_DIGEST=0123456789abcdef\r"
        "ITEM|10|1|interactive|cert|Cert|Cert|Install|-|Summary\r");
    assert(parse_wizard_index(buf, strlen(buf), &m));
    assert(m.disc_version == 11);
    assert(strcmp(m.tools_digest, "0123456789abcdef") == 0);
    assert(m.count == 1);
    free_wizard_manifest(&m);

    snprintf(buf, sizeof buf,
        "SHEEPSTATION-WIZARD/1\rDISC_VERSION=10\r"
        "ITEM|10|1|interactive|cert|Cert|Cert|Install|-|Summary\r");
    assert(parse_wizard_index(buf, strlen(buf), &m));
    assert(m.disc_version == 10);
    assert(m.tools_digest[0] == '\0');
    free_wizard_manifest(&m);

    /* 1b. Dynamic wizard list > 16 items (25 items and cap 256; 257 rejected) */
    {
        size_t cap = 64 * 1024;
        char *big = (char *)malloc(cap);
        assert(big != NULL);
        size_t off = (size_t)snprintf(big, cap, "SHEEPSTATION-WIZARD/1\rDISC_VERSION=21\r");
        for (int i = 0; i < 25; i++) {
            off += (size_t)snprintf(big + off, cap - off,
                "ITEM|%d|%d|run|%s-%d|Tool %d|Folder %d|Entry %d|%s|Summary %d\r",
                10 + i, i % 2,
                (i == 24) ? "os93-upgrade" : "tool", i, i, i, i,
                (i == 23) ? "enhanced" : "-", i);
        }
        assert(parse_wizard_index(big, off, &m));
        assert(m.count == 25);
        filter_manifest_for_capability(&m, true);
        assert(m.count == 25);
        filter_manifest_for_capability(&m, false);
        assert(m.count == 23);
        free_wizard_manifest(&m);

        off = (size_t)snprintf(big, cap, "SHEEPSTATION-WIZARD/1\rDISC_VERSION=21\r");
        for (int i = 0; i < 256; i++) {
            off += (size_t)snprintf(big + off, cap - off,
                "ITEM|%d|0|run|t-%d|T%d|F%d|E%d|-|S\r", 1 + i, i, i, i, i);
        }
        assert(parse_wizard_index(big, off, &m));
        assert(m.count == 256);
        free_wizard_manifest(&m);

        off = (size_t)snprintf(big, cap, "SHEEPSTATION-WIZARD/1\rDISC_VERSION=21\r");
        for (int i = 0; i < 257; i++) {
            off += (size_t)snprintf(big + off, cap - off,
                "ITEM|%d|0|run|t-%d|T%d|F%d|E%d|-|S\r", 1 + i, i, i, i, i);
        }
        assert(!parse_wizard_index(big, off, &m));
        assert(m.items == NULL && m.count == 0);
        free(big);
    }

    /* 1c. commit_tools_receipt_and_notify suppresses host emit on receipt failure */
    {
        WizardManifest cm = {0};
        ToolsCommitOps ops = {mock_publish, mock_emit, mock_alert};
        cm.disc_version = 21;
        strcpy(cm.tools_digest, "abcdef01");

        g_mock_publish_calls = g_mock_emit_calls = g_mock_alert_calls = 0;
        g_mock_publish_err = -44; /* wPrErr */
        assert(!commit_tools_receipt_and_notify(&cm, "1024x768@32#1", true, true, false, false, &ops));
        assert(g_mock_publish_calls == 1 && g_mock_alert_calls == 1 && g_mock_alert_err == -44);
        assert(g_mock_emit_calls == 0);

        g_mock_publish_calls = g_mock_emit_calls = g_mock_alert_calls = 0;
        g_mock_publish_err = 0;
        assert(commit_tools_receipt_and_notify(&cm, "1024x768@32#1", true, true, false, false, &ops));
        assert(g_mock_publish_calls == 1 && g_mock_alert_calls == 0 && g_mock_emit_calls == 1);
    }

    /* 2. Receipt format + parse + upgrade detection */
    m.disc_version = 11;
    strcpy(m.tools_digest, "abcdef01");
    size_t n = format_tools_receipt(buf, sizeof buf, 10, "12345678", "1024x768@32#1");
    assert(n > 0);
    assert(parse_tools_receipt(buf, n, &rcpt));
    assert(rcpt.present);
    assert(rcpt.disc_version == 10);
    assert(strcmp(rcpt.tools_digest, "12345678") == 0);
    assert(strcmp(rcpt.display_sig, "1024x768@32#1") == 0);
    assert(tools_upgrade_status(&m, &rcpt) == kUpgradeAvailable);

    /* Same disc_version=11, different tools_digest still detects upgrade! */
    n = format_tools_receipt(buf, sizeof buf, 11, "12345678", "1024x768@32#1");
    assert(parse_tools_receipt(buf, n, &rcpt));
    assert(tools_upgrade_status(&m, &rcpt) == kUpgradeAvailable);

    /* Matching disc_version and tools_digest -> up to date */
    n = format_tools_receipt(buf, sizeof buf, 11, "abcdef01", "1024x768@32#1");
    assert(parse_tools_receipt(buf, n, &rcpt));
    assert(tools_upgrade_status(&m, &rcpt) == kUpgradeUpToDate);

    /* 3. Localized Extensions (Disabled) matcher */
    assert(is_localized_disabled_folder_name("Extensions (Disabled)"));
    assert(is_localized_disabled_folder_name("Extensions (d\x8esactiv\x8e" "es)"));
    assert(is_localized_disabled_folder_name("Systemerweiterungen (Deaktiviert)"));
    assert(is_localized_disabled_folder_name("Estensioni (Disattivate)"));
    assert(is_localized_disabled_folder_name("Extensies (Uit)"));
    assert(is_localized_disabled_folder_name("\x8b\x40\x94\x5c\x8a\x67\x92\xa3\x81\x69\x8e\x67\x97\x70\x92\xe2\x8e\x7e\x81\x6a"));
    assert(!is_localized_disabled_folder_name("Extensions"));
    assert(!is_localized_disabled_folder_name("Control Panels (Disabled)"));

    printf("PASS setup_guest_tools_update_mechanics\n");
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            (tdir / "Multiverse.h").write_text("", encoding="utf-8")
            src = tdir / "setup_test.c"
            src.write_text(host_test, encoding="utf-8")
            out_bin = tdir / "setup_test"
            comp = subprocess.run(
                ["cc", "-Wall", "-Wextra", "-Werror", "-Wno-multichar",
                 "-Wno-unused-function", "-I", str(tdir), "-I", str(LAUNCHER),
                 str(src), "-o", str(out_bin)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp.returncode, 0, comp.stdout + comp.stderr)
            run = subprocess.run([str(out_bin)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("PASS setup_guest_tools_update_mechanics", run.stdout)

    def test_get_classic_software_skips_ejected_disks(self):
        """#425: Get Classic Software must skip ejected discs before calling FSMakeFSSpec."""
        text = (LAUNCHER / "get_classic_software.c").read_text(encoding="utf-8")

        def body(start):
            rest = text[text.index(start):]
            return rest[:rest.index("\n}\n")]

        vol_still = body("static Boolean volume_still_mounted(")
        self.assertIn("PBHGetVInfoSync(&pb) == noErr && !gt_is_ejected(&pb)", vol_still)

        find_body = body("static Boolean find_mounted_payload(")
        check = "if (gt_is_ejected(&pb)) continue;"
        self.assertEqual(find_body.count(check), 1)
        before, after = find_body.split(check)
        self.assertEqual(re.findall(r"\b((?:PB|FS)\w+)\(", before), ["PBHGetVInfoSync"])
        self.assertIn("FSMakeFSSpec(", after)

    def test_script_send_proc_enforces_shared_deadline_and_stop_flags(self):
        """#425: script_send_proc must clamp outgoing AE timeouts to remaining host ms,
        short-circuit sends after host_stop/oom_stop, and re-check on errAETimeout."""
        text = (LAUNCHER / "sheepstation_agent.c").read_text(encoding="utf-8")
        clamp_fn = re.search(
            r"static long clamp_ae_timeout_ticks\(long requested, UInt32 rem_ms\)\n\{.*?\n\}",
            text, re.S,
        )
        self.assertIsNotNone(clamp_fn, "missing clamp_ae_timeout_ticks")

        send_start = text.index("static pascal OSErr script_send_proc(")
        send_body = text[send_start:text.index("\n}\n", send_start)]
        call_pos = send_body.index("++g_script.in_osa_send;")
        before_send = send_body[:call_pos]
        after_send = send_body[call_pos:]
        self.assertIn("if (g_should_quit || g_script.host_stop || g_script.oom_stop)", before_send)
        self.assertIn("check_host_status(true, &rem_ms)", before_send)
        self.assertIn("clamp_ae_timeout_ticks(timeOutInTicks, rem_ms)", before_send)
        self.assertIn("timeOutInTicks = clamped_ticks;", before_send)
        self.assertIn("if (err == kGaErrAETimeout && !g_script.host_stop)", after_send)
        self.assertIn("check_host_status(true, NULL)", after_send)

        program = f"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t UInt32;

{clamp_fn.group(0)}

int main(void) {{
    /* 0 ms left stops immediately. */
    assert(clamp_ae_timeout_ticks(120L, 0UL) == 0L);
    assert(clamp_ae_timeout_ticks(-1L, 0UL) == 0L);

    /* kAEDefaultTimeout (-1) and kNoTimeOut (-2) clamp to remaining ticks (ceil). */
    assert(clamp_ae_timeout_ticks(-1L, 1000UL) == 60L);
    assert(clamp_ae_timeout_ticks(-2L, 1001UL) == 61L);
    assert(clamp_ae_timeout_ticks(0L, 2500UL) == 150L);
    assert(clamp_ae_timeout_ticks(-1L, 1UL) == 1L);

    /* Longer explicit timeout clamps to remaining budget; shorter explicit stays intact. */
    assert(clamp_ae_timeout_ticks(36000L, 2500UL) == 150L);
    assert(clamp_ae_timeout_ticks(60L, 2500UL) == 60L);
    assert(clamp_ae_timeout_ticks(150L, 2500UL) == 150L);

    /* Huge rem_ms (49.7 days) converts cleanly without overflowing 32-bit signed ticks. */
    assert(clamp_ae_timeout_ticks(-1L, 0xFFFFFFFFUL) == 257698038L);
    assert(clamp_ae_timeout_ticks(500L, 0xFFFFFFFFUL) == 500L);
    return 0;
}}
"""
        with tempfile.TemporaryDirectory() as tmp:
            source, binary = Path(tmp) / "clamp.c", Path(tmp) / "clamp"
            source.write_text(program, encoding="utf-8")
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-o", str(binary), str(source)], check=True, timeout=60)
            subprocess.run([str(binary)], check=True, timeout=10)

    def test_gt_boot_volume_is_writable_and_settings_queries(self):
        common_text = (LAUNCHER / "guest_tools_common.h").read_text(encoding="utf-8")
        writable_fn = re.search(
            r"static inline Boolean gt_boot_volume_is_writable\(void\)\n\{.*?\n\}",
            common_text, re.S,
        )
        self.assertIsNotNone(writable_fn, "missing gt_boot_volume_is_writable")

        program = f"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t UInt8;
typedef uint16_t UInt16;
typedef uint32_t UInt32;
typedef int16_t OSErr;
typedef unsigned char Boolean;
typedef unsigned char *StringPtr;
typedef unsigned char Str255[256];
typedef struct {{
    struct {{
        StringPtr ioNamePtr;
        short ioVRefNum;
        short ioVolIndex;
        uint16_t ioVAtrb;
    }} volumeParam;
}} HParamBlockRec;
enum {{ noErr = 0, nsvErr = -35, kSystemFolderType = 0x6d616373 }};

static OSErr g_ff_err = 0;
static short g_ff_vref = -1;
static OSErr g_vinfo_err = 0;
static uint16_t g_vatrb = 0;
static UInt32 g_sig1 = 0;
static UInt32 g_sig2 = 0;
static UInt32 g_mock_status_d0 = 0;
static UInt32 g_mock_cap_d0 = 0;
static unsigned g_query_calls = 0;

static OSErr FindFolder(short vRefNum, uint32_t folderType, Boolean createFolder,
                        short *foundVRefNum, long *foundDirID) {{
    assert(vRefNum == -32768);
    assert(folderType == kSystemFolderType);
    assert(createFolder == 0);
    *foundVRefNum = g_ff_vref;
    *foundDirID = 2;
    return g_ff_err;
}}

static OSErr PBHGetVInfoSync(HParamBlockRec *pb) {{
    assert(pb->volumeParam.ioVolIndex == 0);
    assert(pb->volumeParam.ioNamePtr == NULL);
    assert(pb->volumeParam.ioVRefNum == g_ff_vref);
    if (g_vinfo_err != 0) return g_vinfo_err;
    pb->volumeParam.ioVAtrb = g_vatrb;
    return noErr;
}}

static UInt32 test_read_lowmem32(UInt32 addr) {{
    if (addr == 0x2860u) return g_sig1;
    if (addr == 0x2864u) return g_sig2;
    return 0u;
}}
#define GT_READ_LOWMEM32(addr) test_read_lowmem32((UInt32)(addr))
#define GUEST_TOOLS_COMMON_H 1
#define GT_SETTINGS_QUERY_HOST_TEST 1
#define GT_SETTINGS_QUERY_HAS_MOCK 1
#include "gt_host_guard.h"

static Boolean gt_query_settings_regs(const char *cmd, UInt32 out_regs[4]) {{
    out_regs[0] = out_regs[1] = out_regs[2] = out_regs[3] = 0u;
    if (!gt_host_present()) return 0;
    ++g_query_calls;
    if (strcmp(cmd, "[SHEEPSTATION-SETTINGS]status") == 0) {{
        out_regs[0] = g_mock_status_d0;
    }} else if (strcmp(cmd, "[SHEEPSTATION-SETTINGS]capability") == 0) {{
        out_regs[0] = g_mock_cap_d0;
    }}
    return 1;
}}

#include "gt_settings_query.h"

{writable_fn.group(0)}

int main(void) {{
    /* 1. gt_boot_volume_is_writable */
    g_ff_err = 0; g_ff_vref = -2; g_vinfo_err = 0;
    g_vatrb = 0x0000u; assert(gt_boot_volume_is_writable());
    g_vatrb = 0x8000u; assert(!gt_boot_volume_is_writable()); /* software lock */
    g_vatrb = 0x0080u; assert(!gt_boot_volume_is_writable()); /* hardware lock */
    g_vatrb = 0x8080u; assert(!gt_boot_volume_is_writable());
    g_vatrb = 0x0000u; g_vinfo_err = nsvErr; assert(!gt_boot_volume_is_writable());
    g_vinfo_err = 0; g_ff_err = nsvErr; assert(!gt_boot_volume_is_writable());

    /* 2. gt_settings_query without host signature */
    g_sig1 = g_sig2 = 0u;
    g_mock_status_d0 = 0x53010002u;
    g_mock_cap_d0 = 0x53030001u;
    assert(!gt_query_sheepssl_effective());
    assert(!gt_query_machine_enhanced());
    assert(g_query_calls == 0u);

    /* 3. gt_settings_query with host signature */
    g_sig1 = 0x53485354u;
    g_sig2 = 0x42616168u;
    g_mock_status_d0 = 0x53010000u;
    assert(!gt_query_sheepssl_effective());
    g_mock_status_d0 = 0x53010002u;
    assert(gt_query_sheepssl_effective());

    g_mock_cap_d0 = 0u; /* NS_GS_RESULT_REJECTED */
    assert(!gt_query_machine_enhanced());
    g_mock_cap_d0 = 0x53030000u; /* Faithful */
    assert(!gt_query_machine_enhanced());
    g_mock_cap_d0 = 0x53030001u; /* Enhanced */
    assert(gt_query_machine_enhanced());
    assert(g_query_calls == 5u);

    printf("PASS gt_boot_volume_is_writable_and_settings_queries\\n");
    return 0;
}}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            (tdir / "Multiverse.h").write_text("", encoding="utf-8")
            src = tdir / "writable_and_query.c"
            out = tdir / "writable_and_query"
            src.write_text(program, encoding="utf-8")
            comp = subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                 "-I", str(tdir), "-I", str(LAUNCHER),
                 str(src), "-o", str(out)],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(comp.returncode, 0, comp.stdout + comp.stderr)
            run = subprocess.run([str(out)], capture_output=True, text=True, timeout=10)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("PASS gt_boot_volume_is_writable_and_settings_queries", run.stdout)


if __name__ == "__main__":
    unittest.main()
