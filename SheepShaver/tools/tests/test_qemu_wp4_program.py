#!/usr/bin/env python3
"""Offline WP4 producer/checker controls. Synthetic results are never live proof."""
import copy
import importlib.util
import hashlib
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('wp4_oracle', HERE / 'qemu_oracle/qemu-wp4-program.py')
oracle = importlib.util.module_from_spec(spec)
spec.loader.exec_module(oracle)
IDENTITY = dict(nonce='123456789abcdef0', run='11112222333344445555666677778888',
                build='1864f5504007e2ba')
FIXTURES = HERE / 'test-data/wp4-program-oracle'


def receipt(mode):
    words = oracle.WORDS.copy()
    words[3] = oracle.CAUSE[mode]
    return ('WP4BEFOREv1 nonce={nonce} mode=' + mode + ' build={build} '
            'descriptor=00400000 toc=00500000 entry=00100000 pc=0010000c word=' + words[3] +
            ' hi=12345678 lo=9abcdef0 words=' + ','.join(words) + '\r').format(**IDENTITY)


def analyze(log, mode='illegal', **changes):
    args = {**IDENTITY, 'mode': mode, **changes}
    return oracle.check(log, receipt(mode), **args)


def rows(log):
    return [json.loads(line[len(oracle.PREFIX):]) for line in log.splitlines() if line.startswith(oracle.PREFIX)]


def encoded(items):
    return ''.join(oracle.PREFIX + json.dumps(item) + '\n' for item in items)


