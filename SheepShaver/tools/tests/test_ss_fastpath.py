#!/usr/bin/env python3
"""ss-fastpath.py: the JIT dispatch fast-path verdict read from a boot log (#3110).

Offline: synthetic log text and source text only, never a guest.  Pins that
  * the three evidence tiers classify as documented, best tier first;
  * a zero-hit run is OFF, never LIVE or silently UNMEASURED;
  * every NS_DOBS_* bit in ns_dispatch_observe.h has a name in the emulator's
    [JIT-FASTPATH] table and a hint in the tool (a new observer bit must not
    print as bare hex);
  * the ATA access ring alone no longer arms block-PC tracking;
  * RAM-target stub hits (#2927 C4 stage 4) count as probe hits, and its mask
    misses as mask misses, in the emulator's verdict and in the tool.
What it does NOT establish: that the emulator prints the line on a real boot.
"""
import importlib.util
import io
import re
import unittest
from contextlib import redirect_stdout
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
SRC = TOOLS.parent / "src"
spec = importlib.util.spec_from_file_location("ss_fastpath", TOOLS / "diagnostics/ss-fastpath.py")
fastpath = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fastpath)

ILK = ("[JIT-ILOOKUP] phase=exit armed={armed} sites_bclr=1 sites_bcctr=1 refused_xlate_ram_src=0 "
       "hits={hits} ram_src_hits=0 ram_src_lift=1 miss_range=5 miss_mask={miss} miss_flags=0 "
       "miss_flush=0 miss_tag=0 note=hits-are-not-in-READY-WORK-blocks\n")
ARENA = ("[JIT-ILOOKUP-ARENA] phase=exit armed=1 sites_bclr=3 hits={hits} miss_range=9 "
         "miss_mask={miss} miss_flags=0 miss_flush=0 miss_tag=0 refused_switch=0 bcctr_armed=1 "
         "sites_bcctr=5 bcctr_hits={chits} bcctr_miss_range=0 bcctr_miss_mask={cmiss} "
         "bcctr_miss_flags=0\n")
VERDICT = ("[JIT-FASTPATH] when=exit state={state} probe_hits={hits} probe_miss_mask={miss} "
           "mask_miss_pct=1.0 held_now={now} held_while_off={seen} off_checks=7{tail}\n")
HB = "[HB 20s] blocks={blocks}M (6.0M/s) comp=1 | rss=1MB ilk_hits={hits} ilk_arena_hits={ahits}(blocks=C-dispatches)\n"


