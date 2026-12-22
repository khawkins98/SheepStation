#!/usr/bin/env python3
"""#2011: compile and run tools/ramtop-band-guard-test.cpp against the real
src/include/ramtop_band_guard.h, then prove the fixture can fail.

Each mutation rewrites one load-bearing line of the header in a temporary copy
and the fixture must then FAIL (compile or run).  A mutation whose anchor is not
found exactly once is a harness failure, not a pass: a stale anchor would let
the mutation silently test nothing.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / 'src' / 'include' / 'ramtop_band_guard.h'
FIXTURE = ROOT / 'tools' / 'tests/ramtop-band-guard-test.cpp'

# name -> (old, new).  Each names the failure it stands for.
MUTATIONS = {
    # A floor other than RAMSize-4MiB watches a band the #1621 reroute does not cover.
    'band-floor': ('(uint32_t)(ram_end - RTB_BAND_BYTES)', '(uint32_t)(ram_end - RTB_BAND_BYTES / 2u)'),
    # An HTAB at the floor would leave an empty band that still "arms".
    'htab-at-floor-admitted': ('if (htab_org <= lo ||', 'if (htab_org < lo ||'),
    # An HTAB above RAM end means the geometry is not the measured one.
    'htab-above-ram-admitted': ('(uint64_t)htab_org > ram_end)', '(uint64_t)htab_org > ram_end + RTB_BAND_BYTES)'),
    # The pre-registered probe is 0x0fcff000, not the band floor.
    'probe-at-floor': ('p.probe_ea = lo + RTB_PROBE_OFFSET;', 'p.probe_ea = lo;'),
    # An unaligned HTAB edge would protect part of the HTAB's host page.
    'htab-alignment-unchecked': ('(htab_org & (host_page - 1u)) != 0', 'false'),
    # A read resolution must never name a store's writer.
    'realm-ignores-write': ('return s.write != 0 && ', 'return '),
    # Only the NATMEM_DIRECT verdict is the flat ijit lane.
    'realm-ignores-kind': ('s.kind == RTB_REALM_NATMEM_DIRECT && ', ''),
    # Width is exclusive: one byte past is a different access.
    'realm-width-inclusive': ('fault_ea - s.ea < s.width', 'fault_ea - s.ea <= s.width'),
    # A stale realm snapshot must not relabel a host (interpreter/C++) store.
    'classify-realm-without-jit': ('if (in_jit && realm_covers)', 'if (realm_covers)'),
    # The probe must be labelled as the probe, whatever else matches.
    'classify-selftest-dropped': ('\tif (selftest_active)\n\t\treturn RTB_LANE_SELFTEST;\n', '\n'),
    # The positive control must be the FIRST trap.
    'selftest-not-first': ('return traps_before == 0 && ', 'return '),
    # The positive control must leave the guest word unchanged.
    'selftest-word-unchecked': (' &&\n\t       before_word == after_word;', ';'),
    # The HTAB's first byte is outside the band.
    'page-index-hi-inclusive': ('ea < p.lo || ea >= p.hi)', 'ea < p.lo || ea > p.hi)'),
    # #2596: rounding the range floor UP would leave the gap's first bytes unwatched.
    'range-floor-rounds-in': ('const uint32_t glo = lo & ~(host_page - 1u);',
                              'const uint32_t glo = (lo + host_page - 1u) & ~(host_page - 1u);'),
    # #2596: rounding the range top DOWN would leave the gap's last bytes (the record) unwatched.
    'range-top-rounds-in': ('((uint64_t)hi + host_page - 1u) & ~(uint64_t)(host_page - 1u)',
                            '(uint64_t)hi & ~(uint64_t)(host_page - 1u)'),
    # #2596: the probe must prove the fault path on a gap word, not on a neighbour's.
    'range-probe-unchecked': ('if (probe_ea < lo || probe_ea > hi - 4u || (probe_ea & 3u) != 0) {',
                              'if (false) {'),
    # #2596: an empty range must not arm a zero-page watch that reports "no write".
    'range-empty-admitted': ('if (hi <= lo) { p.refusal = RTB_PLAN_EMPTY_RANGE; return p; }', ''),
}


def build_and_run(include_dir: Path, workdir: Path):
    exe = workdir / 'rtbtest'
    cc = subprocess.run(['c++', '-std=c++11', '-O1', '-Wall', '-I', str(include_dir), '-o', str(exe),
                         str(FIXTURE)], capture_output=True, text=True, timeout=120)
    if cc.returncode != 0:
        return 'compile', cc.stderr
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    return run.returncode, run.stdout + run.stderr


class RamtopBandGuardTest(unittest.TestCase):
    def test_fixture_passes_on_real_header(self):
        with tempfile.TemporaryDirectory() as d:
            rc, out = build_and_run(HEADER.parent, Path(d))
            self.assertEqual(rc, 0, out)
            self.assertIn('all checks passed', out)

    def test_every_mutation_is_killed(self):
        text = HEADER.read_text()
        for name, (old, new) in MUTATIONS.items():
            with self.subTest(mutation=name):
                self.assertEqual(text.count(old), 1, f'anchor for {name} must occur exactly once')
                with tempfile.TemporaryDirectory() as d:
                    inc = Path(d) / 'inc'
                    inc.mkdir()
                    (inc / HEADER.name).write_text(text.replace(old, new))
                    rc, out = build_and_run(inc, Path(d))
                    self.assertNotEqual(rc, 0, f'mutation {name} survived:\n{out}')


if __name__ == '__main__':
    unittest.main()
