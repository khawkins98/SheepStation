#!/usr/bin/env python3
"""#2927 C4 stage 1: not-taken conditional bclr/bcctr fall-through. Asset-free, no boot.

1. The private NS_TEST_JIT_INDIRECT_FALLTHROUGH fixture: which exit the not-taken arm takes
   (chained, or today's dispatcher exit when a flag is pending), per form, plus the
   deferred-link and disabled-latch cases.
2. The ft_* vectors from run.sh, interpreter versus JIT, with the fall-through on (default)
   and off (NS_JIT_INDIRECT_FALLTHROUGH=0): every REGDUMP must equal the interpreter's.
3. Liveness of the mechanism in the vectors themselves: the ft_loop_* vectors must need
   fewer native block calls with the fall-through on than off (the not-taken arm chains
   instead of returning to the harness loop). Equal counts would mean the vectors passed
   without exercising the new exit.
4. With NS_DR_R24_RING, NS_PROBE_68K or NS_M18_SYSTRAJ armed the loops fall back to the old exit.
No guest, ROM or media; says nothing about speed or interrupt delivery in a boot.
"""
import argparse, os, re, subprocess, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--output', type=Path)
p.add_argument('--vectors-only', action='store_true',
               help='skip the fixture (mutation checks: do the vectors alone catch it?)')
a = p.parse_args()
binary = a.binary.resolve()
here = Path(__file__).resolve().parent
out = a.output or Path(tempfile.mkdtemp(prefix='indirect-ft-'))
out.mkdir(parents=True, exist_ok=True)
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
home = out / 'home'
home.mkdir(exist_ok=True)
clean = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
clean.update(HOME=str(home), NS_USE_JIT='0', NS_TEST_DUMP='1')


def run(extra):
    q = subprocess.run([str(binary), '--config', str(prefs)], env={**clean, **extra},
                       capture_output=True, text=True, timeout=120)
    return q.returncode, q.stdout + q.stderr


# 1. fixture
rc, text = (0, '') if a.vectors_only else run({'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1',
                'NS_TEST_JIT_INDIRECT_FALLTHROUGH': '1'})
(out / 'fixture.log').write_text(text)
assert a.vectors_only or rc == 0, (rc, text[-2000:])
forms = ('bcctr', 'bcctrl', 'bclr', 'bclrl', 'bdnzlr')
if not a.vectors_only:
    fails = [l for l in text.splitlines() if 'SELFTEST] FAIL' in l]
    assert '[JIT-NOTTAKEN-FT-SELFTEST] PASS\n' in text, fails or text[-3000:]
    for f in forms:
        for case in ('chain/pending/irq-bits/taken', 'deferred', 'disabled'):
            assert f'[JIT-NOTTAKEN-FT-SELFTEST] form={f} {case} PASS' in text, (f, case)
    print(f'indirect-ft fixture: PASS ({len(forms)} forms x 3 case groups)')

# 2./3. vectors
src = (here / 'run.sh').read_text()
vectors = re.findall(r'^T_(ft_[a-z0-9_]+)="([0-9A-Fa-f ]+)"$', src, re.M)
assert len(vectors) >= 30, len(vectors)


def regdump(text):
    lines = [l for l in text.splitlines() if l.startswith('REGDUMP:')]
    return lines[0] if len(lines) == 1 else None


def native_blocks(text):
    m = re.search(r'NS_TEST_JIT: native blocks executed=(\d+) reached_sentinel=1', text)
    return int(m.group(1)) if m else None


loops = {}
for name, hexwords in vectors:
    _, ref = run({'NS_TEST_HEX': hexwords})
    want = regdump(ref)
    assert want, (name, 'interpreter produced no REGDUMP')
    for arm, extra in (('on', {}), ('off', {'NS_JIT_INDIRECT_FALLTHROUGH': '0'})):
        _, got = run({'NS_TEST_HEX': hexwords, 'NS_TEST_JIT': '1', **extra})
        (out / f'{name}.{arm}.log').write_text(got)
        n = native_blocks(got)
        assert n is not None, (name, arm, 'JIT arm did not reach the sentinel natively')
        assert regdump(got) == want, (name, arm, 'REGDUMP differs from the interpreter')
        if name.startswith('ft_loop_'):
            loops.setdefault(name, {})[arm] = n
for name, n in sorted(loops.items()):
    assert n['on'] < n['off'], (name, n)
    print(f'{name}: native block calls on={n["on"]} off={n["off"]} (chained not-taken arm)')

# 4. A dispatcher-keyed 68k observer keeps the old exit (decided at compile time): with one
#    armed, the loops need exactly as many native block calls as with the switch off.
src_by_name = dict(vectors)
for obs in ({'NS_DR_R24_RING': '1'}, {'NS_PROBE_68K': '0x50000000'},
            {'NS_M18_SYSTRAJ': '68000000:68100000'}):
    for name in sorted(loops):
        _, ref = run({'NS_TEST_HEX': src_by_name[name]})
        _, got = run({'NS_TEST_HEX': src_by_name[name], 'NS_TEST_JIT': '1', **obs})
        key = next(iter(obs))
        (out / f'{name}.{key}.log').write_text(got)
        assert regdump(got) == regdump(ref), (name, key, 'REGDUMP differs from the interpreter')
        assert native_blocks(got) == loops[name]['off'], (name, key, native_blocks(got), loops[name])
        print(f'{name} with {key} armed: native block calls {native_blocks(got)} = off (old exit kept)')
print(f'indirect-ft vectors: PASS ({len(vectors)} vectors x on/off, equal to the interpreter; logs {out})')