class Classify(unittest.TestCase):
    def test_exit_counters_zero_hits_is_off(self):
        text = ILK.format(armed=1, hits=0, miss=343481750) + ARENA.format(
            hits=0, miss=1964309931, chits=0, cmiss=80497977)
        got = fastpath.classify(text)
        self.assertEqual((got["state"], got["hits"], got["miss"]), ("OFF", 0, 2388289658))

    def test_exit_counters_live(self):
        text = ILK.format(armed=1, hits=343671070, miss=70787) + ARENA.format(
            hits=3450909059, miss=6868369, chits=10, cmiss=1)
        self.assertEqual(fastpath.classify(text)["state"], "LIVE")

    def test_switch_off_is_disabled_and_few_probes_unmeasured(self):
        self.assertEqual(fastpath.classify(ILK.format(armed=0, hits=0, miss=0))["state"], "DISABLED")
        self.assertEqual(fastpath.classify(ILK.format(armed=1, hits=10, miss=900))["state"], "UNMEASURED")

    def test_verdict_line_wins_and_names_held_bits(self):
        text = (ILK.format(armed=1, hits=5_000_000, miss=0) +
                "[JIT-FASTPATH] WARN state=OFF when=hb held=TRACK_PC mask=0x0000000008000000 x\n" +
                VERDICT.format(state="OFF", hits=0, miss=9_000_000, now="TRACK_PC,PROBE_PC",
                               seen="TRACK_PC", tail=": advice"))
        got = fastpath.classify(text)
        self.assertEqual(got["state"], "OFF")
        self.assertEqual(got["held"], ["TRACK_PC", "PROBE_PC"])
        self.assertIn("exit line", got["source"])

    def test_live_verdict_does_not_report_bits_held_only_at_exit(self):
        got = fastpath.classify(VERDICT.format(state="LIVE", hits=9_000_000, miss=5, now="PROBE_PC",
                                               seen="none", tail=""))
        self.assertEqual((got["state"], got["held"]), ("LIVE", []))

    def test_heartbeat_only(self):
        self.assertEqual(fastpath.classify(HB.format(blocks=161, hits=0, ahits=0))["state"], "OFF")
        self.assertEqual(fastpath.classify(HB.format(blocks=10, hits=0, ahits=0))["state"], "UNMEASURED")
        self.assertEqual(fastpath.classify(HB.format(blocks=37, hits=5, ahits=3_000_000))["state"], "LIVE")
        self.assertIn("no exit receipt", fastpath.classify(HB.format(blocks=161, hits=0, ahits=0))["source"])

    def test_heartbeat_minute_stamps_and_large_counts(self):
        # A killed long run: the LAST heartbeat is stamped in minutes with a G count
        # (jit-heartbeat.hpp), and must not be skipped in favour of an early one.
        early = HB.format(blocks=40, hits=0, ahits=0).replace("[HB 20s]", "[HB 115s]")
        late_off = ("[HB 14m] blocks=12.3G (3.1M/s) comp=9 | rss=1MB ilk_hits=0 "
                    "ilk_arena_hits=0(blocks=C-dispatches) fastpath=OFF(TRACK_PC) [PROGRESS hwm=1]\n")
        got = fastpath.classify(early + late_off)
        self.assertEqual((got["state"], got["held"]), ("OFF", ["TRACK_PC"]))
        self.assertIn("12,300M", got["note"])
        late_live = ("[HB 5m] blocks=680M (2.1M/s) comp=9 | rss=1MB ilk_hits=343671070 "
                     "ilk_arena_hits=3450909059(blocks=C-dispatches) [PROGRESS hwm=1]\n")
        self.assertEqual(fastpath.classify(early + late_live)["state"], "LIVE")
        small = "[HB 10s] blocks=4567 (0.0M/s) comp=1 | rss=1MB ilk_hits=0(blocks=C-dispatches)\n"
        self.assertEqual(fastpath.classify(small)["state"], "UNMEASURED")

    def test_heartbeat_suffix_outranks_early_hits(self):
        # Went OFF late: cumulative hits are large, but the last interval was held off.
        line = ("[HB 9m] blocks=900M (5.0M/s) comp=9 | rss=1MB ilk_hits=5000000 "
                "ilk_arena_hits=90000000(blocks=C-dispatches) fastpath=OFF(PROBE_PC,TRACK_PC)\n")
        got = fastpath.classify(line)
        self.assertEqual((got["state"], got["held"]), ("OFF", ["PROBE_PC", "TRACK_PC"]))

    def test_ram_target_hits_count_as_probe_hits(self):
        # #2927 C4 stage 4: a binary without the verdict line, where the RAM-target stub carried
        # the run.  ROM + arena hits alone would read OFF; with RAM hits it is LIVE.
        ram = ("[JIT-ILOOKUP-RAM] phase=exit armed=1 sites_bclr=157000 hits={hits} miss_not_ram=5 "
               "miss_mask={miss} miss_flags=0 miss_flush=0 miss_xlate=0 stub_words=143 note=x\n")
        base = ILK.format(armed=1, hits=100, miss=2_000_000) + ARENA.format(hits=0, miss=0, chits=0, cmiss=0)
        self.assertEqual(fastpath.classify(base)["state"], "OFF")
        got = fastpath.classify(base + ram.format(hits=487_000_000, miss=7))
        self.assertEqual((got["state"], got["hits"], got["miss"]), ("LIVE", 487_000_100, 2_000_007))
        # its mask misses count against it like any other probe's
        self.assertEqual(fastpath.classify(ILK.format(armed=1, hits=0, miss=0) +
                                           ram.format(hits=10, miss=3_000_000))["state"], "OFF")

    def test_ram_ir0_hits_count_as_probe_hits(self):
        # #3218: the IR=0 arm's hits_ir0= (after stub_words=) count as probe hits; hits= stays IR=1.
        ram = ("[JIT-ILOOKUP-RAM] phase=exit armed=1 sites_bclr=157000 hits={hits} miss_not_ram=5 "
               "miss_mask={miss} miss_flags=0 miss_flush=0 miss_xlate=0 refused_no_stub=0 stub_words=208 "
               "hits_ir0={h0} miss_ir0_low=0 ir0=1 ir0_refused=none note=x\n")
        base = ILK.format(armed=1, hits=100, miss=3_000_000)
        got = fastpath.classify(base + ram.format(hits=1_000_000, miss=0, h0=60_000_000))
        self.assertEqual((got["state"], got["hits"]), ("LIVE", 61_000_100))
        # an older line without the field still parses (hits_ir0 counted as 0)
        old = ram.split(" hits_ir0=")[0] + " note=x\n"
        self.assertEqual(fastpath.classify(base + old.format(hits=1_000_000, miss=0))["state"], "OFF")
        line = ("[HB 5m] blocks=239M (0.5M/s) comp=9 | rss=1MB ilk_hits=0 ilk_arena_hits=0 "
                "ilk_ram_hits=100 ilk_ram_ir0_hits=4870000(blocks=C-dispatches) [PROGRESS hwm=1]\n")
        got = fastpath.classify(line)
        self.assertEqual((got["state"], got["hits"]), ("LIVE", 4_870_100))
        held = ("[HB 9m] blocks=900M (5.0M/s) comp=9 | rss=1MB ilk_hits=5 ilk_ram_hits=7 "
                "ilk_ram_ir0_hits=9(blocks=C-dispatches) fastpath=OFF(PROBE_PC)\n")
        self.assertEqual(fastpath.classify(held)["held"], ["PROBE_PC"])

    def test_heartbeat_ram_hits(self):
        line = ("[HB 5m] blocks=239M (0.5M/s) comp=9 | rss=1MB ilk_hits=0 ilk_arena_hits=0 "
                "ilk_ram_hits=4870000(blocks=C-dispatches) [PROGRESS hwm=1]\n")
        got = fastpath.classify(line)
        self.assertEqual((got["state"], got["hits"]), ("LIVE", 4_870_000))
        held = ("[HB 9m] blocks=900M (5.0M/s) comp=9 | rss=1MB ilk_hits=5 ilk_arena_hits=9 "
                "ilk_ram_hits=7(blocks=C-dispatches) fastpath=OFF(PROBE_PC)\n")
        self.assertEqual(fastpath.classify(held)["held"], ["PROBE_PC"])
        no_arena = "[HB 10s] blocks=4567 (0.0M/s) comp=1 | rss=1MB ilk_hits=1 ilk_ram_hits=2000000(blocks=C-dispatches)\n"
        self.assertEqual(fastpath.classify(no_arena)["hits"], 2_000_001)

    def test_no_receipt_is_unmeasured_not_live(self):
        self.assertEqual(fastpath.classify("[READY] desktop settled\n")["state"], "UNMEASURED")

    def test_require_live_exit_status(self):
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            off = Path(tmp) / "off.log"
            off.write_text(ILK.format(armed=1, hits=0, miss=5_000_000))
            live = Path(tmp) / "live.log"
            live.write_text(ILK.format(armed=1, hits=5_000_000, miss=0))
            out = io.StringIO()
            with redirect_stdout(out):
                self.assertEqual(fastpath.main([str(off)]), 0)
                self.assertEqual(fastpath.main(["--require-live", str(off), str(live)]), 1)
                self.assertEqual(fastpath.main(["--require-live", str(live)]), 0)
                self.assertEqual(fastpath.main(["--require-live", str(Path(tmp) / "absent")]), 1)
            self.assertIn("Do not use it as a speed baseline", out.getvalue())


