#!/usr/bin/env python3
"""test_vmon_census.py -- offline gate for ss-vmon-census.py (the VM-on [READY] denominator).

WHAT A GREEN RESULT CERTIFIES: on synthetic run directories, that admission is decided by
pre-launch records (profile, env against section 1.3, cap, lease, identity) and never by
the outcome; that every exclusion is itemised; that an outcome is read from in-band
witnesses ([SYSV], [READY], the FINAL $AF0 value, SIGSEGV, the exit record); that a
transient $AF0 blip does not turn a cap-surviving run into a failure; that a directory
whose records name two different runs is refused as FATAL-HARNESS; and that an empty
denominator prints REFUSED instead of a rate.

WHAT IT DOES NOT CERTIFY: that any real run directory is classified correctly (that is
the census output, reviewed against the evidence), or anything about the guest.
"""

import importlib.util
import io
import os
import shutil
import subprocess
import tempfile
import unittest

_HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
_SPEC = importlib.util.spec_from_file_location("ss_vmon_census", os.path.join(_HERE, "diagnostics/ss-vmon-census.py"))
vc = importlib.util.module_from_spec(_SPEC)
_SPEC.loader.exec_module(vc)

RECIPE_ENV = [
    'NS_M18_INTERP_EMULOP_DEPTH1=1', 'NS_TERM_DUMP=1', 'NS_VM_SELECTOR_CENSUS=1', 'NS_UI_AUTH=1',
    'NS_M18_ARENA_PAST_RAM_FAULT=1', 'NS_M18_EDP_REDIRECT=1', 'NS_M18_EDP_REDIRECT_ALLOW_IPL_MIRROR=1',
    'NS_M18_DATA_TXN_HOST_APERTURE=1', 'NS_FATAL_EXIT_DUMPS=1', 'NS_M18_ARENA_PAST_RAM_FAULT_FLOOR=bank0',
    'NS_MEMRETRY_TOKEN_ROUTE=1', 'NS_M18_APR_EXT_BOUND=logical', 'NS_M18_COMPOSITE_APERTURE_WRITES=1',
    'NS_M18_HLE_GUEST_BUFFER_XLATE=1',
]

RECIPE_MD = """# recipe

### 1.3 The boot

```bash
SheepShaver/e2e/.venv/bin/python SheepShaver/tools/ss-visual-capture.py \\
  --timeout 900 \\
""" + ''.join(f'  --env {e} \\\n' for e in RECIPE_ENV) + """  --env NS_EXIT_RAMDUMP=$D/S-ram-at-exit.bin
```

### 1.4 next
"""

RECEIPTS = """[FATAL-EXIT-DUMPS] ARMED (#1620 T8): a [GUEST-DATA-MMU] FATAL runs vm_selector_census_summary before abort()
[MEMRETRY-TOKEN] ARMED (#1621 Option 1): token=...
[UI-AUTH] ARMED first-eligible-DR-callback phases=shadow-active-not-UI
[ARENA-PAST-RAM-FAULT] EXT-BOUND logical: extension ends at VMGlobals+0x17c source=env
"""

SYSV = "[SYSV] osVersion=0x0922 (9.2.2)\n"
READY = "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=26059 (434.3s)\n"
PHASE = ("[PHASE] POST STREAM first{ms=6389 call=1 work=4129058} last{ms=545748 call=443277 "
         "work=2414083429} fe06_calls=443277 fe0a_calls=66849 window_end_ms=898931 quiet_at_end_ms=353183\n")


def af0_block(states, last):
    out = ''
    for i, v in enumerate(states):
        out += (f'[UI-AUTH] RECORD phase=1 kind=STATE index={i} ns={1000 + i} witness=1\n'
                f'[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 status=1 domain=1 hex={v}\n')
    out += ('[UI-AUTH] RECORD phase=1 kind=LAST_SAMPLED_STATE index=0 ns=9999 witness=1\n'
            f'[UI-AUTH] BYTES field=candidate_AF0 address=00000af0 length=2 status=1 domain=1 hex={last}\n')
    return out


