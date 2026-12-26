#!/usr/bin/env python3
"""#2601 content-validated reuse: asset-free native lifecycle fixture, no boot.

Runs the private NS_TEST_JIT_CONTENT_REUSE fixture under NS_JIT_CONTENT_REUSE=0
(control/rollback), =1 (treatment) and =shadow (comparator), in both invalidation
walks, and checks the default (unset -> on since 2026-10-25), the observer refusal
and malformed-value rules, and the coupled block-pool default (524288 when reuse is
effectively on, 131072 when off, explicit NS_JIT_BLOCK_POOL always wins). No guest,
ROM or media; no speed claim.
"""
import argparse, json, os, re, subprocess, sys, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--output', type=Path)
a = p.parse_args()
binary = a.binary.resolve()
out = a.output or Path(tempfile.mkdtemp(prefix='content-reuse-'))
out.mkdir(parents=True, exist_ok=True)
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
home = out / 'home'
home.mkdir(exist_ok=True)
base = dict(NS_TEST_HEX='60000000', NS_TEST_DUMP='1', NS_TEST_JIT='1', NS_TEST_JIT_CONTENT_REUSE='1')
clean = {k: v for k, v in os.environ.items()
         if not k.startswith('NS_') and not k.startswith('JIT_SELFTEST_')}
clean['HOME'] = str(home)
cases = []
CASES = ('positive', 'bytes', 'occupancy', 'generation', 'mmio', 'context', 'retarget', 'xlate-s1',
         'dma-inval', 'refill-remap-alias', 'host-reg-preserve')


def run(name, extra, effective, pool=None, pool_source=None):
    env = {**base, **extra}
    q = subprocess.run([str(binary), '--config', str(prefs)], env={**clean, **env},
                       capture_output=True, text=True, timeout=120)
    text = q.stdout + q.stderr
    (out / (name + '.log')).write_text(text)
    assert q.returncode == 0, (name, q.returncode)
    assert '[JIT-CONTENT-REUSE-SELFTEST] PASS\n' in text, (name, text[-2000:])
    assert 'GPR3=00000001' in text, name
    for case in CASES:
        assert f'[JIT-CONTENT-REUSE-SELFTEST] case={case} ' in text, (name, case)
    assert '[JIT-CONTENT-REUSE-SELFTEST] case=refill-no-flush [OBSERVATIONAL] ' in text, (name, 'obs')
    if os.uname().sysname == 'Darwin' and os.uname().machine == 'arm64':
        assert '[JIT-CONTENT-REUSE-SELFTEST] case=mmio-guest-boundary host_page=0x4000 fast_and_slow=PASS' in text, (
            name, 'mmio-guest-boundary')
    banner = re.search(r'\[JIT-CONTENT-REUSE\] requested=\S+ effective=(\S+)', text)
    assert banner, (name, 'reuse banner is unconditional')
    got = banner[1]
    assert got == effective, (name, 'effective', got, effective)
    pr = re.search(r'/ \d+ pool \(effective (\d+) source=(\S+) content_reuse=(\S+)\)', text)
    assert pr, (name, 'pool receipt')
    assert pr[3] == effective, (name, 'pool receipt reuse', pr[3])
    want_pool = pool if pool is not None else (131072 if effective == '0' else 524288)
    want_src = pool_source or ('default' if effective == '0' else 'default-reuse')
    assert (int(pr[1]), pr[2]) == (want_pool, want_src), (name, 'pool', pr[1], pr[2], want_pool, want_src)
    m = re.search(r'case=positive cycles=(\d+) hits=(\d+) shadow_match=(\d+) PASS', text)
    assert m, name
    n = int(m[1])
    assert int(m[2]) == (n if effective == '1' else 0), (name, 'hits')
    assert int(m[3]) == (n if effective == 'shadow' else 0), (name, 'shadow_match')
    if effective != '0':
        s = re.search(r'\[JIT-CONTENT-REUSE\] mode=\S+ .* lookups=(\d+) reuse_hit=(\d+) reuse_miss=(\d+)', text)
        assert s, (name, 'exit summary')
        if effective == 'shadow':
            sh = re.search(r'shadow would_hit=(\d+) shadow_match=(\d+) shadow_mismatch=(\d+)', text)
            assert sh and int(sh[3]) == 0 and int(sh[1]) == int(sh[2]), (name, 'shadow')
            assert int(s[1]) == int(s[2]) + int(s[3]) + int(sh[1]), (name, 'conservation')
        else:
            assert int(s[1]) == int(s[2]) + int(s[3]), (name, 'conservation')
    else:
        assert '[JIT-CONTENT-REUSE] mode=' not in text, (name, 'off emits no summary')
    cases.append(dict(name=name, status='PASS', effective=effective))


