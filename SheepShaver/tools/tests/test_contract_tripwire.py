#!/usr/bin/env python3
"""#2927 WP2 NS_CONTRACT_TRIPWIRE: offline checks of the count-only contract table.

What this pins, and why each matters:
  * The table is OFF unless NS_CONTRACT_TRIPWIRE is exactly "1": with it unset (or
    any other value) every hook is a no-op and nothing prints, which is the
    "default off, one not-taken branch" claim the hooks rely on.
  * Armed, a hit/compare/sample lands in its row and the report prints one
    greppable `[CONTRACT] name=... hits=... first_pc=... last_pc=...` line per row,
    once at READY and once at exit, plus the bounded [CONTRACT-DIFF] log.
  * The emulator wires it: init in main(), the READY report beside [READY-CPU],
    the exit report in Quit().

What this does NOT establish: that any hook site is reached at runtime, or that a
hook leaves guest state alone.  That is shown by a boot (the PR body's receipts);
the hooks are count-only by inspection.
"""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
INCLUDE = ROOT / "src/include"

PROGRAM = r'''
#include "ns_contract_tripwire.h"
int main() {
    ns_contract_tripwire_init();
    ns_ct_hit(NS_CT_ROM_WRITE_DROP, 0x1000);
    ns_ct_hit(NS_CT_ROM_WRITE_DROP, 0x1004);
    ns_ct_priv(NS_CT_PRIV_PR1_RFI, 0x2000, 0x4000);   /* user mode */
    ns_ct_priv(NS_CT_PRIV_PR1_RFI, 0x2004, 0x0000);   /* supervisor */
    ns_ct_spr(0, 1008, 0x3000);
    ns_ct_illegal_nop(0x0c000000u, 0x4000);           /* twi (untaken) */
    ns_ct_illegal_nop(0x7c000264u, 0x4004);           /* tlbie */
    if (ns_ct_on()) {
        ns_wp3_arena_note(ns_wp3_arena_census(), 0x68fff000, 4, false);
        const NsContractId visits[] = {NS_CT_K3_VISIT, NS_CT_K4_VISIT, NS_CT_K7_VISIT, NS_CT_K9_VISIT, NS_CT_K10_VISIT};
        const NsContractId copies[] = {NS_CT_K3_COPY, NS_CT_K4_HANDOFF, NS_CT_K7_COPY, NS_CT_K9_COPY, NS_CT_K10_RESET_WORDS, NS_CT_K10_LAUNCH_CB};
        for (unsigned i = 0; i < 5; ++i) {
            ns_ct_hit(visits[i], 0);
            ns_ct_cmp(copies[i], 0, 0x1000, false, 1, 2);
            ns_ct_cmp(copies[i], 0, 0x1000, true, 2, 2);
        }
        ns_ct_cmp(NS_CT_K10_LAUNCH_CB, 0, 0x1000, false, 1, 2);
        ns_ct_cmp(NS_CT_K10_LAUNCH_CB, 0, 0x1000, true, 2, 2);
        ns_ct_cmp(NS_CT_FORGE_COPY_IPL_RFI, 0x5000, 0x68fff070, true, 1, 1);
        ns_ct_cmp(NS_CT_FORGE_COPY_IPL_RFI, 0x5004, 0x68fff070, false, 0, 2);
        ns_ct_cmp(NS_CT_FORGE_ACCESS_EDP, 0x6000, 0x68fff804, false, 0x6806d780, 0x5036f780, true);
    }
    ns_ct_report_ready();
    ns_ct_report_ready();   /* idempotent */
    if (ns_ct_on()) ns_wp3_arena_census().refused_sites = 1;
    ns_ct_report_exit();
    if (ns_ct_on() != ns_contract_tripwire_wants_sysreg_bridge()) return 7;
    return ns_ct_on() ? 1 : 0;
}
'''


def _row(lines, name, when):
    hit = [l for l in lines if l.startswith(f"[CONTRACT] name={name} ") and l.endswith(f"when={when}")]
    assert len(hit) == 1, (name, when, hit)
    return hit[0]


