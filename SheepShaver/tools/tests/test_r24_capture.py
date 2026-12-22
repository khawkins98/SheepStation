"""Actual CLI capture-contract controls; no emulator or guest fixtures required."""
import pathlib
import subprocess
import sys
import tempfile
import unittest

TOOLS = pathlib.Path(__file__).resolve().parents[1]
RING = TOOLS.parents[1] / 'tools/ring-walk.py'
SHEAD = '[R24STREAM] non-wrapping genuine 68k-PC (r24) transition stream (compatible with r24-pathdiff.py / r24-runs.py; token = deduped r24; start-r24=0x00000000 start-block=0x00000000 host-shutdown=0 postpublish=0)\n'
QHEAD = ('# ns-r24-trajectory v1 window=off[0x00000000,0xffffffff] block_gate=[0x68060000,0x68070000] a7={a7}\n'
         '# columns: index ppc_block_pc r24_68k_pc{col} repeat_count\n')


def sheep(end='[R24STREAM-END] tokens=3\n'):
    return SHEAD + ' 5000002a 50000030 50000036\n' + end


def qemu(a7=0, end='# stream-end distinct_records=3 capped=0\n'):
    return QHEAD.format(a7=a7, col=' a7_68k_sp' if a7 else '') + ''.join(
        f'{i} 6806d764 {pc:08x}' + (' 00001234' if a7 else '') + f' {i+1}\n'
        for i, pc in enumerate([0xffc0002a, 0xffc00030, 0xffc00036])) + end


