#!/usr/bin/env python3
"""Synthetic-fixture tests for ss-ram-corruption-scan.py (#2051/#2053/#2056 exit-RAM scanner).

No proprietary RAM is used: every dump is built here from a seeded generator, with a hand-made
SysZone, so each positive and negative control is known by construction. numpy is a hard
dependency of the scanner and of this module; tool-tests.yml installs it. A missing numpy is an
import ERROR here, never a skip, so CI cannot report this lane green without running it.
"""
import contextlib
import gzip
import importlib.util
import io
import json
import random
import struct
import tempfile
import unittest
from pathlib import Path

import numpy  # noqa: F401  (hard dependency, see module docstring)

HERE = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("ramscan", HERE / "diagnostics/ss-ram-corruption-scan.py")
ramscan = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ramscan)

SIZE = 0x200000
Z = 0x10000
TICKS = 60 * 400          # 400 s -> TB bound 1.5e10 at the default 25 MHz x 1.5
D1 = 4726403855           # 0x41f19b73_30f00000, the #1937 AE-table double
D2 = 5191853455           # 0x41f35756_58f00000
SRC, S_2051 = 0x100000, 0x100003
DST_2051 = 0x180000
S_VAR, DST_VAR = 0x108005, 0x184000
DST_JUNK = 0x188000


def be(v):
    return struct.pack(">I", v)


def dbl(v):
    return struct.pack(">d", float(v))


class Fixture:
    """A 2 MiB guest RAM image with a valid SysZone and planted signatures."""

    def __init__(self):
        self.b = bytearray(SIZE)
        rnd = random.Random(2051)
        self.put(0x16A, be(TICKS))
        self.put(0x2A6, be(Z))
        self.put(0xB78, be(0))                   # VM-off by the $B78 heuristic
        self.b[0xAF0:0xAF2] = b"\xff\xff"
        # Informative copy source for the splat runs.
        for i in range(0x10000):
            self.b[SRC + i] = rnd.randrange(1, 256)
        self.build_zone()

    def put(self, a, data):
        self.b[a:a + len(data)] = data

    def build_zone(self):
        # (name, tag, size, x). The MP block holds rel1's master pointer; x is relative to Z.
        specs = [("anchor", 0x6B000000, 0x100, 0), ("mpb", 0x6B110000, 0x40, 0),
                 ("rel1", 0xAB000000, 0x80, 0), ("stack", 0x6B000004, 0x1000, 0),
                 ("data", 0x6B000000, 0x200, 0), ("rel2", 0xAB000000, 0x60, 0),
                 ("free1", 0x00000000, 0x40, 0), ("tail", 0x6B000000, 0x40, 0)]
        cur, prev, self.hdr = Z + 0x30, 0, {}
        for name, tag, size, x in specs:
            self.hdr[name] = cur
            self.put(cur, be(prev) + be(tag) + be(size) + be(x))
            prev, cur = cur, cur + size
        self.lim = cur + 16
        self.put(cur, be(prev) + be(0x6B000000) + be(0xC) + be(0))   # zone trailer
        self.put(Z, be(self.lim))
        # Master pointers: slot 0 -> rel1 data, slot 1 -> rel2 data.
        mpb = self.hdr["mpb"] + 16
        for slot, rel in ((0, "rel1"), (1, "rel2")):
            self.put(mpb + 4 * slot, be(self.hdr[rel] + 16))
            self.put(self.hdr[rel] + 12, be(mpb + 4 * slot - Z))
        # Free list: head -> free1 -> anchor.
        self.put(Z + 0x54, be(self.hdr["free1"]))
        self.put(self.hdr["free1"] + 12, be(Z + 0x48))
        # Stack block: a 6-frame PPC back chain, and a legit FP frame {0,0,D} inside it.
        st = self.hdr["stack"] + 0x100
        for i in range(6):
            self.put(st + 0x100 * i, be(st + 0x100 * (i + 1)))
        self.stack_hit = st + 0x80
        self.put(self.stack_hit, be(0) + be(0) + dbl(D1))
        # Victims: {x,0,D} in block data, and {0,0,D} as a handle's first unit.
        self.data_hit = self.hdr["data"] + 0x80
        self.put(self.data_hit, be(0x008B9700) + be(0) + dbl(D1))
        self.head_hit = self.hdr["rel2"] + 16
        self.put(self.head_hit, be(0) + be(0) + dbl(D2))
        # Filtered: a D that is a multiple of 1024.
        self.put(self.hdr["data"] + 0x100, be(0x11) + be(0) + dbl(4726403072))

    def plant_splats(self):
        s = self.b
        # #2051 BlockMove vperm image: {src[S+16k] x14, src[S+16k+17], src[S+16k+12]}.
        for k in range(8):
            a = S_2051 + 16 * k
            self.put(DST_2051 + 16 * k, bytes([s[a]] * 14 + [s[a + 17], s[a + 12]]))
        # #2044-style variant {X, Y, X x14}: lane 1 = src[S-4]; lanes 0 and 2-15 = src[S].
        for k in range(6):
            a = S_VAR + 16 * k
            self.put(DST_VAR + 16 * k, bytes([s[a], s[a - 4]] + [s[a]] * 14))
        # Legit-looking dominant rows with no stride source anywhere: must not FIT.
        for k, x in enumerate((0x9D, 0x9E, 0x9D, 0x9E, 0x9D)):
            self.put(DST_JUNK + 16 * k, bytes([x] * 13 + [0x01, 0x02, 0x03]))

    def write(self, path, compress=False):
        if compress:
            with gzip.open(path, "wb") as g:
                g.write(bytes(self.b))
        else:
            Path(path).write_bytes(bytes(self.b))
        return str(path)


