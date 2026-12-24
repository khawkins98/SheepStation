"""Execute actual ExtFS delete/lookup/stub producers against bounded guest/host fixtures.

The synthetic FSM trap checks the public ABI; it does not establish a real ROM's
no-match result. Live v02.28 qualification remains required before promotion.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


def function(source, signature):
    start = source.index(signature)
    opening = source.index('{', start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


class ExtFSDeleteOpenTest(unittest.TestCase):
    def run_fixture(self, bypass=False, wide_mount=False, mutate=None):
        source = (ROOT / 'SheepShaver/src/extfs.cpp').read_text()
        state = source[source.index('struct ExtFSDeleteMount {'):
                       source.index('static void extfs_init_locate_fcb_stub')]
        bodies = '\n'.join(function(source, signature) for signature in (
            'static void extfs_init_locate_fcb_stub',
            'static bool extfs_delete_record_ok',
            'static bool extfs_delete_volume_current',
            'static bool extfs_delete_adopt_restored',
            'static int16 extfs_delete_check_open',
            'static int16 fs_delete(',
            'static int16 fs_volume_mount('))
        if bypass:
            bodies = bodies.replace('result = extfs_delete_check_open(vcb, cnid, epoch);',
                                    '(void)extfs_delete_check_open(vcb, cnid, epoch); result = noErr;')
        if mutate:
            self.assertEqual(bodies.count(mutate[0]), 1, mutate[0])
            bodies = bodies.replace(*mutate)
        if wide_mount:
            bodies = bodies.replace('const int16 vRefNum = (int16)ReadMacInt16(fs_data + fsReturn);',
                                    'const int16 vRefNum = (int16)ReadMacInt32(fs_data + fsReturn);')
        fixture = (ROOT / 'SheepShaver/tools/tests/extfs_delete_open_fixture.cpp').read_text()
        fixture = fixture.replace('@STATE@', state).replace('@BODIES@', bodies)
        with tempfile.TemporaryDirectory(prefix='extfs-delete-open-') as directory:
            cpp = Path(directory) / 'fixture.cpp'
            binary = Path(directory) / 'fixture'
            cpp.write_text(fixture)
            compiled = subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                                       '-I', str(ROOT / 'SheepShaver/src/include'),
                                       str(cpp), '-o', str(binary)],
                                      capture_output=True, text=True, timeout=120)
            self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
            return subprocess.run([str(binary), directory], capture_output=True, text=True, timeout=30)

    def test_actual_delete_lookup_and_pascal_stub(self):
        result = self.run_fixture()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('PASS', result.stdout)
        print(result.stdout.strip())
        # Restore adoption (#170): the live-run witness lines, and every refusal
        # reason the fixture drives. No line may appear for a normal boot, which
        # the fixture asserts by counting VCB queue-head reads.
        self.assertIn('[EXTFS] delete identity adopted after restore vcb=00000080 vref=-5 drive=7',
                      result.stderr)
        for reason in ('host-state', 'stub-mismatch', 'queue-head-unreadable', 'stub-unreadable',
                       'queue-bound', 'vcb-unreadable', 'vcb-not-queued', 'fsid-not-unique',
                       'drive-mismatch', 'vref-not-negative'):
            self.assertIn('not rebuilt after restore reason=%s ' % reason, result.stderr)
        # 40 consecutive failures of one restore log attempts 1, 2, 4, 8, 16, 32 only.
        logged = [line for line in result.stderr.splitlines() if 'reason=vcb-not-queued queue=0' in line]
        attempts = [int(line.rsplit('attempt=', 1)[1]) for line in logged]
        self.assertEqual([n for n in attempts if n > 1], [2, 4, 8, 16, 32])
        self.assertIn('adopted after restore vcb=00000080 vref=-5 drive=7 queue=1 attempt=41', result.stderr)
        # Ours within the bound and a second ExtFS VCB past it is refused AT the bound.
        self.assertIn('reason=queue-bound queue=129 extfs=1 ', result.stderr)

    def test_bypassed_busy_result_control_fails(self):
        self.assertNotEqual(self.run_fixture(bypass=True).returncode, 0)

    def test_wide_mount_result_control_fails(self):
        self.assertNotEqual(self.run_fixture(wide_mount=True).returncode, 0)

    def test_restore_adoption_mutation_controls_fail(self):
        # Each weakened proof must fail the fixture: no uniqueness check, no stub
        # comparison, a bound that truncates instead of refusing.
        for old, new in (
                ('else if (ours != 1) reason = "fsid-not-unique";', ''),
                ('reason = "stub-mismatch";', '{}'),
                ('{ reason = "queue-bound"; break; }', 'break;')):
            with self.subTest(mutation=old):
                self.assertNotEqual(self.run_fixture(mutate=(old, new)).returncode, 0)

    def test_production_wiring(self):
        source = (ROOT / 'SheepShaver/src/extfs.cpp').read_text()
        self.assertIn('extfs_init_locate_fcb_stub(p);', function(source, 'bool InstallExtFS('))
        self.assertIn('return fs_delete(paramBlock, hfs ? ReadMacInt32(paramBlock + ioDirID) : 0, vcb);', source)
        self.assertIn('extfs_delete_mount_clear();', function(source, 'void ExtFSResetForRestart('))
        self.assertIn('extfs_delete_mount.vcb = vcb;', function(source, 'static int16 fs_volume_mount('))
        self.assertIn('extfs_delete_mount_clear();', function(source, 'static int16 fs_unmount_vol('))
        # Restore (#170): the loader drops the old identity and arms adoption only
        # for a mounted volume; nothing else may arm it, and only fs_delete adopts.
        loader = function(source, 'bool ss_extfs_load_cnids(')
        armed = 'extfs_delete_mount.restore_pending = 1;'
        self.assertIn('extfs_delete_mount_clear();\n\tif (g_extfs_volume_mounted)\n\t\t' + armed
                      + '\n\treturn true;\n}', loader)
        self.assertEqual(source.count(armed), 1)
        # Every lifetime event drops the pending state through the one clear.
        self.assertIn('extfs_delete_mount_clear();', function(source, 'void ExtFSExit('))
        mount = function(source, 'static int16 fs_volume_mount(')
        self.assertLess(mount.index('extfs_delete_mount_clear();'), mount.index('extfs_delete_mount.vcb = vcb;'))
        self.assertIn('(extfs_delete_mount.vcb == vcb || extfs_delete_mount.restore_pending))',
                      function(source, 'static int16 fs_unmount_vol('))
        self.assertIn('if (!extfs_delete_mount.restore_pending || extfs_delete_mount.vcb) return false;',
                      function(source, 'static bool extfs_delete_adopt_restored('))
        self.assertEqual(source.count('extfs_delete_adopt_restored('), 2)
        delete = function(source, 'static int16 fs_delete(')
        self.assertLess(delete.index('extfs_delete_adopt_restored(vcb);'),
                        delete.index('const uint64 epoch = extfs_delete_mount.epoch;'))
        self.assertIn('extfs_delete_mount.restore_pending = 0;',
                      function(source, 'static void extfs_delete_mount_clear('))


if __name__ == '__main__':
    unittest.main()
