#!/usr/bin/env python3
"""Unit tests for ss-determinism-diff (#1938 Stage A): parser, lease binding, alignment.

WHY THESE EXIST.  The tool's job is to name the FIRST point at which two runs' guest PATH
(kind, pc; spin loops collapsed) differs, to name the differing timer read before it as the
candidate cause, and to refuse rather than score when it cannot say which runs it read.  Timer
VALUES differ on every pair from the first read, so a value-only difference must NOT be a path
divergence.  These tests build synthetic NS_DETLOG files and slot leases offline.  The positive
control injects a timer-value difference followed by a branch and requires the tool to name the
branch point AND the timer read; a tool that reported "identical", the wrong record, or no cause
would fail here.  They say nothing about whether the
emulator's records are complete or deterministic -- that needs boots and a pre-registration.
"""
from __future__ import annotations

import importlib.machinery
import importlib.util
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parents[1]
_loader = importlib.machinery.SourceFileLoader("ss_determinism_diff", str(HERE / "diagnostics/ss-determinism-diff"))
_spec = importlib.util.spec_from_loader("ss_determinism_diff", _loader)
dd = importlib.util.module_from_spec(_spec)
_loader.exec_module(dd)

EXE = 0x1234_5678_9ABC_DEF0


def rec(kind, pc, seq, ordv, value, reghash=0x55, aux=0, lane=0):
    return struct.pack(dd.REC_FMT, kind, lane, 0, pc, seq, *ordv, value, reghash, aux)


def cpu_stream(n, mutate=None):
    """n CPU records: MFTB/DEC_READ/IRQ_POLL rotating, ordinals advancing like a JIT lane."""
    out = []
    for i in range(n):
        kind = (1, 2, 3)[i % 3]
        r = dict(kind=kind, pc=0x5031_0000 + 4 * i, seq=i,
                 ordv=(100 + 7 * i, 3, 0, 11 * i), value=0x1000 + i, reghash=0xA000 + i)
        if mutate:
            mutate(i, r)
        out.append(r)
    return out


def write_log(path, cpu, host=(), end=1, budget=None, pid=4242, exe=EXE, dropped=0,
              init_s=1_000_050, torn=0, truncate=0, host_dropped=0, budget_work=0,
              final_work=0, legacy_header=False):
    budget = len(cpu) + dropped if budget is None else budget
    flags = (dd.FLAG_BUDGET_RECORDS if budget else 0) | (dd.FLAG_BUDGET_WORK if budget_work else 0)
    host = list(host)
    body = b"".join(rec(**r) for r in cpu)
    hbody = b"".join(rec(**r) for r in host) + b"\0" * (dd.REC_BYTES * torn)
    head = struct.pack(dd.HEADER_FMT, dd.MAGIC, dd.VERSION, dd.HEADER_BYTES, dd.REC_BYTES, end,
                       pid, flags, budget,
                       1 << 20, len(cpu), len(cpu) + dropped, dropped, 0,
                       1 << 16, len(host) + torn, len(host) + torn + host_dropped, host_dropped,
                       *(cpu[-1]["ordv"] if cpu else (0, 0, 0, 0)),
                       exe, 999, init_s, b"Sep 23 2026 12:00:00", budget_work, final_work)
    if legacy_header:
        # A pre-#2003 writer left these 16 bytes as zero pad.
        head = head[:200]
    head += b"\0" * (dd.HEADER_BYTES - len(head))
    data = head + body + hbody
    path.write_bytes(data[:len(data) - truncate] if truncate else data)


def make_run(root, slot, pid=4242, env="NS_RTC_EPOCH=1 HOME=/x", released=True, lease_rundir=None):
    slotdir = root / f"slot{slot}"
    run = slotdir / "runs" / f"20260923-1200{slot}.{pid}"
    run.mkdir(parents=True)
    lines = [f"slot={slot}", "label=t", "wrapper_pid=1", "start=1000000",
             f"rundir={lease_rundir or run}", f"env={env}", f"emu_pid={pid}"]
    if released:
        lines += ["exit_status=0", "end=1000100"]
    (slotdir / "lease").write_text("\n".join(lines) + "\n")
    return run


