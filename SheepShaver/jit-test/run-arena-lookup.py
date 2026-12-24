#!/usr/bin/env python3
"""#2927 C4 stages 3b/3c: taken-bclr and taken-bcctr inline lookup of ARENA targets from ARENA sources.
Asset-free, no boot.

1. The private NS_TEST_JIT_ARENA_LOOKUP fixture (1 MiB mapped at the arena's executable alias,
   HEAVY base set for its duration): which exit the taken arm takes -- hit (branch to the arena
   target's chain entry) or today's exit -- for blr, bgelr cr2, blrl and bdnzlr arena sources
   and (3c) bctr, bgectr cr2, bctrl and bsoctrl cr2 (CTR/LR on hit and miss, odd CTR stays in C),
   under every pending spcflag (bit 11 = flush), the real flush requests
   (VM-shadow publish, XLATE alias re-check), every observer-mask bit class incl. the guest-ticks
   bit, range/PC kills, table flushes, incomplete entries, neighbours, targets one word outside the
   arena and in RAM; r24/x21 at the target equals the dispatcher's path; rollback emits main's
   pre-3b words; VM-shadow refusal; check_spcflags reaches the UI-AUTH service point; the guest-clock
   latch cases (#2995/#3003) on arena targets.  Each miss must advance exactly its reason counter.
2. Environments that must refuse every arena probe (NS_JIT_NO_CHAIN, NS_ICOUNT_EXACT=verify, a 68k
   dispatcher observer, the input-edge trace, NS_MACHINE=newclassic): the white-box kind check
   reads them and no arena site is emitted.
3. The shipped default: unset arms the arena probe ([JIT-ILOOKUP-ARENA] armed=1), and
   NS_JIT_JUMP_CACHE_ARENA=0 or NS_JIT_JUMP_CACHE=0 disarms it.
No guest, ROM or media; says nothing about speed or interrupt delivery in a boot.
"""
import argparse, os, re, subprocess, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--output', type=Path)
a = p.parse_args()
binary = a.binary.resolve()
here = Path(__file__).resolve().parent
out = a.output or Path(tempfile.mkdtemp(prefix='arena-lookup-'))
out.mkdir(parents=True, exist_ok=True)
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
home = out / 'home'
home.mkdir(exist_ok=True)
clean = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
clean.update(HOME=str(home), NS_USE_JIT='0', NS_TEST_DUMP='1')
FIXTURE = {'NS_TEST_HEX': '60000000', 'NS_TEST_JIT': '1', 'NS_TEST_JIT_ARENA_LOOKUP': '1'}


def run(extra):
    try:
        q = subprocess.run([str(binary), '--config', str(prefs)], env={**clean, **extra},
                           capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired as e:
        o = (e.stdout or b'') + (e.stderr or b'')
        return 'timeout', o.decode(errors='replace') if isinstance(o, bytes) else o
    return q.returncode, q.stdout + q.stderr


def died_in(text):
    running = [l.split('case=', 1)[1] for l in text.splitlines() if 'SELFTEST] RUNNING case=' in l]
    done = {l.split('case=', 1)[1] for l in text.splitlines() if 'SELFTEST] DONE case=' in l}
    open_cases = [c for c in running if c not in done]
    return open_cases[-1] if open_cases else None


# 0. source pins for what the fixture cannot drive (each names why)
src_root = here.parent / 'src'
def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)
jit = strip_comments('\n'.join(
    p.read_text() for p in sorted((src_root / 'kpx_cpu/src/cpu/jit/aarch64').glob('ppc-jit*.[ch]*'))
    if p.name != 'ppc-jit-fixtures.cpp'
))
i = jit.index('static inline bool jit_indirect_lookup_arena_site_ok(uint32_t pc, bool site_observed, bool bcctr')
body = jit[i:jit.index('\n}\n', i)]
for needle in ('MachineProfileIsNewClassic()', 'ns_m18_vm_shadow_active_flag != 0', 'ns_icount_verify()',
               'jit_compile_chaining_allowed()', 'ns_dispatch_68k_observers_armed()',
               'jit_input_edge_trace_enabled()', 'jit_pc_in_arena_emulator(pc)'):
    assert needle in body, ('arena site predicate lost a refusal', needle)
# the BTB fast path is gone (it chained past the mask and the flags test, ahead of the probe)
for gone in ('NS_JIT_BTB_FASTPATH', 'btb_fastpath', 'targets_7f80'):
    assert gone not in jit, ('BTB fast path still present', gone)
cpu = strip_comments((src_root / 'kpx_cpu/src/cpu/ppc/ppc-cpu.cpp').read_text())
k = cpu.index('bool powerpc_cpu::check_spcflags()')
chk = cpu[k:k + 6000]
assert 'SPCFLAG_CPU_UI_AUTH_REQUEST' not in cpu, 'no host-raised UI-AUTH spcflag (it broke early boot, #2927 C4 3b)'
print('arena-lookup source pins: PASS (arena refusals, BTB fast path deleted, no UI-AUTH spcflag)')

