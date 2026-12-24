#!/usr/bin/env python3
"""#1954: execute the ACTUAL 68k OP_CHECKLOAD case and CheckLoad span funnel.

The case body is spliced from src/emul_op.cpp and the funnel from
src/rsrc_patches.cpp into tools/checkload-emulop-guard-test.cpp, which supplies
a fake guest RAM whose flat accessors abort past its end (the fixture's model of
the #1758 SIGSEGV).  Each scenario runs in its own process so the per-site
witness budgets start fresh.

Mutations prove the test can fail: reverting the guard, collapsing the two
witness budgets into one, and dropping the payload or p<8 refusal must each be
killed.  A mutation whose anchor is not unique is a harness failure, not a pass.
"""
from pathlib import Path
import os
import signal
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
FIXTURE = ROOT / 'tools' / 'tests/checkload-emulop-guard-test.cpp'

GUARD_LINE = 'if (ns_m18_hle_guest_buffer_xlate_on()) {\n\t\t\t\tuint8 *payload;\n\t\t\t\tif (!ns_check_load_resolve(NS_CHECKLOAD_SITE_EMULOP'

# name -> (source key, old, new)
MUTATIONS = {
    # The whole point of #1954: without the guard the 68k path reads flat.
    'revert-guard': ('case', GUARD_LINE, GUARD_LINE.replace(
        'if (ns_m18_hle_guest_buffer_xlate_on()) {', 'if (false) {', 1)),
    # Both sites spending one budget would starve the native witness.
    'shared-budget': ('case', 'ns_check_load_resolve(NS_CHECKLOAD_SITE_EMULOP',
                      'ns_check_load_resolve(NS_CHECKLOAD_SITE_NATIVE'),
    'drop-payload-refusal': ('funnel', '\tif (payload == NULL)\n\t\treturn false;\n', '\n'),
    'drop-small-p': ('funnel', '\tif (p < 3 * 4)\n\t\treturn false;\n', '\n'),
    # The pre-fix extent: the raw block size, which covers the next header.
    'declared-extent': ('funnel', '\treturn declared - 12 - correction;\n', '\treturn declared;\n'),
    # #2017: an arm-independent skip must print without a budget ...
    'budget-skipped-patch': ('funnel',
        'if (host == NULL && vm_guest_buffer_refusal_is_arm_independent(reason)) {',
        'if (host == NULL && vm_guest_buffer_refusal_is_arm_independent(reason) && print) {'),
    # ... and every answer must reach the unbudgeted REPORT.
    'drop-report-count': ('funnel',
        '\tns_hle_guest_span_count(site == NS_CHECKLOAD_SITE_EMULOP',
        '\tif (print) ns_hle_guest_span_count(site == NS_CHECKLOAD_SITE_EMULOP'),
}


def brace_block(text, start):
    """Text from `start` through the brace that closes the first `{` after it."""
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


def extract():
    emul = (ROOT / 'src/emul_op.cpp').read_text()
    rsrc = (ROOT / 'src/rsrc_patches.cpp').read_text()
    case = brace_block(emul, emul.index('case OP_CHECKLOAD: {'))
    f_start = rsrc.index('static const char *const ns_check_load_site_name')
    f_end = rsrc.index('#ifdef __BEOS__\nstatic\n#else\nextern "C"\n#endif\nvoid check_load_invoc')
    funnel = rsrc[f_start:f_end]
    sig = rsrc.index('void check_load_invoc_with_vm_attempt(uint32 type,int16 id,uint32 h,uint64_t vm_attempt)\n')
    invoc = brace_block(rsrc, sig)
    invoc_body = invoc[invoc.index('{'):]
    return {'case': case, 'funnel': funnel, 'invoc': invoc_body}


