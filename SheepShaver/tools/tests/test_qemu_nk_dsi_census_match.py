#!/usr/bin/env python3
"""Offline tests for the QEMU NK DSI census keying and zero rule (#1983).

Host-only: compiles qemu-nk-dsi-census-match-test.c against the header the
plugin itself includes, so the tested matcher and report text are the ones the
plugin runs. No QEMU, glib or guest is involved; this proves the key and the
UNMEASURED rule, not what the oracle executes.
"""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parents[1]
HEADER = HERE / 'qemu_oracle/qemu-nk-dsi-census-match.h'
PLUGIN = HERE / 'qemu_oracle/qemu-nk-dsi-census-plugin.c'
SITE_SOURCE = HERE.parent / 'src/include/ns_nk_copy_dsisr_trace.h'


def c_table(text, start_marker):
    start = text.index(start_marker)
    body = text[text.index('{', start) + 1:text.index('};', start)]
    return body


class NkDsiCensusMatchTest(unittest.TestCase):
    def test_c_fixture(self):
        cc = shutil.which('cc') or shutil.which('gcc') or shutil.which('clang')
        self.assertIsNotNone(cc, 'no C compiler: this test is UNMEASURED, not passing')
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / 'nk-census-match-test'
            subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror', '-I', str(HERE / 'qemu_oracle'),
                            str(HERE / 'tests/qemu-nk-dsi-census-match-test.c'), '-o', str(binary)],
                           check=True, timeout=120)
            out = subprocess.run([str(binary)], check=True, capture_output=True, text=True, timeout=30)
            self.assertIn('qemu-nk-dsi-census-match-test: PASS', out.stdout)

    def test_site_table_matches_source_of_truth(self):
        """The census table must be the 57 PCs of ns_nk_copy_dsisr_sites[], in order."""
        ours = [int(x, 16) for x in re.findall(
            r'0x[0-9a-fA-F]{8}', c_table(HEADER.read_text(), 'nk_census_sites[]'))]
        theirs = [int(x, 16) for x in re.findall(
            r'\{(0x[0-9a-fA-F]{8})u,', c_table(SITE_SOURCE.read_text(),
                                               'ns_nk_copy_dsisr_sites[]'))]
        self.assertEqual(len(theirs), 57)
        self.assertEqual(ours, theirs)

    def test_plugin_uses_the_shared_matcher_and_report(self):
        """Guards against the plugin growing a private physical-only key again."""
        src = PLUGIN.read_text()
        self.assertIn('#include "qemu-nk-dsi-census-match.h"', src)
        self.assertNotIn('SS_TO_QEMU_PHYS_DELTA 0x4F400000', src)
        # SRR0 match, per-insn site key and control key all go through the matcher.
        self.assertEqual(src.count('nk_census_match(g_ss_sites, N_SITES, srr0,'), 1)
        self.assertEqual(src.count('nk_census_match(g_ss_sites, N_SITES, va,'), 1)
        self.assertEqual(src.count('nk_census_match(&g_control_ss, 1, va,'), 1)
        self.assertIn('nk_census_format_report(', src)
        self.assertNotIn('site_exec_total=%', src)


if __name__ == '__main__':
    unittest.main()
