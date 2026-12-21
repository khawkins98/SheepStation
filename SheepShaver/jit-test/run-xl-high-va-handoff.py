#!/usr/bin/env python3
"""High-VA XLATE decode-cache -> JIT handoff: asset-free native fixture, no boot.

Runs NS_TEST_JIT_XL_HIGH_VA_HANDOFF across default, explicit =1, non-zero (=2),
=0 rollback, content-validated reuse off, and exhaustive invalidation walk, plus
an isolated NS_JIT_INTERP_RANGE exclusion check. Verifies startup switch latching,
all 16 predicate/boundary cases, and all 4 live powerpc_cpu::execute() cases
(SheepMem thunk -> high-VA mapped caller warm handoff with zero duplicate
decode-cache allocations, cold-memo ns_xlate_dcache_gate fallback handoff,
=0 rollback reproduction with deferred-dcache phantom-hit elimination, and
deferred-dcache Site-1-decline recovery on cold and warm my_block_cache).
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--output', type=Path)
a = p.parse_args()
binary = a.binary.resolve()
out = a.output or Path(tempfile.mkdtemp(prefix='xl-high-va-handoff-'))
out.mkdir(parents=True, exist_ok=True)
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
home = out / 'home'
home.mkdir(exist_ok=True)

base = dict(
    NS_MACHINE='newworld',
    NS_TEST_HEX='60000000',
    NS_TEST_DUMP='1',
    NS_TEST_JIT='1',
    NS_USE_JIT='1',
    NS_M18_NK_SUPERVISOR='1',
    NS_M18_PAGED_MMU='1',
    NS_XLATE='1',
    NS_GUEST_DATA_MMU='1',
    NS_TEST_JIT_XL_HIGH_VA_HANDOFF='1',
    SDL_VIDEODRIVER='dummy',
)
clean = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
clean['HOME'] = str(home)

CASES = (
    'memo-positive',
    'stale-epoch-lo',
    'stale-epoch-hi48',
    'pr-flip',
    'ir-off',
    'le-on',
    'misaligned',
    'other-page',
    'refused-class',
    'pa-out-of-ram',
    'upper-bound',
    'boot-owned',
    'incomplete-cached',
    'xlate-unarmed',
    'gate-positive',
    'rollback-off',
    'live-exec-warm',
    'live-exec-gate-fallback',
    'live-exec-rollback',
    'live-exec-deferred-dcache-decline',
)

trials = (
    ('default', {}, 1, 1),
    ('explicit-on', {'NS_JIT_XLATE_HIGH_VA_HANDOFF': '1'}, 1, 1),
    ('nonzero-2', {'NS_JIT_XLATE_HIGH_VA_HANDOFF': '2'}, 1, 1),
    ('explicit-off', {'NS_JIT_XLATE_HIGH_VA_HANDOFF': '0'}, 0, 0),
    ('reuse-off', {'NS_JIT_CONTENT_REUSE': '0'}, 1, 1),
    ('exhaustive-inval', {'NS_JIT_INVALIDATION_INDEXED': '0'}, 1, 1),
)

for name, extra, want_startup_armed, want_final_armed in trials:
    q = subprocess.run(
        [str(binary), '--config', str(prefs)],
        env={**clean, **base, **extra},
        capture_output=True,
        text=True,
        timeout=120,
    )
    text = q.stdout + q.stderr
    (out / f'{name}.log').write_text(text)
    assert q.returncode == 0, (name, q.returncode, text[-2500:])
    assert f'[JIT-XL-HIGH-VA-SELFTEST] startup_armed={want_startup_armed}\n' in text, (
        name, want_startup_armed, text[-3000:]
    )
    assert '[JIT-XL-HIGH-VA-SELFTEST] PASS\n' in text, (name, text[-3000:])
    assert 'GPR3=00000001' in text, (name, text[-1500:])
    assert f'[XLATE] REPORT high_va_handoff{{armed={want_final_armed} ' in text, (
        name, want_final_armed, text[-1500:]
    )
    for case in CASES:
        assert f'[JIT-XL-HIGH-VA-SELFTEST] case={case} PASS' in text, (name, case)
    print(f'xl-high-va-handoff {name}: PASS ({len(CASES)} cases)')

q_ir = subprocess.run(
    [str(binary), '--config', str(prefs)],
    env={
        **clean,
        **base,
        'NS_TEST_JIT_XL_HIGH_VA_HANDOFF': 'interp_range',
        'NS_JIT_INTERP_RANGE': '3e50000c-3e500028,10100000-10100008,20100000-20100008',
    },
    capture_output=True,
    text=True,
    timeout=120,
)
ir_text = q_ir.stdout + q_ir.stderr
(out / 'interp-range.log').write_text(ir_text)
assert q_ir.returncode == 0, ('interp-range', q_ir.returncode, ir_text[-2500:])
assert '[JIT-XL-HIGH-VA-SELFTEST] startup_armed=1\n' in ir_text, ir_text[-2500:]
assert '[JIT-XL-HIGH-VA-SELFTEST] case=live-exec-interp-range PASS\n' in ir_text, ir_text[-2500:]
assert '[JIT-XL-HIGH-VA-SELFTEST] PASS\n' in ir_text, ir_text[-2500:]
print('xl-high-va-handoff interp-range: PASS (1 case)')

print(f'JIT XL high-VA decode-cache handoff fixture: PASS (logs {out})')