# 1. fixture
rc, text = run(FIXTURE)
(out / 'fixture.log').write_text(text)
dead = died_in(text)
assert dead is None, f'fixture process died (rc={rc}) during case {dead}: a probe followed an incomplete entry?'
assert rc == 0, (rc, text[-3000:])
fails = [l for l in text.splitlines() if 'SELFTEST] FAIL' in l]
assert '[JIT-ILOOKUP-ARENA-SELFTEST] PASS\n' in text, fails or text[-3000:]
for f in ('blr', 'bgelr', 'blrl', 'bdnzlr', 'bctr', 'bgectr', 'bctrl', 'bsoctrl'):
    assert f'[JIT-ILOOKUP-ARENA-SELFTEST] form={f} PASS' in text, f
for g in ('source kind', 'ram source', 'rollback', 'bcctr rollback', 'vm-shadow refusal',
          'ui-auth service point', 'clock stream', 'clock stream bcctr', 'clock control', 'clock chain',
          'clock bound', 'flat vs legacy', 'arena pin gprs', 'arena w3 fast'):
    assert f'[JIT-ILOOKUP-ARENA-SELFTEST] {g} PASS' in text, g
assert '[JIT-ILOOKUP-ARENA] arena_flat=1 (NS_JIT_JUMP_CACHE_ARENA_FLAT, #3493 Step 1; default)' in text, text[-2000:]
assert '[JIT-ARENA-PIN] armed=1 (NS_JIT_ARENA_PIN_GPRS, #3493 Step 2; default)' in text, text[-2000:]
assert '[JIT-ARENA-DISP-OPT] armed=1 (NS_JIT_ARENA_DISPATCH_OPT, #36 Wave 3; default)' in text, text[-2000:]
assert '[JIT-ARENA-BCCTR-FT] armed=1 (NS_JIT_ARENA_BCCTR_FT, #36 Wave 3; default)' in text, text[-2000:]
print('arena-lookup fixture: PASS (4 bclr + 4 bcctr forms; kind, RAM source, rollback words (3b, 3c), '
      'VM-shadow refusal, UI-AUTH service point, guest-clock stream (bclr, bcctr)/control/chain/bound, flat vs legacy, arena pin gprs, arena w3 fast)')

# 1b. #3493 Step 1 & Step 2: rollback switches (NS_JIT_JUMP_CACHE_ARENA_FLAT=0, NS_JIT_ARENA_PIN_GPRS=0) pass full fixture cleanly
rc_leg, text_leg = run({**FIXTURE, 'NS_JIT_JUMP_CACHE_ARENA_FLAT': '0'})
(out / 'fixture-legacy-flat0.log').write_text(text_leg)
assert rc_leg == 0 and '[JIT-ILOOKUP-ARENA-SELFTEST] PASS\n' in text_leg, (rc_leg, text_leg[-2000:])
assert '[JIT-ILOOKUP-ARENA] arena_flat=0 (NS_JIT_JUMP_CACHE_ARENA_FLAT, #3493 Step 1; env)' in text_leg, text_leg[-2000:]
print('arena-lookup flat=0 rollback fixture: PASS')

rc_pin0, text_pin0 = run({**FIXTURE, 'NS_JIT_ARENA_PIN_GPRS': '0'})
(out / 'fixture-legacy-pin0.log').write_text(text_pin0)
assert rc_pin0 == 0 and '[JIT-ILOOKUP-ARENA-SELFTEST] PASS\n' in text_pin0, (rc_pin0, text_pin0[-2000:])
assert '[JIT-ARENA-PIN] armed=0 (NS_JIT_ARENA_PIN_GPRS, #3493 Step 2; env)' in text_pin0, text_pin0[-2000:]
print('arena-lookup pin=0 rollback fixture: PASS')

rc_lrf0, text_lrf0 = run({**FIXTURE, 'NS_JIT_LR_FORWARD': '0'})
(out / 'fixture-legacy-lrf0.log').write_text(text_lrf0)
assert rc_lrf0 == 0 and '[JIT-ILOOKUP-ARENA-SELFTEST] PASS\n' in text_lrf0, (rc_lrf0, text_lrf0[-2000:])
assert '[JIT-LR-FWD] armed=0 (NS_JIT_LR_FORWARD, #36; env)' in text_lrf0, text_lrf0[-2000:]
print('arena-lookup lr-forward=0 rollback fixture: PASS')

rc_xlh0, text_xlh0 = run({**FIXTURE, 'NS_JIT_ARENA_XLATE_HOIST': '0'})
(out / 'fixture-legacy-xlh0.log').write_text(text_xlh0)
assert rc_xlh0 == 0 and '[JIT-ILOOKUP-ARENA-SELFTEST] PASS\n' in text_xlh0, (rc_xlh0, text_xlh0[-2000:])
assert '[JIT-ARENA-XL-HOIST] armed=0 (NS_JIT_ARENA_XLATE_HOIST, #36; env)' in text_xlh0, text_xlh0[-2000:]
print('arena-lookup arena-xlate-hoist=0 rollback fixture: PASS')

