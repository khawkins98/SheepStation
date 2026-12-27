#!/usr/bin/env python3
"""Exercise the real scored harness with ambient engine flags (#1279), no ROM.

The reference must remain interpreted; score equality alone misses JIT-vs-JIT.
The negative control wraps the actual binary and damages one JIT REGDUMP, never
emulated state, to prove that engine isolation has not bypassed the scorer.
An owned copy selects three real vectors; full opcode coverage belongs to the
separate authoritative suite, so corpus growth cannot exhaust this control's bound.
"""
import fnmatch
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


def parse_oracle_functions(source):
    """Return {func_name: [case_label, ...]} for all *_oracle_expected() tables."""
    tables = {}
    for match in re.finditer(
            r'^([a-zA-Z0-9_]+_oracle_expected)\(\)\s*\{(.*?)^\}',
            source, re.M | re.S):
        fn_name, body = match.group(1), match.group(2)
        labels = []
        in_arm = False
        for raw in body.splitlines():
            line = raw.strip()
            if not line or line.startswith('#'):
                continue
            if line.startswith('case ') or line == 'esac':
                in_arm = False
                continue
            if not in_arm:
                if ')' not in line:
                    continue
                lhs, rhs = line.split(')', 1)
                for pat in lhs.split('|'):
                    pat = pat.strip()
                    if pat and pat != '*':
                        labels.append(pat)
                if ';;' not in rhs:
                    in_arm = True
            elif ';;' in line:
                in_arm = False
        tables[fn_name] = labels
    return tables


def parse_guarded_oracle_calls(source):
    """Return [(func_name, [guard_patterns_per_enclosing_case, ...]), ...]."""
    calls = []
    call_re = re.compile(r'\$\(([a-zA-Z0-9_]+_oracle_expected)\s+"\$name"\)')
    non_name_case_re = re.compile(r'^case\s+.+\s+in(?:\s|$)')
    esac_end_re = re.compile(r'(?:^|[;\s])esac$')
    case_stack = []
    non_name_depth = 0

    def active_guards():
        return [list(layer) for layer in case_stack if layer is not None]

    for raw in source.splitlines():
        line = raw.strip()
        if not line or line.startswith('#'):
            continue
        if line == 'case "$name" in' and non_name_depth == 0:
            case_stack.append(None)
            continue
        if not case_stack:
            for m in call_re.finditer(line):
                calls.append((m.group(1), []))
            continue
        if non_name_case_re.match(line):
            # Single-line `case "$other" in ... ;; esac` opens and closes on one line;
            # multi-line nested non-$name `case` blocks increment the nesting depth so
            # inner `;;` and `esac` never pop the outer `case "$name" in` guard.
            if esac_end_re.search(line):
                for m in call_re.finditer(line):
                    calls.append((m.group(1), active_guards()))
            else:
                non_name_depth += 1
            continue
        if non_name_depth > 0:
            for m in call_re.finditer(line):
                calls.append((m.group(1), active_guards()))
            if esac_end_re.search(line):
                non_name_depth -= 1
            continue
        if line == 'esac':
            case_stack.pop()
            continue
        if case_stack[-1] is None:
            if ')' not in line:
                continue
            lhs, rhs = line.split(')', 1)
            pats = [p.strip() for p in lhs.split('|') if p.strip()]
            case_stack[-1] = pats
            for m in call_re.finditer(rhs):
                calls.append((m.group(1), active_guards()))
            if ';;' in rhs:
                case_stack[-1] = None
        else:
            for m in call_re.finditer(line):
                calls.append((m.group(1), active_guards()))
            if line.endswith(';;'):
                case_stack[-1] = None
    return calls


def check_oracle_prefix_guards(source):
    """Assert every case label in every guarded *_oracle_expected() matches its outer guard(s)."""
    tables = parse_oracle_functions(source)
    guarded_calls = parse_guarded_oracle_calls(source)
    assert len(guarded_calls) >= 15, (
        f'expected >= 15 guarded *_oracle_expected calls, found {len(guarded_calls)}')
    violations = []
    total_labels = 0
    for fn_name, guard_layers in guarded_calls:
        assert fn_name in tables, f'guarded call to undefined oracle function {fn_name}'
        if not guard_layers:
            violations.append(f'{fn_name}: unguarded oracle call outside case "$name" in')
            continue
        labels = tables[fn_name]
        assert labels, f'oracle function {fn_name} has no case labels'
        total_labels += len(labels)
        for label in labels:
            for layer in guard_layers:
                if not any(fnmatch.fnmatchcase(label, guard) for guard in layer):
                    violations.append(
                        f'{fn_name}: label {label!r} does not match outer guard {"|".join(layer)!r}')
    if violations:
        raise AssertionError(
            'oracle prefix-guard drift detected:\n  ' + '\n  '.join(violations))
    return len(guarded_calls), total_labels


