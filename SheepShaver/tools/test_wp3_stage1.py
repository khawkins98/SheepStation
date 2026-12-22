#!/usr/bin/env python3
"""Compile the actual DEC/RFI mirror seams for the default-off WP3 experiment.

Synthetic cells pin write authority, comparison liveness and actual-read history;
they do not prove redundancy in a guest, app, Shut Down or another memory arm.
The production header and source bodies are consumed directly, not reimplemented.
"""
from pathlib import Path
import json
import itertools
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
INCLUDE = ROOT / "src/include"
GLUE = ROOT / "src/kpx_cpu/sheepshaver_glue.cpp"
EXECUTE = ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp"
EMUL_OP = ROOT / "src/emul_op.cpp"
MAIN = ROOT / "src/Unix/unix_lifecycle.cpp"
MAIN_UNIX = ROOT / "src/Unix/main_unix.cpp"


def body(text, signature):
    start = text.index(signature)
    opening = text.index("{", start)
    depth = 0
    for i in range(opening, len(text)):
        depth += {"{": 1, "}": -1}.get(text[i], 0)
        if depth == 0:
            return text[start:i + 1]
    raise AssertionError("unterminated source seam: " + signature)


def program(glue, execute, emul_op, main):
    start = glue.index('static const bool s_ipl_mirror = MachineEnvFlag("NS_M18_IPL_MIRROR");')
    dec = glue[start:glue.index("/* Paired observation:", start)]
    rfi = body(execute, "static inline void ns_m18_ipl_mirror_ext_rfi(")
    machine = (ROOT / "src/machine/machine_profile.cpp").read_text()
    env_flag = body(machine, "bool MachineEnvFlag(const char *name)")
    shutdown = emul_op[emul_op.index("static void e2e_check_host_shutdown(void)\n{"):]
    request = body(shutdown, "if (host_shutdown_requested)")
    dialog = shutdown[shutdown.index("uint32 fw, kind = 0, visible = 0, dialog_items"):
                      shutdown.index("static uint32 logged_dialog_record")]
    settle = shutdown[shutdown.index("case PH_SETTLE_DIALOG:"):shutdown.index("case PH_PAUSED:")]
    verify = shutdown[shutdown.index("case PH_VERIFY:"):shutdown.index("case PH_DONE:")]
    action = body(emul_op, "static void wp3_observe_shutdown_action(")
    exit_site = main.index("if (power_off_requested && !host_force_quit &&")
    exit_emit = main[exit_site:main.index("\n\t\tbreak;", exit_site)]
    return r'''
#include "ns_wp3.h"
#include "ns_wp3_phase.h"
#include "ns_wp3_line_witness.h"
#include "ns_wp3_bridge.h"
#include "ns_shutdown_dialog_ready.h"
#include <stdint.h>
#include <string>
extern bool wp3_other_tu_enabled();
extern const NsWp3State *wp3_other_tu_state();
using uint32 = uint32_t;
using uint16 = uint16_t;
static uint32 KernelDataAddr = 0x680fe000;
static uint16 live_value, forge_value;
static uint16 g_ns_ipl_mirror_last_live = 0, g_ns_ipl_mirror_last_forge = 0;
static unsigned reads, writes;
static int last_site = -2;
static bool bad_address;
static const NsCtCounter &dec_counter = ns_ct_state().c[NS_CT_FORGE_COPY_IPL_DEC];
static const NsCtCounter &rfi_counter = ns_ct_state().c[NS_CT_FORGE_COPY_IPL_RFI];
enum { NS_EDP_IPL_MIRROR_DEC_LIVE_TO_FORGE, NS_EDP_IPL_MIRROR_DEC_FORGE_TO_LIVE,
       NS_EDP_IPL_MIRROR_EXT_RFI };
''' + env_flag + r'''
static bool MachineProfileIsNewWorld() { return true; }
static uint32 ns_nk_live_kdp_base(uint32) { return 0x100000; }
static uint32 sdr1_reg() { return 7; }
static uint32 pc() { return 0x6806db94; }
static void ns_edp_redirect_note_ipl_mirror(unsigned, int site, uint32, uint32) {
    last_site = site;
}
static uint16 ReadMacInt16(uint32 address) {
    ++reads;
    if (address == 0x101070) return live_value;
    if (address == KernelDataAddr + 0x1070) return forge_value;
    bad_address = true; return 0;
}
static void WriteMacInt16(uint32 address, uint16 value) {
    ++writes;
    if (address == 0x101070) live_value = value;
    else if (address == KernelDataAddr + 0x1070) forge_value = value;
    else bad_address = true;
}
static uint16 vm_read_memory_2(uint32 address) { return ReadMacInt16(address); }
static void vm_write_memory_2(uint32 address, uint16 value) { WriteMacInt16(address, value); }
static void dec_seam() {
''' + dec + "\n}\n" + rfi + r'''
using int16 = int16_t;
using uint8 = uint8_t;
enum { PH_IDLE, PH_HOLD_POWER, PH_WAIT_DIALOG, PH_SETTLE_DIALOG, PH_PAUSED, PH_VERIFY, PH_DONE };
static int s_shutdown_phase, s_shutdown_counter, s_returns_sent, s_action_kind;
static bool host_shutdown_requested = true;
static bool host_restart_requested = false;
static bool front_visible = true;
static uint8 s_dialog_owner[32] = {6, 'F', 'i', 'n', 'd', 'e', 'r'};
static unsigned s_settle_foreign;
static ns_shutdown::Dwell s_dialog_dwell;
static uint32 fake_ticks = 100;
static uint8 window_memory[0x3400];
static void power_release_held_modifiers() {}
static void keypath_sample(const char *) {}
static void ns_dr_r24_stream_arm_host_shutdown() {}
static void power_receipt_begin() {}
static void power_receipt_confirmed() {}
static void quiet_shutdown_engage() {}
static void quiet_shutdown_cleanup() {}
// #3175: e2e_check_host_shutdown takes the NS_NM_QUEUE snapshot just before the request marker.
// The reader walks guest memory and is inert unless armed; this fixture never arms it.
static void ns_nm_queue_request() {}
static void ADBKeyDown(int code) { fprintf(stderr, "FIXTURE ADB down %02x\n", code); }
static void ADBKeyUp(int code) { fprintf(stderr, "FIXTURE ADB up %02x\n", code); }
static bool e2e_read_word(int address, int, uint32 *out) {
    *out = address == 0x16a ? fake_ticks : 0x2000;
    return true;
}
static bool e2e_read_field(uint32, int offset, int, uint32 *out) {
    *out = offset == 0x6c ? 2 : offset == 0x6e ? front_visible : offset == 0x9c ? 0x3000 : 1;
    return true;
}
static bool e2e_read_bytes(uint32 address, uint8 *out, size_t length) {
    if (uint64_t(address) + length > sizeof(window_memory)) return false;
    memcpy(out, window_memory + address, length);
    return true;
}
static void title(const char *text) {
    window_memory[0x3228] = strlen(text);
    memcpy(window_memory + 0x3229, text, strlen(text));
}
static void make_dialog() {
    memcpy(window_memory + 0x910, s_dialog_owner, sizeof(s_dialog_owner));
    window_memory[0x3002] = 0x31;  // DITL handle -> 3100
    window_memory[0x3104] = 0x33;  // first DITL item -> ControlHandle 3300
    window_memory[0x310b] = 20;    // item rect bottom
    window_memory[0x310d] = 100;   // item rect right
    window_memory[0x310e] = 4;     // standard button item
    window_memory[0x3302] = 0x32;  // ControlHandle -> ControlRecord 3200
    window_memory[0x3206] = 0x20;  // control owner -> WindowRecord 2000
    window_memory[0x320d] = 20;    // control rect bottom
    window_memory[0x320f] = 100;   // control rect right
    window_memory[0x3210] = 1;     // visible
    title("Shut Down");
}
''' + action + r'''
static void shutdown_request() {
''' + request + r'''
}
static void shutdown_tick() {
''' + dialog + r'''
    switch (s_shutdown_phase) {
''' + settle + verify + r'''
    default: break;
    }
}
static void cpu_exit(bool power_off_requested, bool host_force_quit, int cuda_request) {
    constexpr int CUDA_CMD_RESET_SYSTEM = 1;
''' + exit_emit + r'''
}
#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "FIXTURE-FAIL line=%d: %s\n", __LINE__, #condition); return 1; } } while (0)
int main(int argc, char **argv) {
    const std::string mode = argc > 1 ? argv[1] : "parser";
    static char stderr_buffer[8192];
    if (mode == "abrupt-dec-difference") {
        CHECK(setvbuf(stderr, stderr_buffer, _IOFBF, sizeof(stderr_buffer)) == 0);
        atexit(ns_ct_report_exit_atexit);
    }
    if (!ns_wp3_init_from_env(MachineEnvFlag("NS_M18_EDP_REDIRECT"))) return 2;
    ns_contract_tripwire_init();
    ns_wp3_phase::bind_cpu_owner();
    const bool skip = ns_wp3_no_dec_ipl_copy();
    CHECK(wp3_other_tu_enabled() == skip && wp3_other_tu_state() == &ns_wp3_state());
    /* Late environment edits cannot change the cached experiment. */
    setenv("NS_WP3", skip ? "" : "no-dec-ipl-copy", 1);
    CHECK(ns_wp3_no_dec_ipl_copy() == skip);
    if (mode == "parser") return 0;
    if (mode == "post") {
        live_value = 4; forge_value = 0;
        dec_seam();
        CHECK(writes == (skip ? 0u : 1u));
        CHECK(live_value == 4 && forge_value == (skip ? 0 : 4));
        CHECK(dec_counter.hits == 1 && dec_counter.differ == 1 && reads == 4);
        CHECK(last_site == NS_EDP_IPL_MIRROR_DEC_LIVE_TO_FORGE);
    } else if (mode == "retire") {
        live_value = forge_value = 2;
        dec_seam();
        CHECK(writes == 0 && last_site == -1);
        forge_value = 9;
        dec_seam();
        CHECK(writes == (skip ? 0u : 1u));
        CHECK(live_value == (skip ? 2 : 9) && forge_value == 9);
        CHECK(dec_counter.hits == 2 && dec_counter.differ == 1 && reads == 8);
        CHECK(last_site == NS_EDP_IPL_MIRROR_DEC_FORGE_TO_LIVE);
    } else if (mode == "history") {
        CHECK(skip);
        live_value = 9; forge_value = 1;
        dec_seam();
        CHECK(last_site == NS_EDP_IPL_MIRROR_DEC_LIVE_TO_FORGE);
        dec_seam();
        CHECK(last_site == -1);  /* history is actual reads, not an imagined copy */
        CHECK(writes == 0 && reads == 8 && dec_counter.hits == 2 && dec_counter.differ == 2);
    } else if (mode == "rfi") {
        live_value = 11; forge_value = 2;
        ns_m18_ipl_mirror_ext_rfi(0x2000, 0x2000, 0, 7);
        CHECK(writes == 1 && forge_value == 11 && live_value == 11);
        CHECK(rfi_counter.hits == 1 && reads == 2);
        CHECK(last_site == NS_EDP_IPL_MIRROR_EXT_RFI);
    } else if (mode == "abrupt-dec-difference") {
        live_value = 7;
        for (unsigned i = 0; i < 10; ++i) {
            forge_value = 0;
            ns_m18_ipl_mirror_ext_rfi(0x2000, 0x2000, 0, 7);
        }
        CHECK(rfi_counter.differ == 10 && ns_ct_state().copy_diffs_logged == 8);
        forge_value = 0;
        dec_seam();
        dec_seam();
        CHECK(dec_counter.differ == 2 && ns_ct_state().copy_diffs_logged == 8);
        // Simulate abrupt death without stdio or atexit cleanup. The parent
        // can see the buffered comparison only if its source hook flushed it.
        _Exit(73);
    } else if (mode == "phase") {
        using namespace ns_wp3_phase;
        const auto sample = []() { puts(snapshot().c_str()); };
        sample();  // no comparison, no identity
        live_value = forge_value = 2;
        dec_seam();
        live_value = 3;
        ns_m18_ipl_mirror_ext_rfi(0x2000, 0x2000, 0, 7);
        sample();
        sample();  // capture alone does no comparison or guest work
        CHECK(reads == 6 && writes == 1);
        live_value = 4;
        dec_seam();  // the actual comparison sees a difference in the other window
        sample();
        KernelDataAddr += 0x1000;
        dec_seam();
        KernelDataAddr -= 0x1000;
        dec_seam();
        sample();  // same endpoint identity, different viewChanges
        KernelDataAddr = 0x100000;
        dec_seam();
        ns_m18_ipl_mirror_ext_rfi(0x2000, 0x2000, 0, 7);
        sample();  // DEC can see one cell twice; this is not distinct-view evidence
    } else if (mode == "shutdown") {
        shutdown_request();  // exact host branch emitting the request before Power
        shutdown_request();  // no duplicate ordinal from a consumed host flag
        make_dialog();
        s_shutdown_phase = PH_SETTLE_DIALOG;  // existing WAIT captured Finder's owner
        shutdown_tick();
        CHECK(s_returns_sent == 0);
        fake_ticks += 30;
        shutdown_tick();
        CHECK(s_returns_sent == 1 && s_shutdown_phase == PH_VERIFY);

        front_visible = false;
        fprintf(stderr, "FIXTURE foreign process PSN 2 named Finder sees no dialog\n");
        shutdown_tick();
        CHECK(s_returns_sent == 1 && s_shutdown_phase == PH_VERIFY);

        front_visible = true;
        s_shutdown_counter = 29;
        shutdown_tick();
        CHECK(s_shutdown_phase == PH_WAIT_DIALOG);
        s_shutdown_phase = PH_SETTLE_DIALOG;
        s_dialog_dwell.reset();  // existing WAIT reacquires the dialog/dwell
        title("shut Down");      // same length, wrong bytes: readiness must refuse input
        shutdown_tick();
        fake_ticks += 30;
        shutdown_tick();
        CHECK(s_returns_sent == 1 && s_shutdown_phase == PH_SETTLE_DIALOG);
        CHECK(s_dialog_dwell.samples == 0);
        // Preserve the observer's unqualified-title diagnostic coverage without
        // asking the production input gate to send Return to a refused target.
        ns_shutdown::Target refused_target = s_dialog_dwell.target;
        CHECK(e2e_read_bytes(0x3200, refused_target.action_control.bytes,
                            sizeof(refused_target.action_control.bytes)));
        fprintf(stderr, "FIXTURE unqualified action observation only\n");
        wp3_observe_shutdown_action(refused_target, 2);
        fprintf(stderr, "FIXTURE unqualified observation ended without key\n");
        CHECK(s_returns_sent == 1);
        title("Shut Down");
        shutdown_tick();
        fake_ticks += 30;
        shutdown_tick();
        CHECK(s_returns_sent == 2 && s_shutdown_phase == PH_VERIFY);
        cpu_exit(false, false, 0);
        cpu_exit(true, true, 0);
        cpu_exit(true, false, 1);
        fprintf(stderr, "FIXTURE authentic power-off\n");
        cpu_exit(true, false, 0);
    } else return 3;
    CHECK(!bad_address);
    return 0;
}
'''


