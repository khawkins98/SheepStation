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
        and '[JIT-XLSTWCX-SELFTEST] summary pass=11 fail=0' in text
        and '[JIT-XLSTWCX-SELFTEST] PASS' in text
        and all(f'[JIT-XLSTWCX-SELFTEST] case={c} PASS' in text for c in CASES)
    )
    if not ok:
        print(f'xlate-stwcx fixture: FAIL arm fast_hit={fast_hit} cold_flush={cold_flush} rc={res.returncode}',
              file=sys.stderr)
        for line in text.splitlines():
            if 'XLSTWCX' in line or 'XLATE' in line or 'FAIL' in line:
                print('  ' + line, file=sys.stderr)
        sys.exit(1)
    print(f'xlate-stwcx arm fast_hit={fast_hit} cold_flush={cold_flush}: PASS ({len(CASES)} cases)')

print(f'xlate-stwcx fixture: PASS ({len(ARMS)} arms x {len(CASES)} cases)')
