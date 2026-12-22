import struct, unittest
import apm

BS = 512

def _blk(*fields):
    """Build a 512-byte block from (offset, '>fmt', value) tuples."""
    b = bytearray(BS)
    for off, fmt, val in fields:
        if isinstance(val, (bytes, bytearray)):
            b[off:off+len(val)] = val
        else:
            struct.pack_into(fmt, b, off, val)
    return bytes(b)

def build_bare_hfs(volname='Scratch', nblocks=8):
    """A minimal bare-HFS image: LK boot block at block 0, BD MDB at block 2."""
    buf = bytearray(nblocks * BS)
    struct.pack_into('>H', buf, 0, apm.LK)          # block 0: 'LK'
    mdb = 2 * BS
    struct.pack_into('>H', buf, mdb, apm.BD)        # block 2: 'BD'
    name = volname.encode('latin1')[:27]
    buf[mdb+0x24] = len(name)                        # drVN length
    buf[mdb+0x25:mdb+0x25+len(name)] = name
    struct.pack_into('>I', buf, mdb+0x5C, 100)      # drFndrInfo[0] blessed dir id
    return bytes(buf)

def build_apm(parts, map_reserved=63):
    """Build an APM disk. `parts` = list of dicts: {type,start,count,name,status,
    hfs? (bytes to place at start)}. Block 0 DDR, blocks 1.. = PM entries."""
    total = max(p['start'] + p['count'] for p in parts)
    buf = bytearray(total * BS)
    # DDR
    struct.pack_into('>H', buf, 0, apm.DDM_SIG)
    struct.pack_into('>I', buf, 4, total - 1)       # sbBlkCount
    map_cnt = len(parts)
    for i, p in enumerate(parts, start=1):
        off = i * BS
        struct.pack_into('>H', buf, off + 0x00, apm.PM_SIG)
        struct.pack_into('>I', buf, off + apm.PM_MAP_CNT, map_cnt)
        struct.pack_into('>I', buf, off + apm.PM_PY_START, p['start'])
        struct.pack_into('>I', buf, off + apm.PM_BLK_CNT, p['count'])
        buf[off+apm.PM_NAME:off+apm.PM_NAME+32] = p.get('name','').encode('latin1').ljust(32, b'\0')
        buf[off+apm.PM_TYPE:off+apm.PM_TYPE+32] = p['type'].encode('latin1').ljust(32, b'\0')
        struct.pack_into('>I', buf, off + apm.PM_STATUS, p.get('status', apm.STATUS_LOCKED))
    for p in parts:
        if 'hfs' in p:
            s = p['start'] * BS
            buf[s:s+len(p['hfs'])] = p['hfs']
    return bytes(buf)

def sample_disk():
    """A driver-partition + bootable-HFS APM disk with room in the map region."""
    hfs = build_bare_hfs('BootVol', 40)
    return build_apm([
        dict(type='Apple_partition_map', start=1, count=63, name='Apple'),
        dict(type='Apple_Driver_ATA',    start=64, count=32, name='Macintosh'),
        dict(type='Apple_HFS', start=96, count=40, name='BootVol',
             status=apm.STATUS_LOCKED, hfs=hfs),
    ])

class TestParse(unittest.TestCase):
    def test_parse_partitions(self):
        _, parts = apm.parse(sample_disk())
        self.assertEqual([p.type for p in parts],
                         ['Apple_partition_map', 'Apple_Driver_ATA', 'Apple_HFS'])
        self.assertEqual(parts[2].start, 96)
        self.assertFalse(parts[2].writable)
        self.assertTrue(apm.is_lk(sample_disk(), 96))
        self.assertEqual(apm.hfs_volname(sample_disk(), 96), 'BootVol')
        self.assertEqual(apm.hfs_blessed(sample_disk(), 96), 100)

