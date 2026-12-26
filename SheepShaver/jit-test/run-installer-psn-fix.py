#!/usr/bin/env python3
"""#3245: installer PSN-publish compile hook on real generated code, in both switch states.

Asset-free, no boot. Runs the private NS_TEST_JIT_INSTALLER_PSN_FIX fixture
(installer-psn-fix-fixture.inc) with NS_NW_INSTALLER_PSN_FIX unset (default: on), =0 (off,
the stock control) and =yes (any other value: on). The fixture places Apple's 17 pinned
words and the loop tail before them in private RAM and executes JIT blocks for each loop
exit. Expected:
  on : the launched PSN reaches the caller's slot on every exit (timeout r31=-600, active
       time 0, both loop-tail entries, a stale pre-hook block), and the control path;
  off: only the control path (noErr with active time > 0) publishes; every other exit keeps
       the previous helper's PSN, which is the #3245 stall precondition.
Says nothing about the guest installer, its timing, XLATE frames (the tool unit test covers
the translated write and page cut) or the interpreter lanes, which never run the hook.
"""
import argparse, os, re, subprocess, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--output', type=Path)
a = p.parse_args()
binary = a.binary.resolve()
out = a.output or Path(tempfile.mkdtemp(prefix='installer-psn-fix-'))
out.mkdir(parents=True, exist_ok=True)
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
home = out / 'home'
home.mkdir(exist_ok=True)
clean = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
clean.update(HOME=str(home), NS_TEST_DUMP='1', NS_TEST_HEX='60000000', NS_TEST_JIT='1',
             NS_TEST_JIT_INSTALLER_PSN_FIX='1')
CASES = ('timeout', 'inactive', 'control', 'tail-timeout', 'tail-cancel', 'stale')
LINE = re.compile(r'\[INSTALL-PSN-FIX-SELFTEST\] case=(\S+) enabled=(-?\d) published=(\d) '
                  r'kept=(\d) .* (PASS|FAIL)$', re.M)


def run(name, switch, want_enabled, extra_env=None):
    env = dict(clean)
    if switch is not None:
        env['NS_NW_INSTALLER_PSN_FIX'] = switch
    if extra_env:
        env.update(extra_env)
    q = subprocess.run([str(binary), '--config', str(prefs)], env=env, capture_output=True,
                       text=True, timeout=120)
    text = q.stdout + q.stderr
    (out / f'{name}.log').write_text(text)
    assert q.returncode == 0, (name, q.returncode, text[-2000:])
    assert '[INSTALL-PSN-FIX-SELFTEST] PASS\n' in text, (name, text[-3000:])
    got = {m[1]: m.groups() for m in LINE.finditer(text)}
    assert set(got) == set(CASES), (name, sorted(got))
    for case, (_, enabled, published, kept, verdict) in got.items():
        assert verdict == 'PASS' and int(enabled) == want_enabled, (name, case, verdict, enabled)
        want_pub = want_enabled == 1 or case == 'control'
        assert (int(published), int(kept)) == ((1, 0) if want_pub else (0, 1)), (name, case)
    source = 'default' if switch is None else 'env'
    assert (f'[INSTALL-PSN-FIX] policy enabled={want_enabled} source={source} '
            'hook=aarch64-compile') in text, (name, 'policy receipt')
    summary = re.search(r'\[INSTALL-PSN-FIX\] summary boundary=exit enabled=(\d) .*applied=(\d+) '
                        r'.* status=(\S+)', text)
    assert summary, (name, 'exit summary')
    applied = text.count('[INSTALL-PSN-FIX] applied pc=')
    if want_enabled:
        # one application per case that compiles the anchor from a fresh seed
        assert applied == int(summary[2]) == 6 and summary[3] == 'applied', (name, applied, summary[0])
    else:
        assert applied == 0 and summary[3] == 'disabled', (name, applied, summary[0])
    blocks = re.search(r'blocks tail_insns=(\d+) anchor_insns=(\d+) ebb=(\d)', text)
    assert blocks, (name, text[-2000:])
    ebb_on = int(blocks[3]) == 1
    want_tail = (7 if want_enabled else 20) if ebb_on else 4
    want_anchor = 18 if ebb_on else (13 if want_enabled else 3)
    assert int(blocks[1]) == want_tail and int(blocks[2]) == want_anchor, (name, blocks.groups())
    print(f'PASS {name}: {len(CASES)} cases, enabled={want_enabled}, applied={applied}, '
          f'anchor block {blocks[2]} words (ebb={blocks[3]})')


run('default-on', None, 1)
run('off', '0', 0)
run('other-value-on', 'yes', 1)
run('ebb-off', None, 1, {'NS_JIT_SAME_PAGE_EBB': '0'})
print(f'PASS installer PSN fix fixture (logs: {out})')
