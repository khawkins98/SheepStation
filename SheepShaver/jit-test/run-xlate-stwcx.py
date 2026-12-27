#!/usr/bin/env python3
"""Wave 2 Slice 2A: XLATE stwcx. slow-exit, real-PTE RO fault, and CR0 gate (asset-free)."""
import argparse, os, platform, subprocess, sys
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
args = p.parse_args()

if platform.machine() not in ('arm64', 'aarch64'):
    print('xlate-stwcx fixture: SKIP (requires native arm64)')
    sys.exit(0)

if not args.binary.is_file():
    print(f'xlate-stwcx fixture: FAIL missing binary {args.binary}', file=sys.stderr)
    sys.exit(1)

CASES = (
    'stwu-retry',
    'stwux-retry',
    'ro-same-block',
    'ro-split-block',
    'rw-slow-match-so0',
    'rw-slow-match-so1',
    'rw-slow-invalid-so0',
    'rw-slow-invalid-so1',
    'rw-slow-mismatch-so0',
    'rw-slow-mismatch-so1',
    'rw-fill-lwarx-stwcx-bne',
    'rw-fill-branch-match-so1',
    'rw-skip-branch-mismatch-so1',
)

ARMS = (
    ('0', '0'),
    ('1', '0'),
    ('1', '1'),
    ('0', '1'),
)

for fast_hit, cold_flush in ARMS:
    env = os.environ.copy()
    for k in ('NS_HARNESS_BATCH', 'NS_TEST_HEX_FILE', 'NS_TEST_DATA_MMU', 'JIT_SELFTEST_STWU_MUTANT'):
        env.pop(k, None)
    env.update({
        'NS_TEST_HEX': '60000000',
        'NS_TEST_JIT': '1',
        'NS_USE_JIT': '1',
        'NS_MACHINE': 'newworld',
        'NS_M18_NK_SUPERVISOR': '1',
        'NS_M18_PAGED_MMU': '1',
        'NS_XLATE': '1',
        'NS_GUEST_DATA_MMU': '1',
        'NS_JIT_SELF_LOOP_SEGMENTED': '1',
        'NS_TEST_JIT_XLATE_STWCX': '1',
        'NS_JIT_XLATE_FAST_HIT': fast_hit,
        'NS_JIT_XLATE_COLD_FLUSH': cold_flush,
        'SDL_VIDEODRIVER': 'dummy',
    })
    res = subprocess.run([str(args.binary)], env=env, capture_output=True, text=True, timeout=30)
    text = (res.stdout or '') + (res.stderr or '')
    ok = (
        res.returncode == 0
        and '[JIT-XLSTWCX-SELFTEST] dsi=1 control=1 lwz=0 stw=0' in text
        and f'[JIT-XLSTWCX-SELFTEST] config fast_hit={fast_hit} cold_flush={cold_flush}' in text
        and f'[JIT-XLSTWCX-SELFTEST] summary pass={len(CASES)} fail=0' in text
        and '[JIT-XLSTWCX-SELFTEST] PASS' in text
        and all(f'[JIT-XLSTWCX-SELFTEST] case={c} PASS' in text for c in CASES)
        and 'case=stwu-retry PASS (' in text
        and 'case=stwux-retry PASS (' in text
        and text.count('writes_fault=0 writes_retry=1 other=0 bad=00000000') == 2
    )
    if not ok:
        print(f'xlate-stwcx fixture: FAIL arm fast_hit={fast_hit} cold_flush={cold_flush} rc={res.returncode}',
              file=sys.stderr)
        for line in text.splitlines():
            if 'XLSTWCX' in line or 'XLATE' in line or 'FAIL' in line:
                print('  ' + line, file=sys.stderr)
        sys.exit(1)
    print(f'xlate-stwcx arm fast_hit={fast_hit} cold_flush={cold_flush}: PASS ({len(CASES)} cases, stwu/stwux write_count=1)')