class CaptureCLITest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.dir = pathlib.Path(self.temp.name)
        self.s = self.dir/'s.log'; self.q = self.dir/'q.log'
        self.s.write_text(sheep()); self.q.write_text(qemu())

    def cli(self, tool, *args):
        return subprocess.run([sys.executable, "-S", str(tool), *map(str,args)],
                              capture_output=True, text=True, timeout=15)

    def test_disassembly_dependency_is_separate(self):
        tool = TOOLS/'diagnostics/ss-r4-forward-diff.py'
        result = self.cli(tool, '--help')
        self.assertEqual(result.returncode, 0, result.stderr)
        # The child uses -S: site-installed Capstone cannot mask this boundary.
        rom = self.dir/'rom.bin'
        rom.write_bytes(b'\x4e\x71' * 32)
        result = self.cli(tool, '--oracle', self.q, '--heavy', self.s,
                          '--anchor', '5000002a', '--rom', rom)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('need capstone: pip3 install capstone', result.stderr)
        self.assertNotIn('NON-MEASUREMENT', result.stderr)
        self.assertNotIn('Traceback', result.stderr)

    def runs(self, path, *extra):
        return self.cli(TOOLS/'diagnostics/r24-runs.py', path, '0x5000002a', '--exact', *extra)

    def pathdiff(self, path):
        return self.cli(TOOLS/'diagnostics/r24-pathdiff.py', path, self.s)

    def forward(self, limit=100):
        return self.cli(TOOLS/'diagnostics/ss-r4-forward-diff.py', '--oracle', self.q,
                        '--heavy', self.s, '--anchor', '5000002a', '--raw', '--limit',limit)

    def refused(self, result):
        out = result.stdout + result.stderr
        self.assertNotEqual(result.returncode, 0, out)
        self.assertIn('NON-MEASUREMENT', out)
        self.assertIn('lines_inspected=', out)
        self.assertNotIn('Traceback', out)

    def test_real_streams_and_columns(self):
        for a7 in (0, 1):
            self.q.write_text(qemu(a7))
            for result in (self.runs(self.s), self.runs(self.q), self.pathdiff(self.q), self.forward()):
                self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
                self.assertIn('records=3', result.stdout)
                self.assertIn('raw samples, not execution proof', result.stdout)
        result=self.cli(TOOLS/'diagnostics/r24-runs.py', self.s, '0x50009999', '--control', '0x50000028:mid')
        self.assertIn('execution UNKNOWN', result.stdout)
        self.assertNotIn('TRUE-NEGATIVE',result.stdout)

    def test_stream_refusals_actual_clis(self):
        for data in (sheep(''), sheep('[R24STREAM-END] tokens=4\n'),
                     sheep('[R24STREAM-END] tokens=3 capped=1\n'),
                     sheep().replace('50000030', '[interleaved]'),
                     sheep()+'50000040\n', SHEAD+'[R24STREAM-END] tokens=0\n'):
            with self.subTest(data=data):
                self.s.write_text(data)
                for result in (self.runs(self.s), self.pathdiff(self.s), self.forward()):
                    self.refused(result)
        self.s.write_text(sheep())
        for data in (qemu(end=''), qemu(end='# stream-end distinct_records=2 capped=0\n'),
                     qemu(end='# stream-end distinct_records=3 capped=1\n'),
                     qemu().replace('1 6806d764', '4 6806d764'),
                     qemu().replace(' 2\n',' 0\n')):
            with self.subTest(data=data):
                self.q.write_text(data)
                for result in (self.runs(self.q), self.pathdiff(self.q), self.forward()):
                    self.refused(result)

    def test_explicit_prefix_is_not_closure(self):
        self.s.write_text(sheep('')); self.q.write_text(qemu(end=''))
        for result in (self.runs(self.s,'--prefix',2), self.forward(2)):
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
            self.assertIn('explicit-prefix; tail/end/cap-uninspected',result.stdout)
            self.assertIn('records=2',result.stdout)
        self.refused(self.forward(4))
        self.refused(self.forward(0))

    def test_ring_units_and_interleaving(self):
        head='[R24RING] 20 transitions recorded (showing last 3, oldest first; PC*N = N-1 dedup-suppressed repeats)\n'
        self.s.write_text('boot preamble\n'+head+' 5000002a*40 50000030*2 50000036\n\n[OTHER] later log\n deadbeef cafebabe\n')
        for result in (self.runs(self.s), self.pathdiff(self.s), self.cli(RING,self.s)):
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
            self.assertIn('records=3 repeat_sum=43 producer_total=20 shown=3',result.stdout)
            self.assertIn('chronology-not-preserved',result.stdout)
        for body in (' 5000002a\n[OTHER] interleaved\n50000030 50000036\n', '5000002a 50000030\n',
                     '5000002a 50000030 50000036 50000040\n'):
            self.s.write_text(head+body)
            for result in (self.runs(self.s),self.pathdiff(self.s),self.cli(RING,self.s)):
                self.refused(result)

    def test_markers_and_duplicate_metadata(self):
        self.s.write_text(SHEAD+'5000002a\n[R24STREAM-T] t=0.000 n=1 (first token; markers every 1.000s)\n50000030 50000036\n[R24STREAM-T] t=1.000 n=3 (trailer)\n[R24STREAM-END] tokens=3\n')
        self.assertEqual(self.runs(self.s).returncode,0)
        valid=self.s.read_text()
        for bad in (valid.replace(' n=1 ', ' n=2 '), valid+SHEAD,
                    valid+'[R24STREAM-END] tokens=3\n', '5000002a\n[R24STREAM-END] tokens=1\n'):
            self.s.write_text(bad);self.refused(self.runs(self.s))
        self.q.write_text(qemu(1).replace(' a7_68k_sp repeat_count', ' repeat_count'))
        self.refused(self.runs(self.q))

    def test_header_and_prefix_contract(self):
        for data in (sheep().replace(' postpublish=0)', ')'),
                     sheep().replace('transition stream (compatible', 'transition stream garbage (compatible')):
            self.s.write_text(data); self.refused(self.runs(self.s))
        for version in ('v10', 'v1garbage'):
            self.q.write_text(qemu().replace(' v1 ', ' '+version+' '))
            self.refused(self.runs(self.q)); self.refused(self.forward())
        self.s.write_text('[R24RING] 1 transitions recorded (showing last 1, oldest first; PC*N = N-1 dedup-suppressed repeats)\n5000002a\n')
        self.refused(self.runs(self.s,'--prefix',1))

    def test_max_limit_differs_from_exact_prefix(self):
        self.refused(self.runs(self.s,'--prefix',4))
        for result in (self.forward(4), self.forward(2_000_000)):
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
            self.assertIn('closed-filtered-stream',result.stdout)

    def test_capped_prefix_optin(self):
        self.s.write_text(sheep('[R24STREAM-END] tokens=3 capped=1\n'))
        self.q.write_text(qemu(end='# stream-end distinct_records=3 capped=1\n'))
        for result in (self.runs(self.s,'--prefix',2),self.forward(2)):
            self.assertEqual(result.returncode,0,result.stdout+result.stderr)
            self.assertIn('tail/end/cap-uninspected',result.stdout)
        self.refused(self.forward(4))

    def test_qemu_ring_end_and_counts(self):
        text='[R24RING-QEMU] 3 transitions recorded (oldest first; PC*N = N-1 dedup-suppressed repeats); mode=pinned keep_first=0 reason=exit\n ffc0002a*9 ffc00030 ffc00036\n'
        self.q.write_text(text+'[R24RING-QEMU] ==== end ====\n')
        self.assertEqual(self.runs(self.q).returncode,0)
        self.q.write_text(text)
        self.refused(self.runs(self.q))


if __name__ == '__main__':
    unittest.main()
