#!/usr/bin/env python3
"""#2042: compile and run tools/sigsegv-fault-path-test.cpp, then prove it can fail.

The fixture has a pure part (every host) that pins sigsegv_choose_fault_path()
and the one-shot receipt text in src/CrossPlatform/sigsegv_fault_path.h, and a
live part (macOS arm64 only) that links the real src/CrossPlatform/sigsegv.cpp,
takes a first Mach fault at 0x10 and then two faults above 4 GiB, and checks the
reported addresses are the full 64-bit ones.

Each mutation rewrites one load-bearing line in a temporary copy of the sources
and the fixture must then FAIL AT RUN TIME. A mutation that stops the fixture
compiling is a harness failure, not a kill: it would prove only that the edit
was malformed. A mutation whose anchor is not found exactly once is also a
harness failure, since a stale anchor would silently test nothing.

DELIBERATE LIMIT: the live part runs only on a Darwin arm64 host. On Linux CI
only the pure part and the header mutations run; the sigsegv.cpp mutations are
skipped there and are unmeasured by that run.
"""
from pathlib import Path
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
XPLAT = ROOT / 'src' / 'CrossPlatform'
SOURCES = ('sigsegv.cpp', 'sigsegv.h', 'sigsegv_fault_path.h')
FIXTURE = ROOT / 'tools' / 'tests/sigsegv-fault-path-test.cpp'

LIVE = sys.platform == 'darwin' and platform.machine() == 'arm64'

# The defines the Unix configure produces for the Mach fault path on macOS
# arm64 (SheepShaver/src/Unix/config.h), and nothing else from config.h.
LIVE_DEFINES = ['-DSIGSEGV_FAULT_PATH_LIVE', '-DHAVE_MACH_EXCEPTIONS=1', '-DEMULATED_PPC=1',
                '-DHAVE_SIGSEGV_SKIP_INSTRUCTION=1', '-DHAVE_UNISTD_H=1', '-DHAVE_SYS_MMAN_H=1']

RECEIPT_LOW = ('[MACH-FAULT-LATCH] path=slow first_far=0x0000000000000010 '
               'code1=0x0000000000000010 codes=32 env=- reason=truncated-codes')

# name -> (file, old, new).  Each names the failure it stands for.
MUTATIONS = {
    # Upstream's latch: truncating codes fall through to the first-fault compare.
    'latch-trusts-truncated-codes': ('sigsegv_fault_path.h',
                                     '\tif (!codes_carry_full_address) {',
                                     '\tif (false) {'),
    # Honouring SIGSEGV_MACH_FAULT=fast on a truncating build.
    'env-fast-honoured': ('sigsegv_fault_path.h',
                          '\t\tc.env_refused = want_fast;\n',
                          '\t\tc.env_refused = want_fast;\n\t\tif (want_fast) c.path = SIGSEGV_FAULT_PATH_FAST;\n'),
    # A refusal nobody can see.
    'refusal-silent': ('sigsegv_fault_path.h',
                       '\tif (c.env_refused)\n\t\treturn snprintf',
                       '\tif (false)\n\t\treturn snprintf'),
}
# Mutations of sigsegv.cpp itself: only the live part can see them.
LIVE_ONLY = {
    # The call site ignores the decision and restores upstream's compare.
    'callsite-upstream-compare': ('sigsegv.cpp',
                                  '\t\t\tuse_fast_path = choice.path;\n',
                                  '\t\t\tuse_fast_path = addr == SIP->addr;\n'),
    # The call site claims the codes are wide.
    'callsite-codes-full': ('sigsegv.cpp',
                            'const bool codes_full = sizeof(mach_exception_data_type_t) >= sizeof(sigsegv_address_t);',
                            'const bool codes_full = true;'),
}


def stage(dest: Path, mutation=None):
    for name in SOURCES:
        shutil.copy(XPLAT / name, dest / name)
    if mutation:
        fname, old, new = mutation
        text = (dest / fname).read_text()
        if text.count(old) != 1:
            raise AssertionError(f'anchor not unique in {fname}: {old!r}')
        (dest / fname).write_text(text.replace(old, new, 1))


