#!/usr/bin/env python3
"""Exercise the real scored harness with ambient engine flags (#1279), no ROM.

The reference must remain interpreted; score equality alone misses JIT-vs-JIT.
The negative control wraps the actual binary and damages one JIT REGDUMP, never
emulated state, to prove that engine isolation has not bypassed the scorer.
An owned copy selects three real vectors; full opcode coverage belongs to the
separate authoritative suite, so corpus growth cannot exhaust this control's bound.
"""
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
BINARY = HERE.parent / 'src/Unix/SheepShaver'
CONTROL_CASES = ('alu_add', 'alu_sub', 'av_vsro')


def run(script, use_jit, expected_fail=0, retain_failure=True, return_output=False):
    # Keep inherited loader/toolchain settings, but make the test independent of
    # unrelated diagnostic switches; the production runner owns engine choice.
    env = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
    env.update(NS_HARNESS_MODE='jit', NS_HARNESS_BATCH='1', NS_HARNESS_KEEP='1')
    if use_jit is not None:
        env['NS_USE_JIT'] = use_jit
    proc = subprocess.run(['bash', str(script)], env=env, capture_output=True,
                          text=True, timeout=180)
    output = proc.stdout + proc.stderr
    kept = re.search(r'^HARNESS kept run dir: (.+)$', output, re.M)
    if not kept:
        raise AssertionError('harness did not retain evidence:\n' + output[-4000:])
    directory = Path(kept[1])
    passed = False
    try:
        metrics = {k: int(v) for k, v in re.findall(
            r'^METRIC (pass|fail|total|score)=(\d+)$', output, re.M)}
        assert proc.returncode == (1 if expected_fail else 0), (
            use_jit, proc.returncode, metrics, output[-2000:])
        total = metrics['total']
        assert total == len(CONTROL_CASES) and metrics == {
            'total': total, 'fail': expected_fail, 'pass': total-expected_fail,
            'score': (total-expected_fail)*100//total}, metrics
        dumps = {}
        for arm in ('interp', 'jit'):
            dumps[arm] = {p.name: p.read_bytes() for p in
                          (directory / f'batch-{arm}-out').glob('*.txt')}
            assert set(dumps[arm]) == {f'{name}.txt' for name in CONTROL_CASES}, (
                arm, sorted(dumps[arm]))
            logs = list(directory.glob(f'batch-{arm}-*/emu.log'))
            assert len(logs) == 1, logs
            log = logs[0].read_text()
            if arm == 'interp':
                assert '[JIT] ROM JIT range:' not in log, 'reference entered runtime JIT'
                assert 'NS_TEST_JIT: native execution complete' not in log
            else:
                # The legacy 'native execution complete' line also appears
                # on fallback before any native call. Require the actual
                # post-call counter for a known fully compilable vector.
                alu_add = log.split('=== VECTOR alu_add ===\n', 1)[1].split(
                    '=== VECTOR ', 1)[0]
                witness = re.search(
                    r'NS_TEST_JIT: native blocks executed=(\d+) reached_sentinel=1',
                    alu_add)
                assert witness and int(witness[1]) > 0, 'alu_add has no native execution witness'
        print(f'HARNESS-ENV use_jit={use_jit} fail={expected_fail} total={total} PASS')
        passed = True
        return (dumps, output) if return_output else dumps
    finally:
        if passed or not retain_failure:
            shutil.rmtree(directory)
        else:
            print(f'HARNESS-ENV failure evidence retained: {directory}', file=sys.stderr)


def run_oracle_case(script, env_overrides):
    env = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
    env.update(NS_HARNESS_MODE='jit')
    env.update(env_overrides)
    proc = subprocess.run(['bash', str(script)], env=env, capture_output=True,
                          text=True, timeout=180)
    return proc.returncode, proc.stdout + proc.stderr


def test_oracle_and_regdump_controls(root, source, marker, wrapper):
    oracle_cases = ('fpscr_fadd_fprf', 'av_vrfin', 'rc1_dead_lt_clear',
                    'av_vscr_sat_vaddubs_clear')
    script = root / 'jit-test/run.sh'
    script.write_text(source.replace(
        marker, f'TEST_ORDER=({" ".join(oracle_cases)})\n\n' + marker))

    # 1. Real binary baseline passes all 4 oracle families (batch=1).
    wrapper.unlink()
    wrapper.symlink_to(BINARY)
    rc, out = run_oracle_case(script, {'NS_HARNESS_BATCH': '1'})
    assert rc == 0 and 'METRIC pass=4' in out and 'METRIC fail=0' in out, out[-2000:]
    print('HARNESS-ENV oracle baseline PASS')

    # 2. ORACLE MISMATCH: corrupt expected fields identically in BOTH arms so a
    # diff-only scorer would pass vacuously. All 4 oracle checks must reject.
    wrapper.unlink()
    wrapper.write_text(f'''#!{sys.executable}
import re, subprocess, sys
p = subprocess.run([{str(BINARY)!r}, *sys.argv[1:]], capture_output=True)
data = p.stdout + p.stderr
# Flip GPR5/GPR6/CR values so fpscr, av_vrfin, av_vscr_sat, and rc1_dead_lt_clear mismatch.
data = re.sub(rb'GPR5=[0-9a-fA-F]{{8}}', b'GPR5=deadbeef', data)
data = re.sub(rb'GPR6=[0-9a-fA-F]{{8}}', b'GPR6=deadbeef', data)
data = re.sub(rb'GPR3=[0-9a-fA-F]{{8}}', b'GPR3=deadbeef', data)
sys.stdout.buffer.write(data)
sys.exit(p.returncode)
''')
    wrapper.chmod(0o755)
    rc, out = run_oracle_case(script, {'NS_HARNESS_BATCH': '1'})
    assert rc == 1 and 'METRIC fail=4' in out, (rc, out[-2000:])
    for name in oracle_cases:
        assert f'ORACLE MISMATCH for {name}:' in out, (name, out[-2000:])
    print('HARNESS-ENV oracle mismatch rejected PASS')

    # 3. 2-line REGDUMP rejection (under NS_HARNESS_BATCH=0 where duplicate
    # REGDUMP lines reach the file): both arms emit identical duplicate lines.
    wrapper.write_text(f'''#!{sys.executable}
import subprocess, sys
p = subprocess.run([{str(BINARY)!r}, *sys.argv[1:]], capture_output=True)
data = p.stdout + p.stderr
for line in data.splitlines(keepends=True):
    sys.stdout.buffer.write(line)
    if line.startswith(b'REGDUMP:'):
        sys.stdout.buffer.write(line)
sys.exit(p.returncode)
''')
    wrapper.chmod(0o755)
    script.write_text(source.replace(marker, 'TEST_ORDER=(av_vrfin)\n\n' + marker))
    rc, out = run_oracle_case(script, {'NS_HARNESS_BATCH': '0', 'NS_JIT_TEST_JOBS': '1'})
    assert rc == 1 and 'METRIC fail=1' in out and 'ORACLE MISMATCH for av_vrfin:' in out, (
        rc, out[-2000:])
    print('HARNESS-ENV 2-line REGDUMP rejected PASS')

    # 4. ORACLE MISSING: synthetic av_pack_alias_* entry with no oracle tuple.
    wrapper.unlink()
    wrapper.symlink_to(BINARY)
    script.write_text(source.replace(
        marker,
        'T_av_pack_alias_nonexistent_test="38600001"\n'
        'TEST_ORDER=(av_pack_alias_nonexistent_test)\n\n' + marker))
    rc, out = run_oracle_case(script, {'NS_HARNESS_BATCH': '1'})
    assert rc == 1 and 'METRIC fail=1' in out and 'ORACLE MISSING for av_pack_alias_nonexistent_test' in out, (
        rc, out[-2000:])
    print('HARNESS-ENV oracle missing rejected PASS')


def main():
    with tempfile.TemporaryDirectory(prefix='ss-harness-negative-') as tmp:
        root = Path(tmp)
        harness = root / 'jit-test'
        unix = root / 'src/Unix'
        harness.mkdir()
        unix.mkdir(parents=True)
        for name in ('run.sh', 'check-altivec-xo.py'):
            shutil.copy2(HERE / name, harness / name)
        script = harness / 'run.sh'
        source = script.read_text()
        marker = '# ---- Execute all tests -------------------------------------------------------\n'
        assert source.count(marker) == 1, 'expected one production execution boundary'
        # Exercise real batch/engine/scorer logic with native and fallback inputs.
        # Keep alu_add first: the corruption control targets the first JIT dump.
        script.write_text(source.replace(
            marker, f'TEST_ORDER=({" ".join(CONTROL_CASES)})\n\n' + marker))
        (root / 'src/kpx_cpu').symlink_to(HERE.parent / 'src/kpx_cpu')
        for name in ('config.h', 'Makefile'):
            (unix / name).touch()
        wrapper = unix / 'SheepShaver'
        wrapper.symlink_to(BINARY)
        baseline = run(script, None)
        for ambient in ('0', '1'):
            observed = run(script, ambient)
            assert observed == baseline, f'ambient NS_USE_JIT={ambient} changed REGDUMPs'
        wrapper.unlink()
        wrapper_source = f'''#!{sys.executable}
import os, subprocess, sys
p = subprocess.run([{str(BINARY)!r}, *sys.argv[1:]], capture_output=True)
data = p.stdout + p.stderr
if os.environ.get('NS_TEST_JIT') == '1':
    data = data.replace(b'REGDUMP: GPR0=00000000',
                        b'REGDUMP: GPR0=00000001', 1)
sys.stdout.buffer.write(data)
sys.exit(p.returncode)
'''
        wrapper.write_text(wrapper_source)
        wrapper.chmod(0o755)
        damaged, damaged_out = run(harness / 'run.sh', '1', expected_fail=1, return_output=True)
        assert '  DIFF for alu_add:' in damaged_out, damaged_out[-2000:]
        assert damaged['interp'] == baseline['interp']
        changed = [name for name, dump in damaged['jit'].items()
                   if dump != baseline['jit'][name]]
        assert changed == ['alu_add.txt'], changed

        # Keep all dumps identical, but zero the native-call witness. A score
        # of 100 must not certify execution that the in-band observer denies.
        wrapper.write_text(wrapper_source.replace(
            "data.replace(b'REGDUMP: GPR0=00000000',\n                        b'REGDUMP: GPR0=00000001', 1)",
            "__import__('re').sub(rb'native blocks executed=[0-9]+', b'native blocks executed=0', data)"))
        try:
            run(harness / 'run.sh', '1', retain_failure=False)
        except AssertionError as error:
            assert str(error) == 'alu_add has no native execution witness', error
            print('HARNESS-ENV zero native-block witness rejected PASS')
        else:
            raise AssertionError('zero native-block witness was accepted')

        test_oracle_and_regdump_controls(root, source, marker, wrapper)
    print('HARNESS-ENV PASS: isolated engines, identical dumps, corruption rejected')


if __name__ == '__main__':
    main()