class Checker(unittest.TestCase):
    def test_all_modes_have_positive_execution_boundaries(self):
        for mode in oracle.CAUSE:
            with self.subTest(mode=mode):
                result = analyze((FIXTURES / ('synthetic-' + mode + '.jsonl')).read_text(), mode)
                self.assertEqual(result['status'], 'observed')
                self.assertEqual(result['handler_continued'], mode != 'benign')
                self.assertTrue(result['stub_returned'])
                self.assertEqual(result['guest_health'], 'unmeasured')
                self.assertEqual(result['cross_emulator_match'], 'unmeasured')

    def test_event_removal_duplicate_reorder_and_summary_overclaim(self):
        original = rows((FIXTURES / 'synthetic-illegal.jsonl').read_text())
        for index in range(len(original)):
            for mutation in ('delete', 'duplicate', 'reorder'):
                data = copy.deepcopy(original)
                if mutation == 'delete':
                    del data[index]
                elif mutation == 'duplicate':
                    data.insert(index, data[index])
                else:
                    other = (index + 1) % len(data)
                    data[index], data[other] = data[other], data[index]
                with self.subTest(index=index, mutation=mutation), self.assertRaises(oracle.Refused):
                    analyze(encoded(data))
        # Even a consistently renumbered gap cannot masquerade as another producer.
        for index in range(1, len(original) - 1):
            data = copy.deepcopy(original)
            del data[index]
            for seq, row in enumerate(data, 1):
                row['seq'] = seq
            data[-1]['records'] = len(data)
            with self.subTest(gap=index), self.assertRaises(oracle.Refused):
                analyze(encoded(data))

    def test_all_bound_fields_reject_mutation(self):
        original = rows((FIXTURES / 'synthetic-illegal.jsonl').read_text())
        # Every emitted numeric/hex/identity boundary except diagnostic counters,
        # raw unpinned instruction words and reported (unconstrained) response MSR.
        excluded = {'code_rejects', 'active_tbs', 'word'}
        mutations = 0
        for index, row in enumerate(original):
            for key, value in row.items():
                if key in excluded or (key == 'msr' and row['kind'] in ('stub-resumed', 'stub-return')):
                    continue
                data = copy.deepcopy(original)
                data[index][key] = value + 1 if type(value) is int else 'corrupted'
                with self.subTest(kind=row['kind'], key=key), self.assertRaises(oracle.Refused):
                    analyze(encoded(data))
                mutations += 1
        self.assertGreater(mutations, 100)

    def test_receipt_and_after_binding(self):
        log = (FIXTURES / 'synthetic-illegal.jsonl').read_text()
        before = receipt('illegal')
        for bad in (before.replace('\r', '\n'), before[:-1], before + '\r',
                    before.replace('0010000c', '00100008'),
                    before.replace('9abcdef0', '9ABCDEF0'),
                    before.replace('word=00000000', 'word=60000000')):
            with self.subTest(before=bad), self.assertRaises(oracle.Refused):
                oracle.check(log, bad, mode='illegal', **IDENTITY)
        after = ('WP4AFTERv1 nonce={nonce} mode=illegal build={build} returned=00006a17\r').format(**IDENTITY)
        self.assertTrue(analyze(log, after=after)['after_bound'])
        with self.assertRaises(oracle.Refused):
            analyze(log, after=after.replace('00006a17', '00000000'))
        for key, value in [('nonce', '0000000000000000'), ('nonce', '123456789abcdef1'),
                           ('run', 'f' * 32), ('build', 'f' * 16)]:
            with self.subTest(key=key), self.assertRaises(oracle.Refused):
                analyze(log, **{key: value})

    def test_duplicate_keys_malformed_rows_and_overflow(self):
        log = (FIXTURES / 'synthetic-illegal.jsonl').read_text()
        for bad in (log.replace('"schema":2', '"schema":2,"schema":2', 1),
                    'noise [WP4-PROGRAM-ORACLE] {}\n' + log,
                    log + oracle.PREFIX + '{', 'x' * (1024 * 1024 + 1), ''):
            with self.assertRaises(oracle.Refused):
                analyze(bad)

    def test_continued_handler_does_not_imply_return_or_guest_health(self):
        data = rows((FIXTURES / 'synthetic-illegal.jsonl').read_text())
        data = data[:9] + [data[-1]]
        data[-1].update(seq=10, records=10, status='unmeasured', reason='incomplete-sequence')
        result = analyze(encoded(data))
        self.assertEqual(result['status'], 'unmeasured')
        self.assertTrue(result['handler_continued'])
        self.assertFalse(result['stub_returned'])

    def test_schema2_requires_metadata_and_available_separate_raw_nip(self):
        original = rows((FIXTURES / 'synthetic-illegal.jsonl').read_text())
        for mutate in ('legacy-schema', 'legacy-pc', 'wrong-site', 'missing-raw',
                       'wrong-producer', 'memory-raw', 'discontinuity-raw'):
            data = copy.deepcopy(original)
            if mutate == 'legacy-schema':
                for row in data: row['schema'] = 1
            elif mutate == 'legacy-pc': data[1]['pc'] = data[1]['callback_pc']
            elif mutate == 'wrong-site': data[2]['callback_pc'] = data[1]['callback_pc']
            elif mutate == 'missing-raw': del data[1]['raw_nip']
            elif mutate == 'wrong-producer': data[1]['callback'] = 'tb-exec-pre'
            elif mutate == 'memory-raw': data[6]['raw_nip'] = '00000700'
            else: data[4]['raw_nip'] = '0010000c'
            with self.subTest(mutation=mutate), self.assertRaises(oracle.Refused):
                analyze(encoded(data))
        # An available raw sample is retained, never normalized or interpreted
        # as the executing metadata site, even at handler/caller TB boundaries.
        for row in original:
            if 'raw_nip' in row: row['raw_nip'] = '00123456'
        self.assertEqual(analyze(encoded(original))['status'], 'observed')


