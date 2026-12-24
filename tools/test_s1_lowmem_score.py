"""Regression controls for #1621 S1a receipt scoring."""
import importlib.util
import io
from contextlib import redirect_stdout
from pathlib import Path
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    's1_score', ROOT / 'SheepShaver' / 'tools' / 'diagnostics' / 'ss-s1-lowmem-score.py')
SCORER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(SCORER)


def launch(arm, path):
    env = ('NS_M18_BLUE_VIEW=' + arm + ' NS_M18_FLATMAP_CENSUS=1 '
           'NS_M18_FLATMAP_CENSUS_OPEN_MS=0 NS_M18_FLATMAP_CENSUS_LANES=all')
    return ('instr_env=' + env + '\n' +
            f'host_exclusive=acquired\nprefs={path}/prefs\nlabel=s1a\n'
            'binary=/tmp/s1a/SheepShaver\n'
            'binary_build_id=macho-loaded-v1:abc\n'
            'rom_md5=rom\nata_identity=media:stable\nprofile=newworld-e2e\n')


def lease(path, i):
    return (f'wrapper_pid={100 + i}\nemu_pid={200 + i}\nstart={1000 + i}\n'
            f'end={1100 + i}\nrundir={path}\nlabel=s1a\n'
            'binary=/tmp/s1a/SheepShaver\nhost_exclusive=acquired\n')


def log(arm, blind='0', *, phase='post-publish', frame='PASS',
        verdict='MEASURED', classified='10', anchor='1/0', unknown='0',
        lane='interp-emu', unclassified='0'):
    alias = '0' if arm == 'off' else '1'
    remap = str(10 if classified != '0' else 0)
    at_pa = str(10 - int(blind) - int(unknown))
    common = '''[FLATMAP-CENSUS] LANES DECODER data(page0->00004000)=PASS
[FLATMAP-CENSUS] LANES RECONCILE do_interpret cpu-thread snapshots=1 mismatches=0 last{} MATCH
[FLATMAP-CENSUS] LANES RECONCILE per-array cpu-thread checks=1 mismatches=0 MATCH
[FLATMAP-CENSUS] LOW12 range=[00000000,00c00000) shadow_published_at_report=1 s1_alias_armed_at_report=ALIAS transition_drains_excluded=1 guest_vm_pref=UNATTESTED
[FLATMAP-CENSUS] LOW12 lane=interp-emu phase=PHASE s1_alias=ALIAS classified_dr1=CLASSIFIED unclassified=UNCLASSIFIED anchors{page0=ANCHOR low_shift=0/0} REMAP=COUNT REMAP-served{at_pa=AT_PA BLIND-REMAP=VALUE unknown=UNKNOWN} verdict=VERDICT frame_control=FRAME
[FLATMAP-CENSUS] LANES SPLIT pages_split=0 split_again=0 unknown_frame=0 fed_accesses=1 frame_key{queries=1 misses=0 failures=0} verdict=MEASURED
[FLATMAP-CENSUS] LANES PHYS-LOW dr1_writes_to_phys[0,3000)=0 domain_writes(logical [0,10000))=1
[FLATMAP-CENSUS] LANES END
[READY] Finder
[CUDA] authentic guest POWERDOWN acknowledged
'''.replace('ALIAS', alias).replace('PHASE', phase).replace(
        'classified_dr1=CLASSIFIED', 'classified_dr1=' + classified).replace(
        'unclassified=UNCLASSIFIED', 'unclassified=' + unclassified).replace(
        'ANCHOR', anchor).replace('REMAP=COUNT', 'REMAP=' + remap).replace('AT_PA', at_pa).replace(
        'BLIND-REMAP=VALUE', 'BLIND-REMAP=' + blind).replace('UNKNOWN', unknown).replace(
        'VERDICT', verdict).replace('FRAME', frame)
    common = common.replace('lane=interp-emu', 'lane=' + lane)
    if arm == 'off':
        return '[S1-LOWMEM] OFF source=env value=off\n' + common
    return '''[S1-LOWMEM] ARMED source=env value=low
[S1-LOWMEM] INTERLOCK lanes=8 verdict=ADMIT
[S1-LOWMEM] ACTIVE t_ms=1 verify=PASS pages=3068
[S1-LOWMEM] REPORT activation{active=1 t_ms=1}
[S1-LOWMEM] REPORT vector_f20{phys_now=1 2 3 matches_stub=1 snapshot=yes}
[S1-LOWMEM] REPORT exec_return_0x284c{fetches=1 opcode_ok=1 bad=0}
[S1-LOWMEM] REPORT resume_redirect_words01{writes=1 to_phys_0_4=0 to_alias=1}
[S1-LOWMEM] REPORT interp_route{dr1_alias=1 dr0_physical=1}
[S1-LOWMEM] REPORT fetch{ir0_low_uncached_diverts=1 alias_fetch_words=1}
''' + common


