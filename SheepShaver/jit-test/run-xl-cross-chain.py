#!/usr/bin/env python3
"""#2871 perf3 cross-page RAM chain guard: asset-free native fixture, no boot.

Runs the private NS_TEST_JIT_XL_CROSS_CHAIN fixture with content-validated reuse at its
default (on) and off, and in both invalidation walks. Every case must print PASS: a chain
across a page boundary is taken only when the guard's memo/epoch/key/IR checks would let the
dispatcher choose the same block. No guest, ROM or media; no speed claim.
"""
import argparse, os, subprocess, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--output', type=Path)
a = p.parse_args()
binary = a.binary.resolve()
out = a.output or Path(tempfile.mkdtemp(prefix='xl-cross-chain-'))
out.mkdir(parents=True, exist_ok=True)
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
home = out / 'home'
home.mkdir(exist_ok=True)
base = dict(NS_TEST_HEX='60000000', NS_TEST_DUMP='1', NS_TEST_JIT='1', NS_TEST_JIT_XL_CROSS_CHAIN='1')
clean = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
clean['HOME'] = str(home)
CASES = ('positive', 'stale-epoch', 'other-key', 'pr-flip', 'ir-off', 'other-page',
         'deferred', 'relink', 'ir0', 'disabled')

settings = (('default', {}),
            ('reuse-off', {'NS_JIT_CONTENT_REUSE': '0'}),
            ('exhaustive', {'NS_JIT_INVALIDATION_INDEXED': '0'}))
trials = list(settings) + [(name + '-ccmp', {**env, 'NS_XLATE_CROSS_PAGE_CCMP': '1'})
                           for name, env in settings]
trials.append(('rollback', {'NS_XLATE_CROSS_PAGE_CCMP': '0'}))
trials.append(('invalid', {'NS_XLATE_CROSS_PAGE_CCMP': '01'}))
for name, extra in trials:
    q = subprocess.run([str(binary), '--config', str(prefs)], env={**clean, **base, **extra},
                       capture_output=True, text=True, timeout=120)
    text = q.stdout + q.stderr
    (out / (name + '.log')).write_text(text)
    assert q.returncode == 0, (name, q.returncode, text[-2000:])
    assert '[JIT-XL-CROSS-SELFTEST] PASS\n' in text, (name, text[-3000:])
    mode = extra.get('NS_JIT_INVALIDATION_INDEXED', '2')
    assert any(line.startswith('[JIT-INVALIDATION]') and f' mode={mode} ' in line
               for line in text.splitlines()), (name, mode, out)
    expected = int(extra.get('NS_XLATE_CROSS_PAGE_CCMP') == '1')
    assert f'[JIT-XL-CROSS-SELFTEST] emitted-ccmp={expected}' in text, name
    assert 'GPR3=00000001' in text, name
    for case in CASES:
        assert f'[JIT-XL-CROSS-SELFTEST] case={case} PASS' in text, (name, case)
    print(f'xl-cross-chain {name}: PASS ({len(CASES)} cases)')
print(f'JIT XL cross-page chain guard fixture: PASS (logs {out})')
