#!/usr/bin/env python3
"""#275 far-link veneers (NS_JIT_CHAIN_VENEER): asset-free native fixture, no boot.

Forces chain links between the two halves of a real 256 MiB code cache and checks execution,
sharing, invalidation, reset, slot reuse, exhaustion, Host RAS calls, content-reuse revival and
guarded cross-page edges, in both invalidation walks and both icache-flush modes. The off arm
must keep the old dispatcher exits. No guest, ROM or media; no speed claim.
"""
import argparse, os, re, subprocess, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--output', type=Path)
a = p.parse_args()
out = a.output or Path(tempfile.mkdtemp(prefix='chain-veneer-'))
(out / 'home').mkdir(parents=True, exist_ok=True)
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
env = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
env.update(HOME=str(out / 'home'), NS_TEST_HEX='60000000', NS_TEST_DUMP='1', NS_TEST_JIT='1',
           NS_TEST_JIT_CHAIN_VENEER='1')
ON = ['direct', 'share', 'invalidate', 'backpatch', 'mixed-batch', 'reuse-slot', 'reset', 'call', 'revive',
      'revive-two', 'xl-guard', 'exhausted', 'large', 'small']
arms = (
    ('default', {}, ON),
    ('explicit-on', {'NS_JIT_CHAIN_VENEER': '1'}, ON),
    ('exhaustive-walk', {'NS_JIT_INVALIDATION_INDEXED': '0'}, ON),
    ('legacy-icache', {'NS_JIT_EXACT_ICACHE_FLUSH': '0'}, ON),
    ('reuse-off', {'NS_JIT_CONTENT_REUSE': '0'}, [c for c in ON if not c.startswith('revive')]),
    ('ras-off', {'NS_JIT_HOST_RAS': '0'}, [c for c in ON if c != 'call']),
    ('off', {'NS_JIT_CHAIN_VENEER': '0'}, ['off']),
)
for name, extra, cases in arms:
    q = subprocess.run([str(a.binary.resolve()), '--config', str(prefs)], env={**env, **extra},
                       capture_output=True, text=True, timeout=120)
    text = q.stdout + q.stderr
    (out / f'{name}.log').write_text(text)
    assert q.returncode == 0, (name, q.returncode, text[-2000:])
    assert '[JIT-CHAIN-VENEER-SELFTEST] PASS\n' in text and 'GPR3=00000001' in text, (name, text[-3000:])
    got = re.findall(r'\[JIT-CHAIN-VENEER-SELFTEST\] case=(\S+) PASS', text)
    assert got == cases, (name, got)
    want = '0' if name == 'off' else '1'
    source = 'env' if 'NS_JIT_CHAIN_VENEER' in extra else 'default'
    assert f'[JIT-CHAIN-VENEER] enabled={want} slots=16384 (NS_JIT_CHAIN_VENEER, #275; {source})' in text, name
    print(f'chain-veneer {name}: PASS ({len(cases)} cases)')
# A cache within B range has no pool and never reads the switch; the exit line must say so.
q = subprocess.run([str(a.binary.resolve()), '--config', str(prefs)],
                   env={**{k: v for k, v in env.items() if k != 'NS_TEST_JIT_CHAIN_VENEER'}, 'NS_JIT_CACHE_KB': '65536'},
                   capture_output=True, text=True, timeout=120)
(out / 'small-exit.log').write_text(q.stdout + q.stderr)
assert '[JIT-CHAIN-VENEER] exit enabled=unread(no-pool) made=0 ' in q.stdout + q.stderr, 'small-exit'
print(f'JIT far-link veneer fixture: PASS (logs {out})')