class TestEdit(unittest.TestCase):
    def test_set_status_toggles_only_bit5(self):
        d = sample_disk()
        w = apm.set_part_status(d, 3, writable=True)
        _, parts = apm.parse(w)
        self.assertTrue(parts[2].writable)
        self.assertEqual(parts[2].status, apm.STATUS_LOCKED | apm.STATUS_WRITABLE_BIT)
        # every other block byte-identical
        self.assertEqual(d[:3*BS], w[:3*BS])
        self.assertEqual(d[4*BS:], w[4*BS:])
        back = apm.set_part_status(w, 3, writable=False)
        self.assertEqual(back, d)

    def test_swap_entries_exchanges_full_records(self):
        boot = build_bare_hfs('BootVol', 40)
        disk = apm.wrap_hfs_with_driver(boot, b'clean-room-driver')
        target_hfs = build_bare_hfs('Target', 24)
        grafted, target_idx = apm.graft_hfs(disk, target_hfs, writable=True,
                                             reuse_free=True)
        _, parts = apm.parse(grafted)
        boot_idx = next(p.idx for p in parts if p.name == 'BootVol')
        self.assertNotEqual(boot_idx, target_idx)

        swapped = apm.swap_entries(grafted, boot_idx, target_idx)
        _, sparts = apm.parse(swapped)
        by_idx = {p.idx: p for p in sparts}
        # records (including data-block pointers and status) traded slots...
        self.assertEqual(by_idx[boot_idx].name, 'Target')
        self.assertEqual(by_idx[boot_idx].type, 'Apple_HFS')
        self.assertTrue(by_idx[boot_idx].writable)
        self.assertEqual(by_idx[target_idx].name, 'BootVol')
        self.assertFalse(by_idx[target_idx].writable)
        # ...but each partition's DATA never moved.
        orig_by_name = {p.name: p for p in parts}
        self.assertEqual(by_idx[boot_idx].start, orig_by_name['Target'].start)
        self.assertEqual(by_idx[boot_idx].count, orig_by_name['Target'].count)
        self.assertEqual(by_idx[target_idx].start, orig_by_name['BootVol'].start)
        self.assertEqual(apm.hfs_volname(swapped, by_idx[boot_idx].start), 'Target')
        self.assertEqual(apm.hfs_volname(swapped, by_idx[target_idx].start), 'BootVol')
        # every block outside the two swapped slots is byte-identical
        for i in range(0, len(grafted) // BS):
            if i in (boot_idx, target_idx):
                continue
            off = i * BS
            self.assertEqual(grafted[off:off + BS], swapped[off:off + BS],
                              f"block {i} changed")

    def test_swap_entries_is_its_own_inverse(self):
        # p2 (Apple_Driver_ATA) and p3 (Apple_HFS) are different types; the involution
        # property doesn't depend on type-matching, so opt out of that guard here.
        d = sample_disk()
        boot = apm.parse(d)[1][-1]  # the Apple_HFS entry
        once = apm.swap_entries(d, 2, boot.idx, require_same_type=False)
        twice = apm.swap_entries(once, 2, boot.idx, require_same_type=False)
        self.assertEqual(twice, d)

    def test_swap_entries_same_index_is_noop(self):
        d = sample_disk()
        self.assertEqual(apm.swap_entries(d, 3, 3), d)

    def test_swap_entries_bad_index_raises(self):
        d = sample_disk()
        with self.assertRaises(ValueError):
            apm.swap_entries(d, 3, 99)

    def test_swap_entries_refuses_mismatched_types_by_default(self):
        # Regression for a real footgun found while validating #461: swapping an
        # Apple_HFS slot with a driver-descriptor slot silently succeeded before this
        # guard, which would move which map index the driver's own boot-loader fields
        # (pmLgBootStart/pmBootSize/pmBootCksum) live at -- a way to quietly brick boot.
        d = sample_disk()  # p2 = Apple_Driver_ATA, p3 = Apple_HFS
        with self.assertRaisesRegex(ValueError, "mismatched partition types"):
            apm.swap_entries(d, 2, 3)
        # explicit opt-out still works
        swapped = apm.swap_entries(d, 2, 3, require_same_type=False)
        _, parts = apm.parse(swapped)
        by_idx = {p.idx: p for p in parts}
        self.assertEqual(by_idx[2].type, 'Apple_HFS')
        self.assertEqual(by_idx[3].type, 'Apple_Driver_ATA')

    def test_graft_appends_writable_hfs(self):
        d = sample_disk()
        hfs = build_bare_hfs('DataVol', 24)
        out, new_idx = apm.graft_hfs(d, hfs, writable=True)
        ddr, parts = apm.parse(out)
        # one more partition, typed Apple_HFS, writable
        self.assertEqual(len(parts), 4)
        g = next(p for p in parts if p.idx == new_idx)
        self.assertEqual(g.type, 'Apple_HFS')
        self.assertTrue(g.writable)
        self.assertEqual(g.name, 'DataVol')
        # pmMapBlkCnt bumped in EVERY entry
        for p in parts:
            cnt = struct.unpack_from('>I', out, p.idx*BS + apm.PM_MAP_CNT)[0]
            self.assertEqual(cnt, 4)
        # DDR sbBlkCount updated to new total-1
        self.assertEqual(ddr, len(out)//BS - 1)
        # grafted HFS bytes are intact at the new partition start
        self.assertEqual(out[g.start*BS:g.start*BS+len(hfs)], hfs)
        self.assertEqual(apm.hfs_volname(out, g.start), 'DataVol')

    def test_graft_no_free_map_slot_errors(self):
        # tight map: first data partition immediately after the used entries
        hfs = build_bare_hfs('X', 8)
        tight = build_apm([
            dict(type='Apple_partition_map', start=1, count=2, name='Apple'),
            dict(type='Apple_HFS', start=3, count=8, name='X', hfs=hfs),
        ])
        with self.assertRaises(ValueError):
            apm.graft_hfs(tight, build_bare_hfs('Y', 8))

    def test_graft_can_reuse_trailing_free_map_entry(self):
        boot = build_bare_hfs('BootVol', 40)
        disk = apm.wrap_hfs_with_driver(boot, b'clean-room-driver')
        hfs = build_bare_hfs('DataVol', 24)
        out, new_idx = apm.graft_hfs(disk, hfs, writable=True, reuse_free=True)
        _, parts = apm.parse(out)
        self.assertEqual(len(parts), apm.SYNTH_MAP_COUNT)
        self.assertEqual(new_idx, 7)
        g = next(p for p in parts if p.idx == new_idx)
        self.assertEqual(g.type, 'Apple_HFS')
        self.assertEqual(g.name, 'DataVol')
        self.assertTrue(g.writable)
        self.assertEqual(out[g.start*BS:g.start*BS+len(hfs)], hfs)

    def test_graft_reuse_free_returns_correct_index_when_reused_slot_is_not_trailing(self):
        # Regression for a real bug found by adversarial review: a second graft onto an
        # already-grafted disk reuses a NON-trailing Apple_Free slot (the wrapper's
        # earlier "Reserved" entries, e.g. index 3/4/5), so callers MUST use the index
        # graft_hfs() reports rather than assuming "the new partition is always last".
        boot = build_bare_hfs('BootVol', 40)
        disk = apm.wrap_hfs_with_driver(boot, b'clean-room-driver')
        first, first_idx = apm.graft_hfs(disk, build_bare_hfs('Target1', 24),
                                          writable=True, reuse_free=True)
        second, second_idx = apm.graft_hfs(first, build_bare_hfs('Target2', 24),
                                            writable=True, reuse_free=True)
        self.assertNotEqual(second_idx, first_idx)
        _, parts = apm.parse(second)
        by_idx = {p.idx: p for p in parts}
        # first_idx must still be Target1 -- the second graft must not have silently
        # relocated or overwritten it
        self.assertEqual(by_idx[first_idx].name, 'Target1')
        self.assertEqual(by_idx[second_idx].name, 'Target2')
        self.assertNotEqual(parts[-1].idx, second_idx,
                             "test is only meaningful if the reused slot ISN'T trailing")

import importlib.util, importlib.machinery, os, tempfile
_spec = importlib.util.spec_from_loader(
    'apmtool', importlib.machinery.SourceFileLoader('apmtool',
    os.path.join(os.path.dirname(os.path.dirname(__file__)), 'core', 'apm-tool')))
apmtool = importlib.util.module_from_spec(_spec); _spec.loader.exec_module(apmtool)

class TestCli(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp()
    def _w(self, name, data):
        p = os.path.join(self.d, name)
        with open(p, 'wb') as f: f.write(data)
        return p

    def test_graft_cli_end_to_end(self):
        disk = self._w('boot.dsk', sample_disk())
        hfs = self._w('data.dsk', build_bare_hfs('DataVol', 24))
        out = os.path.join(self.d, 'out.dsk')
        rc = apmtool.main(['graft', '--disk', disk, '--hfs', hfs, '--out', out])
        self.assertEqual(rc, 0)
        with open(out, 'rb') as f: data = f.read()
        _, parts = apm.parse(data)
        self.assertEqual(len(parts), 4)
        self.assertTrue(parts[-1].writable)

    def test_graft_cli_reuse_free_on_tight_map(self):
        # sheep media wrap's synthetic container has no free map slack; --reuse-free
        # is required to graft onto it (matches test_graft_can_reuse_trailing_free_map_entry
        # at the Python API level, exercised here through the CLI end-to-end).
        boot = build_bare_hfs('BootVol', 40)
        disk = self._w('boot.dsk', apm.wrap_hfs_with_driver(boot, b'clean-room-driver'))
        hfs = self._w('data.dsk', build_bare_hfs('DataVol', 24))
        out = os.path.join(self.d, 'out.dsk')
        rc = apmtool.main(['graft', '--disk', disk, '--hfs', hfs, '--out', out,
                            '--reuse-free'])
        self.assertEqual(rc, 0)
        with open(out, 'rb') as f: data = f.read()
        _, parts = apm.parse(data)
        self.assertEqual(len(parts), apm.SYNTH_MAP_COUNT)
        self.assertEqual(parts[-1].name, 'DataVol')
        self.assertTrue(parts[-1].writable)

    def test_graft_cli_without_reuse_free_errors_on_tight_map(self):
        boot = build_bare_hfs('BootVol', 40)
        disk = self._w('boot.dsk', apm.wrap_hfs_with_driver(boot, b'clean-room-driver'))
        hfs = self._w('data.dsk', build_bare_hfs('DataVol', 24))
        out = os.path.join(self.d, 'out.dsk')
        rc = apmtool.main(['graft', '--disk', disk, '--hfs', hfs, '--out', out])
        self.assertEqual(rc, 1)
        self.assertFalse(os.path.exists(out))

    def test_set_status_cli_locks(self):
        disk = self._w('boot.dsk', sample_disk())
        rc = apmtool.main(['set-status', disk, '--part', '3', '--writable'])
        self.assertEqual(rc, 0)
        with open(disk, 'rb') as f: data = f.read()
        _, parts = apm.parse(data)
        self.assertTrue(parts[2].writable)

    def test_info_cli_runs(self):
        disk = self._w('boot.dsk', sample_disk())
        self.assertEqual(apmtool.main(['info', disk]), 0)

    def test_graft_refuses_existing_out_without_force(self):
        disk = self._w('boot.dsk', sample_disk())
        hfs = self._w('data.dsk', build_bare_hfs('DataVol', 24))
        out = self._w('out.dsk', b'existing-contents')
        rc = apmtool.main(['graft', '--disk', disk, '--hfs', hfs, '--out', out])
        self.assertEqual(rc, 1)
        with open(out, 'rb') as f:
            self.assertEqual(f.read(), b'existing-contents')

    def test_swap_order_cli_swaps_records(self):
        boot = build_bare_hfs('BootVol', 40)
        base = apm.wrap_hfs_with_driver(boot, b'clean-room-driver')
        target_hfs = build_bare_hfs('Target', 24)
        grafted, target_idx = apm.graft_hfs(base, target_hfs, writable=True,
                                             reuse_free=True)
        disk = self._w('boot.dsk', grafted)
        rc = apmtool.main(['swap-order', disk, '--idx1', '6', '--idx2',
                            str(target_idx)])
        self.assertEqual(rc, 0)
        with open(disk, 'rb') as f:
            data = f.read()
        _, parts = apm.parse(data)
        by_idx = {p.idx: p for p in parts}
        self.assertEqual(by_idx[6].name, 'Target')
        self.assertEqual(by_idx[target_idx].name, 'BootVol')

    def test_swap_order_cli_bad_index_errors(self):
        disk = self._w('boot.dsk', sample_disk())
        rc = apmtool.main(['swap-order', disk, '--idx1', '3', '--idx2', '99'])
        self.assertEqual(rc, 1)

    def test_set_status_bad_part_index(self):
        disk = self._w('boot.dsk', sample_disk())
        rc = apmtool.main(['set-status', disk, '--part', '99', '--writable'])
        self.assertEqual(rc, 1)

    def test_info_on_non_apm_returns_1(self):
        disk = self._w('notapm.dsk', b'\0' * BS)
        self.assertEqual(apmtool.main(['info', disk]), 1)

if __name__ == '__main__':
    unittest.main()