class SourceContract(unittest.TestCase):
    def setUp(self):
        self.header = (SRC / "include/ns_dispatch_observe.h").read_text()
        self.jit = (
            (SRC / "kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp").read_text()
            + "\n"
            + (SRC / "kpx_cpu/src/cpu/jit/aarch64/ppc-jit-branches.cpp").read_text()
        )
        self.main_unix = (SRC / "Unix/main_unix.cpp").read_text()

    def header_bits(self):
        bits = re.findall(r"^\tNS_DOBS_([A-Z0-9_]+)\s*=\s*1ull <<", self.header, re.M)
        self.assertGreater(len(bits), 30)
        return bits

    def test_every_header_bit_is_named_by_emulator_and_tool(self):
        table = self.jit.split("s_jit_fastpath_bits[] = {", 1)[1].split("};", 1)[0]
        emulator = dict(re.findall(r'\{ NS_DOBS_([A-Z0-9_]+), "([A-Z0-9_]+)" \}', table))
        for bit in self.header_bits():
            self.assertEqual(emulator.get(bit), bit, f"[JIT-FASTPATH] table lacks {bit}")
            self.assertIn(bit, fastpath.BIT_HINTS, f"ss-fastpath.py BIT_HINTS lacks {bit}")
        self.assertEqual(sorted(fastpath.BIT_HINTS), sorted(self.header_bits()))

    def test_tool_and_emulator_share_the_probe_floor(self):
        self.assertIn(f"#define JIT_FASTPATH_MIN_PROBES {fastpath.MIN_PROBES}ull", self.jit)

    def test_verdict_is_printed_at_exit_and_on_the_heartbeat(self):
        self.assertEqual(self.jit.count('ppc_jit_aarch64_fastpath_report("exit");'), 1)
        cpu = (SRC / "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
        self.assertEqual(cpu.count("ppc_jit_aarch64_fastpath_hb(excbuf + hb_i"),
                         cpu.count("ppc_jit_aarch64_indirect_lookup_hb(excbuf + hb_i"))

    def test_ram_target_stub_is_in_the_verdict(self):
        # #2927 C4 stage 4: the emulator's verdict and HB suffix must count RAM-target hits, and
        # its mask-miss total must count the RAM stub's mask misses, or a RAM-heavy run would
        # read OFF (the prototype's gap, design doc section 4).
        hits = self.jit.split("uint64_t jit_fastpath_hits(void)\n{", 1)[1].split("\n}\n", 1)[0]
        self.assertIn("jit_ilk_ram_hits()", hits)
        miss = self.jit.split('extern "C" uint64_t ppc_jit_aarch64_ilk_miss_mask(void)\n{', 1)[1].split("\n}\n", 1)[0]
        self.assertIn("jit_ilk_ram_mask_misses()", miss)
        self.assertIn("return s_ilk_ram_miss[JIT_ILK_RAM_MISS_MASK];", self.jit)
        hb = self.jit.split('extern "C" int ppc_jit_aarch64_indirect_lookup_hb', 1)[1].split("\n}\n", 1)[0]
        self.assertIn('" ilk_ram_hits=%llu"', hb)
        # #3218 + #36 Item 10.3/10.7: IR=0 and arena-cross arm hits are in the verdict, HB suffix, and report line
        self.assertIn("return s_ilk_ram_hits + s_ilk_ram_hits_ir0 + s_ilk_ram_hits_arena;", self.jit)
        self.assertIn('" ilk_ram_hits=%llu ilk_ram_ir0_hits=%llu"', hb)
        self.assertIn('" stub_words=%llu hits_ir0=%llu"', self.jit)
        # the report line ss-fastpath.py parses: hits first, then miss_not_ram, then miss_mask
        self.assertIn('"[JIT-ILOOKUP-RAM] phase=%s armed=%d sites_bclr=%llu hits=%llu"', self.jit)
        names = self.jit.split("s_ilk_ram_miss_name[JIT_ILK_RAM_MISS_COUNT] = {", 1)[1].split("};", 1)[0]
        self.assertTrue(names.strip().startswith('"not_ram", "mask",'), names)

    def test_guest_ticks_hold_alone_is_not_warned(self):
        hb = self.jit.split('extern "C" int ppc_jit_aarch64_fastpath_hb', 1)[1].split("\n}\n", 1)[0]
        self.assertIn("if (mask == 0 || mask == NS_DOBS_GUEST_TICKS)\n\t\treturn 0;", hb)
        self.assertLess(hb.index("mask == NS_DOBS_GUEST_TICKS"), hb.index("[JIT-FASTPATH] WARN"))

    def test_device_diagnostics_do_not_arm_block_pc_tracking(self):
        # #3161: device diagnostics (PIC, ATA, ATAPI, VIA, ATA rings) now take exact
        # access-time guest PCs without arming any dispatch observer bit.
        self.assertNotIn("NS_DOBS_TRACK_PC", self.header.split("enum : uint64_t {", 1)[1].split("};", 1)[0].replace(
            "/* bit 27 retired (#3161): was NS_DOBS_TRACK_PC; device diagnostics now read\n"
            "\t * exact access-time guest PC via ns_device_access_guest_pc() (mmio_access_pc.h). */", ""))
        self.assertNotIn("ns_dispatch_observe_arm(NS_DOBS_TRACK_PC)", self.main_unix)
        self.assertNotIn('getenv("NS_M18_ATA_ACCESS_RING_PC")', self.main_unix)
        via = (SRC / "machine/dev_via6522.cpp").read_text()
        self.assertNotIn("NS_DOBS_TRACK_PC", via)
        self.assertNotIn("ns_jit_track_block_pc", via)
        cpu = (SRC / "kpx_cpu/src/cpu/ppc/ppc-cpu.cpp").read_text()
        self.assertNotIn("NS_DOBS_TRACK_PC", cpu)
        # Historical pre-#3161 logs carrying held=TRACK_PC still render a clear note.
        rendered = fastpath.render(Path("old.log"), {
            "state": "OFF", "source": "test", "hits": 0, "miss": 2_000_000,
            "held": ["TRACK_PC"], "note": "",
        })
        self.assertIn("retired in #3161", rendered)


if __name__ == "__main__":
    unittest.main()
