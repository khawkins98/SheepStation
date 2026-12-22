#!/usr/bin/env python3
"""Offline contract for the 9.2.2 / v02.28 QEMU ladder (#2927 WP1).

No QEMU, no guest, no proprietary media: synthetic plugin and boot.log lines exercise the
parser, the analyzer and the main-vs-QEMU comparison; the plugin source is pinned read-only;
the ss-trajdiff manifest is checked against the tool's single ladder table. The plugin compile
check runs only where qemu-plugin.h exists and is UNMEASURED (skipped) elsewhere.
"""
import contextlib
import importlib.util
import io
import json
import os
import pathlib
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parents[1]


def _load(name, filename):
    spec = importlib.util.spec_from_file_location(name, HERE / filename)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


L = _load("qemu_ladder922", "qemu_oracle/qemu-ladder922.py")
TD = _load("ss_trajdiff_for_ladder922", "diagnostics/ss-trajdiff.py")
PLUGIN = (HERE / "qemu_oracle/qemu-ladder922-plugin.c").read_text()
MANIFEST = HERE / "landmarks" / "922-v0228-early-boot.yaml"

_C_LEX_RE = re.compile(
    r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*',
    flags=re.S,
)


def _strip_c_comments(src: str) -> str:
    """Strip /*...*/ and //... comments in one pass while preserving string/char literals."""
    return _C_LEX_RE.sub(lambda m: m.group(0) if m.group(0)[0] in ('"', "'") else "", src)


def qemu_lines():
    """A minimal ladder922 capture in r2's order (values shaped like the real log)."""
    return [
        "[LADDER] install tick=20000000 census_bkt=100000000 npc=31 nlm=38",
        "[TICK] ic=100000000 t_us=1000000000 tb=0 pc=fff0b56c r24=0 msr=0",
        "[PCFIRST] nk-rfi pc=00f24524 ic=2474535766 t_us=1 r24=0 msr=0 r1=0",
        "[PCFIRST] kcall0 pc=6806e8c0 ic=2474535981 t_us=1 r24=0 msr=0 r1=0",
        "[EXC] ic=2477034137 t_us=1 type=2 from=6806c9e8 to=00000900 srr0=0 srr1=0 dar=0 dsisr=0 r24=0",
        "[LM] DSErrCode ea=0af0 st_ea=0af0 sz=4 val=ffffffff pa=00004af0 pc=68061414 ic=2477536830 t_us=1 n=4",
        "[ROMRD] ea=ffc001fe ic=2482466849 t_us=1 pc=6806608c",
        "[EXC] ic=2483102613 t_us=1 type=2 from=1 to=00000500 srr0=0 srr1=0 dar=0 dsisr=0 r24=0",
        "[ROMRD] ea=ffc00268 ic=2574289621 t_us=1 pc=68067fc4",
        "[ROMRD] ea=ffc002c6 ic=2624756962 t_us=1 pc=6806e200",
        "[ROMRD] ea=ffc52f8a ic=2625181588 t_us=1 pc=68069090",
        "[LM] ScrnBase ea=0824 st_ea=0824 sz=4 val=000c3410 pa=00004824 pc=680662a8 ic=2625181607 t_us=1 n=6",
        # Same value at the PPC vector page (pa 0x824) must NOT count as the 68k store.
        "[LM] ScrnBase ea=0824 st_ea=0824 sz=4 val=81000000 pa=00000824 pc=1 ic=2600000000 t_us=1 n=1",
        "[ROMRD] ea=ffc00300 ic=2628889551 t_us=1 pc=680688d4",
        "[ROMRD] ea=ffc0033a ic=2652032745 t_us=1 pc=68067da0",
        "[ROMRD] ea=ffc70322 ic=2694349616 t_us=1 pc=68063e70",
        "[LM] ScrnBase ea=0824 st_ea=0824 sz=4 val=81000000 pa=00004824 pc=680662a8 ic=2694968341 t_us=1 n=7",
        "[ROMRD] ea=ffc0033e ic=2697066597 t_us=1 pc=68067da0",
        "[ALLOC] ic=2700997989 inuse_new=80000000 depth=1 bit=80000000 r24=0 r1=0 r31=68fff000 lastexc=t2:0->0 r24@exc=0 exc_ic=0",
        "[REL] ic=2700998599 inuse_new=00000000 depth=0 bit=00026000 r24=0 r1=0 r31=68fff000 lastexc=t2:0->0 r24@exc=0 exc_ic=0",
        "[ROMRD] ea=ffc00344 ic=2992934281 t_us=1 pc=68067da0",
        "[ROMRD] ea=ffc0034a ic=3371854629 t_us=1 pc=680688c4",
        "[ROMRD] ea=ffc00354 ic=3371857133 t_us=1 pc=68067da0",
        "[ROMRD] ea=ffc03600 ic=3411530898 t_us=1 pc=680b0800",
        "[ALLOC] ic=3411705439 inuse_new=c0000000 depth=2 bit=40000000 r24=0 r1=0 r31=68fff000 lastexc=t2:0->0 r24@exc=0 exc_ic=0",
        "[ROMRD] ea=ffc039bc ic=3445827308 t_us=1 pc=6806bf60",
        "[LM] BootDrive(w) ea=0210 st_ea=0210 sz=2 val=0004 pa=00004210 pc=680662c8 ic=3445827318 t_us=1 n=5",
        "[TICK] ic=3500000000 t_us=1017000000 tb=0 pc=0 r24=0 msr=0",
        "[FINAL] ic=3500000001 t_us=2 reg_fail=0 exc_type1(int)=0 exc_type2(exc)=3 exc_type4(host)=0 "
        "exc_logged_first=3000 exc_logged_unusual=14758(cap 100000) alloc_logged=18662(cap 200000)",
        "[DEPTH] max=2 at_ic=3411705439 hist(after-alloc popcount): d1=1 d2=1",
        "[CENSUS] 25 2 00000700 6806e8c0 count=40 first_ic=2500000000 last_ic=2599999999 first_r24=0 first_dar=0 first_srr1=0",
        "[CENSUS] 26 2 00000900 6806c9e8 count=3 first_ic=2600000005 last_ic=2690000000 first_r24=0 first_dar=0 first_srr1=0",
        "[CENSUS] 24 2 00000300 00f15eb8 count=7 first_ic=2477000000 last_ic=2477000001 first_r24=0 first_dar=0 first_srr1=0",
        # r2: the first DEC (cold-entry rfi) is 215 instructions before KCall0 and has no [EXC] line.
        "[CENSUS] 24 2 00000900 00f24524 count=1 first_ic=2474535766 last_ic=2474535766 first_r24=0 first_dar=0 first_srr1=0",
    ]


# In-band arm receipts, in the exact formats of the 2026-11-12 WP1 boots (main3 / main1).
ARM_922 = [
    "[ARCHITECTURE] SELECTING architecture=coherent source=default -- XLATE requested at the NATMEM_EMU seam",
    "[S2B-ROM-ADMITTED] family=v02.28 header=ecc6f29a decoded-sha256=7d40a036 ROM-file-md5=d69b40cf Trampoline-bytes=94216",
    "[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=off xlate=requested nk_window_split=off "
    "-- Coherent Memory (#2871): one software translation",
    "[SYSV] osVersion=0x0922 (9.2.2)",
]
ARM_921_VOID = [
    "[ARCHITECTURE] SELECTING architecture=coherent source=default -- XLATE requested at the NATMEM_EMU seam",
    "[S2B-ROM-ADMITTED] family=v02.27 header=ec86128e decoded-sha256=0bc7a4a4 ROM-file-md5=66210b4f Trampoline-bytes=94144",
    "[ARCHITECTURE] architecture=routed source=scope rom=other -- Routed Memory (legacy, deprecated; #2871): "
    "why: ROM is not exact v02.28",
    "[SYSV] osVersion=0x0921 (9.2.1)",
]
UNRELIABLE = (" [REGS UNRELIABLE: r24-stale at native/A-trap seam \u2014 target never seen at an in-arena DR "
              "dispatch; stale @obs #%d]")