def test_oracle_prefix_guards(source):
    # 1. Production run.sh must have zero unguarded oracle case labels.
    n_funcs, n_labels = check_oracle_prefix_guards(source)
    assert n_labels >= 800, f'unexpectedly few oracle labels parsed: {n_labels}'

    # 2. Negative control (mutant 1): unguarded case label added to spr_oracle_expected().
    mutant_label = source.replace(
        '        mfspr_dsisr_dar) echo "13579BDF 2468ACE0" ;;',
        '        mfspr_dsisr_dar) echo "13579BDF 2468ACE0" ;;\n'
        '        rogue_unguarded_spr_vector) echo "DEADBEEF CAFEBABE" ;;',
        1,
    )
    assert mutant_label != source
    try:
        check_oracle_prefix_guards(mutant_label)
    except AssertionError as exc:
        assert 'spr_oracle_expected' in str(exc) and 'rogue_unguarded_spr_vector' in str(exc), exc
    else:
        raise AssertionError('unguarded oracle label mutant was not caught')

    # 3. Negative control (mutant 2): outer prefix guard narrowed so existing label skips oracle.
    mutant_guard = source.replace(
        '            fpscr_*) expected="$(fpscr_oracle_expected "$name")" ;;',
        '            fpscr_exc_*) expected="$(fpscr_oracle_expected "$name")" ;;',
        1,
    )
    assert mutant_guard != source
    try:
        check_oracle_prefix_guards(mutant_guard)
    except AssertionError as exc:
        assert 'fpscr_oracle_expected' in str(exc) and 'fpscr_fadd_fprf' in str(exc), exc
    else:
        raise AssertionError('narrowed outer prefix guard mutant was not caught')

    # 4. Negative control (mutant 3): unguarded label inside nested alias-matrix oracle.
    mutant_nested = source.replace(
        'merge_unpack_oracle_expected() {\n    case "$1" in',
        'merge_unpack_oracle_expected() {\n    case "$1" in\n'
        '        av_wrong_prefix_case) echo "GPR5=00000000" ;;',
        1,
    )
    assert mutant_nested != source
    try:
        check_oracle_prefix_guards(mutant_nested)
    except AssertionError as exc:
        assert 'merge_unpack_oracle_expected' in str(exc) and 'av_wrong_prefix_case' in str(exc), exc
    else:
        raise AssertionError('nested unguarded oracle label mutant was not caught')

    # 5. Negative control (mutant 4): nested non-$name `case "$other" in ... esac` inside
    #    `case "$name" in` must preserve the outer guard across inner `;;` and `esac`, AND
    #    an unguarded oracle call placed after the outer `esac` must still be caught.
    nested_snippet = '''
        case "$name" in
            fpscr_*)
                case "$other" in
                    inner_a) expected_inner="$(fpscr_oracle_expected "$name")" ;;
                esac
                expected_after_inner="$(fpscr_oracle_expected "$name")"
                ;;
        esac
        expected_unguarded="$(spr_oracle_expected "$name")"
    '''
    parsed_nested = parse_guarded_oracle_calls(nested_snippet)
    assert parsed_nested == [
        ('fpscr_oracle_expected', [['fpscr_*']]),
        ('fpscr_oracle_expected', [['fpscr_*']]),
        ('spr_oracle_expected', []),
    ], parsed_nested

    # Verify check_oracle_prefix_guards accepts a valid nested non-$name case while still
    # catching a mismatched prefix after the inner esac, and rejects an unguarded call after
    # the outer esac.
    valid_with_nested = source.replace(
        '            fpscr_*) expected="$(fpscr_oracle_expected "$name")" ;;',
        '            fpscr_*)\n'
        '                case "$other" in\n'
        '                    mode_a) : ;;\n'
        '                esac\n'
        '                expected="$(fpscr_oracle_expected "$name")"\n'
        '                ;;',
        1,
    )
    assert valid_with_nested != source
    check_oracle_prefix_guards(valid_with_nested)

    mutant_nested_unguarded = valid_with_nested.replace(
        '                expected="$(fpscr_oracle_expected "$name")"\n'
        '                ;;\n'
        '        esac',
        '                expected="$(fpscr_oracle_expected "$name")"\n'
        '                ;;\n'
        '        esac\n'
        '        expected_rogue="$(spr_oracle_expected "$name")"',
        1,
    )
    assert mutant_nested_unguarded != valid_with_nested
    try:
        check_oracle_prefix_guards(mutant_nested_unguarded)
    except AssertionError as exc:
        assert 'spr_oracle_expected' in str(exc) and 'unguarded oracle call' in str(exc), exc
    else:
        raise AssertionError('unguarded oracle call after outer esac was not caught')

    print(f'HARNESS-ENV oracle prefix-guard drift + mutant kills PASS '
          f'(functions={n_funcs}, labels={n_labels})')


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
        test_oracle_prefix_guards(source)
    print('HARNESS-ENV PASS: isolated engines, identical dumps, corruption rejected')


if __name__ == '__main__':
    main()