for indexed in ('0', '2'):
    for mode, eff in (('0', '0'), ('1', '1'), ('shadow', 'shadow')):
        run(f'm{indexed}-{mode}', {'NS_JIT_INVALIDATION_INDEXED': indexed, 'NS_JIT_CONTENT_REUSE': mode}, eff)
run('default-unset', {}, '1')
assert 'source=default ' in (out / 'default-unset.log').read_text(), 'default source receipt'
run('rollback-0', {'NS_JIT_CONTENT_REUSE': '0'}, '0')
assert 'source=env ' in (out / 'rollback-0.log').read_text(), 'rollback source receipt'
run('literal-empty', {'NS_JIT_CONTENT_REUSE': ''}, '1')
for spelling in ('true', '01', ' 1', 'Shadow', 'on'):
    run('literal-' + repr(spelling), {'NS_JIT_CONTENT_REUSE': spelling}, '0')
# Explicit pool always wins, in both directions and with reuse on or off.
run('pool-explicit-rollback', {'NS_JIT_BLOCK_POOL': '131072'}, '1', 131072, 'env')
run('pool-explicit-reuse-off', {'NS_JIT_CONTENT_REUSE': '0', 'NS_JIT_BLOCK_POOL': '200000'}, '0', 200000, 'env')
run('pool-invalid-falls-back', {'NS_JIT_BLOCK_POOL': 'x'}, '1')
for key, value in (('NS_JIT_PROFILE', str(out / 'profile')), ('NS_JIT_FATAL_MAP', '1'),
                   ('NS_JIT_PHASE_LEDGER', '1'), ('NS_JIT_INVALIDATION_SHADOW_AUDIT', '1'),
                   ('NS_JIT_DUMP_ARM64', '0x10300000'), ('NS_JIT_CHAIN_WATCH', '0x10300100'),
                   ('NS_JIT_COMPILE_CENSUS', '1')):
    for mode in (None, '1', 'shadow'):
        extra = {key: value} if mode is None else {'NS_JIT_CONTENT_REUSE': mode, key: value}
        if key == 'NS_JIT_INVALIDATION_SHADOW_AUDIT':
            extra['NS_JIT_INVALIDATION_INDEXED'] = '2'
        run(f'refusal-{key}-{mode}', extra, '0')
        text = (out / f'refusal-{key}-{mode}.log').read_text()
        assert f'refused_by={key}' in text, (key, mode)