class RunDir:
    """Builds one synthetic ss-visual-capture style run directory."""

    def __init__(self, root, name, stamp='20260923-184700.76361', timeout=900, extra_env=(),
                 drop_env=(), exclusive=True, log='', exit_line='EXIT=0 TIMED_OUT=1',
                 launcher_rundir=None, dump=None, load='INVADED', lock=True,
                 image='/var/folders/x/T/sheep-ata-abc/photoshop701-clean-benchmark-v2.dsk',
                 src_dirty='no', profile=vc.PROFILE, prefs_md5=vc.PREFS_MD5):
        self.path = os.path.join(root, name)
        os.makedirs(self.path)
        slot = f'/tmp/ss-slots/slot0/runs/{stamp}'
        env = dict(vc.PROFILE_ENV)
        for e in RECIPE_ENV:
            k, v = e.split('=', 1)
            env[k] = v
        env['NS_EXIT_RAMDUMP'] = os.path.join(root, name + '-ram-at-exit.bin')
        env.update({'HOME': slot, 'NS_JIT_DIAG_LOG': slot + '/jit_diag.log',
                    'NS_WINDOW_TITLE': 'slot 0 · vmon-x',
                    'NS_M18_ASSET': '/Users/Shared/macemu/newworld-roms/2001-12-19 - Mac OS ROM 9.0.1.rom.src/MacOS.elf',
                    'NS_M18_ATA_IMAGE': image, 'NS_M18_DISK_ISO': image})
        for k in drop_env:
            env.pop(k, None)
        for e in extra_env:
            k, v = e.split('=', 1)
            env[k] = v
        launch = [f'dry_run=0', f'profile={profile}', f'label=vmon-{name}', f'timeout={timeout}',
                  f'prefs={slot}/prefs',
                  'ata_identity=managed:asset=disk-ata-921-photoshop:path=/Users/Shared/macemu/photoshop701-clean-benchmark-v2.dsk',
                  'git_head=0e85f29c1aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa',
                  'env=' + ' '.join(f'{k}={v}' for k, v in env.items()),
                  'binary_md5=dd581214ab95ffffffffffffffffffff', f'rom_md5={vc.ROM_MD5}',
                  f'prefs_md5={prefs_md5}', f'src_tree_dirty={src_dirty}']
        if exclusive:
            launch.append('host_exclusive=acquired')
        self._w('launch', '\n'.join(launch) + '\n')
        self._w('boot.log', log)
        if exit_line is not None:
            self._w('launcher.out', f'SLOT=0 RUNDIR={launcher_rundir or slot} {exit_line} LOG={slot}/boot.log\n')
        if dump is not None:
            af0, c74 = dump
            buf = bytearray(0x1000)
            buf[0xAF0:0xAF2] = bytes.fromhex(af0)
            buf[0xC74:0xC76] = bytes.fromhex(c74)
            with open(env['NS_EXIT_RAMDUMP'], 'wb') as f:
                f.write(bytes(buf))
        if load:
            with open(os.path.join(root, name + '-loadgate-during.txt'), 'w') as f:
                f.write(f'[LOADGATE] verdict={load} phase=during metric=load5 threshold=4 samples=30 '
                        f'min=2.89 mean=4.43 max=6.95 last=4.95 accept_high=0\n')
        if lock:
            with open(os.path.join(root, name + '-lock.txt'), 'w') as f:
                f.write('pid=1\nstarted=2026-09-23T21:43:30+02:00\npurpose=test\n')

    def _w(self, n, text):
        with open(os.path.join(self.path, n), 'w') as f:
            f.write(text)


GOOD_LOG = RECEIPTS + SYSV + READY + af0_block(['0000', 'ffff', '0000'], '0000') + PHASE