def main_log(hit=True, void=False, inverted=False, arm=ARM_922, weak=(), scope=False, lost_report=False):
    """weak: row names the latch flags REGS UNRELIABLE (hits=0), each placed out of order like
    main3's rom-70322 (obs 163M). lost_report: ARMED lines only, as main2 after SIGTERM."""
    lines = list(arm) + ["[REACH] armed: 13 target(s) 0x50000200:[[0xaf0]]",
                         "[EXC] EXT pending ASSERTED (host-irq latch, edge #1)",
                         "[EXC-CENSUS] ARMED classes=dec,ext,sc,program window_s=10",
                         "[SAVEREC-DEPTH] ARMED ecb=0x68fff000 reads [ECB+0xE8]/[ECB+0xEC] at dec/ext/sc/program delivery"]
    if lost_report:
        return lines + ["[EXC] PROGRAM delivered #1: srr0=6806e8c0 word=0fff0000 slot=0 r0=0",
                        "[EXC] DEC delivered #1: restart=6806db94 srr1=0000d032",
                        "[READY] desktop settled frontApp='Finder' (37.0s)"]
    if void:
        lines.append('[REACH] VOID: positive control "any reach_latch_record() call" never fired')
    if scope:
        lines.append("[REACH] SCOPE: this run crossed [NW-VM-SHADOW] INSTALLED without an armed "
                     "NS_M18_VM_POSTPUBLISH_RECEIPT. ... a MISS below covers only the PRE-PUBLISH window")
    obs = 100
    for r in L.LADDER:
        m = r["main"]
        if not m or m["kind"] != "reach":
            continue
        obs += 10
        o = obs
        if inverted and r["name"] == "rom-268":
            o = 105   # earlier than rom-1fe
        if void:
            lines.append("[REACH] 0x%08x UNMEASURED (control never fired)" % m["r24"])
        elif not hit and r["name"] == "rom-34a":
            lines.append("[REACH] 0x%08x MISS" % m["r24"])
        elif r["name"] in weak:
            o = 163068134
            lines.append("[REACH] 0x%08x HIT (first obs #%d, in-arena hits=0)%s [0x00000af0]=0x00000000"
                         " [0x00000824]=0x82008000 [0x00000210]=0x8023ffff" % (m["r24"], o, UNRELIABLE % o))
        else:
            lines.append("[REACH] 0x%08x HIT (first obs #%d, in-arena hits=1) [regs @obs #%d, DR-arena, pre-exec"
                         " — CERTIFIES capture seam ONLY] [0x00000af0]=0xffff0000 [0x00000824]=0x00000000"
                         " [0x00000210]=0xffffffff" % (m["r24"], o, o))
    lines += [
        "[EXC] PROGRAM delivered #1: srr0=6806e8c0 word=0fff0000 slot=0 r0=0",
        "[EXC] DEC delivered #1: restart=6806db94 srr1=0000d032",
        "[READY] desktop settled at 41.2 s",
        "[EXC-CENSUS] total dec=10 ext=20 sc=30 program=40 window_s=10 clock=host-monotonic",
        "[EXC-CENSUS] program_slot kcall0=20 kcall1=19 kcall15=0 nonslot=1",
        "[EXC-CENSUS] window t=0 dec=1 ext=2 sc=3 program=4",
        "[SAVEREC-DEPTH] ecb=0x68fff000 samples=100 translate_fail=0 exist=0xfe000000 pool_records=7 "
        "inuse_changes=12 max_depth=2 at_t=3.000 first_depth_gt2_t=-1.000 first_gt2_class=none "
        "verdict=LIVE (sampled lower bound) hist: d0=80 d1=18 d2=2",
    ]
    return lines


class LadderTableTest(unittest.TestCase):
    def test_reach_env_is_r24_plus_two_and_fits(self):
        env = L.reach_env()
        targets = env.split(";")
        self.assertLessEqual(len(targets), 16)
        self.assertTrue(targets[0].startswith("0x50000200:"))   # ROM 1fe + 2
        self.assertIn("0x5000034c:", env)                        # ROM 34a + 2
        self.assertIn("[0xaf0],[0x824],[0x210]", targets[0])

    def test_plugin_watches_every_romrd_row(self):
        for r in L.LADDER:
            if r["qemu"]["kind"] == "romrd":
                self.assertIn("{0x%08x}" % r["qemu"]["ea"], PLUGIN, r["name"])

    def test_manifest_matches_the_ladder_and_lints(self):
        mani = TD.load_manifest(str(MANIFEST))
        self.assertEqual(TD.lint_manifest(mani), [])
        names = [lm["name"] for lm in mani["landmarks"]]
        comparable = [r["name"] for r in L.LADDER if r["main"] and r["main"]["kind"] in ("reach", "log")]
        self.assertEqual(names, comparable)
        for lm in mani["landmarks"]:
            row = next(r for r in L.LADDER if r["name"] == lm["name"])
            if lm["kind"] == "R":
                self.assertEqual(lm["heavy"]["pc"], row["main"]["pc"])
        # Every row kept out of the ladder is named, with its reason, in the manifest header.
        text = MANIFEST.read_text()
        for r in L.LADDER:
            if r["main"] is None or r["main"]["kind"] in ("value", "census"):
                self.assertIn(r["name"], text)

    def test_manifest_claims_no_writer_for_rom_70322(self):
        # 2026-11-12 review: the 0x70322 read is ~629k instructions before the store.
        text = MANIFEST.read_text()
        self.assertNotIn("Writer is row rom-70322", text)
        self.assertNotIn("second ScreenBase writer", text)
        self.assertIn("A READ IS NOT EXECUTION", text)
        mani = TD.load_manifest(str(MANIFEST))
        for lm in mani["landmarks"]:
            log = (lm.get("heavy") or {}).get("log")
            if log:
                # No main log row may match the EXT pending-latch line.
                self.assertIsNone(__import__("re").search(log, "[EXC] EXT pending ASSERTED (edge #1)"), lm["name"])


class PluginSourceTest(unittest.TestCase):
    def test_read_only_single_vcpu(self):
        self.assertNotIn("qemu_plugin_write", PLUGIN)
        self.assertNotIn("qemu_plugin_read_memory", PLUGIN)
        self.assertIn("requires exactly one vCPU", PLUGIN)

    def test_saverec_sites(self):
        code = _strip_c_comments(PLUGIN)
        for pc in ("0x6806e328", "0x6806e474", "0x6806e8fc"):
            self.assertIn(pc, code)
        pc_cb = _strip_c_comments(
            PLUGIN[PLUGIN.index("static void pc_cb"):PLUGIN.index("/* ---- low-memory store watch")]
        )
        # Pin the actual depth-counting block (not only the per-event logging line's popcount(r7)).
        m = re.search(
            r"if\s*\(\s*w->pc\s*==\s*0x6806e328\s*\)\s*\{[^}]*?"
            r"rd\s*\(\s*R_R7\s*,\s*&(\w+)\s*\)[^}]*?"
            r"int\s+d\s*=\s*__builtin_popcount\s*\(\s*\1\s*\)\s*;[^}]*?"
            r"depth_hist\s*\[\s*d\s*\]\s*\+\+\s*;",
            pc_cb,
            flags=re.S,
        )
        self.assertIsNotNone(m, "expected 0x6806e328 depth accounting block with popcount -> depth_hist[d]++")
        self.assertIn("depth_hist[d]++", pc_cb)
        self.assertIn("__builtin_popcount(r7)", pc_cb)

    def test_comment_stripper_preserves_literals_and_line_comments(self):
        sample = 'const char *u = "http://x/*y*/"; // /* not a block\nint ok = 1; /* drop */ char c = \'/\';'
        stripped = _strip_c_comments(sample)
        self.assertIn('"http://x/*y*/"', stripped)
        self.assertIn("int ok = 1;", stripped)
        self.assertIn("'/'", stripped)
        self.assertNotIn("drop", stripped)
        self.assertNotIn("not a block", stripped)

    def test_depth_accounting_is_not_behind_the_log_cap(self):
        # A runaway run hits the line cap; max depth must keep updating after it.
        body = PLUGIN[PLUGIN.index("static void pc_cb"):PLUGIN.index("/* ---- low-memory store watch")]
        self.assertLess(body.index("depth_hist[d]++"), body.index("alloc_logged < alloc_log_max"))
        self.assertIn("caps_hit=", PLUGIN)

    def test_e8f8_is_not_labelled_kcall14(self):
        self.assertNotIn('"kcall14"', PLUGIN)
        self.assertIn("slot13-word2-e8f8", PLUGIN)

    def test_nk_idle_kcall5_site_is_watched(self):
        # #2948: v02.28 NK idle executes `twui r31, 5` inline at 0x00f24fec, not arena 0x6806e8d4.
        code = _strip_c_comments(PLUGIN)
        self.assertRegex(code, r'\{\s*0x00f24fec\s*,\s*"nk-idle-kcall5"\s*\}')

    def test_header_does_not_claim_time_is_unaltered(self):
        self.assertNotIn("does not alter time", PLUGIN)
        self.assertIn("-icount", PLUGIN)

    def test_compiles_where_header_exists(self):
        inc = next((d for d in (os.environ.get("QEMU_PLUGIN_INCLUDE", ""), "/opt/homebrew/include",
                                "/usr/local/include", "/usr/include")
                    if d and (pathlib.Path(d) / "qemu-plugin.h").is_file()), None)
        if not (inc and shutil.which("cc") and shutil.which("pkg-config")):
            self.skipTest("UNMEASURED: qemu-plugin.h, cc or pkg-config not available")
        with tempfile.TemporaryDirectory() as tmp:
            cmd = L.plugin_build_cmd(pathlib.Path(tmp) / "p.so", include=inc)
            cmd.insert(1, "-Werror")
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(r.returncode, 0, r.stderr)