class ParserAndCompare(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def run_tool(self, a, b):
        from io import StringIO
        buf, old = StringIO(), sys.stdout
        sys.stdout = buf
        try:
            code = dd.main([str(a), str(b)])
        finally:
            sys.stdout = old
        return code, buf.getvalue()

    def pair(self, cpu_a, cpu_b, **kw_b):
        a = make_run(self.root, 1, pid=4242)
        b = make_run(self.root, 2, pid=4343)
        write_log(a / "detlog.bin", cpu_a, pid=4242)
        write_log(b / "detlog.bin", cpu_b, pid=4343, **kw_b)
        return a, b

    def test_identical_over_budget(self):
        a, b = self.pair(cpu_stream(50), cpu_stream(50))
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 0, out)
        self.assertIn("VERDICT IDENTICAL-OVER-BUDGET", out)

    def test_value_only_difference_is_not_a_path_divergence(self):
        # Every timer read returns a different host-time value in arm B, and the register
        # hash follows it.  Same (kind, pc) sequence => the path did NOT diverge.
        def host_time(i, r):
            if r["kind"] in (1, 2):
                r["value"] += 1000 + i
            r["reghash"] ^= 0xFFFF
        a, b = self.pair(cpu_stream(60), cpu_stream(60, host_time))
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 0, out)
        self.assertIn("VERDICT IDENTICAL-OVER-BUDGET", out)
        self.assertNotIn("PATH-DIVERGED", out)
        self.assertIn("annotation first value difference:   A#0 / B#0 (MFTB", out)
        self.assertIn("annotation first reghash difference: A#0 / B#0", out)

    def test_spin_length_difference_is_its_own_class(self):
        # A DEC poll spin at 0x20fed4 runs 5 times in A and 9 in B, then both arms continue on
        # the same path.  Budget-equal logs: B's longer spin leaves it fewer tail records.
        def spin_log(n_spin, tail):
            recs = [dict(kind=1, pc=0x100, seq=0, ordv=(1, 0, 0, 0), value=1, reghash=1)]
            for s in range(n_spin):
                recs.append(dict(kind=2, pc=0x20fed4, seq=0, ordv=(2 + s, 0, 0, 0),
                                 value=0x1000 - s, reghash=2))
            for t in range(tail):
                recs.append(dict(kind=3 if t % 2 else 1, pc=0x300 + 4 * t, seq=0,
                                 ordv=(100 + t, 0, 0, 0), value=7, reghash=3))
            for i, r in enumerate(recs):
                r["seq"] = i
            return recs
        a, b = self.pair(spin_log(5, 20), spin_log(9, 16))
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 3, out)
        self.assertIn("SPIN-LENGTH at pc=0020fed4 DEC_READ: a=5 b=9", out)
        self.assertIn("VERDICT SPIN-LENGTH-ONLY", out)
        self.assertNotIn("PATH-DIVERGED", out)

    def test_path_divergence_names_the_preceding_timer_read_as_cause(self):
        # Positive control.  The shape an NS_TIME_SCALE=2 arm should produce: at record 37 a
        # DEC read returns a different value, and from record 40 the guest takes a different
        # branch (different pc).  The tool must say PATH-DIVERGED at 40, and name the DEC read
        # at 37 as the candidate cause -- not the path point, and not "identical".
        def branch(i, r):
            if i == 37:
                r["value"] += 1
            if i >= 40:
                r["pc"] += 0x1000
        a, b = self.pair(cpu_stream(60), cpu_stream(60, branch))
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1, out)
        self.assertEqual(37 % 3, 1)   # record 37 is a DEC_READ in the rotation
        self.assertEqual(40 % 3, 1)   # record 40 is a DEC_READ too
        pc40 = 0x5031_0000 + 4 * 40
        self.assertIn(f"VERDICT PATH-DIVERGED(DEC_READ, pc={pc40:08x}, index=40)", out)
        pc37 = 0x5031_0000 + 4 * 37
        self.assertIn(f"candidate cause: last differing timer read before it: DEC_READ "
                      f"pc={pc37:08x} A#37=0x1025 B#37=0x1026", out)
        self.assertIn("annotation first value difference:   A#37 / B#37", out)
        # K preceding path groups are printed from both arms, ending at the divergent one.
        self.assertIn("#32 ", out)
        self.assertIn("#40 ", out)

    def test_path_divergence_without_a_timer_difference_says_so(self):
        def branch(i, r):
            if i >= 12:
                r["pc"] += 0x1000
        a, b = self.pair(cpu_stream(30), cpu_stream(30, branch))
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1, out)
        self.assertIn("candidate cause: NONE", out)

    def test_interrupt_taken_at_a_different_point_is_a_path_divergence(self):
        # Same pcs, but B's record 9 is an IRQ_POLL where A had a timer read: the kind differs.
        def irq(i, r):
            if i == 9:
                r["kind"] = 3
        a, b = self.pair(cpu_stream(30), cpu_stream(30, irq))
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1, out)
        self.assertIn("VERDICT PATH-DIVERGED(MFTB", out)
        self.assertIn("B#9 IRQ_POLL", out)

    def test_virtual_tick_record_is_a_named_path_element(self):
        # #1950: NS_VIRT_TICK=icount writes a CPU-thread VTICK record (kind 5) where the tick
        # was taken.  A tick taken at a different point is a path divergence and must be named
        # VTICK, not printed as a bare number.
        def vtick(i, r):
            if i == 12:
                r["kind"] = 5
        a, b = self.pair(cpu_stream(30), cpu_stream(30, vtick))
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1, out)
        self.assertIn("B#12 VTICK", out)

    def test_virtual_dec_record_is_a_named_path_element(self):
        # #1950 increment 2: NS_VIRT_TB=icount writes a CPU-thread VDEC record (kind 11) where a
        # DEC work deadline was taken.  A DEC taken at a different point is a path divergence
        # and must be named VDEC, not printed as a bare number.
        def vdec(i, r):
            if i == 14:
                r["kind"] = 11
        a, b = self.pair(cpu_stream(30), cpu_stream(30, vdec))
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1, out)
        self.assertIn("B#14 VDEC", out)

    def test_ordinal_difference_is_an_annotation_only(self):
        def shift(i, r):
            if i >= 20:
                r["ordv"] = (r["ordv"][0] + 1,) + r["ordv"][1:]
        a, b = self.pair(cpu_stream(40), cpu_stream(40, shift))
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 0, out)
        self.assertIn("annotation first ordinal difference: A#20 / B#20", out)

    def test_host_context_is_printed_and_torn_counted(self):
        host = [dict(kind=16, pc=0, seq=0, ordv=(110, 3, 0, 5), value=61, reghash=0, lane=255),
                dict(kind=17, pc=0, seq=1, ordv=(10**9, 3, 0, 5), value=9, reghash=0, lane=255)]
        a = make_run(self.root, 1, pid=4242)
        b = make_run(self.root, 2, pid=4343)
        write_log(a / "detlog.bin", cpu_stream(10), host=host, pid=4242, torn=2)
        write_log(b / "detlog.bin", cpu_stream(10, lambda i, r: r.update(pc=1) if i == 5 else None),
                  host=host, pid=4343)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1)
        self.assertIn("HOST_TICKS_16A", out)       # approx ordinal below the divergence
        self.assertNotIn("HOST_TIME_20C", out)     # approx ordinal above it
        self.assertIn("torn=2", out)

    # --- #1953: host-side cause attribution -------------------------------------------------
    # The real C1/C2 pair (#1938 "RESULT: first determinism diff") split on an IRQ_POLL with no
    # timer value differing, while the tick thread had written Ticks 24 times in one arm and 19
    # in the other by the same guest point.  The tool printed NONE.  These fixtures reproduce
    # that shape and require the count difference to be NAMED, labelled APPROXIMATE, and to
    # stay secondary to a timer read when one exists.

    def _host_pair(self, cpu_a, cpu_b, host_a, host_b):
        a = make_run(self.root, 1, pid=4242)
        b = make_run(self.root, 2, pid=4343)
        write_log(a / "detlog.bin", cpu_a, host=host_a, pid=4242)
        write_log(b / "detlog.bin", cpu_b, host=host_b, pid=4343)
        return a, b

    @staticmethod
    def _ticks(n, below, above=0, kind=16, value0=1):
        """n host records of `kind` with ordinals starting at `below` (under every split used
        here), then `above` more whose ordinal is past any split (must not be counted)."""
        out = []
        for i in range(n + above):
            o0 = below + i if i < n else 10**9
            out.append(dict(kind=kind, pc=0, seq=i, ordv=(o0, 0, 0, 0), value=value0 + i,
                            reghash=0, lane=255))
        return out

    def test_host_count_difference_is_named_when_no_timer_value_differs(self):
        # Path splits at record 12 (pc changes), no timer value differs.  Arm A's tick thread
        # delivered 5 ticks before the split, arm B's 3 (plus 4 more past its split).
        def branch(i, r):
            if i >= 12:
                r["pc"] += 0x1000
        split_ord = 100 + 7 * 12
        host_a = self._ticks(5, below=0)
        host_b = self._ticks(3, below=0, above=4)
        a, b = self._host_pair(cpu_stream(30), cpu_stream(30, branch), host_a, host_b)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1, out)
        self.assertLess(host_a[-1]["ordv"][0], split_ord)
        self.assertIn("candidate cause (host, APPROXIMATE): HOST_TICKS_16A delivered 5 vs 3 "
                      "before the split", out)
        self.assertNotIn("candidate cause: NONE", out)
        self.assertNotIn("last differing timer read", out)

    def test_intflag_counts_are_split_by_flag(self):
        # Same number of SetInterruptFlag records, but A's are ticks (flag 1) and B's include
        # a Time Manager flag (0x20): a per-kind count alone would call them equal.
        def branch(i, r):
            if i >= 12:
                r["pc"] += 0x1000
        host_a = [dict(kind=18, pc=0, seq=i, ordv=(i, 0, 0, 0), value=1, reghash=0, lane=255)
                  for i in range(4)]
        host_b = [dict(kind=18, pc=0, seq=i, ordv=(i, 0, 0, 0), value=1 if i < 3 else 0x20,
                       reghash=0, lane=255) for i in range(4)]
        a, b = self._host_pair(cpu_stream(30), cpu_stream(30, branch), host_a, host_b)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1, out)
        self.assertIn("HOST_INTFLAG(flag=0x1 VIA) delivered 4 vs 3", out)
        # 0x20 is INTFLAG_TIMER: the HLE Time Manager thread's (timer_func) expiry record.
        self.assertIn("HOST_INTFLAG(flag=0x20 TIMER) delivered 0 vs 1", out)

    def test_equal_host_counts_still_print_none(self):
        def branch(i, r):
            if i >= 12:
                r["pc"] += 0x1000
        host = self._ticks(4, below=0)
        a, b = self._host_pair(cpu_stream(30), cpu_stream(30, branch), host, host)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1, out)
        self.assertIn("candidate cause: NONE -- no timer read differed and no host-thread "
                      "record count differed", out)

    def test_host_ring_overflow_before_split_refuses_the_host_cause(self):
        # Arm B's keep-first host ring overflowed (host_dropped > 0) and its last stored
        # record lies before the split: counts are truncated, so no host cause, no NONE.
        def branch(i, r):
            if i >= 12:
                r["pc"] += 0x1000
        a = make_run(self.root, 1, pid=4242)
        b = make_run(self.root, 2, pid=4343)
        write_log(a / "detlog.bin", cpu_stream(30), host=self._ticks(5, below=0), pid=4242)
        write_log(b / "detlog.bin", cpu_stream(30, branch), host=self._ticks(3, below=0),
                  pid=4343, host_dropped=9)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1, out)
        self.assertIn("candidate cause: UNMEASURED", out)
        self.assertIn("arm(s) B overflowed", out)
        self.assertNotIn("candidate cause (host", out)
        self.assertNotIn("candidate cause: NONE", out)

    def test_host_ring_overflow_after_split_keeps_the_host_cause(self):
        # Dropped records exist, but the last STORED record is already past the split, so
        # every record up to the split was kept.
        def branch(i, r):
            if i >= 12:
                r["pc"] += 0x1000
        a = make_run(self.root, 1, pid=4242)
        b = make_run(self.root, 2, pid=4343)
        write_log(a / "detlog.bin", cpu_stream(30), host=self._ticks(5, below=0), pid=4242)
        write_log(b / "detlog.bin", cpu_stream(30, branch),
                  host=self._ticks(3, below=0, above=1), pid=4343, host_dropped=9)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1, out)
        self.assertIn("candidate cause (host, APPROXIMATE): HOST_TICKS_16A delivered 5 vs 3", out)

    def test_vtick_armed_tick_flags_are_not_counted_as_host_deliveries(self):
        # #1950: with NS_VIRT_TICK=icount the CPU thread raises INTFLAG_VIA and writes 0x3f00
        # at each VTICK deadline; those land in the host ring but are not host deliveries.
        # Arm A has one extra such record before the split; it must NOT become a host cause.
        def with_vtick(i, r):
            if i == 3:
                r["kind"] = 5
        def branch(i, r):
            with_vtick(i, r)
            if i >= 12:
                r["pc"] += 0x1000
        tick = lambda n: [dict(kind=18, pc=0, seq=i, ordv=(i, 0, 0, 0), value=1, reghash=0,
                               lane=255) for i in range(n)]
        a, b = self._host_pair(cpu_stream(30, with_vtick), cpu_stream(30, branch), tick(3),
                               tick(2))
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1, out)
        self.assertNotIn("candidate cause (host", out)
        self.assertIn("candidate cause: NONE", out)
        self.assertIn("note: VTICK armed", out)
        self.assertIn("HOST_INTFLAG(flag=0x1 VIA)", out)
        # Unarmed, the same host records ARE a host cause (the #1938 C1/C2 shape).
        self.tearDown()
        self.setUp()
        a, b = self._host_pair(cpu_stream(30), cpu_stream(30, lambda i, r: branch(i, r) if i != 3
                                                          else None), tick(3), tick(2))
        code, out = self.run_tool(a, b)
        self.assertIn("candidate cause (host, APPROXIMATE): HOST_INTFLAG(flag=0x1 VIA) "
                      "delivered 3 vs 2", out)

    def test_timer_cause_stays_primary_over_host_counts(self):
        def branch(i, r):
            if i == 37:
                r["value"] += 1
            if i >= 40:
                r["pc"] += 0x1000
        a, b = self._host_pair(cpu_stream(60), cpu_stream(60, branch),
                               self._ticks(6, below=0), self._ticks(2, below=0))
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1, out)
        self.assertIn("candidate cause: last differing timer read before it: DEC_READ", out)
        self.assertIn("annotation host-record counts before the split (APPROXIMATE ordinal): "
                      "HOST_TICKS_16A 6 vs 2", out)
        self.assertNotIn("candidate cause (host", out)

    # --- #1953 item 3: the record kinds added for uncollected time sources ------------------

    def _single_kind_divergence(self, kind, name, value_differs=True):
        """A stream whose record 20 is `kind`; B's value there differs (if asked) and the path
        splits at record 23.  Returns the tool output."""
        def base(i, r):
            if i == 20:
                r["kind"] = kind
        def branch(i, r):
            base(i, r)
            if i == 20 and value_differs:
                r["value"] += 5
            if i >= 23:
                r["pc"] += 0x1000
        # Records 0..19 carry no timer difference; make every other timer read equal.
        a, b = self.pair(cpu_stream(40, base), cpu_stream(40, branch))
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1, out)
        return out

    def test_host_time_valued_cpu_kinds_are_timer_causes(self):
        pc20 = 0x5031_0000 + 4 * 20
        for kind, name in ((6, "VIA_TIME_READ"), (7, "MICROSECONDS"), (9, "TM_RMV"),
                           (10, "TM_INTERRUPT")):
            with self.subTest(name=name):
                out = self._single_kind_divergence(kind, name)
                self.assertIn(f"candidate cause: last differing timer read before it: {name} "
                              f"pc={pc20:08x}", out)
                # Reset the per-test directories for the next subtest.
                self.tearDown()
                self.setUp()

    def test_tm_prime_value_is_not_a_timer_cause(self):
        # PrimeTime's value is the guest's own delay argument, not a clock sample.
        out = self._single_kind_divergence(8, "TM_PRIME")
        self.assertNotIn("last differing timer read before it: TM_PRIME", out)
        self.assertIn("TM_PRIME", self.render_kind(8))

    def render_kind(self, kind):
        return dd.Rec(kind, 0, 0x100, 0, (0, 0, 0, 0), 0, 0, 0).render(0)

    def test_new_kinds_parse_and_render_by_name(self):
        host = [dict(kind=18, pc=0, seq=0, ordv=(1, 0, 0, 0), value=0x20, reghash=0, lane=255),
                dict(kind=20, pc=0, seq=1, ordv=(2, 0, 0, 0), value=16_666_667, aux=7,
                     reghash=0, lane=255)]
        cpu = [dict(kind=k, pc=0x100 + 4 * i, seq=i, ordv=(i, 0, 0, 0), value=i, reghash=0,
                    aux=0) for i, k in enumerate((6, 7, 8, 9, 10))]
        path = self.root / "one.bin"
        write_log(path, cpu, host=host)
        log = dd.parse_log(path)
        self.assertEqual([dd.KINDS[r.kind] for r in log.cpu],
                         ["VIA_TIME_READ", "MICROSECONDS", "TM_PRIME", "TM_RMV", "TM_INTERRUPT"])
        self.assertEqual([dd.KINDS[r.kind] for r in log.host],
                         ["HOST_INTFLAG", "HOST_SCHED_FIRE"])
        self.assertEqual(log.host[1].aux, 7)
        self.assertEqual(dd.host_counts_before(log, (5, 0, 0, 0)),
                         {"HOST_INTFLAG(flag=0x20 TIMER)": 1, "HOST_SCHED_FIRE": 1})
        self.assertEqual(dd.host_counts_before(log, (1, 0, 0, 0)),
                         {"HOST_INTFLAG(flag=0x20 TIMER)": 1})

    def test_new_host_kinds_can_be_the_host_cause(self):
        def branch(i, r):
            if i >= 12:
                r["pc"] += 0x1000
        a, b = self._host_pair(cpu_stream(30), cpu_stream(30, branch),
                               self._ticks(2, below=0, kind=20), self._ticks(1, below=0, kind=20))
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 1, out)
        self.assertIn("candidate cause (host, APPROXIMATE): HOST_SCHED_FIRE delivered 2 vs 1", out)

    def test_kind_table_matches_the_c_enum(self):
        # ns_detlog.h owns the numbering; a kind added there without a name here would render
        # as a bare number and be excluded from TIMER_KINDS by accident.
        header = (HERE.parent / "src" / "include" / "ns_detlog.h").read_text()
        import re
        enum = dict((int(v), n) for n, v in re.findall(r"NS_DETLOG_K_(\w+)\s*=\s*(\d+)", header))
        self.assertEqual(sorted(enum), sorted(dd.KINDS))

    def test_refuses_non_budget_end(self):
        a, b = self.pair(cpu_stream(10), cpu_stream(10), end=2)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 2)
        self.assertIn("FATAL-HARNESS: arm B ended by EXIT", out)

    def test_refuses_different_binary(self):
        a, b = self.pair(cpu_stream(10), cpu_stream(10), exe=EXE + 1)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 2)
        self.assertIn("different executables", out)

    def test_refuses_overflow_with_agreeing_prefix(self):
        a, b = self.pair(cpu_stream(10), cpu_stream(10), dropped=5, budget=10)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 2)
        self.assertIn("CPU ring overflow", out)

    def test_refuses_log_from_another_process(self):
        a = make_run(self.root, 1, pid=4242)
        b = make_run(self.root, 2, pid=4343)
        write_log(a / "detlog.bin", cpu_stream(5), pid=4242)
        write_log(b / "detlog.bin", cpu_stream(5), pid=9999)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 2)
        self.assertIn("not this run's", out)

    def test_refuses_lease_for_another_run(self):
        a = make_run(self.root, 1, pid=4242)
        b = make_run(self.root, 2, pid=4343, lease_rundir="/tmp/some/other/run")
        write_log(a / "detlog.bin", cpu_stream(5), pid=4242)
        write_log(b / "detlog.bin", cpu_stream(5), pid=4343)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 2)
        self.assertIn("lacks one exact PID/start/run identity", out)

    def test_refuses_unreleased_lease(self):
        a = make_run(self.root, 1, pid=4242)
        b = make_run(self.root, 2, pid=4343, released=False)
        write_log(a / "detlog.bin", cpu_stream(5), pid=4242)
        write_log(b / "detlog.bin", cpu_stream(5), pid=4343)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 2)
        self.assertIn("not been released", out)

    def test_refuses_truncated_log(self):
        a, b = self.pair(cpu_stream(10), cpu_stream(10), truncate=3)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 2)
        self.assertIn("truncated", out)

    # ---- #2003 budget kinds ------------------------------------------------------------------
    def work_pair(self, cpu_a, cpu_b, kw_a=None, **kw_b):
        a = make_run(self.root, 1, pid=4242)
        b = make_run(self.root, 2, pid=4343)
        base = dict(end=4, budget=0, budget_work=1_000_000, final_work=1_000_003)
        write_log(a / "detlog.bin", cpu_a, pid=4242, **{**base, **(kw_a or {})})
        write_log(b / "detlog.bin", cpu_b, pid=4343, **{**base, **kw_b})
        return a, b

    def test_work_budget_pair_is_comparable_and_named(self):
        a, b = self.work_pair(cpu_stream(30), cpu_stream(30))
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 0, out)
        self.assertIn("VERDICT IDENTICAL-OVER-BUDGET", out)
        self.assertIn("arm A: end=BUDGET-WORK ended_by=work budget_kinds=work budget=0 "
                      "budget_work=1000000 final_work=1000003", out)

    def test_work_budget_absorbs_a_longer_spin(self):
        # The #1953 U2 shape: arm B spins longer at one pc before the work point, so a record
        # budget would have cut it early.  Under a work budget both arms reach the same path
        # end; the spin is reported as SPIN-LENGTH, not as a path divergence.
        spin = [dict(kind=2, pc=0x20FED4, seq=0, ordv=(1, 0, 0, 0), value=v, reghash=0)
                for v in range(5)]
        tail = cpu_stream(10)
        a, b = self.work_pair(spin + tail, spin * 40 + tail)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 3, out)
        self.assertIn("SPIN-LENGTH at pc=0020fed4", out)
        self.assertIn("VERDICT SPIN-LENGTH-ONLY", out)

    def test_refuses_record_vs_work_budget(self):
        a = make_run(self.root, 1, pid=4242)
        b = make_run(self.root, 2, pid=4343)
        write_log(a / "detlog.bin", cpu_stream(10), pid=4242)               # records
        write_log(b / "detlog.bin", cpu_stream(10), pid=4343, end=4, budget=0,
                  budget_work=500)                                          # work
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 2, out)
        self.assertIn("FATAL-HARNESS: budget kinds differ (A=records B=work)", out)

    def test_refuses_different_work_budgets(self):
        a, b = self.work_pair(cpu_stream(10), cpu_stream(10), budget_work=999)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 2, out)
        self.assertIn("FATAL-HARNESS: budgets differ", out)

    def test_both_kinds_armed_ending_differently_is_annotated(self):
        a, b = self.work_pair(cpu_stream(10), cpu_stream(10),
                              kw_a=dict(budget=10, end=4), budget=10, end=1)
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 0, out)
        self.assertIn("arms ended by different budgets (A=work B=records)", out)

    def test_legacy_header_reads_as_record_budget(self):
        a = make_run(self.root, 1, pid=4242)
        b = make_run(self.root, 2, pid=4343)
        write_log(a / "detlog.bin", cpu_stream(10), pid=4242, legacy_header=True)
        write_log(b / "detlog.bin", cpu_stream(10), pid=4343, legacy_header=True)
        log = dd.parse_log(a / "detlog.bin")
        self.assertEqual(log.header["budget_kinds"], "records")
        self.assertEqual(log.header["budget_work"], 0)
        self.assertEqual(log.header["ended_by"], "records")
        code, out = self.run_tool(a, b)
        self.assertEqual(code, 0, out)

    def test_layout_matches_the_c_static_asserts(self):
        # ns_detlog.cpp static_asserts the same offsets on the writer side.
        self.assertEqual(struct.calcsize(dd.REC_FMT), 64)
        self.assertEqual(struct.calcsize("<BBHIQ"), 16)            # rec.ord
        self.assertEqual(struct.calcsize("<BBHIQ4Q"), 48)          # rec.value
        self.assertEqual(struct.calcsize("<8s6I"), 32)             # header.budget
        self.assertEqual(struct.calcsize("<8s6IQ5Q4Q"), 112)       # header.final_ord
        self.assertEqual(struct.calcsize("<8s6IQ5Q4Q4Q3Q"), 168)   # header.build
        self.assertEqual(struct.calcsize("<8s6IQ5Q4Q4Q3Q32s"), 200)  # header.budget_work (#2003)
        self.assertEqual(struct.calcsize("<8s6IQ5Q4Q4Q3Q32sQ"), 208)  # header.final_work
        self.assertLessEqual(struct.calcsize(dd.HEADER_FMT), dd.HEADER_BYTES)

    def test_env_delta_excludes_per_run_paths(self):
        delta = dd.env_delta({"HOME": "/a", "NS_TIME_SCALE": "1", "X": "1"},
                             {"HOME": "/b", "NS_TIME_SCALE": "2", "X": "1"})
        self.assertEqual(delta, [("NS_TIME_SCALE", "1", "2")])


if __name__ == "__main__":
    unittest.main()