# Explicit negative-control mutants: each injected defect must cause the fixture to FAIL
# with GPR3=00000000 and the expected reason tag.
MUTANTS = [
    ('dma-skip-overlap',   {'JIT_SELFTEST_DMA_MUTANT': 'skip-overlap-inval'},     'FAIL reason=dma:overlap-updated-marker'),
    ('dma-coarse-page',    {'JIT_SELFTEST_DMA_MUTANT': 'coarse-page-inval'},      'FAIL reason=dma:non-overlap-no-avoidable-inval'),
    ('dma-skip-page2',     {'JIT_SELFTEST_DMA_MUTANT': 'skip-page2-inval'},       'FAIL reason=dma:page-cross-updated-markers'),
    ('alias-skip-inval',   {'JIT_SELFTEST_ALIAS_MUTANT': 'skip-alias-inval'},     'FAIL reason=alias:refill-alias-updated-marker'),
    ('alias-stale-remap',  {'JIT_SELFTEST_ALIAS_MUTANT': 'stale-remap-key'},      'FAIL reason=alias:remap-stale-target-refused'),
    ('host-reg-x23',       {'JIT_SELFTEST_HOST_REG_MUTANT': 'clobber-x23'},       'FAIL reason=host-reg:mutant-x23:x23'),
    ('host-reg-d11',       {'JIT_SELFTEST_HOST_REG_MUTANT': 'clobber-d11'},       'FAIL reason=host-reg:mutant-d11:d11'),
    ('host-reg-bypass-d',  {'JIT_SELFTEST_HOST_REG_MUTANT': 'bypass-invoke-dreg'}, 'FAIL reason=host-reg:ordinary:d'),
]
if os.uname().sysname == 'Darwin' and os.uname().machine == 'arm64':
    MUTANTS += [
        ('mmio-double-off',  {'JIT_SELFTEST_MMIO_BOUNDARY_MUTANT': 'double-offset'}, 'FAIL reason=mmio-boundary:cold-load-exact-addr-order-count'),
        ('mmio-wrong-end',   {'JIT_SELFTEST_MMIO_BOUNDARY_MUTANT': 'wrong-endian'},  'FAIL reason=mmio-boundary:cold-load-exact-addr-order-count'),
        ('mmio-dup-cb',      {'JIT_SELFTEST_MMIO_BOUNDARY_MUTANT': 'dup-callback'},  'FAIL reason=mmio-boundary:fast-thunk-load-exact-addr-order-count'),
    ]

for mname, menv, want_reason in MUTANTS:
    q = subprocess.run([str(binary), '--config', str(prefs)], env={**clean, **base, **menv},
                       capture_output=True, text=True, timeout=120)
    text = q.stdout + q.stderr
    (out / f'mutant-{mname}.log').write_text(text)
    assert '[JIT-CONTENT-REUSE-SELFTEST] FAIL\n' in text, (mname, 'expected FAIL', text[-1500:])
    assert 'GPR3=00000000' in text, (mname, 'expected GPR3=0')
    assert want_reason in text, (mname, want_reason, text[-1500:])
    cases.append(dict(name=f'mutant-{mname}', status='EXPECTED_FAIL_CAUGHT', reason=want_reason))

# Run Issue #205 Phase 2 JIT/CPU edge contracts (pending FEX, permitted loop-exit
# interrupt injection + skipped-poll mutants, diagnostic guest PC + VM fault resume)
# once per invocation rather than repeating across every reuse-mode sub-run.
p2_script = Path(__file__).resolve().with_name('run-jit-p2-edge-contracts.py')
p2_proc = subprocess.run(
    [sys.executable, str(p2_script), '--binary', str(binary), '--output', str(out / 'p2-edge')],
    capture_output=True, text=True, timeout=180,
)
(out / 'p2-edge.log').write_text(p2_proc.stdout + p2_proc.stderr)
assert p2_proc.returncode == 0, ('p2-edge-contracts', p2_proc.returncode, (p2_proc.stdout + p2_proc.stderr)[-2000:])
assert 'JIT-P2-EDGE-CONTRACTS PASS ' in p2_proc.stdout, ('p2-edge-contracts', p2_proc.stdout[-1000:])
cases.append(dict(name='p2-edge-contracts', status='PASS'))

(out / 'result.json').write_text(json.dumps(dict(status='PASS', cases=cases, binary=str(binary),
                                                 guest='UNRUN', speed='UNMEASURED'), indent=2) + '\n')
print('CONTENT-REUSE PASS', len(cases), 'native processes; no guest/speed claim')
