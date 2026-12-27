#!/usr/bin/env python3
"""#3089/#3091 (part of #3088) AltiVec alias matrices with exact route receipts.

Reuse the permanent generator's inputs and independent scalar oracle. No emulator
route supplies expected results. --output retains every child log and a manifest;
its directory must be new, preventing a prior invocation from supplying evidence.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
import threading
from decimal import Decimal
import struct

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import conformance_pool  # noqa: E402

ROOT = HERE.parents[1]
GENERATOR = ROOT / 'SheepShaver/jit-test/gen-altivec-vectors.py'


def actual_fields(log):
    lines = [line for line in log.splitlines() if line.startswith('REGDUMP:')]
    if len(lines) != 1:
        raise ValueError('expected exactly one REGDUMP, got %d' % len(lines))
    actual = {int(reg): int(value, 16) for reg, value in
              re.findall(r'\bGPR(\d+)=([0-9a-fA-F]{8})\b', lines[0])}
    if set(actual) != set(range(32)):
        raise ValueError('REGDUMP lacks complete GPR0..31 fields')
    return actual


def mismatches(actual, expected, masks=None):
    masks = masks or {}
    errors = []
    for reg, value in expected.items():
        mask = masks.get(reg, 0xffffffff)
        observed = actual.get(reg)
        if observed is not None and (observed & mask) == value:
            continue
        field = f'GPR{reg}' if reg not in masks else f'GPR{reg} mask={mask:08X}'
        raw = f'{observed:08X}' if observed is not None else 'MISSING'
        errors.append(f'{field} expected={value:08X} actual={raw}')
    return errors


def estimate_errors(actual, bounds):
    errors = []
    for reg, (lower, upper) in bounds.items():
        raw = actual[reg]
        value = Decimal.from_float(struct.unpack('>f', raw.to_bytes(4, 'big'))[0])
        if not value.is_finite() or not Decimal(lower) <= value <= Decimal(upper):
            errors.append(f'GPR{reg} outside estimate interval [{lower}, {upper}] actual={raw:08X}')
    return errors


def route_errors(case, route, log):
    if route == 'interpreter':
        return []
    # The target begins its own unconditional successor block. Its exact source
    # word must be compiled there, and reaching the final sentinel/readback proves
    # that this straight-line block executed. Setup native activity cannot satisfy
    # the exact source receipt; an absent debug channel is always a failure.
    pc = '%08x' % case['target_pc']
    word = '%08x' % case['target']
    prefix = 'JIT-DBG ' + pc + ': '
    errors = []
    if not re.search(re.escape(prefix) + r'source \+(?:0|0x0) op=' + word + r'\b', log):
        errors.append('missing exact target source receipt')
    bridge = bool(re.search(re.escape(prefix) +
                  r'compile_one FALLBACK->inline-interp at \+(?:0|0x0) op=' + word + r'\b', log))
    want_bridge = case['default_bridge'] or route == 'forced-fallback'
    if bridge != want_bridge:
        errors.append('target bridge=%s expected=%s' % (bridge, want_bridge))
    if not re.search(re.escape(prefix) + r'compiled n=[1-9]\d* complete=1', log):
        errors.append('missing complete target block receipt')
    if not re.search(r'NS_TEST_JIT: native blocks executed=[1-9]\d* reached_sentinel=1', log):
        errors.append('missing native execution/sentinel receipt')
    if route == 'forced-fallback':
        domain = {'NS_JIT_SKIP_XO': 'XO31 sub-opcodes', 'NS_JIT_SKIP_SPR': 'SPRs',
                  'NS_JIT_SKIP_XO63': 'XO63 sub-opcodes'}
        arm_type = domain.get(case['skip_env'], 'AltiVec sub-opcodes')
        arming = rf"\[JIT\] {re.escape(case['skip_env'])}: {arm_type}\s+{case['skip_value']}\s"
        if not re.search(arming, log):
            errors.append('missing target skip arming receipt')
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, default=ROOT / 'SheepShaver/src/Unix/SheepShaver')
    parser.add_argument('--output', type=Path)
    parser.add_argument('--family', choices=('merge-unpack', 'permute-shift', 'pixel-modulo', 'sat-add', 'sat-sub', 'sat-sum', 'sat-mul', 'int-compare', 'int-shift', 'int-lane', 'logical-splat', 'int-multiply', 'fp-compare', 'fp-values', 'vector-memory', 'vector-control', 'fp-estimate', 'sat-pack', 'fp-arith', 'fp-round', 'to-fixed'),
                        default='merge-unpack', help='bounded permanent input corpus')
    parser.add_argument('--case', help='run one exact generated case name')
    parser.add_argument('--corrupt-oracle', action='store_true', help='negative control: alter an expected result for the first selected case')
    args = parser.parse_args()
    binary = args.binary.resolve(strict=True)
    family_key = args.family.upper().replace('-', '_')
    label = args.family.upper()
    cases = runpy.run_path(str(GENERATOR))[family_key + '_CASES']
    if args.case:
        cases = [case for case in cases if case['name'] == args.case]
    if not cases:
        parser.error('case selection is empty')
    jobs = conformance_pool.resolve_jobs()
    if args.output:
        output = args.output.resolve()
        output.mkdir(parents=True, exist_ok=False)
    else:
        output = Path(tempfile.mkdtemp(prefix='ss-' + args.family + '-'))
    prefs = output / 'prefs'
    prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
    home_pool = conformance_pool.WorkerHomePool(output, jobs)
    stop_event = threading.Event()
    manifest = dict(binary=str(binary), binary_sha256=hashlib.sha256(binary.read_bytes()).hexdigest(),
                    generator_sha256=hashlib.sha256(GENERATOR.read_bytes()).hexdigest(),
                    runner_sha256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                    source_head=subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=ROOT, text=True, timeout=60).strip(),
                    family=args.family, corrupt_oracle=args.corrupt_oracle, cases=len(cases), results=[])
    print(label + ' artifacts=' + str(output), flush=True)
    failures = 0
    control_rejections = 0
    items = [
        (case_index, case, route)
        for case_index, case in enumerate(cases)
        for route in (('interpreter', 'jit') if case['default_bridge'] else ('interpreter', 'jit', 'forced-fallback'))
    ]

    def prepare_item(item):
        case_index, case, route = item
        env = {key: os.environ[key] for key in ('PATH', 'TMPDIR') if key in os.environ}
        # Pin enabled vector semantics without expanding this arithmetic
        # corpus into an unavailable-exception/context-switch test.
        env.update(NS_USE_JIT='0', NS_TEST_HEX=case['hex'], NS_TEST_DUMP='1',
                   NS_TEST_MSR=case.get('msr', '0x02000000'))
        if route != 'interpreter':
            env.update(NS_TEST_JIT='1', NS_JIT_DEBUG_PC='%08x' % case['target_pc'])
        if route == 'forced-fallback':
            env[case['skip_env']] = str(case['skip_value'])
        argv = [str(binary), '--config', str(prefs)]
        return argv, env

    def score_item(item, env, result, exc):
        case_index, case, route = item
        argv = [str(binary), '--config', str(prefs)]
        infrastructure_errors = []
        if isinstance(exc, subprocess.TimeoutExpired):
            # subprocess.run kills/reaps its timed-out child. Keep partial
            # output and the exact case/route instead of losing the packet
            # to an exception before the final manifest can be written.
            def decoded(value):
                return value.decode(errors='replace') if isinstance(value, bytes) else (value or '')
            result = subprocess.CompletedProcess(argv, 124, decoded(exc.stdout), decoded(exc.stderr))
            infrastructure_errors.append('FATAL-HARNESS: child timed out after 30 seconds')
        elif isinstance(exc, OSError):
            result = subprocess.CompletedProcess(argv, 127, '', str(exc))
            infrastructure_errors.append('FATAL-HARNESS: cannot execute child: ' + str(exc))
        elif exc is not None:
            raise exc
        stem = case['name'] + '-' + route
        errors = list(infrastructure_errors)
        if result.returncode:
            errors.append('exit=%d' % result.returncode)
        expected = dict(case['expected'])
        masks = case.get('masks', {})
        bounds = dict(case.get('bounds', {}))
        corrupt_reg = case.get('corrupt_reg', 6)
        mask = masks.get(corrupt_reg, 0xffffffff)
        bit = mask & -mask
        if args.corrupt_oracle and case_index == 0:
            if corrupt_reg in bounds:
                upper = Decimal(bounds[corrupt_reg][1])
                shifted = str(upper + abs(upper) + 1)
                bounds[corrupt_reg] = (shifted, shifted)
            else:
                expected[corrupt_reg] ^= bit
        control_rejected = 0
        try:
            actual = actual_fields(result.stderr)
            errors += mismatches(actual, expected, masks)
            errors += estimate_errors(actual, bounds)
            # This control goes through the same scorer as normal output.
            # Its source tuple is captured from the current run, so even an
            # agreeing pair cannot make a deliberately wrong literal pass.
            corrupted = (actual[corrupt_reg] & mask) ^ bit
            if mismatches(actual, {corrupt_reg: corrupted}, masks):
                control_rejected = 1
            else:
                errors.append('corrupt expected-value control was accepted')
        except ValueError as error:
            actual = {}
            infrastructure_errors.append('FATAL-HARNESS: ' + str(error))
            errors.append(infrastructure_errors[-1])
        errors += route_errors(case, route, result.stderr)
        failed = bool(errors)
        row = dict(name=case['name'], op=case['op'], route=route,
                   argv=argv, env={key: value for key, value in env.items() if key.startswith('NS_')},
                   target='%08X' % case['target'], target_pc='%08X' % case['target_pc'],
                   exit=result.returncode, expected=expected, actual=actual,
                   infrastructure_errors=infrastructure_errors, errors=errors, passed=not failed)
        if masks:
            row['masks'] = masks
        if bounds:
            row['bounds'] = bounds
        if infrastructure_errors:
            stop_event.set()
        return stem, result.stdout, result.stderr, row, failed, control_rejected, infrastructure_errors

    for _, outcome in conformance_pool.run_hex_batch(
        items,
        prepare_item,
        score_item,
        binary=binary,
        prefs=prefs,
        home_pool=home_pool,
        jobs=jobs,
        timeout=30,
        stop_event=stop_event,
    ):
        stem, stdout, stderr, row, failed, control_rejected, infrastructure_errors = outcome
        (output / (stem + '.stdout')).write_text(stdout)
        (output / (stem + '.stderr')).write_text(stderr)
        failures += failed
        control_rejections += control_rejected
        manifest['results'].append(row)
        print('%s %s %s %s%s' %
              (label, row['name'], row['route'], 'FAIL' if failed else 'PASS',
               ': ' + '; '.join(row['errors']) if row['errors'] else ''), flush=True)
        if infrastructure_errors:
            stop_event.set()
            break
    manifest.update(failures=failures, control_rejections=control_rejections)
    (output / 'results.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print('%s summary cases=%d runs=%d failures=%d corrupt_controls_rejected=%d' %
          (label, len(cases), len(manifest['results']), failures, control_rejections))
    # Explicit output directories are evidence owned by the caller; failed
    # defaults are also retained for diagnosis. Successful automatic test-jit
    # invocations need not accumulate hundreds of temporary process logs.
    if not args.output and not failures:
        shutil.rmtree(output)
        print(label + ' temporary artifacts removed after success')
    return bool(failures)


if __name__ == '__main__':
    sys.exit(main())
