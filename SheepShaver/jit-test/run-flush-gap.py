#!/usr/bin/env python3
"""#2967: NS_JIT_FLUSH_GAP_CENSUS counting fixture.  Asset-free, no boot.

Runs the private NS_TEST_JIT_FLUSH_GAP fixture (src/kpx_cpu/src/cpu/jit/aarch64/
flush-gap-fixture.inc): real compiler and generated code with the census codegen forced on, a
compiled `mtspr sdr1` whose inline bridge makes the XLATE alias request from generated code, the
real XLATE consumer and the real census core.  It asserts every count exactly:
  inert             census off: no census word in a compiled block; on: exactly 3 counter
                    sequences; off again: the same words as the first off compile; the C switch
                    off leaves the census state untouched
  flush-direct      request from generated code (jit_direct), 2 x (3 bodies, 2 chains), flush:
                    window 6/4, exposed and exact, SDR1 trigger old/new, net changed
  noop-nested       request under a (synthetic) nested execute(), same-value SDR1 rewrite, a
                    poll-less block counted, IR=0 does not consume, no-op re-check: window 7/5,
                    not exposed, net same
  c-bounce-coalesce request from C, an entry-poll return is neither an entry nor a chain, a
                    coalesced re-request, a flush with an empty window is not exposed, a mapping
                    write is the trigger of the alias request only
  flush-bound       a flush whose window holds a compile: exposed, as a bound (not exact)
  flush-one-entry   a flush whose window holds exactly one entry: exposed and exact
The inert case also pins the off-path words to a capture from origin/main (not a self-compare).
Plus the histogram bucket edges.
Then the receipt lines the fixture printed are parsed with the same field names a boot uses.
Says nothing about any boot (the [JIT-FLUSH-GAP] receipt of a census boot does that).
"""
import argparse, os, re, subprocess, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
a = p.parse_args()
out = Path(tempfile.mkdtemp(prefix='flush-gap-'))
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
(out / 'home').mkdir()
env = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
# off1 pins the shipping default `clamp` guest-clock prologue (which includes the
# `ns_guest_clock_armed()` checkpoint poll), whereas NS_TEST_HEX* defaults unset NS_GUEST_CLOCK to `host`.
env.update(HOME=str(out / 'home'), NS_USE_JIT='0', NS_TEST_DUMP='1', NS_TEST_HEX='60000000',
           NS_TEST_JIT='1', NS_TEST_JIT_FLUSH_GAP='1', NS_GUEST_CLOCK='clamp')
q = subprocess.run([str(a.binary.resolve()), '--config', str(prefs)], env=env,
                   capture_output=True, text=True, timeout=120)
text = q.stdout + q.stderr
(out / 'fixture.log').write_text(text)
fails = [l for l in text.splitlines() if 'SELFTEST] FAIL' in l]
assert q.returncode == 0, (q.returncode, fails or text[-2000:])
assert not fails, fails
for case in ('inert', 'flush-direct', 'noop-nested', 'c-bounce-coalesce', 'flush-bound', 'flush-one-entry'):
    assert re.search(r'\[JIT-FLUSH-GAP-SELFTEST\] case=' + case + r' .*PASS', text), (case, text[-3000:])
assert '[JIT-FLUSH-GAP-SELFTEST] PASS\n' in text, text[-3000:]
# The census was switched on only inside the fixture: the env var was never set, so the ARMED
# line must be absent (the switch is latched from the environment, not from the fixture).
assert '[JIT-FLUSH-GAP] ARMED' not in text, 'census armed without NS_JIT_FLUSH_GAP_CENSUS'
# Receipt (state after cases 3-5): the alias window was a C request consumed as a no-op with an
# empty window; vec_gate requested four times (one coalesced), flushed with an empty window, then
# with a 3-entry window that held a compile (exposed, not exact), then with a 1-entry window
# (exposed, exact).
m = re.search(r'\[JIT-FLUSH-GAP\] phase=selftest-gap id=xl_alias requests=1 inner\{c=1 jit_direct=0 '
              r'jit_nested=0 foreign=0 walk_limit=0\} .* consumed=1 orphan=0 open=0 '
              r'change\{noop=1 flush=0 mirror=0\} win_entries\{0=1 ', text)
assert m, ('xl_alias receipt line', [l for l in text.splitlines() if 'id=xl_alias' in l])
m = re.search(r'\[JIT-FLUSH-GAP\] phase=selftest-gap id=vec_gate requests=4 .* rerequests=1 consumed=3 '
              r'.* change\{noop=0 flush=3 mirror=0\} win_entries\{0=1 1=1 2-10=1 .* exposed=2 exposed_exact=1 '
              r'exposed_entries=4 ', text)
assert m, ('vec_gate receipt line', [l for l in text.splitlines() if 'id=vec_gate' in l])
m = re.search(r'\[JIT-FLUSH-GAP\] phase=selftest-gap verdict=(\S+) flush_consumptions=3 noop_consumptions=1 '
              r'exposed=2 exposed_exact=1', text)
assert m and m.group(1) == 'STALE-BLOCK-RAN-PROVEN', ('verdict line', m and m.group(0))
w = re.search(r'case=inert words_off=(\d+) words_on=(\d+)', text)
print(f'flush-gap fixture: PASS (6 cases and bucket edges; off words pinned to origin/main; inert off/on/off words {w.group(1)}/{w.group(2)}/{w.group(1)}; '
      'window counts, classification, exposure and receipt asserted exactly)')
