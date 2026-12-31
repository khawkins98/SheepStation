#!/usr/bin/env python3
"""#334 E0: two register banks take turns in one CPU object. Asset-free, no boot.

Runs register-bank-swap-fixture.inc (NS_TEST_BANK_SWAP=1) twice: `jit` is compiled code, `interp`
is the interpreter's decode-cache lane (the only interpreter lane that counts work units). See
the fixture for what the loops do. Required, for every turn length N from 1,000 to 1,000,000
work units:

  pair     two unrelated loops end with the registers and memory of their solo runs;
  shared   an lwarx/stwcx. counter that both banks increment is exact.

Required once or at two turn lengths:

  pair-bat, pair-table  as `pair`, with the banks' memory separated by a DBAT or by SDR1 instead
                        of the segment registers;
  bytes                 every byte of a bank moves, except the host's own state;
  refuse-*              a swap inside a nested execute(), with an MSR poll pending or while the
                        CPU is stopping returns false and changes nothing.

Required to give a WRONG answer, or the checks above prove nothing:

  control-no-flush          cached translations survive the swap (the banks have different
                            segment registers);
  control-keep-reservation  the reservation survives the swap;
  control-short-turn        a turn shorter than one lwarx/stwcx. loop makes no progress.

Not measured: a guest OS, interrupts, devices, instruction translation, two host threads.
"""
import argparse
import os
import platform
import re
import subprocess
import sys
import time
from pathlib import Path

TURNS = (1000, 1009, 3163, 10007, 31627, 100003, 316223, 1000000)
NO_CODE = [('bytes', 0), ('refuse-nested', 2), ('refuse-msr-poll', 1), ('refuse-exec-return', 1),
           ('refuse-unwind', 1)]
CASES = [('pair', n) for n in TURNS] + [('shared', n) for n in TURNS] + NO_CODE + [
    (kind, n) for kind in ('pair-bat', 'pair-table') for n in (1009, 10007)] + [
    ('control-no-flush', 1000), ('control-keep-reservation', 1009), ('control-short-turn', 1)]

p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--verbose', action='store_true', help='print every fixture line')
a = p.parse_args()

if platform.machine() not in ('arm64', 'aarch64'):
    print('register-bank-swap: SKIP (requires native arm64)')
    sys.exit(0)

base = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
base.update(NS_TEST_HEX='60000000', NS_TEST_BANK_SWAP='1', NS_MACHINE='newworld',
            NS_M18_NK_SUPERVISOR='1', NS_M18_PAGED_MMU='1', NS_XLATE='1', NS_GUEST_DATA_MMU='1',
            SDL_VIDEODRIVER='dummy')


def check(engine, text, code):
    """Return the list of problems in one run."""
    bad = [] if code == 0 else [f'exit status {code}']
    if '[BANK-SWAP] PASS\n' not in text:
        bad.append('the fixture did not report PASS')
    rows = {}
    for m in re.finditer(r'^\[BANK-SWAP\] ([\w-]+) n=(\d+) (.*)$', text, re.M):
        rows[(m.group(1), int(m.group(2)))] = dict(f.split('=', 1) for f in m.group(3).split())
    if sorted(rows) != sorted(CASES):
        return bad + [f'case list differs: {sorted(set(rows) ^ set(CASES))}']
    for (kind, n), r in rows.items():
        where = f'{kind} n={n}'
        control = kind.startswith('control-')
        good = r.get('equal', r.get('exact')) == '1'
        if good == control:
            bad.append(f'{where}: {"control was not caught" if control else "wrong result"}: {r}')
        if (kind, n) in NO_CODE:
            continue
        if int(r['turns']) < 2:
            bad.append(f'{where}: only {r["turns"]} turns')
        if kind.startswith('pair'):
            # The engine under test must be the one that did the work.
            jit, interp = int(r['jit_units']), int(r['interp_units'])
            if (jit > 0, interp > 0) != (engine == 'jit', engine == 'interp'):
                bad.append(f'{where}: jit_units={jit} interp_units={interp} in the {engine} arm')
    # A turn that ends between lwarx and stwcx. is what the shared counter is about.
    if int(rows[('shared', 1009)]['split']) < 100 or int(rows[('control-keep-reservation', 1009)]['split']) < 100:
        bad.append('turns did not end between lwarx and stwcx.')
    if rows[('control-short-turn', 1)]['counter'] != '0':
        bad.append('control-short-turn made progress')
    return bad


procs = []
for engine, jit in (('jit', '1'), ('interp', '0')):
    env = dict(base, NS_TEST_JIT=jit, NS_USE_JIT=jit)
    procs.append((engine, time.monotonic(), subprocess.Popen(
        [str(a.binary.resolve())], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, errors='replace')))
failed = False
for engine, started, proc in procs:
    try:
        text, _ = proc.communicate(timeout=600)
        problems = check(engine, text, proc.returncode)
    except subprocess.TimeoutExpired:
        proc.kill()
        text, _ = proc.communicate(timeout=30)
        problems = ['timed out after 600 s']
    lines = [l for l in text.splitlines() if '[BANK-SWAP]' in l]
    if problems or a.verbose:
        print('\n'.join(lines))
    for problem in problems:
        print(f'register-bank-swap {engine}: FAIL {problem}', file=sys.stderr)
    failed |= bool(problems)
    if not problems:
        print(f'register-bank-swap {engine}: PASS ({len(TURNS)} turn lengths x pair and shared counter, '
              f'BAT and page-table pairs, {len(NO_CODE)} checks without code, '
              f'3 controls caught, {time.monotonic() - started:.0f} s)')
sys.exit(1 if failed else 0)