def run(argv):
    out = io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
        code = ramscan.main(argv)
    return code, out.getvalue()


def run_json(argv):
    code, text = run(argv + ["--json"])
    return code, json.loads(text)


class RamScanTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="ramscan-")
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def dump(self, fx=None, name="ram.bin", compress=False):
        return (fx or Fixture()).write(self.dir / name, compress)

    # ------------------------------------------------------------------ fp8
    def test_fp8_classifies_victims_and_excludes_stack_by_default(self):
        fx = Fixture()
        code, res = run_json(["fp8", self.dump(fx)])
        self.assertEqual(code, 0)
        r = res["dumps"][0]["result"]
        got = {h["addr"]: h["cls"] for h in r["hits"]}
        self.assertEqual(got, {"%08x" % fx.data_hit: "IN-DATA", "%08x" % fx.head_hit: "HANDLE-HEAD"})
        self.assertEqual(r["excluded_legit"], {"STACK": 1})
        self.assertEqual(r["filtered"], {"D%1024==0": 1})
        self.assertIn("recurrence filter NOT applied", res["note"])

    def test_fp8_include_legit_shows_stack_hit(self):
        fx = Fixture()
        _, res = run_json(["fp8", "--include-legit", self.dump(fx)])
        hits = {h["addr"]: h for h in res["dumps"][0]["result"]["hits"]}
        st = hits["%08x" % fx.stack_hit]
        self.assertEqual(st["cls"], "STACK")
        self.assertTrue(st["legit"])
        self.assertGreaterEqual(st["frames"], 3)

    def test_fp8_isolation_rule_drops_adjacent_doubles(self):
        # A TB double in either neighbouring unit means an array of doubles, not a lone stamp.
        for delta in (16, -16):
            fx = Fixture()
            fx.put(fx.data_hit + delta, be(0) + be(0) + dbl(D2))
            _, res = run_json(["fp8", self.dump(fx, "iso%d.bin" % delta)])
            addrs = {h["addr"] for h in res["dumps"][0]["result"]["hits"]}
            self.assertNotIn("%08x" % fx.data_hit, addrs, delta)

    def test_fp8_recurrence_filter_across_dumps(self):
        paths = [self.dump(name="r%d.bin" % i) for i in range(3)]
        _, res = run_json(["fp8"] + paths)
        self.assertIsNone(res["note"])
        for r in res["dumps"]:
            self.assertEqual(r["result"]["hits"], [])
            self.assertEqual(r["result"]["filtered"].get("recurs-in>=3-dumps"), 2)

    def test_fp8_fail_on_hit_and_gzip_input(self):
        code, _ = run(["fp8", "--fail-on-hit", self.dump(name="ram.bin.gz", compress=True)])
        self.assertEqual(code, 1)

    def test_unmeasured_when_syszone_is_implausible(self):
        fx = Fixture()
        fx.put(0x2A6, be(0xFFFFFF00))
        code, text = run(["fp8", self.dump(fx)])
        self.assertEqual(code, 2)
        self.assertIn("UNMEASURED", text)

    # ------------------------------------------------------------------ splat
    def test_splat_fits_2051_and_2044_variant_not_junk(self):
        fx = Fixture()
        fx.plant_splats()
        code, res = run_json(["splat", self.dump(fx)])
        self.assertEqual(code, 0)
        runs = {r["addr"]: r for r in res["dumps"][0]["result"]["runs"]}
        a = runs["%08x" % DST_2051]
        self.assertEqual((a["rows"], a["fit"]["status"]), (8, "FIT"))
        self.assertTrue(a["fit"]["lane_function_2051"])
        self.assertEqual(a["fit"]["src"], "%08x" % S_2051)
        self.assertEqual(a["fit"]["signature"], "s" + ",".join(map(str, range(14))) + "|14:+17|15:+12")
        v = runs["%08x" % DST_VAR]
        self.assertEqual(v["fit"]["status"], "FIT")
        self.assertFalse(v["fit"]["lane_function_2051"])
        self.assertTrue(v["fit"]["signature"].endswith("|1:-4"))
        j = runs["%08x" % DST_JUNK]
        self.assertNotEqual(j["fit"]["status"], "FIT")
        r = res["dumps"][0]["result"]
        self.assertEqual(r["status_counts"]["FIT"], 2)
        self.assertEqual(r["fitted_rows_2051"], 8)

    def test_legacy_2051_shape_misses_the_2044_variant(self):
        # The session scanner's {X x14, Y, Z} filter is the known gap (#2044 comment 5840344584).
        fx = Fixture()
        fx.plant_splats()
        _, res = run_json(["splat", "--shape", "2051", "--no-fit", self.dump(fx)])
        addrs = {r["addr"] for r in res["dumps"][0]["result"]["runs"]}
        self.assertIn("%08x" % DST_2051, addrs)
        self.assertNotIn("%08x" % DST_VAR, addrs)

    def test_splat_without_source_is_unfit(self):
        fx = Fixture()
        fx.plant_splats()
        # Destroy the variant's source: its run can no longer fit (counts are a FLOOR).
        for i in range(-32, 16 * 6 + 32):
            fx.b[S_VAR + i] = 0x55 ^ (i & 0x3F)
        _, res = run_json(["splat", self.dump(fx)])
        runs = {r["addr"]: r for r in res["dumps"][0]["result"]["runs"]}
        self.assertNotEqual(runs["%08x" % DST_VAR]["fit"]["status"], "FIT")

    def test_repetitive_source_is_not_a_fit(self):
        # Bitmap-like data: every lane is explained by a source whose own quads are mostly the
        # splat byte. That is a coincidence of repetitive data, reported REPETITIVE, not FIT.
        fx = Fixture()
        for k in range(6):
            x, y, z = (0xC0, 0xF0, 0xCF) if k % 2 == 0 else (0x0C, 0x0F, 0xFC)
            fx.put(0x190000 + 16 * k, bytes([x] * 14 + [y, z]))
            fx.put(0x1A0000 + 16 * k, bytes([x] * 12 + [y, z, x, x]))
        _, res = run_json(["splat", self.dump(fx)])
        runs = {r["addr"]: r for r in res["dumps"][0]["result"]["runs"]}
        self.assertEqual(runs["00190000"]["fit"]["status"], "REPETITIVE")

    # ------------------------------------------------------------------ heap
    def test_heap_clean_zone(self):
        fx = Fixture()
        code, res = run_json(["heap", "--stacks", self.dump(fx)])
        self.assertEqual(code, 0)
        r = res["dumps"][0]["result"]
        self.assertEqual(r["nonbaseline_breaks"], 0)
        self.assertEqual([b["baseline"] for b in r["breaks"]], [True])     # the zone trailer
        self.assertEqual(r["master_pointer_mismatch"], 0)
        self.assertEqual(r["dangling_master_pointers"], 0)
        self.assertEqual((r["free_blocks"], r["free_list_length"]), (1, 1))
        self.assertEqual(r["free_list_not_free"] + r["free_not_on_list"], [])
        self.assertEqual(r["placements"].get("FP8/BODY"), 4)   # 3 planted + the %1024 one

    def test_heap_tb_double_over_a_header_is_a_break(self):
        fx = Fixture()
        h = fx.hdr["rel2"]
        fx.put(h + 8, dbl(D1))                    # size field replaced by a TB double (#2056 Q1b)
        _, res = run_json(["heap", self.dump(fx)])
        r = res["dumps"][0]["result"]
        bad = [b for b in r["breaks"] if not b["baseline"]]
        self.assertEqual(len(bad), 1)
        self.assertEqual(bad[0]["at"], "%08x" % h)
        self.assertIn("TB@+8", bad[0]["signatures"])
        self.assertIn("TB@+8/HDR-BREAK", r["placements"])

    def test_heap_next_prev_link_is_checked_at_the_earlier_block(self):
        fx = Fixture()
        fx.put(fx.hdr["tail"], be(fx.hdr["data"]))              # tail.prev no longer -> free1
        _, res = run_json(["heap", self.dump(fx)])
        bad = [b for b in res["dumps"][0]["result"]["breaks"] if not b["baseline"]]
        self.assertEqual(bad[0]["at"], "%08x" % fx.hdr["free1"])
        self.assertTrue(bad[0]["why"].startswith("next.prev"), bad[0]["why"])

    def test_heap_master_pointer_and_free_list_damage(self):
        fx = Fixture()
        fx.put(fx.hdr["mpb"] + 16, be(fx.hdr["data"] + 0x40))   # rel1's MP now points into data
        fx.put(Z + 0x54, be(Z + 0x48))                          # free list emptied
        code, res = run_json(["heap", "--fail-on-hit", self.dump(fx)])
        self.assertEqual(code, 1)
        r = res["dumps"][0]["result"]
        self.assertEqual(r["master_pointer_mismatch"], 1)
        self.assertEqual(r["dangling_master_pointers"], 1)
        self.assertEqual(r["free_not_on_list"], ["%08x" % fx.hdr["free1"]])

    # ------------------------------------------------------------------ lanefit / extent
    def test_lanefit_recovers_the_2051_lane_function(self):
        fx = Fixture()
        fx.plant_splats()
        code, res = run_json(["lanefit", self.dump(fx), "--dst", "%x" % DST_2051,
                              "--len", "0x80", "--src", "%x" % S_2051])
        self.assertEqual(code, 0)
        for i in range(14):
            self.assertIn(0, res["lanes"][str(i)])
        self.assertIn(17, res["lanes"]["14"])
        self.assertIn(12, res["lanes"]["15"])
        self.assertEqual(res["unexplained"], [])

    def test_extent_reports_aligned_ends_against_controls(self):
        ctl = Fixture()
        vic = Fixture()
        vic.plant_splats()
        c1 = self.dump(ctl, "c1.bin")
        c2 = self.dump(ctl, "c2.bin")
        v = self.dump(vic, "v.bin")
        code, res = run_json(["extent", v, "--controls", c1, c2,
                              "--start", "%x" % (DST_2051 - 0x40), "--len", "0x100"])
        self.assertEqual(code, 0)
        self.assertEqual(res["first"], "%08x" % DST_2051)
        self.assertEqual((res["first_mod16"], res["end_mod16"]), (0, 0))
        self.assertEqual(res["controls_vary"], 0)


if __name__ == "__main__":
    unittest.main()