@unittest.skipIf(shutil.which("c++") is None, "no C++ compiler")
class Wp3Stage1(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.glue, cls.execute = GLUE.read_text(), EXECUTE.read_text()
        cls.emul_op, cls.main = EMUL_OP.read_text(), MAIN.read_text()
        cls.exe = cls.compile("actual", cls.glue, cls.execute)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    @classmethod
    def compile(cls, name, glue, execute, emul_op=None):
        source = Path(cls.tmp.name) / (name + ".cpp")
        source.write_text(program(glue, execute, emul_op or cls.emul_op, cls.main))
        other = Path(cls.tmp.name) / "other.cpp"
        other.write_text('#include "ns_wp3.h"\n'
                         'bool wp3_other_tu_enabled() { return ns_wp3_no_dec_ipl_copy(); }\n'
                         'const NsWp3State *wp3_other_tu_state() { return &ns_wp3_state(); }\n')
        exe = source.with_suffix("")
        r = subprocess.run(["c++", "-std=c++17", "-O1", "-Wall", "-Werror", "-I", str(INCLUDE),
                            str(source), str(other), "-o", str(exe)], capture_output=True, text=True, timeout=120)
        if r.returncode:
            raise AssertionError(r.stderr)
        return exe

    def run_fixture(self, mode, value=None, redirect=None, exe=None, tripwire="1", ui_auth="0"):
        env = {k: v for k, v in os.environ.items()
               if k not in ("NS_WP3", "NS_M18_EDP_REDIRECT", "NS_M18_EXT_EOI_RING",
                            "NS_E2E_SHUTDOWN_PAUSE_AT_MODAL")}
        env["NS_M18_IPL_MIRROR"] = "1"
        env["NS_CONTRACT_TRIPWIRE"] = tripwire
        env["NS_UI_AUTH"] = ui_auth
        if value is not None:
            env["NS_WP3"] = value
        if redirect is not None:
            env["NS_M18_EDP_REDIRECT"] = redirect
        return subprocess.run([str(exe or self.exe), mode], env=env, capture_output=True,
                              text=True, timeout=20)

    def check_fixture(self, mode, value=None, **kwargs):
        r = self.run_fixture(mode, value, **kwargs)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r

    def test_default_on_and_retired_rollback_refusal(self):
        for value in (None, ""):
            for mode in ("post", "retire", "history"):
                with self.subTest(value=value, mode=mode):
                    r = self.check_fixture(mode, value)
                    self.assertIn("[WP3] stages=no-dec-ipl-copy,line,apply,trap-latch,rfi-latch default_on=1", r.stderr)
                    self.assertNotIn("[IPL-MIRROR]", r.stderr)
            for mode in ("post", "retire"):
                with self.subTest(value=value, mode=mode, redirect="1"):
                    r = self.check_fixture(mode, value, redirect="1")
                    self.assertIn("[WP3] stages=line,apply,trap-latch,rfi-latch default_on=1", r.stderr)
                    self.assertIn("[IPL-MIRROR]", r.stderr)
        r = self.run_fixture("post", "none")
        self.assertEqual(r.returncode, 2, r.stderr)
        self.assertIn("[WP3] REFUSED: none is retired", r.stderr)
        self.assertNotIn("[IPL-MIRROR]", r.stderr)

    def test_armed_has_no_dec_writes_but_live_comparison_and_history(self):
        for mode in ("post", "retire", "history"):
            with self.subTest(mode=mode):
                r = self.check_fixture(mode, "no-dec-ipl-copy")
                self.assertIn("[WP3] stages=no-dec-ipl-copy,line,apply default_on=1", r.stderr)
                self.assertNotIn("[IPL-MIRROR]", r.stderr)

    def test_rfi_transport_stays_live_in_both_arms(self):
        for value in ("line", None, "no-dec-ipl-copy"):
            r = self.check_fixture("rfi", value)
            self.assertIn("[IPL-MIRROR-RFI]", r.stderr)

    def test_unknown_empty_and_duplicate_tokens_refuse(self):
        for value in ("line,line", "apply,apply", "trap-latch,trap-latch",
                      "rfi-latch,rfi-latch", "none,line", "line,none", "none,rfi-latch",
                      "none,none", "unknown", "0", " no-dec-ipl-copy", "no-dec-ipl-copy,",
                      ",no-dec-ipl-copy", "no-dec-ipl-copy,no-dec-ipl-copy"):
            with self.subTest(value=value):
                r = self.run_fixture("post", value)
                self.assertEqual(r.returncode, 2, r.stderr)
                self.assertIn("[WP3] REFUSED", r.stderr)
                self.assertNotIn("[IPL-MIRROR]", r.stderr)

    def test_line_selects_independently_of_dec_copy(self):
        line = self.check_fixture("post", "line")
        self.assertIn("[WP3] stages=line,apply default_on=1", line.stderr)
        self.assertIn("[IPL-MIRROR]", line.stderr)
        for value in ("line,no-dec-ipl-copy", "no-dec-ipl-copy,line"):
            both = self.check_fixture("rfi", value)
            self.assertIn("[WP3] stages=no-dec-ipl-copy,line,apply default_on=1", both.stderr)

    def test_apply_is_independent_of_the_dec_copy(self):
        r = self.check_fixture("post", "apply", redirect="1")
        self.assertIn("[WP3] stages=line,apply default_on=1", r.stderr)
        self.assertIn("[IPL-MIRROR]", r.stderr)
        for value in ("apply,no-dec-ipl-copy", "no-dec-ipl-copy,apply"):
            r = self.check_fixture("post", value)
            self.assertIn("[WP3] stages=no-dec-ipl-copy,line,apply default_on=1", r.stderr)
            self.assertNotIn("[IPL-MIRROR]", r.stderr)

    def test_trap_latch_selects_independently(self):
        r = self.check_fixture("post", "trap-latch", redirect="1")
        self.assertIn("[WP3] stages=line,apply,trap-latch default_on=1", r.stderr)
        self.assertIn("[IPL-MIRROR]", r.stderr)
        for value in ("trap-latch,apply", "apply,trap-latch"):
            r = self.check_fixture("post", value)
            self.assertIn("[WP3] stages=line,apply,trap-latch default_on=1", r.stderr)

    def test_rfi_latch_selects_independently(self):
        r = self.check_fixture("post", "rfi-latch", redirect="1")
        self.assertIn("[WP3] stages=line,apply,rfi-latch default_on=1", r.stderr)
        self.assertIn("[IPL-MIRROR]", r.stderr)
        for value in ("rfi-latch,trap-latch", "trap-latch,rfi-latch"):
            r = self.check_fixture("post", value)
            self.assertIn("[WP3] stages=line,apply,trap-latch,rfi-latch default_on=1", r.stderr)
        r = self.check_fixture("post", "rfi-latch,no-dec-ipl-copy,line,apply,trap-latch")
        self.assertIn("[WP3] stages=no-dec-ipl-copy,line,apply,trap-latch,rfi-latch default_on=1", r.stderr)

    def test_all_stage_combinations_have_one_canonical_receipt(self):
        for stages in (("line", "apply"),
                       ("no-dec-ipl-copy", "line", "apply"),
                       ("line", "apply", "trap-latch"),
                       ("no-dec-ipl-copy", "line", "apply", "trap-latch"),
                       ("apply", "trap-latch", "rfi-latch")):
            resolved = (stage for stage in ("no-dec-ipl-copy", "line", "apply", "trap-latch", "rfi-latch")
                        if stage in ("line", "apply") or stage in stages)
            expected = f"[WP3] stages={','.join(resolved)} default_on=1"
            for order in itertools.permutations(stages):
                with self.subTest(order=order):
                    result = self.check_fixture("post", ",".join(order))
                    self.assertEqual(result.stderr.count("[WP3]"), 1, result.stderr)
                    self.assertIn(expected, result.stderr)
                    self.assertEqual("[IPL-MIRROR]" in result.stderr, "no-dec-ipl-copy" not in stages)

    def test_only_effectively_armed_redirect_conflicts(self):
        self.check_fixture("post", "no-dec-ipl-copy", redirect="0")
        for value in ("1", "yes"):
            r = self.run_fixture("post", "no-dec-ipl-copy", redirect=value)
            self.assertEqual(r.returncode, 2)
            self.assertIn("with EDP redirect", r.stderr)
        r = self.check_fixture("post", redirect="1")  # default omits no-dec-ipl-copy under redirect
        # rfi-latch stays selected: its runtime interlock blocks it under redirect (#3237).
        self.assertIn("[WP3] stages=line,apply,trap-latch,rfi-latch default_on=1", r.stderr)
        self.check_fixture("post", "line", redirect="1")  # DEC-copy suppression stays off

    def test_required_runtime_wiring(self):
        main = MAIN_UNIX.read_text()
        seam = 'if (!ns_wp3_init_from_env(MachineEnvFlag("NS_M18_EDP_REDIRECT")))'
        self.assertIn(seam, main)
        self.assertLess(main.index(seam), main.index("ns_contract_tripwire_init();"))
        self.assertIn('NSExitDumpRegisterNamed("ns_wp3_trap_latch_report_exit", ns_wp3_trap_latch_report_exit);', main)
        self.assertIn('NSExitDumpRegisterNamed("ns_wp3_rfi_latch_report_exit", ns_wp3_rfi_latch_report_exit);', main)
        self.assertIn("emul_thread = pthread_self();\n\tns_wp3_phase::bind_cpu_owner();", main)
        self.assertIn("ns_wp3_phase::emit(ns_wp3_phase::Event::ready);",
                      body(self.emul_op, "static void e2e_emit_idle_signals(void)\n{"))

    def test_legacy_nested_return_reraise_keeps_depth_one_suppression(self):
        guard = body(self.glue, "void sheepshaver_cpu::post_nested_return_interrupt(")
        self.assertIn("current_execute_depth() != 1 && MachineProfileIsNewWorld() && ExcAsyncPending()", guard)
        self.assertIn("trigger_interrupt();", guard)
        interrupt = body(self.glue, "void sheepshaver_cpu::interrupt(")
        for retired in ("post_nested_return_interrupt", "trigger_interrupt()", "mark_legacy_return()"):
            self.assertNotIn(retired, interrupt)
        last_restore = {
            "execute_68k": "ns_dr_host_reentry_exit(host_reentry_token,",
            "execute_macos_code": "ctr()= saved_ctr;",
            "execute_ppc": "lr() = saved_lr;",
        }
        for site, restore in last_restore.items():
            caller = body(self.glue, "sheepshaver_cpu::" + site + "(")
            post = 'post_nested_return_interrupt("%s");' % site
            self.assertIn(post, caller)
            self.assertLess(caller.index(restore), caller.index(post))

    def test_phase_counters_and_identity_are_live_only_after_comparisons(self):
        r = self.check_fixture("phase", "no-dec-ipl-copy")
        initial, live, unchanged, differs, moves, same = map(json.loads, r.stdout.splitlines())
        for lane in ("dec", "rfi"):
            self.assertEqual(initial[lane], dict(hits=0, equal=0, differ=0, live=None,
                                                 forge=None, viewChanges=0))
            self.assertEqual(live[lane]["hits"], 1)
            self.assertEqual(live[lane]["live"], "00101070")
            self.assertEqual(live[lane]["forge"], "680ff070")
            self.assertEqual(live[lane]["viewChanges"], 0)
            self.assertEqual(unchanged[lane], live[lane])
        self.assertEqual((live["dec"]["equal"], live["dec"]["differ"]), (1, 0))
        self.assertEqual((live["rfi"]["equal"], live["rfi"]["differ"]), (0, 1))
        self.assertEqual((differs["dec"]["hits"], differs["dec"]["differ"]), (2, 1))
        self.assertEqual(moves["dec"]["forge"], live["dec"]["forge"])
        self.assertEqual(moves["dec"]["viewChanges"], 2)
        self.assertEqual(same["dec"]["live"], same["dec"]["forge"])
        self.assertEqual(same["rfi"], moves["rfi"])
        self.assertEqual([p["seq"] for p in (initial, live, unchanged, differs, moves, same)],
                         [1, 2, 3, 4, 5, 6])

    def test_first_dec_difference_survives_exhausted_rfi_budget_and_abrupt_exit(self):
        r = self.run_fixture("abrupt-dec-difference", "no-dec-ipl-copy")
        self.assertEqual(r.returncode, 73, r.stderr)
        rows = [line for line in r.stderr.splitlines() if line.startswith("[CONTRACT-DIFF]")]
        self.assertEqual(len(rows), 9)
        self.assertTrue(all("name=forge.copy.ipl_rfi" in line for line in rows[:8]))
        self.assertEqual(rows[8], "[CONTRACT-DIFF] #9 name=forge.copy.ipl_dec "
                                  "pc=6806db94 ea=680ff070 off=070 served=00000000 other=00000007")
        self.assertNotIn("when=exit", r.stderr)

    @staticmethod
    def shutdown_events(result):
        events = []
        for line in result.stderr.splitlines():
            if line.startswith("[WP3-PHASE] "):
                _, name, data = line.split(" ", 2)
                events.append((name, json.loads(data)))
        return events

    def test_shutdown_applicable_action_precedes_return_and_rejects_same_name_clear(self):
        r = self.check_fixture("shutdown", ui_auth="1")
        events = self.shutdown_events(r)
        self.assertEqual([(n, p["seq"], p["shutdownOrdinal"]) for n, p in events], [
            ("shutdown-request", 1, 1), ("shutdown-action", 2, 1),
            ("shutdown-action", 3, 1), ("shutdown-action", 4, 1), ("exit", 5, 1),
        ])
        self.assertLess(r.stderr.index("[WP3-PHASE] shutdown-request"),
                        r.stderr.index("FIXTURE ADB down 7f"))
        self.assertLess(r.stderr.index("FIXTURE authentic power-off"),
                        r.stderr.index("[WP3-PHASE] exit"))
        returns = [i for i, line in enumerate(r.stderr.splitlines()) if line == "FIXTURE ADB down 24"]
        self.assertEqual(len(returns), 2)
        for i, (_, row) in enumerate((events[1], events[3]), 1):
            lines = r.stderr.splitlines()
            self.assertEqual((row["actionAttempt"], row["targetWindow"], row["targetControl"]),
                             (i, "00002000", "00003300"))
            passive = (f"[BOOT] WP3 shutdown-action pid={row['pid']} actionAttempt={i} "
                       "targetWindow=00002000 targetControl=00003300 status=")
            self.assertEqual(lines[returns[i - 1] - 1],
                             passive + "qualified")
            self.assertTrue(lines[returns[i - 1] - 2].startswith("[WP3-PHASE] shutdown-action "))
        self.assertEqual(events[1][1]["status"], "captured")
        self.assertIn("dec", events[1][1])
        self.assertEqual(events[2][1]["status"], "unavailable")
        self.assertEqual(events[2][1]["reason"], "unexpected-action-title")
        self.assertNotIn("dec", events[2][1])
        self.assertEqual(events[3][1]["status"], "captured")
        refused = r.stderr.split("FIXTURE unqualified action observation only", 1)[1].split(
            "FIXTURE unqualified observation ended without key", 1)[0]
        self.assertNotIn("FIXTURE ADB", refused)
        self.assertIn("FIXTURE foreign process PSN 2 named Finder sees no dialog", r.stderr)
        self.assertNotIn("shutdown-confirmed", r.stderr)

    def test_passive_shutdown_action_remains_available_without_tripwire(self):
        r = self.check_fixture("shutdown", tripwire="0", ui_auth="1")
        self.assertEqual(self.shutdown_events(r), [])
        passive = [line for line in r.stderr.splitlines() if line.startswith("[BOOT] WP3 ")]
        self.assertEqual(len(passive), 3)
        self.assertIn("actionAttempt=1 targetWindow=00002000 targetControl=00003300 status=qualified",
                      passive[0])
        self.assertIn("actionAttempt=2", passive[1])
        self.assertTrue(passive[1].endswith("status=unexpected-action-title"))
        self.assertIn("actionAttempt=2", passive[2])
        self.assertTrue(passive[2].endswith("status=qualified"))
        for ui_auth in ("0", "yes"):
            r = self.check_fixture("shutdown", tripwire="0", ui_auth=ui_auth)
            self.assertEqual(self.shutdown_events(r), [])
            self.assertNotIn("[BOOT] WP3", r.stderr)
            self.assertEqual(r.stderr.count("FIXTURE ADB down 24"), 2)

    def test_leaking_either_write_comparison_or_rfi_is_detected(self):
        guard = "if (!ns_wp3_no_dec_ipl_copy()) {"
        self.assertEqual(self.glue.count(guard), 1)
        mutants = [
            ("leak-post", self.glue.replace(guard, "if (!ns_wp3_no_dec_ipl_copy() || ipl_site == NS_EDP_IPL_MIRROR_DEC_LIVE_TO_FORGE) {"), self.execute, "post"),
            ("leak-retire", self.glue.replace(guard, "if (!ns_wp3_no_dec_ipl_copy() || ipl_site == NS_EDP_IPL_MIRROR_DEC_FORGE_TO_LIVE) {"), self.execute, "retire"),
            ("blind-comparison", self.glue.replace("if (ns_ct_on())   /* #2927: is this copy load-bearing or a no-op? */",
                                                  "if (false)"), self.execute, "post"),
            ("disable-rfi", self.glue,
             self.execute.replace("\tvm_write_memory_2(forge_cell, live);",
                                  "\tif (ns_wp3_no_dec_ipl_copy()) return;\n\tvm_write_memory_2(forge_cell, live);"), "rfi"),
        ]
        for name, glue, execute, mode in mutants:
            with self.subTest(mutant=name):
                self.assertNotEqual((glue, execute), (self.glue, self.execute))
                exe = self.compile(name, glue, execute)
                r = self.run_fixture(mode, "no-dec-ipl-copy", exe=exe)
                self.assertEqual(r.returncode, 1, r.stderr)
                self.assertIn("FIXTURE-FAIL", r.stderr)


if __name__ == "__main__":
    unittest.main()
