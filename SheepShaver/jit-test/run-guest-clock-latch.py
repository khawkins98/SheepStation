#!/usr/bin/env python3
"""#2927 C4 step 3a: the guest Ticks producer latch does not depend on C-dispatch frequency.

Asset-free, no boot.
1. The private NS_TEST_JIT_GUEST_CLOCK_LATCH fixture (fake 4 MiB ROM at 0x50000000): with a
   producer PC published and the latch unseen, every entry by an inline-hit route (the stage-2
   probe from RAM and ROM sources, blr and bctr; the stand-in for stage 3's arena probe) falls
   back to the C dispatcher's latch until r24 equals the producer, the latch fires exactly once,
   the route bit NS_DOBS_GUEST_TICKS clears through the real settle and later entries hit; wrong
   PCs never fire; with no producer nothing changes; direct chains and stage-1 fall-throughs
   (which read no mask, as on main) neither fire nor clear; the dispatcher's cold-path predicate
   keeps the bit alone hot and sends a stale or unwanted bit cold; with the bit forced clear a
   hit hides the producer (the failure the bit prevents).
2. Source pins for what the fixture cannot drive: both production publications arm the bit, and
   the three dispatcher tests use the predicate.
Says nothing about boot timing, the tick thread's OWNER claim, or the stage-3 arena probe.
"""
import argparse, os, re, subprocess, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--output', type=Path)
a = p.parse_args()
binary = a.binary.resolve()
here = Path(__file__).resolve().parent
out = a.output or Path(tempfile.mkdtemp(prefix='guest-clock-latch-'))
out.mkdir(parents=True, exist_ok=True)
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
home = out / 'home'
home.mkdir(exist_ok=True)
clean = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
clean.update(HOME=str(home), NS_USE_JIT='0', NS_TEST_DUMP='1')
FIXTURE = {'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1', 'NS_TEST_JIT_GUEST_CLOCK_LATCH': '1'}

src_root = here.parent / 'src'


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


# 0. source pins
rp = strip_comments((src_root / 'rom_patches.cpp').read_text())
# every non-zero producer write is the publication helper's, and the helper arms the bit next
pubs = [m for m in re.finditer(r'\bg_guest_ticks_instruction_r24\s*=(?!=)\s*([^;]*);', rp)
        if m.group(1).strip() not in ('0', '0u')]
assert len(pubs) == 1 and pubs[0].group(1).strip() == 'r24', ('one write, inside the helper', len(pubs))
helper = rp[rp.index('void ns_publish_guest_ticks_producer(uint32 r24)'):]
helper = helper[:helper.index('\n}\n')]
assert 'ns_dispatch_observe_arm(NS_DOBS_GUEST_TICKS);' in helper.split('g_guest_ticks_instruction_r24 = r24;', 1)[1]
assert rp.count('ns_publish_guest_ticks_producer(') == 3, 'helper definition + the two PatchROM publications'
cpu = strip_comments((src_root / 'kpx_cpu/src/cpu/ppc/ppc-cpu.cpp').read_text())
# the cold decision is taken once per dispatch (after each second mask load) and reused after the
# block: the latch flips its input inside the dispatch (fixture case predicate-flips-at-fire)
assert cpu.count('dobs_cold = ns_dispatch_observe_cold(dobs);') == 2, 'both dispatch sites latch the decision'
assert cpu.count('if (dobs_cold)') == 3, 'site 1, site 2 and the post-block test reuse it'
assert 'if (ns_dispatch_observe_cold(' not in cpu, 'a dispatcher test re-evaluates the predicate'
assert not re.search(r'if \(__builtin_expect\(dobs != 0, false\)\)', cpu), 'a dispatcher test bypasses the predicate'
pred = cpu[cpu.index('static inline __attribute__((always_inline)) bool ns_dispatch_observe_cold'):]
pred = pred[:pred.index('\n}\n')]
for cond in ('dobs == NS_DOBS_GUEST_TICKS', 's_guest_ticks_unseen', 'g_guest_ticks_instruction_r24 != 0',
             '!s_guest_ticks_route_abandoned'):
    assert cond in pred, ('predicate lost a condition', cond)
# the bound is checked from the dispatcher, and READY reports an unfired latch
assert '(void)ns_guest_ticks_route_check(jit_block_count);' in cpu
assert 'ns_guest_ticks_unfired_warn("ready", jit_block_count);' in cpu
print('guest-clock-latch source pins: PASS (one publication helper arms, dispatch decision latched, bound + READY warn wired)')

# 1. fixture
try:
    q = subprocess.run([str(binary), '--config', str(prefs)], env={**clean, **FIXTURE},
                       capture_output=True, text=True, timeout=120)
    rc, text = q.returncode, q.stdout + q.stderr
except subprocess.TimeoutExpired as e:
    rc, text = 'timeout', ((e.stdout or b'') + (e.stderr or b'')).decode(errors='replace')
(out / 'fixture.log').write_text(text)
fails = [l for l in text.splitlines() if 'SELFTEST] FAIL' in l]
assert rc == 0 and '[GUEST-CLOCK-LATCH-SELFTEST] PASS\n' in text, (rc, fails or text[-3000:])
for s in ('ram-blr', 'ram-bctr', 'rom-blr', 'rom-bctr'):
    assert f'[GUEST-CLOCK-LATCH-SELFTEST] src={s} stream PASS' in text, s
for case in ('wrong-pc PASS', 'no-producer PASS', 'chain/fall-through PASS', 'release PASS', 'bound PASS',
             'predicate PASS',
             'control (no bit: hit hides the producer) PASS'):
    assert f'[GUEST-CLOCK-LATCH-SELFTEST] {case}' in text, case
# the latch's own receipt: once per stream source + routes, release, bound and predicate cases
n = text.count('[GUEST-CLOCK] producer-reached ')
assert n == 8, ('producer-reached receipts', n)
assert 'OWNER=guest' not in text, 'a receipt other than the tick thread claim names OWNER=guest'
w = [l for l in text.splitlines() if l.startswith('[GUEST-CLOCK] WARN latch-unfired ')]
assert len(w) == 2 and 'when=route-abandoned' in w[0] and 'route_bit=abandoned' in w[0], w
assert 'when=exit' in w[1] and 'route_bit=abandoned' in w[1], ('exit WARN for an unfired latch', w)
late = [l for l in text.splitlines() if l.startswith('[GUEST-CLOCK] producer-reached ') and 'route_bit=abandoned-earlier' in l]
assert len(late) == 1, ('a latch firing after the bound must say so', late)
assert 'route_bit=KEPT' not in text, 'settle kept the route bit after the latch fired'
print(f'guest-clock-latch fixture: PASS (4 hit-route sources, wrong-pc, no-producer, chain/fall-through, '
      f'release, bound, predicate, control; {n} latch receipts) log={out / "fixture.log"}')
