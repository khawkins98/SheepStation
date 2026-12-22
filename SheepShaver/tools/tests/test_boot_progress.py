"""Real CLI controls with synthetic current-producer records; no guest boot evidence.

Full-format fixtures replace #360's abbreviated strings. Rejected/quoted records cannot
establish a rung; accepted records still cannot establish whole-boot coverage (#1257).
"""
import subprocess
import tempfile
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
SCRIPT = TOOLS / 'diagnostics/boot-progress.sh'
DATA = TOOLS / 'testdata' / 'boot-progress'

TRAMP = "[S2B-LOADER] placed 2 PT_LOAD from '/fixture/MacOS.elf' (family=newworld entry=0x20f078 image-top=0x210000, bytes=4096)"
DR = '[DR68K] first instruction: r24=0x50000002 ppc_block=0x503244d4 — 68k DR emulator started'
DR_SUM = '[NW-PROG dr68k]    dr68k=1  OK    68k DR emulator entered; 0=never started'
MOUNT = '[ATA-ACCEPT] boot-vcb=PASS ptr=00001000 sig=4244 drive=1 refnum=-1'
SYSV = '[SYSV] osVersion=0x0922 (9.2.2)'
FINDER = "[APP] frontApp='Finder' modal=0 win=0x0 title='' ticks=120"
IDLE = "[BOOT] idle frontApp='Finder' modal=0 win=0x0 title='' menubar=20 ticks=120 (2.0s)"
READY = "[READY] desktop settled frontApp='Other' menubar=0 modal=0 ticks=240 (4.0s)"
PARK = '[JIT 10.0s] HOT-PC pc=68067ed4 sampled 3 consecutive heartbeats (may be sampling artifact)'
STALL = '[STALL] still wedged at 10.0s (no new blocks for 5s, 3M/s, pre-idle)'
ALARM = '[ALARM] boot stalled at 10.0s: no new blocks for 5s, guest NOT idle, still spinning 3M/s -> pre-idle busy loop (cause unclassified). WindowManager not up; capture the pre-System screen and measure the blocked task\'s real wait.'


def sched(n):
    state = 'DONE' if n >= 200 else 'OK' if n >= 40 else 'PARK'
    return f'[NW-PROG sched]    dec_expiries={n}  {state}  scheduler liveness: 5-6=long-park, >=40=baseline-healthy, >=200=milestone-done'


def run_text(text, script=SCRIPT):
    with tempfile.TemporaryDirectory() as directory:
        log = Path(directory) / 'synthetic.log'
        log.write_text(text)
        return subprocess.run(['bash', str(script), str(log)], capture_output=True, text=True, timeout=120)


def rung(out):
    return next(line for line in out.splitlines() if line.startswith('BOOT-PROGRESS:'))


class RungCase(unittest.TestCase):
    def assert_rung(self, text, expected, records=1, script=SCRIPT):
        result = run_text(text, script)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(rung(result.stdout).startswith(f'BOOT-PROGRESS: L{expected} —'), result.stdout)
        self.assertIn(f'recognized_records={records}', result.stdout.splitlines()[0])
        self.assertIn('complete_boot=UNMEASURED', result.stdout.splitlines()[0])
        return result.stdout

    def test_each_current_producer(self):
        for record, expected in [(TRAMP, 1), (DR, 2), (DR_SUM, 2), (sched(40), 1),
                                 (MOUNT, 4), (MOUNT.replace('ATA-', 'ATAPI-'), 4),
                                 (SYSV, 6), (FINDER, 7), (IDLE, 7), (READY, 7)]:
            with self.subTest(record=record):
                self.assert_rung(record, expected)

    def test_coverage_counts_noise_and_unterminated_line_before_verdict(self):
        output = self.assert_rung('noise\n' + DR + '\n' + SYSV, 6, 2)
        self.assertIn('lines_inspected=3', output.splitlines()[0])
        self.assertNotIn('by implication', output)
        self.assertIn('mount=0', output)

    def test_low_and_large_cumulative_scheduler(self):
        self.assert_rung(sched(3), 0)
        self.assert_rung(sched(39), 0)
        output = self.assert_rung(sched(18446744073709551615) + '\n' + sched(1), 1, 2)
        self.assertIn('dec_expiries=18446744073709551615', output)
        self.assertIn('not a generation delta', output)

    def test_ready_latch_does_not_require_current_finder_or_menubar(self):
        output = self.assert_rung(READY, 7)
        self.assertIn('not pixel or current-Finder proof', output)
        self.assertIn('finder=0 ready=1', output)

    def test_watchdog_and_pc_hints_are_separate(self):
        output = self.assert_rung('\n'.join([DR, PARK, ALARM, STALL]), 2)
        self.assertIn('#101-park-hits=1 alarm/stall=2', output)
        self.assertNotIn('park', rung(output).lower())
        output = self.assert_rung(DR + '\n[CFM-CANARY address=0x68067ed4]\n' + 'quoted ' + PARK, 2)
        self.assertNotIn('hints:', output)

    def test_committed_synthetic_logs(self):
        for name, expected in [('early', 0), ('finder', 7), ('mount-direct', 4),
                               ('park-control', 2), ('park-banner-only', 7)]:
            with self.subTest(name=name):
                result = subprocess.run(['bash', str(SCRIPT), str(DATA / (name + '.log'))], capture_output=True, text=True, timeout=120)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertTrue(rung(result.stdout).startswith(f'BOOT-PROGRESS: L{expected} —'))


class RefusalCase(unittest.TestCase):
    def assert_refusal(self, text, script=SCRIPT):
        result = run_text(text, script)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn('recognized_records=0', result.stdout.splitlines()[0])
        self.assertIn('BOOT-PROGRESS: INCONCLUSIVE', result.stdout)
        self.assertNotIn('BOOT-PROGRESS: L', result.stdout)

    def test_empty_noise_dead_markers_and_wall_only_refuse(self):
        for text in ['', 'noise\nanother', 'DefVCBPtr=0x1234', "VCB 'BD'", 'SysError',
                     '[PROFILE] program_max=8', '[PROFILE] program_max=4294967295',
                     'dr68k=1 dec_expiries=200', PARK, ALARM, STALL]:
            with self.subTest(text=text):
                self.assert_refusal(text)

    def test_all_verdict_markers_must_be_complete_unquoted_records(self):
        for record in [TRAMP, DR, DR_SUM, sched(200), MOUNT, SYSV, FINDER, IDLE, READY]:
            for text in ['quoted ' + record, record + ' quoted', '"' + record + '"', record[:len(record) // 2]]:
                with self.subTest(text=text):
                    self.assert_refusal(text)

    def test_missing_file_is_not_a_verdict(self):
        result = subprocess.run(['bash', str(SCRIPT), '/nonexistent/boot.log'], capture_output=True, text=True, timeout=120)
        self.assertEqual(result.returncode, 2)
        self.assertNotIn('BOOT-PROGRESS:', result.stdout)


if __name__ == '__main__':
    unittest.main()