@unittest.skipIf(shutil.which("c++") is None, "no C++ compiler")
class ContractTripwireTable(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        src = Path(cls.tmp.name) / "t.cpp"
        src.write_text(PROGRAM, encoding="utf-8")
        cls.exe = Path(cls.tmp.name) / "t"
        cc = subprocess.run(["c++", "-std=c++14", "-O1", "-Wall", "-Werror", "-I", str(INCLUDE),
                             "-o", str(cls.exe), str(src)], capture_output=True, text=True, timeout=120)
        if cc.returncode:
            raise AssertionError(cc.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_with(self, value):
        env = {k: v for k, v in os.environ.items() if k != "NS_CONTRACT_TRIPWIRE"}
        if value is not None:
            env["NS_CONTRACT_TRIPWIRE"] = value
        return subprocess.run([str(self.exe)], capture_output=True, text=True, env=env, timeout=60)

    def test_off_unless_exactly_one(self):
        for value in (None, "", "0", "yes", "true", " 1"):
            with self.subTest(value=value):
                r = self.run_with(value)
                self.assertEqual(r.returncode, 0, "the flag armed for a value other than 1")
                self.assertNotIn("[CONTRACT", r.stderr)

    def test_armed_rows(self):
        r = self.run_with("1")
        self.assertEqual(r.returncode, 1)
        lines = r.stderr.splitlines()
        self.assertTrue(lines[0].startswith("[CONTRACT] ARMED NS_CONTRACT_TRIPWIRE=1"))
        for when in ("READY", "exit"):
            rows = [line for line in lines if line.startswith("[WP3-ARENA-CENSUS]")
                    and line.endswith("when=" + when)]
            self.assertEqual(len(rows), 2)
            if when == "READY":
                self.assertTrue(any("scope=shadow-base-sites-only" in row and
                                    "edp_read=1" in row and "witness_read=LIVE" in row and
                                    "witness_write=UNMEASURED" in row and "snapshot=cpu" in row
                                    for row in rows))
                self.assertTrue(any("scope=canonical-direct-only" in row and
                                    "witness_read=UNMEASURED" in row for row in rows))
            else:
                self.assertTrue(all("witness_read=PARTIAL" in row and "witness_write=PARTIAL" in row
                                    and "refused_sites=1" in row and "snapshot=unverified" in row
                                    for row in rows))
        for when in ("READY", "exit"):
            for name in ("k3.republish.visit", "k4.vsa_handoff.visit", "k7.swi_layout.visit", "k9.hwinfo.visit", "k10.resume.visit"):
                self.assertIn("hits=1 ", _row(lines, name, when))
            for name in ("k3.raw_page_copy", "k4.vsa_handoff.copy", "k7.swi_layout.copy", "k9.hwinfo.copy", "k10.reset_words", "k10.launch_cb"):
                self.assertIn("equal=1 differ=1", _row(lines, name, when))
            self.assertIn("hits=2 first_pc=00001000 last_pc=00001004",
                          _row(lines, "rom_write_drop", when))
            self.assertIn("hits=2 first_pc=00002000 last_pc=00002004",
                          _row(lines, "priv.exec_all", when))
            self.assertIn("hits=1 first_pc=00002000 last_pc=00002000",
                          _row(lines, "priv.pr1.rfi", when))
            self.assertIn("hits=0 ", _row(lines, "past_ram.read0", when))
            self.assertIn("hits=1 ", _row(lines, "illegal_nop.untaken_trap", when))
            self.assertIn("hits=1 ", _row(lines, "illegal_nop.tlb_pre_xlate", when))
            self.assertIn("hits=0 ", _row(lines, "illegal_nop.other", when))
            self.assertIn("equal=1 differ=1", _row(lines, "forge.copy.ipl_rfi", when))
            self.assertIn("equal=0 differ=1 differ_reloc_ptr=1",
                          _row(lines, "forge.access.edp_vs_live", when))
            self.assertIn("reached=no", _row(lines, "forge.access.kdp_vs_live", when))
            self.assertIn("classified=0 same_pa=0 diff_pa=0 unmapped=0 verdict=control",
                          _row(lines, "aperture.control.fill.data", when))
            self.assertIn("hits=0 ", _row(lines, "aperture.control.no_translation_fault.fetch", when))
            self.assertIn("hits=1 first_pc=00003000", _row(lines, "spr.read_zero", when))
        self.assertFalse(any("name=spr.read_zero.spr" in l for l in lines))
        self.assertEqual(sum(l.startswith("[CONTRACT-DIFF]") for l in lines), 8)
        self.assertFalse(any("forge.state" in l or "pre_sdr1" in l for l in lines))


def _strip_comments(text):
    """Drop /* */ and // comments so a hook moved into a comment cannot satisfy a pin."""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def _body(text, signature):
    start = text.index(signature)
    depth = 0
    for pos in range(text.index("{", start), len(text)):
        depth += {"{": 1, "}": -1}.get(text[pos], 0)
        if depth == 0:
            return text[start:pos + 1]
    raise AssertionError(signature)


class ContractTripwireHookPlacement(unittest.TestCase):
    """The rows that drive deletion decisions must stay hooked where they count."""

    @classmethod
    def setUpClass(cls):
        cls.x = _strip_comments(
            (ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp").read_text(encoding="utf-8"))

    def test_illegal_nop_hook_sits_on_the_ignoreillegal_skip(self):
        body = _body(self.x, "void powerpc_cpu::execute_illegal(uint32 opcode)")
        arm = body[body.index('if (PrefsFindBool("ignoreillegal")) {'):]
        self.assertLess(arm.index("ns_ct_illegal_nop(opcode, pc());"), arm.index("increment_pc(4);"))

    def test_illegal_nop_rows_fed_from_the_named_noops(self):
        # #2955: the unarmed TLB arms and the untaken-trap arm no longer reach the
        # ignoreillegal skip, so they must feed illegal_nop.tlb_pre_xlate/untaken_trap themselves.
        for name in ("tlbie", "tlbia", "tlbsync"):
            with self.subTest(name=name):
                body = _body(self.x, f"void powerpc_cpu::execute_{name}(uint32 opcode)")
                arm = body[body.index("if (__builtin_expect(ns_xlate_armed == 0, 1)) {"):]
                arm = arm[:arm.index("return;")]
                self.assertIn("ns_ct_illegal_nop(opcode, pc());", arm)
        body = _body(self.x, "void powerpc_cpu::execute_illegal(uint32 opcode)")
        arm = body[body.index("if (!taken) {\n\t\t\t\ts_illegal_benign_untaken_trap++;"):]
        arm = arm[:arm.index("return;")]
        self.assertIn("ns_ct_illegal_nop(opcode, pc());", arm)

    def test_every_privileged_handler_counts(self):
        for name, row in (("mtmsr", "MSR"), ("mfmsr", "MSR"), ("mtsr", "SR"), ("mtsrin", "SR"),
                          ("mfsr", "SR"), ("mfsrin", "SR"), ("tlbie", "TLB"), ("tlbia", "TLB"),
                          ("tlbsync", "TLB"), ("rfi", "RFI")):
            with self.subTest(name=name):
                self.assertIn(f"ns_ct_priv(NS_CT_PRIV_PR1_{row},",
                              _body(self.x, f"void powerpc_cpu::execute_{name}(uint32 opcode)"))
        for name in ("mfspr", "mtspr"):
            with self.subTest(name=name):
                body = _body(self.x, f"void powerpc_cpu::execute_{name}(uint32 opcode)")
                self.assertIn("ns_ct_priv(NS_CT_PRIV_PR1_SPR,", body)
                self.assertIn(f"ns_ct_spr({int(name == 'mtspr')}, spr, pc());", body)

    def test_k_reconciliation_hooks_precede_the_measured_effects(self):
        glue = _strip_comments((ROOT / "src/kpx_cpu/sheepshaver_glue.cpp").read_text())
        specs = (
            ("void ns_nk_republish_ecb_live(uint32_t sdr1)", "NS_CT_K3_VISIT", "NS_CT_K3_COPY", "memcpy(Mac2HostAddr(live_ecb), Mac2HostAddr(forge_ecb), 0x1000)"),
            ("static void ns_vec_gate_vsa_handoff(uint32 forge_ecb, uint32 live_ecb)", "NS_CT_K4_VISIT", "NS_CT_K4_HANDOFF", "WriteMacInt32(forge_ecb + 0x1d8, live_vsa)"),
            ("void ns_m18_swi_mailbox_publish_layout(uint32 sdr1)", "NS_CT_K7_VISIT", "NS_CT_K7_COPY", "WriteMacInt32(live_edp + 0x1c8u, off)"),
            ("static bool ns_m18_hwinfo_publish(const char *why, uint32 sdr1)", "NS_CT_K9_VISIT", "NS_CT_K9_COPY", "WriteMacInt32(forge_rec + 0x10u, lookup)"),
        )
        for signature, visit, compare, write in specs:
            with self.subTest(signature=signature):
                body = _body(glue, signature)
                self.assertLess(body.index(visit), body.index(compare))
                self.assertLess(body.index(compare), body.index(write))
        resume = _body(glue, "void ns_m18_heavy_resume_redirect(uint32_t sdr1, uint32_t trap_pc)")
        self.assertLess(resume.index("NS_CT_K10_VISIT"), resume.index("if (!heavy) return"))
        self.assertLess(resume.index("NS_CT_K10_LAUNCH_CB"), resume.index("WriteMacInt32(live_ecb + 0x184, cont)"))
        self.assertLess(resume.index("NS_CT_K10_RESET_WORDS"), resume.index("WriteMacInt32(0, z.value)"))

    def test_tripwire_interlocks_the_trap_latch(self):
        glue = _strip_comments((ROOT / "src/kpx_cpu/sheepshaver_glue.cpp").read_text())
        body = _body(glue, "static const char *ns_wp3_trap_latch_interlock_reason(void)")
        self.assertRegex(body, r'if\s*\(ns_ct_on\(\)\)\s*return\s*"NS_CONTRACT_TRIPWIRE"')

    def test_hid0_rollback_arm_still_counts_as_unmodelled(self):
        # #2954: SPR_HID0 has its own case, so its NS_HID0_MODEL=0 arm never reaches
        # `default:`; it must call ns_ct_spr itself or the rollback under-reports.
        for name, write in (("mfspr", 0), ("mtspr", 1)):
            with self.subTest(name=name):
                body = _body(self.x, f"void powerpc_cpu::execute_{name}(uint32 opcode)")
                case = body[body.index("case powerpc_registers::SPR_HID0:"):]
                case = case[:case.index("default:")]
                armed = case.index("if (ns_hid0_model_armed())")
                self.assertGreater(case.index(f"ns_ct_spr({write}, spr, pc());"), armed)

    def test_forge_access_compare_precedes_every_route(self):
        body = _body(self.x, "static inline uint8 *ppc_data_shadow_address(")
        self.assertLess(body.index("ns_ct_forge_access(instruction_pc, ea, width);"),
                        body.index("return"))


class ContractTripwireWiring(unittest.TestCase):
    def test_emulator_calls_init_ready_and_exit(self):
        main = (ROOT / "src/Unix/main_unix.cpp").read_text(encoding="utf-8")
        unix_lifecycle = (ROOT / "src/Unix/unix_lifecycle.cpp").read_text(encoding="utf-8")
        emul = (ROOT / "src/emul_op.cpp").read_text(encoding="utf-8")
        self.assertIn("ns_contract_tripwire_init();", main)
        self.assertIn("ns_ct_report_exit();", unix_lifecycle)
        self.assertIn('NSExitDumpRegisterNamed("ns_ct_report_exit"', main)
        ready = emul.index('"[READY] desktop settled')
        self.assertGreater(emul.index("ns_ct_report_ready();", ready), ready)


if __name__ == "__main__":
    unittest.main()