def build_and_run(src: Path, work: Path, env_extra=None):
    exe = work / 'sigsegv-fault-path-test'
    cmd = ['c++', '-std=c++11', '-O1', '-I', str(src), '-I', str(ROOT / 'src' / 'include'),
           '-o', str(exe), str(FIXTURE)]
    if LIVE:
        cmd[1:1] = LIVE_DEFINES
        cmd.append(str(src / 'sigsegv.cpp'))
    cc = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    if cc.returncode != 0:
        return 'compile', cc.stderr
    env = dict(os.environ)
    env.pop('SIGSEGV_MACH_FAULT', None)
    env.pop('NS_THREAD_QOS', None)
    env.update(env_extra or {})
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60, env=env)
    return run.returncode, run.stdout + run.stderr


class SigsegvFaultPathTest(unittest.TestCase):
    def run_real(self, env_extra=None):
        with tempfile.TemporaryDirectory() as d:
            stage(Path(d))
            return build_and_run(Path(d), Path(d), env_extra)

    def test_fixture_passes_on_real_sources(self):
        rc, out = self.run_real()
        self.assertEqual(rc, 0, out)
        self.assertIn('all checks passed', out)
        if LIVE:
            # Exactly one receipt, from the low first fault, choosing slow.
            receipts = [ln for ln in out.splitlines() if ln.startswith('[MACH-FAULT-LATCH]')]
            self.assertEqual(receipts, [RECEIPT_LOW], out)
            self.assertNotIn('SIGSEGV', out)

    @unittest.skipUnless(LIVE, 'live Mach fault path needs a macOS arm64 host')
    def test_env_fast_is_refused_live(self):
        rc, out = self.run_real({'SIGSEGV_MACH_FAULT': 'fast'})
        self.assertEqual(rc, 0, out)
        receipts = [ln for ln in out.splitlines() if ln.startswith('[MACH-FAULT-LATCH]')]
        self.assertEqual(len(receipts), 2, out)
        self.assertTrue(receipts[0].startswith('[MACH-FAULT-LATCH] REFUSED env=fast: 32-bit'), out)
        self.assertIn('path=slow', receipts[1])
        self.assertIn('reason=env-fast-refused', receipts[1])

    @unittest.skipUnless(LIVE, 'live Mach fault path needs a macOS arm64 host')
    def test_exc_thread_qos_interactive_live(self):
        rc, out = self.run_real({'NS_THREAD_QOS': 'interactive'})
        self.assertEqual(rc, 0, out)
        qos = [ln for ln in out.splitlines() if ln.startswith('[QOS] thread=exc ')]
        self.assertEqual(len(qos), 1, out)
        self.assertIn('mode=interactive', qos[0])
        self.assertIn('want=USER_INTERACTIVE', qos[0])
        self.assertIn('readback=USER_INTERACTIVE', qos[0])

    def test_every_mutation_is_killed(self):
        cases = dict(MUTATIONS)
        if LIVE:
            cases.update(LIVE_ONLY)
        for name, mutation in cases.items():
            with self.subTest(mutation=name):
                with tempfile.TemporaryDirectory() as d:
                    stage(Path(d), mutation)
                    rc, out = build_and_run(Path(d), Path(d))
                    self.assertNotEqual(rc, 'compile', f'mutation {name} does not compile:\n{out}')
                    self.assertNotEqual(rc, 0, f'mutation {name} survived:\n{out}')

    def test_live_only_anchors_exist(self):
        # Keeps the sigsegv.cpp anchors honest on hosts that cannot run them.
        for name, (fname, old, _new) in LIVE_ONLY.items():
            with self.subTest(mutation=name):
                self.assertEqual((XPLAT / fname).read_text().count(old), 1, name)


if __name__ == '__main__':
    unittest.main()