class Base(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.mkdtemp(prefix='vmon-census-')
        self.recipe = os.path.join(self.root, 'RECIPE.md')
        with open(self.recipe, 'w') as f:
            f.write(RECIPE_MD)
        self.renv = vc.recipe_env(self.recipe)
        self.runs = os.path.join(self.root, 'dumps')
        os.makedirs(self.runs)

    def tearDown(self):
        shutil.rmtree(self.root)

    def run_(self, name='S', **kw):
        kw.setdefault('log', GOOD_LOG)
        return vc.classify(RunDir(self.runs, name, **kw).path, self.renv)


class TestRecipeParse(Base):
    def test_synthetic_recipe_keys(self):
        self.assertEqual(len(self.renv), 15)
        self.assertIsNone(self.renv['NS_EXIT_RAMDUMP'], 'a $-valued key is required-any-value')
        self.assertEqual(self.renv['NS_M18_APR_EXT_BOUND'], 'logical')

    def test_real_recipe_parses(self):
        # The committed recipe is the reference; if its section 1.3 stops parsing, every
        # census silently changes meaning.  Offline: reads the file only.
        renv = vc.recipe_env(vc.DEFAULT_RECIPE)
        self.assertIn('NS_EXIT_RAMDUMP', renv)
        self.assertIn('NS_UI_AUTH', renv, 'the $AF0 witness must be part of the arm')
        self.assertGreaterEqual(len(renv), 10)

    def test_fingerprint_changes_with_recipe(self):
        other = dict(self.renv)
        other['NS_NEW_GATE'] = '1'
        self.assertNotEqual(vc.env_fingerprint(self.renv), vc.env_fingerprint(other))


class TestAdmission(Base):
    def test_zero_delta_ready_to_cap_is_admitted(self):
        r = self.run_()
        self.assertTrue(r['admitted'], r['reasons'])
        self.assertEqual(r['outcome'], 'READY-TO-CAP')
        self.assertEqual(r['env_delta'], '0')
        self.assertEqual(r['ticks_at_ready'], '26059')
        self.assertEqual(r['fe06_last'], '443277')

    def test_test_boot_prefs_hash_is_admitted(self):
        # #3741: --test-boot adds only `noclipboard true` to the recipe prefs; a run launched
        # that way is the same arm, not silently excluded as prefs_md5=d88f5f6d.
        r = self.run_(prefs_md5=vc.PREFS_MD5_TEST_BOOT)
        self.assertTrue(r['admitted'], r['reasons'])

    def test_other_prefs_hash_is_still_excluded(self):
        r = self.run_(prefs_md5='0' * 32)
        self.assertFalse(r['admitted'])
        self.assertTrue(any(x.startswith('prefs_md5=') for x in r['reasons']), r['reasons'])

    def test_instrument_env_excludes(self):
        r = self.run_(extra_env=['NS_M18_GUEST_BUFFER_CENSUS=1'])
        self.assertFalse(r['admitted'])
        self.assertIn('+NS_M18_GUEST_BUFFER_CENSUS', r['env_delta'])
        self.assertEqual(r['status'], 'EXCLUDED')
        self.assertEqual(r['outcome'], 'READY-TO-CAP', 'outcome is still read, only not counted')

    def test_missing_and_changed_recipe_key(self):
        r = self.run_(drop_env=['NS_M18_HLE_GUEST_BUFFER_XLATE'], extra_env=['NS_M18_APR_EXT_BOUND=configured'])
        self.assertIn('-NS_M18_HLE_GUEST_BUFFER_XLATE', r['env_delta'])
        self.assertIn('NS_M18_APR_EXT_BOUND=configured', r['env_delta'])
        self.assertFalse(r['admitted'])

    def test_profile_key_drift_is_a_delta(self):
        r = self.run_(extra_env=['NS_TIME_SCALE=2'])
        self.assertIn('NS_TIME_SCALE=2', r['env_delta'])

    def test_plumbing_values_are_not_deltas(self):
        r = self.run_(extra_env=['NS_WINDOW_TITLE=anything at all'])
        self.assertEqual(r['env_delta'], '0')

    def test_retired_vector_lane_off_switch_is_not_a_delta(self):
        # #2210/#3378: historical runs carry NS_M18_VECTOR_LANE=0, now unread.
        r = self.run_(extra_env=['NS_M18_VECTOR_LANE=0'])
        self.assertEqual(r['env_delta'], '0')
        self.assertTrue(r['admitted'], r['reasons'])

    def test_retired_vector_lane_armed_is_still_a_delta(self):
        r = self.run_(extra_env=['NS_M18_VECTOR_LANE=1'])
        self.assertIn('+NS_M18_VECTOR_LANE', r['env_delta'])
        self.assertFalse(r['admitted'])

    def test_short_cap_excludes_even_a_bomb(self):
        # Counting a short-cap run only when it failed early would inflate the failure
        # rate: bombs are early, [READY] is late.  Admission ignores the outcome.
        log = RECEIPTS + af0_block(['0000', 'ffff', '0002'], '0002')
        r = self.run_(timeout=600, log=log, dump=('0002', '2004'))
        self.assertFalse(r['admitted'])
        self.assertIn('cap=600', r['reasons'])
        self.assertEqual(r['outcome'], 'BOMB-PRE-SYSV:CFM-S1')

    def test_no_exclusive_lease_excludes(self):
        self.assertIn('no-exclusive-lease', self.run_(exclusive=False)['reasons'])

    def test_canonical_medium_not_a_private_clone(self):
        r = self.run_(image='/Users/Shared/macemu/photoshop701-clean-benchmark-v2.dsk')
        self.assertIn('medium-not-private-clone', r['reasons'])

    def test_dirty_source_excludes(self):
        self.assertIn('src_tree_dirty=yes', self.run_(src_dirty='yes')['reasons'])

    def test_invaded_load_is_admitted_and_recorded(self):
        r = self.run_(load='INVADED')
        self.assertTrue(r['admitted'])
        self.assertEqual(r['load'], 'INVADED')
        self.assertIn('mean=4.43', r['load_detail'])

    def test_unrecorded_load_and_lock_are_admitted_and_reported(self):
        r = self.run_(load=None, lock=False)
        self.assertTrue(r['admitted'], r['reasons'])
        self.assertEqual((r['load'], r['lock']), ('UNRECORDED', 'UNRECORDED'))

    def test_bypassed_load_gate_excludes(self):
        r = self.run_(log=GOOD_LOG + '[LOADGATE] verdict=ACCEPTED-HIGH phase=pre accept_high=1\n')
        self.assertIn('load-gate-bypassed', r['reasons'])

    def test_other_profile_is_out_of_domain(self):
        r = self.run_(profile='heavy-finder-v0227')
        self.assertEqual(r['status'], 'OUT-OF-DOMAIN')


class TestVoid(Base):
    def test_missing_arm_receipt_voids(self):
        log = GOOD_LOG.replace('[MEMRETRY-TOKEN] ARMED', '[MEMRETRY-TOKEN] TRACK-ONLY (routing OFF)')
        r = self.run_(log=log)
        self.assertEqual(r['status'], 'VOID')
        self.assertIn('missing-receipt:MEMRETRY-TOKEN', r['reasons'])

    def test_lazy_aperture_receipt_is_not_required(self):
        self.assertNotIn('DATA-TXN-HOST-APERTURE', GOOD_LOG)
        self.assertTrue(self.run_()['admitted'])

    def test_operator_sigterm_voids(self):
        r = self.run_(log=RECEIPTS + af0_block(['0000'], '0000'), exit_line='EXIT=143 TIMED_OUT=0')
        self.assertEqual(r['status'], 'VOID')
        self.assertIn('external-SIGTERM', r['reasons'])

    def test_no_exit_record_voids(self):
        r = self.run_(exit_line=None)
        self.assertIn('no-exit-record', r['reasons'])

    def test_rundir_mismatch_is_fatal_harness(self):
        r = self.run_(launcher_rundir='/tmp/ss-slots/slot0/runs/20260923-999999.1')
        self.assertEqual(r['status'], 'FATAL-HARNESS')
        self.assertEqual(r['outcome'], '-', 'a harness refusal must never carry a guest outcome')

    def test_boot_log_from_another_run_is_fatal_harness(self):
        log = '[JIT] diagnostic log: /tmp/ss-slots/slot0/runs/20260101-000000.9/jit_diag.log\n' + GOOD_LOG
        r = self.run_(log=log)
        self.assertEqual(r['status'], 'FATAL-HARNESS')
        self.assertIn('boot.log-rundir-mismatch', r['reasons'][0])

    def test_boot_log_naming_its_own_run_is_accepted(self):
        log = '[JIT] diagnostic log: /tmp/ss-slots/slot0/runs/20260923-184700.76361/jit_diag.log\n' + GOOD_LOG
        self.assertTrue(self.run_(log=log)['admitted'])

    def test_af0_unmeasured_at_cap_is_unscorable(self):
        r = self.run_(log=RECEIPTS + PHASE)
        self.assertEqual(r['outcome'], 'UNSCORABLE')
        self.assertFalse(r['admitted'])


class TestOutcome(Base):
    def test_transient_af0_blip_after_ready_is_a_flag_not_an_outcome(self):
        # i1691-ctct-20260919/T1 shape: 0000 -> 0003 -> 0000, then alive to the cap.
        log = RECEIPTS + SYSV + READY + af0_block(['0000', 'ffff', '0000', '0003', '0000'], '0000')
        r = self.run_(log=log)
        self.assertEqual(r['outcome'], 'READY-TO-CAP')
        self.assertEqual(r['af0_excursion'], '0003')

    def test_af0_held_after_ready(self):
        log = RECEIPTS + SYSV + READY + af0_block(['0000', 'ffff', '0002'], '0002')
        self.assertEqual(self.run_(log=log)['outcome'], 'READY-THEN-AF0-HELD:0002')

    def test_segv_after_ready(self):
        log = GOOD_LOG + 'SIGSEGV\n  pc 0x100e0cee8\n  ea 0x4000102d64e8\n'
        r = self.run_(log=log, exit_line='EXIT=70 TIMED_OUT=0')
        self.assertEqual(r['outcome'], 'READY-THEN-DIED')
        self.assertEqual(r['died'], 'SIGSEGV ea 0x4000102d64e8')

    def test_banner_mentioning_fatal_is_not_a_fatal(self):
        self.assertIn('a [GUEST-DATA-MMU] FATAL runs', RECEIPTS)
        self.assertEqual(self.run_()['died'], '-')

    def test_pre_sysv_bomb_shapes_from_dump(self):
        base = RECEIPTS + af0_block(['0000', 'ffff', '0002'], '0002')
        self.assertEqual(self.run_('C', log=base, dump=('0002', '2004'))['outcome'], 'BOMB-PRE-SYSV:CFM-S1')
        base5 = RECEIPTS + af0_block(['0000', 'ffff', '0005'], '0005')
        self.assertEqual(self.run_('W', log=base5, dump=('0005', '0008'))['outcome'], 'BOMB-PRE-SYSV:WILD-S0')
        self.assertEqual(self.run_('U', log=base)['outcome'], 'BOMB-PRE-SYSV:UNSHAPED')

    def test_dump_is_the_fallback_af0_witness(self):
        r = self.run_(log=RECEIPTS, dump=('0003', '0000'))
        self.assertEqual(r['af0'], 'dump:0003')
        self.assertEqual(r['outcome'], 'BOMB-PRE-SYSV:WILD-S0')

    def test_no_ready_at_cap(self):
        log = RECEIPTS + SYSV + af0_block(['0000', 'ffff'], 'ffff')
        self.assertEqual(self.run_(log=log)['outcome'], 'NO-READY-AT-CAP(post-SYSV)')

    def test_guest_data_mmu_fatal_pre_ready(self):
        log = RECEIPTS + af0_block(['0000'], '0000') + '[GUEST-DATA-MMU] FATAL pc=3f975e14 op=7c6060ce\n'
        r = self.run_(log=log, exit_line='EXIT=134 TIMED_OUT=0')
        self.assertEqual(r['outcome'], 'DIED-PRE-READY(pre-SYSV)')
        self.assertTrue(r['admitted'])


class TestCensus(Base):
    def census(self):
        out = io.StringIO()
        rows, rc = vc.census(self.runs, '2026-09-16', self.recipe, out=out)
        return rows, rc, out.getvalue()

    def test_empty_denominator_refuses(self):
        RunDir(self.runs, 'X', extra_env=['NS_FOO_TRACE=1'], log=GOOD_LOG)
        rows, rc, text = self.census()
        self.assertEqual(rc, 3)
        self.assertIn('REFUSED -- admitted=0', text)
        self.assertNotIn('READY 0/', text, 'an empty denominator must not print as a rate of 0')
        self.assertIn('env-delta', text, 'the exclusion must still be itemised')

    def test_rate_line_carries_denominator_and_itemises(self):
        RunDir(self.runs, 'A', stamp='20260923-100000.1', log=GOOD_LOG)
        RunDir(self.runs, 'B', stamp='20260923-110000.2',
               log=RECEIPTS + af0_block(['0000', 'ffff', '0002'], '0002'), dump=('0002', '2000'))
        RunDir(self.runs, 'C', stamp='20260923-120000.3', timeout=600, log=GOOD_LOG)
        rows, rc, text = self.census()
        self.assertEqual(rc, 0)
        self.assertIn('READY 1/2 admitted', text)
        self.assertIn('BOMB-PRE-SYSV:CFM-S1=1', text)
        self.assertIn('cap=*', text)
        self.assertIn('recipe_env_fp=', text)
        self.assertIn('POOLED over 1 binaries', text)

    def test_copies_of_one_slot_run_count_once(self):
        RunDir(self.runs, 'S', stamp='20260923-100000.1', log=GOOD_LOG)
        os.makedirs(os.path.join(self.runs, 'other'))
        RunDir(os.path.join(self.runs, 'other'), 'S', stamp='20260923-100000.1', log=GOOD_LOG,
               exit_line=None)
        rows, rc, text = self.census()
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]['copies'], 2)
        self.assertTrue(rows[0]['admitted'], rows[0]['reasons'])

    def test_since_filters_on_the_run_stamp(self):
        RunDir(self.runs, 'old', stamp='20260915-100000.1', log=GOOD_LOG)
        rows, rc, text = self.census()
        self.assertEqual(rows, [])
        self.assertEqual(rc, 3)


class TestProfileConstant(unittest.TestCase):
    """PROFILE_ENV must equal what the slot wrapper resolves for the profile today, or a
    profile edit would silently change what zero delta means."""

    def test_profile_env_matches_print_resolved(self):
        tool = os.path.join(_HERE, 'core/ss-slot-boot.sh')
        try:
            p = subprocess.run(['bash', tool, '--print-resolved', '--profile', vc.PROFILE],
                               capture_output=True, text=True, timeout=60)
        except (OSError, subprocess.TimeoutExpired) as e:
            self.skipTest(f'cannot run ss-slot-boot.sh --print-resolved: {e}')
        if p.returncode != 0:
            self.skipTest(f'ss-slot-boot.sh --print-resolved exited {p.returncode}: {p.stderr[-300:]}')
        kv = vc.parse_kv(p.stdout)
        resolved = vc.parse_env(kv.get('env_defaults', '') + ' ' + kv.get('env', ''))
        self.assertEqual(dict(resolved), dict(vc.PROFILE_ENV))


if __name__ == '__main__':
    unittest.main()