class S1ScoreTest(unittest.TestCase):
    def pair(self, low_blind='0', wrong_binary=False, stale_lease=False,
             omit_low_row=False, old_aggregate=False, **low_options):
        with tempfile.TemporaryDirectory() as tmp:
            paths = []
            for i, arm in enumerate(('off', 'low', 'off', 'low')):
                path = Path(tmp) / str(i)
                path.mkdir()
                data = launch(arm, path)
                if wrong_binary and i == 3:
                    data = data.replace('macho-loaded-v1:abc', 'macho-loaded-v1:other')
                (path / 'launch').write_text(data)
                retained = lease(path, i)
                if stale_lease and i == 3:
                    retained = retained.replace(f'rundir={path}', 'rundir=/tmp/old-run')
                (path / 'lease.snapshot').write_text(retained)
                receipt = log(arm, '1' if arm == 'off' else low_blind,
                              **(low_options if arm == 'low' else {}))
                if old_aggregate and arm == 'low':
                    receipt += ('[FLATMAP-CENSUS] LANE lane=interp-emu phase=post-publish '
                                'region=low[0,00eff000) REMAP=7 '
                                'REMAP-served{at_pa=0 BLIND-REMAP=7 unknown=0}\n')
                if omit_low_row and arm == 'low':
                    receipt = '\n'.join(line for line in receipt.splitlines()
                                        if 'LOW12 lane=' not in line)
                (path / 'boot.log').write_text(receipt)
                paths.append(path)
            out = io.StringIO()
            with redirect_stdout(out):
                code = SCORER.score(paths)
            return code, out.getvalue()

    def test_pass_needs_controls_and_identity(self):
        code, out = self.pair()
        self.assertEqual(code, 0, out)
        self.assertIn('admitted=4/4', out)

    def test_active_low12_blind_remap_refuses_pair(self):
        code, out = self.pair(low_blind='7')
        self.assertEqual(code, 2)
        self.assertIn('active S1a LOW12 BLIND-REMAP=7', out)
        self.assertIn('admitted=2/4', out)

    def test_wider_legacy_low_aggregate_does_not_override_exact_row(self):
        code, out = self.pair(old_aggregate=True)
        self.assertEqual(code, 0, out)

    def test_different_loaded_binary_voids_pair(self):
        code, out = self.pair(wrong_binary=True)
        self.assertEqual(code, 2)
        self.assertIn('binary_build_id differs or absent', out)

    def test_stale_lease_is_fatal_harness(self):
        code, out = self.pair(stale_lease=True)
        self.assertEqual(code, 2)
        self.assertIn('lease/launch run directory differs from input', out)
        self.assertIn('PAIR verdict=FATAL-HARNESS', out)

    def test_omitted_zero_row_is_unmeasured(self):
        code, out = self.pair(omit_low_row=True)
        self.assertEqual(code, 2)
        self.assertIn('no covered post-publish s1_alias=1 LOW12 lane row', out)
        self.assertIn('PAIR verdict=UNMEASURED', out)

    def test_pre_publish_row_cannot_certify_active_route(self):
        code, out = self.pair(phase='pre-publish')
        self.assertEqual(code, 2)
        self.assertIn('no covered post-publish s1_alias=1 LOW12 lane row', out)

    def test_idle_row_cannot_certify_zero(self):
        code, out = self.pair(classified='0')
        self.assertEqual(code, 2)
        self.assertIn('no covered post-publish s1_alias=1 LOW12 lane row', out)

    def test_unclassified_idle_row_is_not_ignored(self):
        code, out = self.pair(classified='0', unclassified='1')
        self.assertEqual(code, 2)
        self.assertIn('LOW12 unclassified accesses', out)

    def test_missing_anchor_refuses_zero(self):
        code, out = self.pair(anchor='0/0')
        self.assertEqual(code, 2)
        self.assertIn('no contradiction-free in-window LOW12 anchor', out)

    def test_unmeasured_frame_refuses_zero(self):
        code, out = self.pair(frame='UNMEASURED')
        self.assertEqual(code, 2)
        self.assertIn('LOW12 verdict/frame control not measured PASS', out)

    def test_unknown_frame_refuses_zero(self):
        code, out = self.pair(unknown='1')
        self.assertEqual(code, 2)
        self.assertIn('LOW12 served frame unknown', out)

    def test_treatment_must_cover_control_lane(self):
        code, out = self.pair(lane='ijit-emu')
        self.assertEqual(code, 2)
        self.assertIn('treatment lacks covered LOW12 lane from control', out)


if __name__ == '__main__':
    unittest.main()