class CheckLoadEmulOpGuardTest(unittest.TestCase):
    built = {}

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='ns1954-')

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def build(self, mutation=None):
        if mutation in self.built:
            return self.built[mutation]
        parts = extract()
        if mutation:
            key, old, new = MUTATIONS[mutation]
            self.assertEqual(parts[key].count(old), 1, f'{mutation}: anchor not unique')
            parts[key] = parts[key].replace(old, new)
        source = FIXTURE.read_text()
        for marker, key in (('/* EXTRACTED_RSRC_FUNNEL */', 'funnel'),
                            ('/* EXTRACTED_CHECK_LOAD_INVOC_BODY */', 'invoc'),
                            ('/* EXTRACTED_OP_CHECKLOAD_CASE */', 'case')):
            self.assertEqual(source.count(marker), 1, marker)
            source = source.replace(marker, parts[key])
        label = mutation or 'baseline'
        directory = Path(self.tmp.name)
        cpp, binary = directory / f'{label}.cpp', directory / label
        cpp.write_text(source)
        cmd = [os.environ.get('CXX', 'c++'), '-std=c++17', '-Wall', '-Wextra', '-Werror',
               '-Wno-unused-function', '-I', str(ROOT / 'src/include'), str(cpp), '-o', str(binary)]
        compiled = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        self.assertEqual(compiled.returncode, 0, compiled.stderr)
        self.built[mutation] = binary
        return binary

    def run_case(self, scenario, mutation=None):
        run = subprocess.run([str(self.build(mutation)), scenario], capture_output=True, text=True, timeout=120)
        lines = [l for l in run.stderr.splitlines() if l.startswith('[RSRC-CHECKLOAD] ')]
        return run, lines

    def ok(self, scenario, mutation=None):
        run, lines = self.run_case(scenario, mutation)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertIn(f'[FIXTURE] OK {scenario}', run.stderr)
        return lines

    # ---- baseline behaviour ---------------------------------------------
    def test_served_prints_emulop_witness(self):
        lines = self.ok('served')
        self.assertEqual([l.split()[1] for l in lines], ['span=handle', 'span=sizeword', 'span=payload'])
        for l in lines:
            self.assertIn('verdict=SERVED', l)
            self.assertTrue(l.endswith(' site=emulop'), l)
        self.assertIn('type=ICN# addr=00001000 len=4', lines[0])

    def test_refuse_handle_above_ram(self):
        lines = self.ok('refuse-handle')
        self.assertEqual(len(lines), 1)
        self.assertIn('span=handle', lines[0])
        self.assertIn('addr=10002250', lines[0])
        self.assertIn('verdict=REFUSED reason=no-translation', lines[0])
        self.assertTrue(lines[0].endswith(' site=emulop'))

    def test_refuse_sizeword(self):
        lines = self.ok('refuse-sizeword')
        self.assertIn('span=sizeword', lines[-1])
        self.assertIn('verdict=REFUSED', lines[-1])

    def test_refuse_payload_crossing_ram_end(self):
        lines = self.ok('refuse-payload')
        self.assertIn('span=payload', lines[-1])
        self.assertIn('len=256', lines[-1])
        self.assertIn('verdict=REFUSED', lines[-1])

    def test_preserved_header_gets_logical_extent(self):
        lines = self.ok('preserved-header')
        self.assertIn('span=sizeword type=ICN# addr=00002004 len=8', lines[1])
        self.assertIn('span=payload type=ICN# addr=00002010 len=32286', lines[2])
        self.assertEqual(self.ok('bad-correction')[-1].split()[1], 'span=payload')

    def test_mutation_declared_extent_is_killed(self):
        run, lines = self.run_case('preserved-header', 'declared-extent')
        self.assertEqual(run.returncode, -signal.SIGABRT, run.stderr)
        self.assertIn('EXPECT FAILED', run.stderr)
        self.assertTrue(any('len=32304' in l for l in lines), lines)

    def test_translated_handle_is_served(self):
        lines = self.ok('translated')
        self.assertIn('reason=translated', lines[0])

    def test_small_and_null_master_pointer_and_handle(self):
        self.assertEqual(len(self.ok('small-p')), 1)
        self.assertEqual(len(self.ok('null-p')), 1)
        self.assertEqual(self.ok('null-handle'), [])

    def test_gate_off_keeps_flat_path(self):
        self.assertEqual(self.ok('gate-off'), [])

    def test_gate_off_above_ram_is_the_crash_the_guard_prevents(self):
        run, _ = self.run_case('gate-off-above-ram')
        self.assertEqual(run.returncode, -signal.SIGABRT, run.stderr)
        self.assertIn('FLAT ACCESS OFF RAM ReadMacInt32 addr=10002250', run.stderr)

    def test_budgets_are_per_site_and_bounded(self):
        lines = self.ok('budget')
        emulop = [l for l in lines if l.endswith(' site=emulop')]
        native = [l for l in lines if l.endswith(' site=native')]
        # 8 opening spans whatever they decided, then the refusal reserve of 8.
        self.assertEqual(len(emulop), 16, '\n'.join(emulop))
        self.assertEqual(sum('verdict=REFUSED' in l for l in emulop), 8)
        # The native site was untouched by the 68k path's 32 calls.
        self.assertEqual(len(native), 8, '\n'.join(native))
        self.assertTrue(all('verdict=SERVED' in l for l in native))

    def test_arm_independent_skip_prints_unbudgeted(self):
        """#2017: a wrap refusal skips the patch; every such skip is a receipt."""
        lines = self.ok('skip-wrap')
        skipped = [l for l in lines if l.startswith('[RSRC-CHECKLOAD] SKIPPED-PATCH ')]
        self.assertEqual(len(skipped), 20, '\n'.join(lines))
        for l in skipped:
            self.assertIn('span=handle', l)
            self.assertIn('reason=wrap', l)
            self.assertIn('site=emulop', l)
        # a paged-MMU refusal (no-translation) stays on the budgeted line only
        self.assertFalse(any('SKIPPED-PATCH' in l for l in self.ok('refuse-handle')))

    # ---- mutations must be killed ---------------------------------------
    def test_mutation_revert_guard_is_killed(self):
        run, _ = self.run_case('refuse-handle', 'revert-guard')
        self.assertEqual(run.returncode, -signal.SIGABRT, run.stderr)
        self.assertIn('FLAT ACCESS OFF RAM', run.stderr)

    def test_mutation_shared_budget_is_killed(self):
        run, lines = self.run_case('served', 'shared-budget')
        # Killed either way: since #2017 the scenario's own per-site REPORT count
        # EXPECT aborts, and the witness lines name the wrong site.
        self.assertEqual(run.returncode, -signal.SIGABRT, run.stderr)
        self.assertFalse(any(l.endswith(' site=emulop') for l in lines), 'mutation survived')
        # and the property the per-site test pins does not hold
        run, lines = self.run_case('budget', 'shared-budget')
        self.assertNotEqual(len([l for l in lines if l.endswith(' site=native')]), 8)

    def test_mutation_drop_payload_refusal_is_killed(self):
        run, _ = self.run_case('refuse-payload', 'drop-payload-refusal')
        self.assertEqual(run.returncode, -signal.SIGABRT, run.stderr)
        self.assertIn('NULL payload', run.stderr)

    def test_mutation_budget_skipped_patch_is_killed(self):
        run, lines = self.run_case('skip-wrap', 'budget-skipped-patch')
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertLess(len([l for l in lines if 'SKIPPED-PATCH' in l]), 20, 'mutation survived')

    def test_mutation_drop_report_count_is_killed(self):
        run, _ = self.run_case('budget', 'drop-report-count')
        self.assertEqual(run.returncode, -signal.SIGABRT, run.stderr)
        self.assertIn('EXPECT FAILED', run.stderr)

    def test_mutation_drop_small_p_is_killed(self):
        run, lines = self.run_case('small-p', 'drop-small-p')
        self.assertEqual(run.returncode, -signal.SIGABRT, run.stderr)
        self.assertIn('EXPECT FAILED', run.stderr)


if __name__ == '__main__':
    unittest.main()