class AnalyzeTest(unittest.TestCase):
    def setUp(self):
        self.facts = L.parse_qemu_log(qemu_lines())
        self.out = L.analyze(self.facts)
        self.rows = {r["name"]: r for r in self.out["rows"]}

    def test_order_and_values(self):
        self.assertTrue(self.out["ladder_order_matches_table"])
        self.assertEqual(self.rows["rom-34a"]["qemu_ic"], 3371854629)
        self.assertEqual(self.rows["af0-fill"]["qemu_ic"], 2477536830)
        self.assertEqual(self.rows["bootdrive-store"]["qemu_ic"], 3445827318)
        self.assertEqual(self.rows["first-depth2"]["qemu_ic"], 3411705439)
        self.assertIsNone(self.rows["happy-mac"]["qemu_ic"])
        self.assertIsNone(self.rows["happy-mac"]["qemu_reached"])

    def test_vector_page_store_is_not_the_68k_store(self):
        # The pa=0x824 store of 81000000 is earlier but must not satisfy the 68k row.
        self.assertEqual(self.rows["screenbase-81000000"]["qemu_ic"], 2694968341)

    def test_census_excludes_edge_buckets(self):
        c = self.out["census_emu_to_bootdrive"]
        self.assertEqual(c.get("program"), 40)
        self.assertEqual(c.get("dec"), 3)
        self.assertNotIn("dsi", c)        # bucket 24 starts before the emulator's bucket

    def test_unordered_rows_never_break_the_order_check(self):
        # q1 2026-11-12: the first allocation came before rom-33a, not after rom-33e as in r2.
        lines = [l.replace("[ALLOC] ic=2700997989", "[ALLOC] ic=2600000000") for l in qemu_lines()]
        out = L.analyze(L.parse_qemu_log(lines))
        self.assertTrue(out["ladder_order_matches_table"])

    def test_out_of_order_is_reported(self):
        lines = [l.replace("ic=3371854629", "ic=2000000000") if "ffc0034a" in l else l for l in qemu_lines()]
        out = L.analyze(L.parse_qemu_log(lines))
        self.assertFalse(out["ladder_order_matches_table"])

    def test_first_dec_comes_from_the_census(self):
        # The cold-entry DEC has only a [CENSUS] record; the [EXC] line is the SECOND DEC.
        self.assertEqual(self.rows["first-dec"]["qemu_ic"], 2474535766)
        self.assertLess(self.rows["first-dec"]["qemu_ic"], self.rows["emu-cold-entry"]["qemu_ic"])
        self.assertTrue(self.out["capture_complete"])

    def _analyze_rc(self, lines):
        with tempfile.TemporaryDirectory() as tmp:
            run = pathlib.Path(tmp)
            (run / "rt").mkdir()
            (run / "rt" / "qemu.log").write_text("\n".join(lines) + "\n")
            err = io.StringIO()
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(err):
                rc = L.main(["analyze", str(run)])
            out = json.loads((run / "observation" / "ladder.json").read_text())
            return rc, out, err.getvalue()

    def test_analyze_fails_loudly_without_final(self):
        rc, out, err = self._analyze_rc([l for l in qemu_lines() if not l.startswith("[FINAL]")])
        self.assertEqual(rc, 3)
        self.assertFalse(out["capture_complete"])
        self.assertIn("no [FINAL]", err)

    def test_analyze_fails_loudly_when_a_log_cap_was_hit(self):
        lines = [l.replace("alloc_logged=18662(cap 200000)", "alloc_logged=200000(cap 200000)") for l in qemu_lines()]
        rc, out, err = self._analyze_rc(lines)
        self.assertEqual(rc, 3)
        self.assertEqual(out["log_caps_hit"], ["alloc_logged"])
        self.assertIn("log cap hit", err)

    def test_saverec_summary(self):
        self.assertEqual(self.out["saverec"]["depth"]["max"], 2)
        self.assertEqual(self.out["saverec"]["allocs_logged"], 2)
        self.assertEqual(self.out["saverec"]["slot15"], 0)

    def test_kcall5_defaults_to_zero_without_nk_idle_hits(self):
        self.assertEqual(self.out["kcall5"], {
            "arena_pc": "0x6806e8d4",
            "arena_hits": 0,
            "arena_source": "census",
            "nk_idle_pc": "0x00f24fec",
            "nk_idle_hits": 0,
            "nk_idle_first_ic": None,
            "nk_idle_source": "census",
            "total_hits": 0,
        })

    def test_kcall5_extracts_nk_idle_from_legacy_census_only_logs(self):
        # Exact q1 replay (#2948): older plugin watched only arena 0x6806e8d4 (0 hits) in [PCSUM],
        # while [CENSUS] recorded all 16 early-boot inline calls at 0x00f24fec before Core99Plugin attached.
        lines = qemu_lines() + [
            "[PCSUM] kcall5 pc=6806e8d4 hits=0 first_ic=0 last_ic=0",
            "[CENSUS] 26 2 00000700 00f24fec count=16 first_ic=2659240718 last_ic=2670528997 "
            "first_r24=0 first_dar=0 first_srr1=0",
        ]
        out = L.analyze(L.parse_qemu_log(lines))
        self.assertEqual(out["kcall5"], {
            "arena_pc": "0x6806e8d4",
            "arena_hits": 0,
            "arena_source": "pcsum",
            "nk_idle_pc": "0x00f24fec",
            "nk_idle_hits": 16,
            "nk_idle_first_ic": 2659240718,
            "nk_idle_source": "census",
            "total_hits": 16,
        })

    def test_kcall5_prefers_pcsum_when_plugin_watches_nk_idle_site(self):
        lines = qemu_lines() + [
            "[PCFIRST] nk-idle-kcall5 pc=00f24fec ic=2659240718 t_us=1 r24=0 msr=0 r1=0",
            "[PCSUM] kcall5 pc=6806e8d4 hits=0 first_ic=0 last_ic=0",
            "[PCSUM] nk-idle-kcall5 pc=00f24fec hits=18 first_ic=2659240718 last_ic=2670528997",
        ]
        out = L.analyze(L.parse_qemu_log(lines))
        self.assertEqual(out["kcall5"], {
            "arena_pc": "0x6806e8d4",
            "arena_hits": 0,
            "arena_source": "pcsum",
            "nk_idle_pc": "0x00f24fec",
            "nk_idle_hits": 18,
            "nk_idle_first_ic": 2659240718,
            "nk_idle_source": "pcsum",
            "total_hits": 18,
        })
        # 0-hit [PCSUM] must report nk_idle_first_ic=None rather than 0.
        lines_zero = qemu_lines() + [
            "[PCSUM] kcall5 pc=6806e8d4 hits=0 first_ic=0 last_ic=0",
            "[PCSUM] nk-idle-kcall5 pc=00f24fec hits=0 first_ic=0 last_ic=0",
        ]
        out_zero = L.analyze(L.parse_qemu_log(lines_zero))
        self.assertIsNone(out_zero["kcall5"]["nk_idle_first_ic"])
        self.assertEqual(out_zero["kcall5"]["nk_idle_source"], "pcsum")