class ActualSourceApiControls(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='wp4-program-offline-')
        cls.addClassCleanup(cls.temp.cleanup)
        cls.out = pathlib.Path(cls.temp.name)
        cls.inc = next((pathlib.Path(p) for p in
                        [os.environ.get('QEMU_PLUGIN_INCLUDE', ''), '/opt/homebrew/include',
                         '/usr/local/include', '/usr/include'] if p and
                        (pathlib.Path(p) / 'qemu-plugin.h').is_file()), None)
        cls.cc = shutil.which(os.environ.get('CC', 'cc'))
        pkg = shutil.which('pkg-config')
        if not (cls.inc and cls.cc and pkg):
            raise unittest.SkipTest('UNMEASURED: actual qemu-plugin.h, cc, or pkg-config unavailable')
        flags = subprocess.run([pkg, '--cflags', '--libs', 'glib-2.0'], capture_output=True, text=True, timeout=120)
        if flags.returncode:
            raise unittest.SkipTest('UNMEASURED: glib-2.0 pkg-config unavailable')
        cls.flags = shlex.split(flags.stdout)
        cls.common = [cls.cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I', str(cls.inc), '-I', str(HERE), '-I', str(HERE / 'qemu_oracle')]
        cls.harness = cls.compile_harness('baseline')

    @classmethod
    def compile_harness(cls, name, source=None):
        output = cls.out / name
        cmd = cls.common.copy()
        if source is not None:
            path = cls.out / (name + '.c')
            path.write_text(source)
            cmd += ['-DWP4_PLUGIN_SOURCE="' + str(path) + '"']
        cmd += [str(HERE / 'qemu_oracle/qemu-wp4-program-harness.c'), '-o', str(output), *cls.flags]
        result = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        if result.returncode:
            raise AssertionError('actual-header harness compile failed: ' + result.stderr)
        return output

    @staticmethod
    def run_harness(binary, scenario='good', mode='illegal'):
        result = subprocess.run([str(binary), scenario, mode], capture_output=True, text=True, timeout=30)
        if result.returncode:
            raise AssertionError('host harness failed: ' + result.stderr)
        return result.stdout

    @staticmethod
    def diagnostics(log):
        prefix='[WP4-PROGRAM-VECTOR-DIAG] '
        return [json.loads(line[len(prefix):]) for line in log.splitlines() if line.startswith(prefix)]

    def assert_vector_diagnostic(self,log):
        d=self.diagnostics(log);self.assertTrue(d)
        self.assertEqual([r['seq'] for r in d],list(range(1,len(d)+1)))
        self.assertTrue(all(r['parent_status']=='refused' and r['qualification']=='none' for r in d))
        self.assertEqual(d[0]['event'],'refusal-bank');self.assertFalse(d[0]['system_table_match'])
        self.assertEqual(d[0]['bank']['r0'],'01234567')  # legitimate NULL handle
        self.assertEqual(d[-1]['reason'],'first-outside-tb');self.assertEqual(d[-1]['status'],'incomplete')
        ins=[r for r in d if r['event']=='instruction-pre']
        self.assertEqual([r['callback_pc'] for r in ins],['00000700','00000708','0000070c','00000710','00000714','00000718','0000071c','00000720'])
        memory=[r for r in d if r['event']=='memory'];self.assertEqual(len(memory),1)
        self.assertEqual(memory[0]['callback_pc'],'00000718');self.assertEqual(memory[0]['word'],'8021001c')
        self.assertEqual(memory[0]['latched_r1'],'00200000');self.assertEqual(memory[0]['latched_sprg3'],'00200000')
        self.assertEqual(memory[0]['value_u32'],0xf1dc58)
        self.assertEqual(memory[0]['ea'],'000000000020001c');self.assertEqual(memory[0]['pa'],memory[0]['ea'])
        self.assertTrue(memory[0]['hardware_available']);self.assertFalse(memory[0]['io']);self.assertFalse(memory[0]['store'])
        outside=[r for r in d if r['event']=='first-outside-tb'];self.assertEqual(len(outside),1)
        self.assertEqual(outside[0]['callback_pc'],'00f1dc58')
        self.assertEqual(rows(log)[-1]['status'],'refused');self.assertEqual(rows(log)[-1]['reason'],'vector-table-regime')
        with self.assertRaises(oracle.Refused):analyze(log)
        return d

    def test_rejected_vector_diagnostic_keeps_original_parent_refusal(self):
        for scenario in ['diag-good','diag-before-parent','diag-stale-nip','diag-shadow-alias']:
            with self.subTest(scenario=scenario):self.assert_vector_diagnostic(self.run_harness(self.harness,scenario))

    def test_rejected_vector_diagnostic_caps_and_missing_custody(self):
        cases={'diag-instruction-cap':'instruction-cap','diag-memory-cap':'memory-cap',
               'diag-row-cap':'output-cap','diag-byte-cap':'output-cap',
               'diag-missing-pre':'memory-pre-token','diag-reordered-memory':'memory-pre-token',
               'diag-extra-vcpu':'extra-vcpu','diag-extra-init':'extra-vcpu','diag-intervening':'intervening-discontinuity',
               'diag-missing-feature':'diagnostic-register-state','diag-ambiguous-feature':'diagnostic-register-state',
               'diag-short':'diagnostic-register-state','diag-read-fail':'diagnostic-register-state',
               'diag-no-hardware':'memory-shape','diag-io':'memory-shape','diag-wide':'memory-shape',
               'diag-store':'memory-shape','diag-value-type':'memory-shape','diag-parent-end':'process-end'}
        for scenario,reason in cases.items():
            with self.subTest(scenario=scenario):
                log=self.run_harness(self.harness,scenario);d=self.diagnostics(log)
                self.assertEqual(d[-1]['reason'],reason);self.assertLessEqual(d[-1]['instructions'],32);self.assertLessEqual(d[-1]['memory_callbacks'],64)
                self.assertLessEqual(len(d),256)
                self.assertLessEqual(sum(len(x.encode())+1 for x in log.splitlines() if x.startswith('[WP4-PROGRAM-VECTOR-DIAG] ')),128*1024)
                self.assertEqual(rows(log)[-1]['reason'],'vector-table-regime');self.assertEqual(rows(log)[-1]['register_failures'],0)
                if scenario=='diag-value-type':self.assertIsNone(next(r for r in d if r['event']=='memory')['value_u32'])
                if scenario in ['diag-short','diag-read-fail','diag-missing-feature','diag-ambiguous-feature']:
                    self.assertFalse(any(r['event']=='instruction-pre' for r in d))

    def test_diagnostic_actual_callback_omission_and_operand_mutants(self):
        source=(HERE/'qemu_oracle/qemu-wp4-program-plugin.c').read_text();inc=(HERE/'qemu_oracle/qemu-wp4-program-vector-diag.inc').read_text()
        mutants={
            'no-pre-latch':('vector_diag_token_valid=1;','vector_diag_token_valid=0;'),
            'loaded-value-as-pre-base':('vector_diag_token_bank[R_R1],vector_diag_token_bank[R_SPRG3]', '(uint32_t)value.data.u32,vector_diag_token_bank[R_SPRG3]'),
            'fabricated-memory-value':('scalar,sizeof scalar,"%u",value.data.u32','scalar,sizeof scalar,"%u",0xaaaaaaaau'),
            'missing-outside-close':('vector_diag_close(complete?"incomplete":"refused",complete?"first-outside-tb":"diagnostic-register-state");','(void)complete;'),
        }
        for name,(old,new) in mutants.items():
            with self.subTest(mutant=name):
                self.assertIn(old,inc);path=self.out/(name+'.inc');path.write_text(inc.replace(old,new))
                variant=source.replace('#include "qemu-wp4-program-vector-diag.inc"','#include "'+str(path)+'"')
                binary=self.compile_harness(name,variant);log=self.run_harness(binary,'diag-good')
                with self.assertRaises(AssertionError):self.assert_vector_diagnostic(log)
                self.assertEqual(rows(log)[-1]['reason'],'vector-table-regime')

    def test_diagnostic_forbids_debug_read_substitutes_and_mem_register_reads(self):
        source=(HERE/'qemu_oracle/qemu-wp4-program-plugin.c').read_text();inc=(HERE/'qemu_oracle/qemu-wp4-program-vector-diag.inc').read_text()
        needle='    qemu_plugin_mem_value value=qemu_plugin_mem_get_value(info);'
        controls={
            'illegal-memory-register-read':('qemu_plugin_read_register(vector_diag_handle[R_R1],vector_diag_bytes);',10),
            'illegal-debug-read':('GByteArray *borrowed=g_byte_array_new();qemu_plugin_read_memory_vaddr(ea,borrowed,4);g_byte_array_unref(borrowed);',9),
        }
        for name,(insertion,code) in controls.items():
            with self.subTest(mutant=name):
                path=self.out/(name+'.inc');path.write_text(inc.replace(needle,'    '+insertion+'\n'+needle))
                variant=source.replace('#include "qemu-wp4-program-vector-diag.inc"','#include "'+str(path)+'"')
                binary=self.compile_harness(name,variant)
                result=subprocess.run([str(binary),'diag-good','illegal'],capture_output=True,text=True, timeout=30)
                self.assertEqual(result.returncode,code,'actual forbidden API call must be detected')

    def test_real_header_plugin_build(self):
        output = self.out / 'plugin.so'
        cmd = self.common + ['-fPIC', '-shared', str(HERE / 'qemu_oracle/qemu-wp4-program-plugin.c'),
                             '-o', str(output), *self.flags]
        if sys.platform == 'darwin':
            cmd += ['-Wl,-undefined,dynamic_lookup']
        result = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(output.is_file())

    def test_source_driver_produces_pinned_synthetic_fixtures(self):
        for mode in oracle.CAUSE:
            with self.subTest(mode=mode):
                actual = self.run_harness(self.harness, mode=mode)
                self.assertEqual(actual, (FIXTURES / ('synthetic-' + mode + '.jsonl')).read_text())
                self.assertEqual(analyze(actual, mode)['status'], 'observed')

    def test_whole_tb_prefix_and_cause_metadata(self):
        for mode in oracle.CAUSE:
            with self.subTest(mode=mode):
                self.assertEqual(analyze(self.run_harness(self.harness, 'whole-tb', mode), mode)
                                 ['status'], 'observed')

    def test_admission_refuses_before_observer(self):
        for scenario in ('smp2', 'bad-api', 'zero-nonce', 'duplicate-option'):
            with self.subTest(scenario=scenario):
                self.assertEqual(self.run_harness(self.harness, scenario), 'INSTALL-REFUSED\n')

    def test_missing_custody_never_becomes_observed(self):
        scenarios = ('missing-register', 'missing-list', 'read-fail', 'memory-unavailable',
                     'changed-source', 'wrong-nonce', 'pr0', 'cause-metadata', 'detour',
                     'no-discon', 'wrong-discon', 'vector-pr', 'wrong-srr0', 'wrong-cause',
                     'wrong-table', 'missing-hwaddr', 'io', 'wide', 'wrong-pa', 'value-type',
                     'handler-band', 'wrong-handler', 'missing-load', 'no-progress',
                     'unexpected-discon', 'return-sp', 'return-value', 'cap', 'overflow',
                     'extra-vcpu', 'duplicate-stimulus', 'missing-prefix-callback',
                     'whole-stale-cause', 'duplicate-load', 'pc-read-fail', 'pc-bad-width',
                     'wrong-instruction-metadata', 'stale-tb-metadata', 'wrong-vector-metadata',
                     'wrong-memory-metadata', 'wrong-caller-metadata', 'wrong-high-copy',
                     'transient-high-copy', 'wrong-low-copy', 'changed-prefix-msr')
        for scenario in scenarios:
            with self.subTest(scenario=scenario):
                log = self.run_harness(self.harness, scenario)
                summary = rows(log)[-1]
                self.assertNotEqual(summary['status'], 'observed')
                self.assertLessEqual(summary['records'], 128)
                try:
                    result = analyze(log)
                except oracle.Refused:
                    pass
                else:
                    self.assertEqual(result['status'], 'unmeasured')

    def test_handler_only_reports_response_unmeasured(self):
        result = analyze(self.run_harness(self.harness, 'handler-only'))
        self.assertTrue(result['handler_continued'])
        self.assertFalse(result['stub_returned'])
        self.assertEqual(result['status'], 'unmeasured')

    def test_mutating_actual_registration_breaks_acceptance(self):
        source = (HERE / 'qemu_oracle/qemu-wp4-program-plugin.c').read_text()
        mutations = {
            'no-prefix-registration': ('qemu_plugin_register_vcpu_insn_exec_cb(insn, insn_cb,',
                                       'qemu_plugin_register_vcpu_insn_exec_cb(insn, tb_cb,'),
            'no-continuation-registration': ('qemu_plugin_register_vcpu_tb_exec_cond_cb(tb, tb_cb,',
                                            'qemu_plugin_register_vcpu_tb_exec_cond_cb(tb, ((void)tb_cb, insn_cb),'),
        }
        for name, (old, new) in mutations.items():
            self.assertEqual(source.count(old), 1)
            binary = self.compile_harness(name, source.replace(old, new))
            log = self.run_harness(binary)
            self.assertNotEqual(rows(log)[-1]['status'], 'observed')
            try:
                result = analyze(log)
            except oracle.Refused:
                pass
            else:
                self.assertEqual(result["status"], "unmeasured")

    def test_guard_removal_changes_actual_producer_custody(self):
        source = (HERE / 'qemu_oracle/qemu-wp4-program-plugin.c').read_text()
        old = 'value.type != QEMU_PLUGIN_MEM_VALUE_U32 || pa != vector_slot ||'
        self.assertEqual(source.count(old), 1)
        binary = self.compile_harness('remove-value-type-guard', source.replace(old, 'pa != vector_slot ||'))
        mutated = self.run_harness(binary, 'value-type')
        # This witness is not exported in successful records. The mutation must
        # change the producer outcome, showing the runtime guard carries custody.
        self.assertEqual(rows(mutated)[-1]['status'], 'observed')
        self.assertNotEqual(rows(self.run_harness(self.harness, 'value-type'))[-1]['status'], 'observed')

    def test_branch_held_and_precise_synthetic_nip_models(self):
        for mode in oracle.CAUSE:
            for scenario in ('good', 'whole-tb', 'entry-stale-nip', 'precise-nip'):
                with self.subTest(mode=mode, scenario=scenario):
                    log = self.run_harness(self.harness, scenario, mode)
                    self.assertEqual(analyze(log, mode)['status'], 'observed')
                    events = [r for r in rows(log) if 'raw_nip' in r]
                    mismatches = [r for r in events if r['raw_nip'] != r['callback_pc']]
                    self.assertEqual(bool(mismatches), scenario != 'precise-nip')
                    if scenario != 'precise-nip':
                        for event in events:
                            kind = event['kind']
                            if kind in ('physical-vector-pre', 'handler-entry-pre', 'handler-continued-tb'):
                                expected_raw = '00000700'
                            elif kind == 'stub-return': expected_raw = '00300000'
                            elif kind in ('stub-resumed', 'stub-result-pre-blr') and mode != 'benign':
                                expected_raw = '00100010'
                            else: expected_raw = '00400000' if scenario == 'entry-stale-nip' else '00100000'
                            self.assertEqual(event['raw_nip'], expected_raw, kind)


    def test_actual_asset_free_prefix_raw_trace_replays_helper_only(self):
        path = FIXTURES / 'actual-qemu11-f-prefix.jsonl'
        provenance = json.loads((FIXTURES / 'actual-qemu11-f-prefix-provenance.json').read_text())
        self.assertEqual(hashlib.sha256(path.read_bytes()).hexdigest(), provenance['sha256'])
        raw_rows = [json.loads(line) for line in path.read_text().splitlines()]
        self.assertEqual([r['kind'] for r in raw_rows],
                         ['installed', 'armed', 'first-park', 'prefix-reads', 'summary'])
        observed = raw_rows[3]['samples']
        self.assertEqual([(r['site_pc'], r['raw_nip']) for r in observed],
                         [('fff00180', 'fff00180'), ('fff00184', 'fff00180'),
                          ('fff00188', 'fff00180')])
        payload = ''.join(r['site_pc'] + ' ' + r['raw_nip'] + '\n' for r in observed)
        command = [str(self.harness), 'replay-boundary', 'benign']
        replay = subprocess.run(command, input=payload, capture_output=True, text=True, timeout=120)
        self.assertEqual(replay.returncode, 0, replay.stderr)
        self.assertEqual([line for line in replay.stdout.splitlines() if line.startswith('GUARD-REPLAY')],
                         ['GUARD-REPLAY site=' + r['site_pc'] + ' raw_nip=' + r['raw_nip']
                          for r in observed])
        for bad in (payload.replace('fff00184 ', 'fff00180 ', 1), payload.rsplit('\n', 2)[0]):
            self.assertNotEqual(subprocess.run(command, input=bad, capture_output=True,
                                               text=True, timeout=120).returncode, 0)
        source = (HERE / 'qemu_oracle/qemu-wp4-program-plugin.c').read_text()
        old = 'if (!read_reg(R_PC, raw_nip)) { refuse("register-unavailable"); return 0; }'
        mutants = {
            'restore-raw-pc-equality': old + '\n    if (*raw_nip != pc) { refuse("old-pc-assumption"); return 0; }',
            'normalize-raw-nip': old + '\n    *raw_nip = pc;',
        }
        for name, replacement in mutants.items():
            self.assertEqual(source.count(old), 1)
            binary = self.compile_harness(name, source.replace(old, replacement))
            result = subprocess.run([str(binary), 'replay-boundary', 'benign'],
                                    input=payload, capture_output=True, text=True, timeout=30)
            self.assertNotEqual(result.returncode, 0, name)
        old = 'if (!read_reg(R_PC, &raw_nip)) {'
        self.assertEqual(source.count(old), 1)
        binary = self.compile_harness('restore-tb-raw-pc-equality',
                                     source.replace(old, 'if (!read_reg(R_PC, &raw_nip) || raw_nip != pc) {'))
        self.assertNotEqual(rows(self.run_harness(binary))[-1]['status'], 'observed')

    def test_copy_cause_pr_and_metadata_guard_mutants_are_decisive(self):
        source = (HERE / 'qemu_oracle/qemu-wp4-program-plugin.c').read_text()
        mutants = [
            ('copy', 'if (!read_reg(R_R5, &hi) || hi != nonce_high)',
             'if (!read_reg(R_R5, &hi))', 'transient-high-copy', 'illegal'),
            ('cause', '(srr1 & WP4_CAUSE_MASK) != expected_cause() ||\n            '
             'srr1 != ((prefix_msr & 0x0200ffffu) | expected_cause()) ||',
             '', 'wrong-cause', 'illegal'),
            ('pr', 'if (!(msr & WP4_PR))', 'if (0)', 'pr0', 'benign'),
            ('handler-site', 'if (pc != handler_pc)', 'if (0)', 'wrong-handler', 'illegal'),
        ]
        for name, old, replacement, scenario, mode in mutants:
            self.assertEqual(source.count(old), 1)
            binary = self.compile_harness(name, source.replace(old, replacement))
            self.assertNotEqual(rows(self.run_harness(self.harness, scenario, mode))[-1]['status'], 'observed')
            mutated = self.run_harness(binary, scenario, mode)
            self.assertEqual(rows(mutated)[-1]['status'], 'observed', name)
            # Checker independently refuses these bad source/callback states.
            # A transient +4 bad copy was corrected by +8, so its own emitted
            # high-copy row is the indispensable consumer witness.
            with self.assertRaises(oracle.Refused): analyze(mutated, mode)


if __name__ == '__main__':
    unittest.main()
