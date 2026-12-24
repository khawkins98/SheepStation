#!/usr/bin/env python3
"""#2967: deferred JIT flush requests wake the dispatcher.  Asset-free, no boot.

1. The private NS_TEST_JIT_FLUSH_WAKE fixture: for every latch setter (VM-shadow publish, S1a
   activation, XLATE arming and alias re-check, the MMIO-registry hook, NK-split, vec-gate,
   flat-map census lane), driven through its own request function: the wake bit is raised,
   a stage-1 (#2952) not-taken chained exit to a block translated before the request returns
   to the dispatcher, a nested check_spcflags keeps the wake while the latch is pending, the
   production consumer (dispatcher latch consumer, XLATE fetch class; S1a: its reset) clears
   the latch and flushes before any block runs again, the next boundary clears the wake, and
   chaining resumes.  Also the JIT-off rule, the rejoin predicate and a two-thread stress case.  A direct chain is
   pinned as the documented residual (it tests no flag).
2. Placement: each production call site calls its request function (source text; the fixture
   cannot drive a production caller such as ns_xlate_try_arm), and no latch is stored outside
   the shared request.
No guest, ROM or media; says nothing about whether a boot ever makes a request under
generated code (the [JIT-FLUSH-WAKE] receipt counts that).
"""
import argparse, os, re, subprocess, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
a = p.parse_args()
here = Path(__file__).resolve().parent
src = here.parent / 'src'
out = Path(tempfile.mkdtemp(prefix='flush-wake-'))
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
(out / 'home').mkdir()
env = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
env.update(HOME=str(out / 'home'), NS_USE_JIT='0', NS_TEST_DUMP='1', NS_TEST_HEX='60000000',
           NS_TEST_JIT='1', NS_TEST_JIT_FLUSH_WAKE='1')
q = subprocess.run([str(a.binary.resolve()), '--config', str(prefs)], env=env,
                   capture_output=True, text=True, timeout=120)
text = q.stdout + q.stderr
(out / 'fixture.log').write_text(text)
fails = [l for l in text.splitlines() if 'SELFTEST] FAIL' in l]
assert q.returncode == 0, (q.returncode, fails or text[-2000:])
assert '[JIT-FLUSH-WAKE-SELFTEST] PASS\n' in text, fails or text[-3000:]
setters = ('vm_shadow', 'vec_gate', 'fl', 's1a', 'xl_arm', 'xl_alias', 'xl_mmio')
for s in setters:
    assert f'[JIT-FLUSH-WAKE-SELFTEST] setter={s} PASS' in text, s
for i, s in ((0, 'vm_shadow'), (1, 's1a'), (2, 'xl_arm'), (3, 'xl_alias'), (4, 'xl_mmio'), (6, 'vec_gate'), (7, 'fl')):
    mm = re.search(r'\[JIT-FLUSH-WAKE\] phase=selftest-' + s + r' .* pending_mask=(0x[0-9a-f]+)', text)
    assert mm and int(mm.group(1), 16) == 1 << i, ('pending_mask does not name the pending latch', s, mm and mm.group(1))
for case in ('jit-off lane', 'two-thread stress'):
    assert f'[JIT-FLUSH-WAKE-SELFTEST] {case}' in text and f'{case}' in text, case
m = re.search(r'\[JIT-FLUSH-WAKE\] phase=exit requests\{([^}]*)\} .* pending_mask=(0x[0-9a-f]+)', text)
# One request per setter case, plus the JIT-off case (xl_arm) and 20000 stress rounds (xl_mmio).
want = 'vm_shadow=1 s1a=1 xl_arm=2 xl_alias=1 xl_mmio=20001 nks=0 vec_gate=1 fl=1'
assert m and m.group(1) == want, ('receipt request counts', m and m.group(1))
assert m.group(2) == '0x00', ('a latch is still pending at exit', m.group(2))
print(f'flush-wake fixture: PASS ({len(setters)} setters with their production consumers (S1a: reset); '
      'JIT-off lane; rejoin predicate; two-thread stress; receipt counts and pending_mask=0x00)')


def strip_comments(t):
    t = re.sub(r'/\*.*?\*/', '', t, flags=re.S)
    return re.sub(r'//[^\n]*', '', t)


def body(text, head):
    """The definition of `head` (skips forward declarations)."""
    i = text.index(head)
    while not text[i + len(head):].lstrip(' \t').startswith(('\n{', '{')):
        i = text.index(head, i + 1)
    return text[i:text.index('\n}\n', i)]


# 2a. no latch is stored with a non-zero value except through ns_jit_flush_latch_request
LATCHES = ('ns_m18_vm_shadow_jit_flush_pending', 'ns_s1_cache_flush_pending', 's_xl_jit_flush_pending',
           's_xl_mmio_changed', 'ns_vec_gate_jit_flush_pending',
           'ns_fl_jit_flush_pending')
direct = []
for path in list(src.rglob('*.cpp')) + list(src.rglob('*.h')) + list(src.rglob('*.inc')):
    if path.name.endswith('-fixture.inc'):
        continue
    t = strip_comments(path.read_text(errors='replace'))
    for name in LATCHES:
        for mm in re.finditer(r'\b' + name + r'\s*=\s*([^=;][^;]*);', t):
            if mm.group(1).strip() not in ('0', '0u'):
                direct.append(f'{path.name}: {mm.group(0)}')
        for mm in re.finditer(r'__atomic_store_n\(\s*&' + name + r'\s*,\s*([^,]+),', t):
            if mm.group(1).strip() not in ('0', '0u'):
                direct.append(f'{path.name}: {mm.group(0)}')
assert not direct, ('latch set without ns_jit_flush_latch_request', direct)
# 2b. each production setter calls its request function
mu = strip_comments((src / 'Unix/machine_restart.cpp').read_text())
ex = strip_comments((src / 'kpx_cpu/src/cpu/ppc/ppc-execute.cpp').read_text())
gl = strip_comments((src / 'kpx_cpu/sheepshaver_glue.cpp').read_text())
cp = strip_comments((src / 'kpx_cpu/src/cpu/ppc/ppc-cpu.cpp').read_text())
placements = [
    ('S1a activation', 'ns_s1_request_jit_flush();' in body(mu, 'bool ns_s1_activate_now(void)')),
    ('XLATE arming', 'ns_xlate_request_jit_flush(1u);' in body(ex, 'bool ns_xlate_try_arm(uint32 msr, uint32 pc, const char *lane)')),
    ('XLATE alias re-check', 'ns_xlate_request_jit_flush(2u);' in body(ex, 'void ns_xlate_flush(const char *why)')),
    ('MMIO registry hook', 'ns_jit_flush_latch_request(&s_xl_mmio_changed' in body(ex, 'static void ns_xlate_mmio_registry_hook(void)')),
    ('flat-map census lane', 'ns_fl_request_jit_flush();' in ex),
    ('vec-gate disarm', 'ns_vec_gate_request_jit_flush();' in body(cp, 'void powerpc_cpu::execute_vec_gated(uint32 opcode)')),
]
missing = [n for n, ok in placements if not ok]
assert not missing, ('setter does not call its request', missing)
print(f'flush-wake placement: PASS ({len(placements)} production call sites; no direct latch store)')