# Issue #205 Section 2 negative controls: prove duplicate same-value retry writes
# and RO-fault-phase same-value writes are caught loudly by the hardware write-count trap.
STWU_MUTANTS = (
    ('dup-retry-write', 'writes_fault=0 writes_retry=2 other=0 bad=00000000'),
    ('fault-phase-write', 'writes_fault=1 writes_retry=0 other=0 bad=00000000'),
)
for mut_name, expect_tok in STWU_MUTANTS:
    env = os.environ.copy()
    for k in ('NS_HARNESS_BATCH', 'NS_TEST_HEX_FILE', 'NS_TEST_DATA_MMU'):
        env.pop(k, None)
    env.update({
        'NS_TEST_HEX': '60000000',
        'NS_TEST_JIT': '1',
        'NS_USE_JIT': '1',
        'NS_MACHINE': 'newworld',
        'NS_M18_NK_SUPERVISOR': '1',
        'NS_M18_PAGED_MMU': '1',
        'NS_XLATE': '1',
        'NS_GUEST_DATA_MMU': '1',
        'NS_JIT_SELF_LOOP_SEGMENTED': '1',
        'NS_TEST_JIT_XLATE_STWCX': '1',
        'NS_JIT_XLATE_FAST_HIT': '1',
        'NS_JIT_XLATE_COLD_FLUSH': '1',
        'JIT_SELFTEST_STWU_MUTANT': mut_name,
        'SDL_VIDEODRIVER': 'dummy',
    })
    mres = subprocess.run([str(args.binary)], env=env, capture_output=True, text=True, timeout=30)
    mtext = (mres.stdout or '') + (mres.stderr or '')
    killed = (
        mres.returncode == 0
        and '[JIT-XLSTWCX-SELFTEST] FAIL' in mtext
        and '[JIT-XLSTWCX-SELFTEST] case=stwu-retry FAIL (' in mtext
        and '[JIT-XLSTWCX-SELFTEST] case=stwux-retry FAIL (' in mtext
        and mtext.count(expect_tok) == 2
        and f'[JIT-XLSTWCX-SELFTEST] summary pass={len(CASES) - 2} fail=2' in mtext
    )
    if not killed:
        print(f'xlate-stwcx stwu mutant {mut_name}: NOT KILLED (rc={mres.returncode})', file=sys.stderr)
        for line in mtext.splitlines():
            if 'XLSTWCX' in line or 'FAIL' in line:
                print('  ' + line, file=sys.stderr)
        sys.exit(1)
    print(f'xlate-stwcx stwu mutant={mut_name}: KILLED (both stwu-retry & stwux-retry caught {expect_tok})')

# Round 3 Track 3.4: real-PTE XLATE 2-page lmw/stmw straddle regression + Required-RED mutant
STRADDLE_CASES = (
    'straddle-aligned',
    'straddle-unaligned-ff9',
    'straddle-unaligned-ffd',
    'straddle-unaligned-fff',
    'straddle-live-ra-nzcv-fpr',
    'stmw-p2-ro-nopte-mutate',
    'stmw-p2-ro-dsi',
    'lmw-r1-unmapped-p2-dsi',
    'lmw-r1-ra-unmapped-p2-dsi',
    'straddle-wrap-2gb-reject',
    'mutant-drop-ra-sync-red',
    'lmw-r3-ra12-nomulti-dsi',
    'lmw-r3-keep-p2-dsi',
    'swi-straddle-ok',
    'lswi-straddle-p2-dsi',
    'stswi-straddle-p2-ro-dsi',
)
straddle_env = os.environ.copy()
for k in ('NS_HARNESS_BATCH', 'NS_TEST_HEX_FILE', 'NS_TEST_DATA_MMU', 'NS_TEST_JIT_XLATE_STWCX'):
    straddle_env.pop(k, None)
straddle_env.update({
    'NS_TEST_HEX': '60000000',
    'NS_TEST_JIT': '1',
    'NS_USE_JIT': '1',
    'NS_MACHINE': 'newworld',
    'NS_M18_NK_SUPERVISOR': '1',
    'NS_M18_PAGED_MMU': '1',
    'NS_XLATE': '1',
    'NS_GUEST_DATA_MMU': '1',
    'NS_TEST_JIT_XLATE_STRADDLE': '1',
    'SDL_VIDEODRIVER': 'dummy',
})
sres = subprocess.run([str(args.binary)], env=straddle_env, capture_output=True, text=True, timeout=30)
stext = (sres.stdout or '') + (sres.stderr or '')
sok = (
    sres.returncode == 0
    and '[JIT-XL-STRADDLE-SELFTEST] PASS' in stext
    and all(f'[JIT-XL-STRADDLE-SELFTEST] case={c} PASS' in stext for c in STRADDLE_CASES)
)
if not sok:
    print(f'xlate-straddle fixture: FAIL rc={sres.returncode}', file=sys.stderr)
    for line in stext.splitlines():
        if 'STRADDLE' in line or 'XLATE' in line or 'FAIL' in line:
            print('  ' + line, file=sys.stderr)
    sys.exit(1)
print(f'xlate-straddle fixture: PASS ({len(STRADDLE_CASES)} cases)')

print(f'xlate-stwcx fixture: PASS ({len(ARMS)} arms x {len(CASES)} cases + {len(STRADDLE_CASES)} straddle cases)')