for env_k, marker in (
    ('NS_JIT_ARENA_DISPATCH_OPT', '[JIT-ARENA-DISP-OPT] armed=0 (NS_JIT_ARENA_DISPATCH_OPT, #36 Wave 3; env)'),
    ('NS_JIT_ARENA_BCCTR_FT', '[JIT-ARENA-BCCTR-FT] armed=0 (NS_JIT_ARENA_BCCTR_FT, #36 Wave 3; env)'),
):
    rc_w3, text_w3 = run({**FIXTURE, env_k: '0'})
    (out / f'fixture-rollback-{env_k.lower()}.log').write_text(text_w3)
    assert rc_w3 == 0 and '[JIT-ILOOKUP-ARENA-SELFTEST] PASS\n' in text_w3, (env_k, rc_w3, text_w3[-2000:])
    assert marker in text_w3, (env_k, text_w3[-2000:])
    print(f'arena-lookup {env_k}=0 rollback fixture: PASS')

# 1c. #3493 Step 1 & Step 2 + #36: required-RED mutation controls
FLAT_MUTANTS = (
    ('arena_flat_drop_inval_range', 'range-kill'),
    ('arena_flat_drop_inval_pc', 'pc-kill'),
    ('arena_flat_admit_incomplete', 'incomplete'),
    ('arena_flat_drop_flush', 'meta-flush'),
    ('pin_drop_codestart_preload', 'blr-hit'),
    ('pin_drop_post_ldp_store', 'blr-hit'),
    ('pin_drop_miss_store', 'flag-'),
    ('pin_drop_xlate_slow_store', 'pin-xlate-slow-store'),
    ('pin_update_form_slow_clobber', 'pin-update-form-slow-no-clobber'),
    ('pin_drop_blr_flush_or_materialize', 'dispatch-eq-miss'),
    ('pin_allow_cross_arena_chain', 'pin-cross-arena-refused'),
    ('lr_fwd_stale', 'lr-fwd-stale-bclr'),
    ('pin_drop_xl_preload', 'pin-xlate-1load-1store-hoist'),
    ('pin_drop_emulop_xl_reload', 'pin-emulop-handled-xl-reload'),
)
for mname, want_reason in FLAT_MUTANTS:
    rc_m, text_m = run({**FIXTURE, 'NS_TEST_JIT_ARENA_LOOKUP_MUTANT': mname})
    (out / f'mutant-{mname}.log').write_text(text_m)
    assert f'[JIT-ILOOKUP-ARENA-SELFTEST] mutant={mname} ' in text_m, (mname, text_m[-2000:])
    fails_m = [l for l in text_m.splitlines() if 'SELFTEST] FAIL reason=' in l and want_reason in l]
    assert fails_m and '[JIT-ILOOKUP-ARENA-SELFTEST] FAIL\n' in text_m, (mname, want_reason, rc_m, text_m[-2000:])
    print(f'arena-lookup mutant {mname}: RED as required ({fails_m[0]})')

# 2. refusing environments: no arena site may be emitted
for env in ({'NS_JIT_NO_CHAIN': '1'}, {'NS_ICOUNT_EXACT': 'verify'}, {'NS_DR_R24_RING': '1'},
            {'NS_PROBE_68K': '0x50000000'}, {'NS_JIT_INPUT_EDGE_TRACE': '1'},
            {'NS_MACHINE': 'newclassic'}):   # NewClassic: PkCountHook is per-dispatch, not masked
    key = next(iter(env))
    rc, text = run({**FIXTURE, **env})
    (out / f'refused.{key}.log').write_text(text)
    assert rc == 0, (key, rc, text[-2000:])
    assert '[JIT-ILOOKUP-ARENA-SELFTEST] refused-by-environment PASS' in text, (key, text[-3000:])
    print(f'arena-lookup refused under {key}: PASS (no arena site emitted)')

# 3. the shipped default and the rollback spellings (latched from the environment)
DEFAULT_PROBE = {'NS_TEST_HEX': '4e800020', 'NS_TEST_JIT': '1'}
# armed= is the arena bclr probe (3b), bcctr_armed= the arena bcctr probe (3c)
for env, armed, barmed in (({}, '1', '1'), ({'NS_JIT_JUMP_CACHE_ARENA': '0'}, '0', '0'),
                           ({'NS_JIT_JUMP_CACHE': '0'}, '0', '0'),
                           ({'NS_JIT_JUMP_CACHE_ARENA_BCCTR': '0'}, '1', '0')):
    rc, text = run({**DEFAULT_PROBE, **env})
    label = ','.join(f'{k}={v}' for k, v in env.items()) or 'unset'
    (out / f'default.{label}.log').write_text(text)
    line = next((l for l in text.splitlines() if l.startswith('[JIT-ILOOKUP-ARENA] phase=exit ')), '')
    assert rc == 0 and f' armed={armed} ' in line and f' bcctr_armed={barmed} ' in line, (label, text[-2000:])
    print(f'arena-lookup default: {label} -> armed={armed} bcctr_armed={barmed} PASS')