class CompareTest(unittest.TestCase):
    def ladder(self, iso_sha256=L.ISO_SHA256):
        out = L.analyze(L.parse_qemu_log(qemu_lines()))
        if iso_sha256 is not None:
            out["iso_sha256"] = iso_sha256
        return out

    def _compare_cli(self, lad, log_lines, launch_obj=None, launch_raw=None):
        with tempfile.TemporaryDirectory() as tmp:
            t = pathlib.Path(tmp)
            lp = t / "ladder.json"
            bp = t / "boot.log"
            lp.write_text(json.dumps(lad))
            bp.write_text("\n".join(log_lines) + "\n")
            if launch_raw is not None:
                (t / "launch.json").write_text(launch_raw)
            elif launch_obj is not None:
                (t / "launch.json").write_text(json.dumps(launch_obj))
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = L.main(["compare", str(lp), str(bp)])
            return rc, json.loads(buf.getvalue())

    def test_all_in_arena_hits_find_no_divergence(self):
        out = L.compare(self.ladder(), L.parse_main_log(main_log()))
        self.assertEqual(out["verdict"], "NO-DIVERGENCE-FOUND")
        self.assertEqual(out["arm"]["problems"], [])
        self.assertIsNone(out["first_divergence"])
        rows = {r["name"]: r for r in out["rows"]}
        self.assertEqual(rows["screenbase-81000000"]["main"], "NOT-COMPARABLE")
        self.assertEqual(rows["finder-ready"]["main"], "REACHED (order not comparable)")
        self.assertEqual(out["saverec"]["main"]["max_depth"], 2)
        self.assertEqual(out["census"]["main_total"]["program"], 40)
        self.assertTrue(all(ok for _, _, ok in out["value_placements"]["af0-fill"]))

    def test_kcall5_comparability_is_not_comparable_without_changing_verdict(self):
        q_lines = qemu_lines() + [
            "[PCSUM] kcall5 pc=6806e8d4 hits=0 first_ic=0 last_ic=0",
            "[CENSUS] 26 2 00000700 00f24fec count=16 first_ic=2659240718 last_ic=2670528997 "
            "first_r24=0 first_dar=0 first_srr1=0",
        ]
        lad = L.analyze(L.parse_qemu_log(q_lines))
        lad["iso_sha256"] = L.ISO_SHA256
        m_lines = [
            l.replace("kcall1=19", "kcall1=19 kcall5=27000") if "program_slot" in l else l
            for l in main_log()
        ]
        out = L.compare(lad, L.parse_main_log(m_lines))
        self.assertEqual(out["verdict"], "NO-DIVERGENCE-FOUND")
        self.assertEqual(out["census"]["main_program_slots"]["kcall5"], 27000)
        self.assertEqual(out["census"]["qemu_kcall5"]["nk_idle_hits"], 16)
        self.assertEqual(out["census"]["kcall5_comparability"], "NOT-COMPARABLE")
        why = out["census"]["kcall5_comparability_why"]
        for frag in ("/uni-n", "Core99Plugin", "sc #46", "0x00f24fec", "via-cuda"):
            self.assertIn(frag, why)
        # Older ladder.json lacking "kcall5" still produces NOT-COMPARABLE cleanly.
        lad_old = dict(lad)
        lad_old.pop("kcall5")
        out_old = L.compare(lad_old, L.parse_main_log(m_lines))
        self.assertEqual(out_old["verdict"], "NO-DIVERGENCE-FOUND")
        self.assertIsNone(out_old["census"]["qemu_kcall5"])
        self.assertEqual(out_old["census"]["kcall5_comparability"], "NOT-COMPARABLE")

    def test_sampled_miss_is_a_candidate_not_a_certified_divergence(self):
        out = L.compare(self.ladder(), L.parse_main_log(main_log(hit=False)))
        self.assertEqual(out["first_divergence"], "rom-34a")
        self.assertEqual(out["verdict"], "DIVERGED-CANDIDATE")
        row = next(r for r in out["rows"] if r["name"] == "rom-34a")
        self.assertIn("sampled", row["main"])

    # ---- regression cases from the 2026-11-12 red-team review of #2933
    def test_wrong_arm_is_undetermined_and_compares_nothing(self):
        # main1: v02.27 / 9.2.1 / routed. Before the fix this printed DIVERGED-CANDIDATE with
        # 12 rows REACHED.
        out = L.compare(self.ladder(), L.parse_main_log(main_log(arm=ARM_921_VOID)))
        self.assertEqual(out["verdict"], "UNDETERMINED")
        self.assertEqual(out["rows"], [])
        self.assertIsNone(out["first_divergence"])
        why = " ".join(out["undetermined_reasons"])
        for frag in ("family=v02.27", "osVersion=0x0921", "rom=other", "vm=(absent)"):
            self.assertIn(frag, why)

    def test_missing_receipts_are_undetermined(self):
        out = L.compare(self.ladder(), L.parse_main_log(main_log(arm=[])))
        self.assertEqual(out["verdict"], "UNDETERMINED")
        self.assertEqual(len(out["arm"]["problems"]), 3)

    def test_vm_on_is_the_wrong_arm(self):
        arm = [l.replace("vm=off", "vm=on") for l in ARM_922]
        out = L.compare(self.ladder(), L.parse_main_log(main_log(arm=arm)))
        self.assertEqual(out["verdict"], "UNDETERMINED")
        self.assertIn("vm=on", out["undetermined_reasons"][0])

    def test_qemu_iso_identity_is_required_and_checked(self):
        # Neither ladder nor launch.json records iso_sha256 -> refused (UNDETERMINED), never admitted.
        unrec = self.ladder(iso_sha256=None)
        out = L.compare(unrec, L.parse_main_log(main_log()))
        self.assertEqual(out["verdict"], "UNDETERMINED")
        self.assertEqual(out["rows"], [])
        self.assertIsNone(out["arm"]["qemu_iso_sha256"])
        self.assertIn("qemu: no ISO sha256", out["undetermined_reasons"][0])
        # Empty string iso_sha256 is also refused.
        out_empty = L.compare(self.ladder(iso_sha256=""), L.parse_main_log(main_log()))
        self.assertEqual(out_empty["verdict"], "UNDETERMINED")
        self.assertEqual(out_empty["rows"], [])
        # Wrong sha256 -> refused.
        lad = self.ladder(iso_sha256="0" * 64)
        out = L.compare(lad, L.parse_main_log(main_log()))
        self.assertEqual(out["verdict"], "UNDETERMINED")
        self.assertIn("qemu: run ISO", out["undetermined_reasons"][0])
        # Exact pinned sha256 -> admitted.
        lad["iso_sha256"] = L.ISO_SHA256
        self.assertEqual(L.compare(lad, L.parse_main_log(main_log()))["verdict"], "NO-DIVERGENCE-FOUND")

    def test_compare_cli_exit_codes_and_launch_json_fallback(self):
        # 0 = NO-DIVERGENCE-FOUND, 1 = DIVERGED-CANDIDATE, 2 = UNDETERMINED.
        rc, out = self._compare_cli(self.ladder(), main_log())
        self.assertEqual((rc, out["verdict"]), (0, "NO-DIVERGENCE-FOUND"))

        rc, out = self._compare_cli(self.ladder(), main_log(hit=False))
        self.assertEqual((rc, out["verdict"]), (1, "DIVERGED-CANDIDATE"))

        rc, out = self._compare_cli(self.ladder(), main_log(weak=("rom-2c6",)))
        self.assertEqual((rc, out["verdict"]), (2, "UNDETERMINED"))

        rc, out = self._compare_cli(self.ladder(), main_log(arm=ARM_921_VOID))
        self.assertEqual((rc, out["verdict"]), (2, "UNDETERMINED"))

        # Older ladder.json without iso_sha256: refused when launch.json is absent or lacks iso_sha256.
        rc, out = self._compare_cli(self.ladder(iso_sha256=None), main_log())
        self.assertEqual((rc, out["verdict"]), (2, "UNDETERMINED"))
        self.assertEqual(out["rows"], [])

        rc, out = self._compare_cli(self.ladder(iso_sha256=None), main_log(), launch_obj={})
        self.assertEqual((rc, out["verdict"]), (2, "UNDETERMINED"))
        self.assertEqual(out["rows"], [])

        # Older ladder.json without iso_sha256: admitted when adjacent launch.json records the pinned ISO.
        rc, out = self._compare_cli(self.ladder(iso_sha256=None), main_log(),
                                    launch_obj={"iso_sha256": L.ISO_SHA256})
        self.assertEqual((rc, out["verdict"]), (0, "NO-DIVERGENCE-FOUND"))

    def test_unreliable_rows_are_weak_and_never_decide(self):
        # main3: rom-70322 HIT only as a stale r24 at obs 163M, after rom-39bc; rom-2c6 likewise.
        out = L.compare(self.ladder(), L.parse_main_log(main_log(weak=("rom-2c6", "rom-70322"))))
        rows = {r["name"]: r for r in out["rows"]}
        self.assertTrue(rows["rom-70322"]["main"].startswith("WEAK"))
        self.assertEqual([w["name"] for w in out["weak_rows"]], ["rom-2c6", "rom-70322"])
        self.assertEqual(out["main_order_inversions"], [])
        self.assertIsNone(out["first_divergence"])
        self.assertEqual(out["verdict"], "UNDETERMINED")
        self.assertIn("WEAK", out["undetermined_reasons"][0])
        # A weak row never supplies an af0 placement either.
        self.assertNotIn("rom-2c6", [n for n, _, _ in out["value_placements"]["af0-fill"]])

    def test_prepublish_miss_is_unmeasured_not_a_candidate(self):
        out = L.compare(self.ladder(), L.parse_main_log(main_log(hit=False, scope=True)))
        row = next(r for r in out["rows"] if r["name"] == "rom-34a")
        self.assertTrue(row["main"].startswith("UNMEASURED"))
        self.assertIn("pre-publish", row["main"])
        self.assertEqual(out["verdict"], "UNDETERMINED")
        self.assertNotEqual(out["verdict"], "DIVERGED-CANDIDATE")

    def test_lost_exit_report_is_armed_no_report(self):
        # main2: ARMED lines, then SIGTERM without NS_TERM_DUMP: no [REACH]/[EXC-CENSUS]/[SAVEREC] report.
        out = L.compare(self.ladder(), L.parse_main_log(main_log(lost_report=True)))
        self.assertEqual(out["sections"], {"reach": "ARMED-NO-REPORT", "exc_census": "ARMED-NO-REPORT",
                                           "saverec": "ARMED-NO-REPORT"})
        self.assertEqual(out["census"]["main_status"], "ARMED-NO-REPORT")
        self.assertEqual(out["saverec"]["main_status"], "ARMED-NO-REPORT")
        self.assertEqual(out["verdict"], "UNDETERMINED")
        self.assertTrue(any("ARMED-NO-REPORT" in r for r in out["undetermined_reasons"]))

    def test_first_ext_is_not_the_pending_latch(self):
        # "[EXC] EXT pending ASSERTED" precedes the cold entry; it must not mark first-ext reached.
        lines = [l for l in main_log() if not l.startswith("[EXC-CENSUS]")]
        out = L.compare(self.ladder(), L.parse_main_log(lines))
        row = next(r for r in out["rows"] if r["name"] == "first-ext")
        self.assertTrue(row["main"].startswith("UNMEASURED"), row["main"])
        row = next(r for r in L.compare(self.ladder(), L.parse_main_log(main_log()))["rows"]
                   if r["name"] == "first-ext")
        self.assertEqual(row["main"], "REACHED (count 20; order not comparable)")
        self.assertNotIn("main_first_t_s", row)

    def test_first_ext_places_first_t_in_host_time_without_fabricating_ic(self):
        lines = main_log() + [
            "[EXC-CENSUS] first_t dec=0.000120 ext=0.015400 sc=none program=0.000001 "
            "clock=host-monotonic-since-first-delivery",
        ]
        parsed = L.parse_main_log(lines)
        self.assertEqual(parsed["exc_first_t"],
                         {"dec": 0.00012, "ext": 0.0154, "sc": None, "program": 1e-06})
        out = L.compare(self.ladder(), parsed)
        self.assertEqual(out["verdict"], "NO-DIVERGENCE-FOUND")
        self.assertEqual(out["census"]["main_first_t_s"],
                         {"dec": 0.00012, "ext": 0.0154, "sc": None, "program": 1e-06})
        self.assertEqual(out["census"]["main_first_order"], ["program", "dec", "ext"])
        row = next(r for r in out["rows"] if r["name"] == "first-ext")
        self.assertEqual(row["main_first_t_s"], 0.0154)
        self.assertEqual(row["main_first_t_clock"], "host-monotonic-since-first-delivery")
        self.assertIn("first_t=0.015400s", row["main"])
        self.assertIn("not comparable", row["main"])
        self.assertNotIn("obs", row)

    def test_first_ext_unseen_and_negative_sentinel_first_t(self):
        for sentinel in ("none", "-1.000"):
            with self.subTest(sentinel=sentinel):
                lines = [
                    l.replace("ext=20", "ext=0") if l.startswith("[EXC-CENSUS] total ") else l
                    for l in main_log()
                ] + [
                    "[EXC-CENSUS] first_t dec=0.001000 ext=%s sc=0.002000 program=0.000000 "
                    "clock=host-monotonic-since-first-delivery" % sentinel,
                ]
                parsed = L.parse_main_log(lines)
                self.assertIsNone(parsed["exc_first_t"]["ext"])
                out = L.compare(self.ladder(), parsed)
                self.assertEqual(out["census"]["main_first_order"], ["program", "dec", "sc"])
                row = next(r for r in out["rows"] if r["name"] == "first-ext")
                self.assertEqual(row["main"], "NOT-SEEN (count 0)")
                self.assertIsNone(row["main_first_t_s"])

    def test_legacy_exc_census_without_first_t_preserves_fallback(self):
        out = L.compare(self.ladder(), L.parse_main_log(main_log()))
        self.assertIsNone(out["census"]["main_first_t_s"])
        self.assertIsNone(out["census"]["main_first_order"])
        row = next(r for r in out["rows"] if r["name"] == "first-ext")
        self.assertEqual(row["main"], "REACHED (count 20; order not comparable)")
        self.assertNotIn("main_first_t_s", row)

    def test_void_control_is_undetermined(self):
        out = L.compare(self.ladder(), L.parse_main_log(main_log(void=True)))
        self.assertEqual(out["verdict"], "UNDETERMINED")
        self.assertEqual(out["first_divergence"], "rom-1fe")

    def test_inversion_is_reported(self):
        out = L.compare(self.ladder(), L.parse_main_log(main_log(inverted=True)))
        self.assertIn(("rom-1fe", "rom-268"), out["main_order_inversions"])
        self.assertEqual(out["verdict"], "DIVERGED-CANDIDATE")
        self.assertEqual(out["first_divergence"], "rom-1fe")

    def test_oracle_traj_rows(self):
        with tempfile.TemporaryDirectory() as tmp:
            lad = pathlib.Path(tmp) / "ladder.json"
            lad.write_text(json.dumps(self.ladder()))
            out = pathlib.Path(tmp) / "o.jsonl"
            with contextlib.redirect_stdout(io.StringIO()):
                rc = L.main(["oracle-traj", str(lad), str(out)])
            self.assertEqual(rc, 0)
            recs = [json.loads(x) for x in out.read_text().splitlines()]
            self.assertEqual(recs[0]["_meta"]["reached_count"], 13)
            self.assertEqual(recs[1]["pc_ss"], "0x500001fe")
            self.assertEqual([r["first_seq"] for r in recs[1:]], list(range(1, 14)))
            self.assertNotIn("main_weak", recs[1])

    def test_oracle_traj_carries_main_weak_rows_into_ss_trajdiff(self):
        with tempfile.TemporaryDirectory() as tmp:
            t = pathlib.Path(tmp)
            lad = t / "ladder.json"
            lad.write_text(json.dumps(self.ladder()))
            cmp_path = t / "compare.json"
            cmp_data = L.compare(self.ladder(), L.parse_main_log(main_log(weak=("rom-2c6", "rom-70322"))))
            cmp_path.write_text(json.dumps(cmp_data))
            out = t / "o.jsonl"
            with contextlib.redirect_stdout(io.StringIO()):
                rc = L.main(["oracle-traj", str(lad), str(out), "--compare", str(cmp_path)])
            self.assertEqual(rc, 0)
            recs = [json.loads(x) for x in out.read_text().splitlines()]
            meta = recs[0]["_meta"]
            self.assertEqual(meta["main_weak_count"], 2)
            self.assertEqual(meta["main_weak_pcs_ss"], ["0x500002c6", "0x50070322"])
            by_pc = {r["pc_ss"]: r for r in recs[1:]}
            self.assertTrue(by_pc["0x500002c6"]["main_weak"])
            self.assertEqual(by_pc["0x500002c6"]["main_weak_obs"], 163068134)
            self.assertIn("REGS UNRELIABLE", by_pc["0x500002c6"]["main_weak_reason"])
            self.assertTrue(by_pc["0x50070322"]["main_weak"])
            self.assertNotIn("main_weak", by_pc["0x500001fe"])

            # ss-trajdiff OracleTraj and analyze() carry the main_weak marker through.
            traj = TD.OracleTraj(str(out))
            self.assertEqual(sorted(traj.main_weak), [0x500002c6, 0x50070322])
            verdict, detail = traj.verdict(0x500002c6)
            self.assertEqual(verdict, TD.REACHED)
            self.assertTrue(detail["main_weak"])
            self.assertEqual(detail["main_weak_obs"], 163068134)
            _, nonweak = traj.verdict(0x500001fe)
            self.assertNotIn("main_weak", nonweak)

            mani = TD.load_manifest(str(MANIFEST))
            res = TD.analyze(mani, [], None, traj)
            self.assertEqual(res["verdict"], "UNDETERMINED")
            self.assertEqual(res["main_weak_rows"], ["rom-2c6", "rom-70322"])
            blocker = next(b for b in res["earliest_uncertain_blockers"] if b["name"] == "rom-2c6")
            self.assertIn("main-side REACH WEAK", blocker["missing"])
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                TD.human(res)
            self.assertIn("[main-REACH WEAK]", buf.getvalue())

    def test_compare_cli_malformed_or_nondict_launch_json_is_undetermined_rc2(self):
        for label, raw in (
            ("malformed", "{not json"),
            ("list", "[]"),
            ("string", '"abc"'),
            ("null", "null"),
            ("non-string-iso", '{"iso_sha256": 123}'),
        ):
            with self.subTest(launch=label):
                rc, out = self._compare_cli(self.ladder(iso_sha256=None), main_log(), launch_raw=raw)
                self.assertEqual((rc, out["verdict"]), (2, "UNDETERMINED"))
                self.assertEqual(out["rows"], [])
                self.assertIsNone(out["arm"]["qemu_iso_sha256"])

    def test_oracle_traj_refuses_wrong_arm_and_invalid_compare_json(self):
        good = L.compare(self.ladder(), L.parse_main_log(main_log(weak=("rom-2c6",))))
        bad_cases = [
            ("wrong-arm", json.dumps(L.compare(self.ladder(), L.parse_main_log(main_log(arm=ARM_921_VOID))))),
            ("malformed-json", "{not valid json"),
            ("non-dict", "[]"),
            ("missing-arm", json.dumps({k: v for k, v in good.items() if k != "arm"})),
            ("null-arm", json.dumps({**good, "arm": None})),
            ("empty-arm", json.dumps({**good, "arm": {}})),
            ("wrong-arm-iso", json.dumps({**good, "arm": {**good["arm"], "qemu_iso_sha256": "0" * 64}})),
            ("null-rows", json.dumps({**good, "rows": None})),
            ("null-weak-rows", json.dumps({**good, "weak_rows": None})),
            ("non-dict-weak-entry", json.dumps({**good, "weak_rows": ["rom-2c6"]})),
            ("missing-name-weak-entry", json.dumps({**good, "weak_rows": [{"obs": 123}]})),
            ("bad-obs-weak-entry", json.dumps({**good, "weak_rows": [{"name": "rom-2c6", "obs": True}]})),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            t = pathlib.Path(tmp)
            lad = t / "ladder.json"
            lad.write_text(json.dumps(self.ladder()))
            for label, payload in bad_cases:
                with self.subTest(case=label):
                    cmp_path = t / ("cmp_%s.json" % label)
                    cmp_path.write_text(payload)
                    out = t / ("out_%s.jsonl" % label)
                    err = io.StringIO()
                    with contextlib.redirect_stderr(err):
                        rc = L.main(["oracle-traj", str(lad), str(out), "--compare", str(cmp_path)])
                    self.assertEqual(rc, 2)
                    self.assertFalse(out.exists())
                    self.assertIn("refused", err.getvalue().lower())
            # Unreadable / missing --compare file -> refused with exit 2.
            out_missing = t / "out_missing.jsonl"
            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                rc = L.main(["oracle-traj", str(lad), str(out_missing), "--compare", str(t / "nope.json")])
            self.assertEqual(rc, 2)
            self.assertFalse(out_missing.exists())
            self.assertIn("refused", err.getvalue().lower())

    def test_oracle_traj_duplicate_pc_nonweak_clears_stale_main_weak(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = pathlib.Path(tmp) / "dup.jsonl"
            lines = [
                json.dumps({"_meta": {"rig": "qemu", "armed_pcs_ss": ["0x500002c6"]}}),
                json.dumps({"pc_ss": "0x500002c6", "pc_qemu": "0xffc002c6", "first_seq": 1, "hits": 1,
                            "main_weak": True, "main_weak_obs": 100, "main_weak_reason": "stale"}),
                json.dumps({"pc_ss": "0x500002c6", "pc_qemu": "0xffc002c6", "first_seq": 2, "hits": 2}),
            ]
            p.write_text("\n".join(lines) + "\n")
            traj = TD.OracleTraj(str(p))
            self.assertNotIn(0x500002c6, traj.main_weak)
            verdict, detail = traj.verdict(0x500002c6)
            self.assertEqual(verdict, TD.REACHED)
            self.assertNotIn("main_weak", detail)


class MainObserverSourceTest(unittest.TestCase):
    """#2935 review: NS_SAVEREC_DEPTH must be safe by construction (source pin, no build)."""
    GLUE = HERE.parent / "src" / "kpx_cpu" / "sheepshaver_glue.cpp"
    EXIT_DUMPS_CPP = HERE.parent / "src" / "machine" / "ns_exit_dumps.cpp"
    INCLUDE_DIR = HERE.parent / "src" / "include"

    def body(self):
        src = self.GLUE.read_text(errors="replace")
        start = src.rindex("/*", 0, src.index("#2927 WP1: [EXC-CENSUS] and [SAVEREC-DEPTH]"))
        return src[start:src.index("/* #284:")]

    def stripped_body(self):
        return _strip_c_comments(self.body())

    def test_reads_vetted_physical_words_only(self):
        # Code only: the comments explain why vm_read_memory_4() is NOT used.
        b = self.stripped_body()
        self.assertNotIn("vm_read_memory_4(", b)      # EA path: MMIO dispatch + redirects
        self.assertIn("vm_phys_read_memory_4(pa)", b)
        self.assertIn("vm_is_mmio(", b)
        self.assertIn("ns_host_span_readable(", b)

    def test_gated_on_the_exact_v0228_rom(self):
        b = self.stripped_body()
        self.assertRegex(b, r"s_srd_rom_ok\s*=\s*TrampolineLoaderActiveRomIsExactV0228\s*\(\s*\)\s*;")
        note = b[b.index("static void excc_note("):]
        gate = re.search(r"if\s*\(\s*!s_srd_on\s*\|\|\s*!s_srd_rom_ok\s*\)\s*return\s*;", note)
        self.assertIsNotNone(gate, "expected early return gating NS_SAVEREC_DEPTH on s_srd_rom_ok in excc_note")
        self.assertLess(gate.start(), note.index("srd_resolve("))
        self.assertLess(gate.start(), note.index("vm_phys_read_memory_4(pa)"))

    def test_registers_named_exit_dump_with_once_guard_and_first_t(self):
        b = self.stripped_body()
        self.assertNotIn("atexit(excc_report)", b)
        self.assertRegex(b, r'NSExitDumpRegisterNamed\s*\(\s*"excc_report"\s*,\s*excc_report\s*\)')
        report = b[b.index("static void excc_report("):b.index("static void excc_arm(")]
        self.assertIn("__atomic_test_and_set", report)
        self.assertIn("[EXC-CENSUS] first_t", report)
        arm = b[b.index("static void excc_arm("):b.index("static bool srd_resolve(")]
        self.assertIn("NS_TERM_DUMP=1", arm)
        self.assertNotIn("[SAVEREC-DEPTH] WARN", arm)

    def test_compiled_excc_first_t_once_guard_and_exit_dump_registry(self):
        cxx = shutil.which("c++") or shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("UNMEASURED: no C++ compiler available")
        harness = """
#include <atomic>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "ns_exit_dumps.h"
#include "ns_saverec_return.h"

typedef uint32_t uint32;
typedef uint64_t uint64;
struct powerpc_registers {
    uint32 gpr[32];
    uint32 lr, ctr;
};
enum pml_regime_t { PML_IDENTITY = 0 };
static uintptr_t VMBaseDiff = 0;
static uint32 RAMBase = 0;
static uint32 RAMSize = 0x10000000u;
static void *pml_live(void) { return NULL; }
static bool pml_translate(void *, uint32 ea, uint32 *pa, pml_regime_t *reg) {
    *pa = ea;
    *reg = PML_IDENTITY;
    return true;
}
static bool vm_is_mmio(uint32) { return false; }
static uint32 vm_wrap_address(uint32 a) { return a; }
static bool ns_host_span_readable(uintptr_t, size_t) { return false; }
static uint32 vm_phys_read_memory_4(uint32) { return 0; }
static bool TrampolineLoaderActiveRomIsExactV0228(void) { return true; }
static bool MachineEnvFlag(const char *name) __attribute__((unused));
static bool MachineEnvFlag(const char *name) {
    const char *v = getenv(name);
    return v != NULL && *v != '\\0' && strcmp(v, "0") != 0;
}
namespace ns_nvram {
static bool native_wire_enabled(void) __attribute__((unused));
static bool native_wire_enabled(void) {
    const char *v = getenv("NS_NVRAM_NATIVE_WIRE");
    return v != NULL && *v != '\\0' && strcmp(v, "0") != 0;
}
}

""" + self.body() + """

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    if (strcmp(mode, "first_t_and_once") == 0) {
        excc_note(EXCC_PROGRAM, 0x0fff0000u);
        usleep(5000);
        excc_note(EXCC_DEC, 0);
        usleep(5000);
        excc_note(EXCC_EXT, 0);
        const uint64_t after_first_ext_ns = excc_now_ns() - s_excc_t0_ns;
        usleep(10000);
        excc_note(EXCC_EXT, 0);
        assert(NSExitDumpCount() == 1);
        assert(NSExitDumpRanCount() == 0);
        /* Controlled fatal rescue must run explicit NSExitDumpRegisterNamed("excc_report"). */
        NSExitDumpRunFatalRegistered("unit-test");
        assert(NSExitDumpRanCount() == 1);
        /* Second direct invocation must be a no-op via atomic once-guard. */
        excc_report();
        fprintf(stdout, "after_first_ext_s=%.6f\\n", (double)after_first_ext_ns / 1e9);
        fflush(stdout);
        _exit(0);
    }
    if (strcmp(mode, "pre_barrier_and_atexit") == 0) {
        excc_note(EXCC_DEC, 0);
        NSExitDumpBarrier();
        assert(NSExitDumpPreBarrierCount() == 1);
        NSExitDumpRunPreBarrier("term-drain");
        assert(NSExitDumpRanCount() == 1);
        /* Subsequent normal return runs libc atexit; once-guard must prevent a second report. */
        return 0;
    }
    if (strcmp(mode, "normal_atexit") == 0) {
        excc_note(EXCC_SC, 0);
        return 0;
    }
    if (strcmp(mode, "term_note") == 0) {
        excc_note(EXCC_DEC, 0);
        NSExitDumpRunFatalRegistered("unit-test");
        _exit(0);
    }
    if (strcmp(mode, "off") == 0) {
        excc_note(EXCC_EXT, 0);
        assert(NSExitDumpCount() == 0);
        _exit(0);
    }
    return 2;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            t = pathlib.Path(tmp)
            src = t / "excc_harness.cpp"
            exe = t / "excc_harness"
            src.write_text(harness)
            cmd = [cxx, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                   "-I", str(self.INCLUDE_DIR), str(src), str(self.EXIT_DUMPS_CPP), "-o", str(exe)]
            build = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            self.assertEqual(build.returncode, 0, build.stderr)

            base_env = {k: v for k, v in os.environ.items()
                        if k not in ("NS_EXC_CENSUS", "NS_SAVEREC_DEPTH", "NS_SAVEREC_RETURN",
                                     "NS_TERM_DUMP", "NS_NVRAM_NATIVE_WIRE")}

            # Mode 1: first_t ordering, non-overwrite, unseen sc=none, fatal rescue + once-guard.
            r1 = subprocess.run([str(exe), "first_t_and_once"], capture_output=True, text=True,
                                env={**base_env, "NS_EXC_CENSUS": "1", "NS_TERM_DUMP": "1"}, timeout=30)
            self.assertEqual(r1.returncode, 0, r1.stderr)
            self.assertEqual(r1.stderr.count("[EXC-CENSUS] total "), 1, r1.stderr)
            self.assertEqual(r1.stderr.count("[EXC-CENSUS] first_t "), 1, r1.stderr)
            self.assertIn("[DUMP-REGISTRY] fatal rescue #0 excc_report", r1.stderr)
            self.assertNotIn("NS_TERM_DUMP=1 is required", r1.stderr)
            m = re.search(r"after_first_ext_s=([0-9.]+)", r1.stdout)
            self.assertIsNotNone(m, r1.stdout)
            after_first_ext_s = float(m.group(1))
            parsed = L.parse_main_log(r1.stderr.splitlines())
            self.assertEqual(parsed["exc_census"], {"dec": 1, "ext": 2, "sc": 0, "program": 1})
            ft = parsed["exc_first_t"]
            self.assertIsNotNone(ft)
            self.assertIsNone(ft["sc"])
            self.assertGreaterEqual(ft["program"], 0.0)
            self.assertLess(ft["program"], ft["dec"])
            self.assertLess(ft["dec"], ft["ext"])
            self.assertLessEqual(ft["ext"], after_first_ext_s + 1e-6)

            # Mode 2: pre-barrier rescue followed by normal return still prints once.
            r2p = subprocess.run([str(exe), "pre_barrier_and_atexit"], capture_output=True, text=True,
                                 env={**base_env, "NS_EXC_CENSUS": "1", "NS_TERM_DUMP": "1"}, timeout=30)
            self.assertEqual(r2p.returncode, 0, r2p.stderr)
            self.assertIn("[DUMP-REGISTRY] rescue #0 excc_report", r2p.stderr)
            self.assertEqual(r2p.stderr.count("[EXC-CENSUS] total "), 1, r2p.stderr)
            self.assertEqual(r2p.stderr.count("[EXC-CENSUS] first_t "), 1, r2p.stderr)

            # Mode 3: normal return via libc atexit forwarding (Darwin only: Linux glibc puts
            # atexit in libc_nonshared.a, so dlsym(RTLD_NEXT, "atexit") has no target; see
            # test_fatal_exit_dumps.py).
            if sys.platform == "darwin":
                r3a = subprocess.run([str(exe), "normal_atexit"], capture_output=True, text=True,
                                     env={**base_env, "NS_EXC_CENSUS": "1", "NS_TERM_DUMP": "1"}, timeout=30)
                self.assertEqual(r3a.returncode, 0, r3a.stderr)
                self.assertEqual(r3a.stderr.count("[EXC-CENSUS] total "), 1, r3a.stderr)
                self.assertEqual(r3a.stderr.count("[EXC-CENSUS] first_t "), 1, r3a.stderr)
                self.assertNotIn("NS_TERM_DUMP=1 is required", r3a.stderr)
                parsed3 = L.parse_main_log(r3a.stderr.splitlines())
                self.assertEqual(parsed3["exc_census"], {"dec": 0, "ext": 0, "sc": 1, "program": 0})
                self.assertIsNotNone(parsed3["exc_first_t"]["sc"])
                self.assertIsNone(parsed3["exc_first_t"]["ext"])

            # Mode 4 (portable): NS_TERM_DUMP unset or "0" emits NOTE (never [SAVEREC-DEPTH] WARN),
            # including saverec-only; NS_NVRAM_NATIVE_WIRE=1 suppresses the NOTE.
            for label, extra_env in (
                ("unset", {"NS_EXC_CENSUS": "1", "NS_SAVEREC_DEPTH": "1"}),
                ("explicit-zero", {"NS_EXC_CENSUS": "1", "NS_TERM_DUMP": "0"}),
            ):
                with self.subTest(term_dump=label):
                    r4 = subprocess.run([str(exe), "term_note"], capture_output=True, text=True,
                                        env={**base_env, **extra_env}, timeout=30)
                    self.assertEqual(r4.returncode, 0, r4.stderr)
                    self.assertIn("[EXC-CENSUS] NOTE: NS_TERM_DUMP=1 is required", r4.stderr)
                    self.assertIsNone(L.parse_main_log(r4.stderr.splitlines())["saverec_warn"])

            r4s = subprocess.run([str(exe), "term_note"], capture_output=True, text=True,
                                 env={**base_env, "NS_SAVEREC_DEPTH": "1"}, timeout=30)
            self.assertEqual(r4s.returncode, 0, r4s.stderr)
            self.assertIn("[SAVEREC-DEPTH] NOTE: NS_TERM_DUMP=1 is required", r4s.stderr)
            self.assertIsNone(L.parse_main_log(r4s.stderr.splitlines())["saverec_warn"])

            r4nw = subprocess.run([str(exe), "term_note"], capture_output=True, text=True,
                                  env={**base_env, "NS_EXC_CENSUS": "1", "NS_NVRAM_NATIVE_WIRE": "1"}, timeout=30)
            self.assertEqual(r4nw.returncode, 0, r4nw.stderr)
            self.assertNotIn("NS_TERM_DUMP=1 is required", r4nw.stderr)
            self.assertEqual(r4nw.stderr.count("[EXC-CENSUS] total "), 1, r4nw.stderr)
            self.assertEqual(r4nw.stderr.count("[EXC-CENSUS] first_t "), 1, r4nw.stderr)

            # Mode 5: default-OFF does nothing and registers no exit dump.
            r5 = subprocess.run([str(exe), "off"], capture_output=True, text=True, env=base_env, timeout=30)
            self.assertEqual(r5.returncode, 0, r5.stderr)
            self.assertEqual(r5.stderr, "")

    def test_new_receipt_still_parses(self):
        line = ("[SAVEREC-DEPTH] ecb=0x68fff000 samples=5 translate_fail=0 exist=0xfe000000 pool_records=7 "
                "inuse_changes=4 max_depth=2 at_t=1.000 first_depth_gt2_t=-1.000 first_gt2_class=none "
                "refused=0 refuse_reason=none read=phys-natmem verdict=LIVE (sampled lower bound) hist: d0=3 d2=2")
        d = L.parse_main_log([line])["saverec"]
        self.assertEqual((d["max_depth"], d["verdict"], d["hist"]), (2, "LIVE", {0: 3, 2: 2}))


class MediaAndArgvTest(unittest.TestCase):
    def test_resolve_refuses_unresolved_or_missing(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake = pathlib.Path(tmp) / "sheep"
            fake.write_text("#!/bin/sh\necho /nonexistent/macos-922.iso\n")
            fake.chmod(fake.stat().st_mode | stat.S_IXUSR)
            with self.assertRaises(ValueError):
                L.resolve_iso(fake)
            fake.write_text("#!/bin/sh\necho 'no asset' >&2\nexit 1\n")
            with self.assertRaises(ValueError):
                L.resolve_iso(fake)

    def test_run_refuses_long_out_before_hashing(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = pathlib.Path(tmp) / ("x" * 120)
            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                rc = L.main(["run", "--out", str(out), "--iso", "/nonexistent/never-hashed.iso"])
            self.assertEqual(rc, 2)
            self.assertIn("too long", err.getvalue())
            self.assertNotIn("media admission", err.getvalue())
            self.assertFalse(out.exists())

    def test_run_refuses_wrong_identity_without_launching(self):
        with tempfile.TemporaryDirectory() as tmp:
            iso = pathlib.Path(tmp) / "not-922.iso"
            iso.write_bytes(b"x" * 4096)
            out = pathlib.Path(tmp) / "run"
            rc = L.main(["run", "--out", str(out), "--iso", str(iso)])
            self.assertEqual(rc, 2)
            self.assertFalse(out.exists())

    def test_rig_argv_is_locked_read_only_and_probe_free(self):
        argv = L.rig_argv(pathlib.Path("/tmp/x/rt"), 90)
        self.assertTrue(argv[0].endswith("ns-boot-lock.sh"))
        self.assertEqual(argv[1], "shared")
        for flag in ("--no-probes", "--qmp", "--quit"):
            self.assertIn(flag, argv)
        extra = L.qemu_extra_args(pathlib.Path("/tmp/p.so"))
        self.assertIn("-S -smp 1 -cpu 7400", extra)
        self.assertNotIn("-drive", extra)
        self.assertNotIn("-hda", extra)

    def test_frame_schedule_is_r2s(self):
        s = L.frame_schedule(60)
        self.assertEqual(s[:2], [1.0, 2.0])
        self.assertIn(9.7, s)
        self.assertEqual(s[-1], 60.0)

    def test_iso_identity_matches_the_installer_media_tool(self):
        media = _load("qemu_922_media_for_ladder", "qemu_oracle/qemu-922-installer-media.py")
        self.assertEqual(L.ISO_SHA256, media.ISO_SHA256)

    def test_verdict_note_directs_68k_certification_to_nochain_reach(self):
        """68k ROM rows need NS_JIT_NO_CHAIN=1 + NS_M18_REACH, not PPC-only DECODE_TRACE."""
        ladder = {
            "iso_sha256": L.ISO_SHA256,
            "capture_complete": True,
            "rows": [],
        }
        main = L.parse_main_log([
            "[S2B-ROM-ADMITTED] family=v02.28",
            "[SYSV] osVersion=0x0922",
            "[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=off",
        ])
        out = L.compare(ladder, main)
        note = out["verdict_note"]
        self.assertIn("NS_JIT_NO_CHAIN=1", note)
        self.assertIn("NS_M18_REACH", note)
        self.assertIn("PPC-only", note)
        self.assertNotIn("DECODE_TRACE via ss-trajdiff", note)


if __name__ == "__main__":
    unittest.main()
