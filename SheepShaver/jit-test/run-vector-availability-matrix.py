#!/usr/bin/env python3
"""No-boot F20 delivery, retry and exempt-opcode witnesses for AltiVec."""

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


HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
import conformance_pool  # noqa: E402
GENERATOR = HERE / 'gen-altivec-vectors.py'
SCORER = HERE / 'run-merge-unpack-alias.py'
GUEST_START = 0x10004000
MSR_OFF = 0x00001000
MSR_ON = 0x02001000
# The NanoKernel's AltiVec availability probe enables VEC in SRR1, restores
# LR and r1 from SPRG2/SPRG1, and retries SRR0 with rfi. The implementation
# accepts this exact entry signature in vec_unavailable_nk.h.
PROBE_ENTRY = (0x7c3b02a6, 0x64210200, 0x7c3b03a6, 0x7c3242a6,
               0x7c2803a6, 0x7c3142a6, 0x4c000064)
EXEMPT = {'dss', 'dssall', 'dst', 'dstt', 'dstst', 'dststt', 'mfvrsave', 'mtvrsave'}
F20_EVENT = re.compile(r'^\[VEC-GATE\] F20 #[0-9]+ kind=(\w+) pc=(\w+) op=(\w+) msr=(\w+)', re.M)


def all_cases(g):
    cases = {}
    for name, entries in g.items():
        if name.endswith('_CASES') and isinstance(entries, (list, tuple)):
            for case in entries:
                if isinstance(case, dict) and 'op' in case:
                    cases.setdefault(case['op'], case)
    # Some cohorts use a permanent host-helper test and external opcode
    # replays. Choose safe, finite operands for exercising their F20 path.
    images = {reg: g['sat_lane_bytes']((0x3fc00000, 0xc0000000, 0, 0x3f800000), 4, False)
              for reg in g['_ALIAS_VRS']}
    binary = (('vaddfp', 10), ('vsubfp', 74), ('vpkshss', 398), ('vpkshus', 270),
              ('vpkswss', 462), ('vpkswus', 334), ('vpkuhus', 142), ('vpkuwus', 206))
    unary = (('vctsxs', 970, 1), ('vctuxs', 906, 1),
             ('vrfim', 714, 0), ('vrfin', 522, 0), ('vrfip', 650, 0), ('vrfiz', 586, 0))
    targets = [(op, g['vx'](6, 1, 2, xo), True, 0) for op, xo in binary]
    targets.append(('vmaddfp', g['va'](6, 1, 2, 3, 46), True, 0))
    targets.extend((op, g['vx'](6, field, 1, xo), op not in ('vrfin', 'vrfiz'), xo)
                   for op, xo, field in unary)
    for op, target, default_bridge, skip_value in targets:
        cases.setdefault(op, dict(op=op, default_bridge=default_bridge,
                                  skip_env='NS_JIT_SKIP_VXO', skip_value=skip_value,
                                  **g['vector_state_case'](target, images, images, 1, 0xA5C39E71,
                                                          1, 0xA5C39E71)))
    assert len(cases) == 177 and EXEMPT <= cases.keys()
    return cases


def make_program(g, case, mode):
    words = [int(word, 16) for word in case['hex'].split()]
    index = (case['target_pc'] - GUEST_START) // 4
    assert words[index - 2:index + 1] == [g['branch_rel'](8), 0x60000000, case['target']]
    prefix = [g['branch_rel'](4 * (1 + len(PROBE_ENTRY))), *PROBE_ENTRY]
    entry = GUEST_START + 4
    sprg3 = 275
    write_sprg3 = 0x7c0003a6 | (29 << 21) | ((sprg3 & 31) << 16) | ((sprg3 >> 5) << 11)
    # Install a private SPRG3 table, then observe the actual MSR immediately
    # before and after the isolated target. r2/r4 are outside the readback set.
    setup = [g['addi'](29, 1, 0x1800), g['lis'](30, entry >> 16),
             g['ori'](30, entry & 0xffff), g['stw'](30, 0x3c, 29), write_sprg3,
             g['lis'](29, mode >> 16), g['ori'](29, mode & 0xffff),
             0x7fa00124, 0x4c00012c, 0x7c4000a6]
    following = [0x7c8000a6, g['lis'](29, MSR_ON >> 16), g['ori'](29, MSR_ON & 0xffff),
                 0x7fa00124, 0x4c00012c]
    program = prefix + words[:index - 2] + setup + words[index - 2:index + 1] + following + words[index + 1:]
    pc = GUEST_START + 4 * (len(prefix) + len(setup) + index)
    return pc, ' '.join(map(g['H'], program))


def run_pair(g, scorer, binary, output, case, route, corrupt):
    # Compare enabled and disabled-start runs of the same operand and route.
    # Other cohorts own the architecture oracle for the instruction's result.
    op = case['op']
    sampled = set(case['expected']) | set(case.get('bounds', {}))
    assert not {2, 4} & sampled
    masks = case.get('masks', {})
    baseline = None
    for mode in (MSR_ON, MSR_OFF):
        pc, program = make_program(g, case, mode)
        name = f'{op}-{route}-{mode:08x}'
        env = {key: os.environ[key] for key in ('PATH', 'TMPDIR') if key in os.environ}
        env.update(HOME=str(output), NS_USE_JIT='0', NS_TEST_HEX=program,
                   NS_TEST_DUMP='1', NS_TEST_MSR=f'{MSR_ON:#x}',
                   NS_VEC_GATE='1', NS_FP_GATE='0', NS_LAZY_GATE_SPLIT='1')
        if route != 'interpreter':
            env.update(NS_TEST_JIT='1', NS_JIT_DEBUG_PC=f'{pc:08x}')
        if route == 'forced-fallback':
            env[case['skip_env']] = str(case['skip_value'])
        argv = [str(binary), '--config', str(output / 'prefs')]
        errors = []
        try:
            child = subprocess.run(argv, env=env, text=True, capture_output=True, timeout=30)
        except subprocess.TimeoutExpired as exc:
            text = lambda raw: raw.decode(errors='replace') if raw else ''
            child = subprocess.CompletedProcess(argv, 124, text(exc.stdout), text(exc.stderr))
            errors.append('fixture execution timed out')
        (output / (name + '.stdout')).write_text(child.stdout)
        (output / (name + '.stderr')).write_text(child.stderr)
        log = child.stdout + child.stderr
        if child.returncode:
            errors.append(f'exit={child.returncode}')
        try:
            regs = scorer['actual_fields'](child.stderr)
        except ValueError as exc:
            errors.append(str(exc))
            regs = {}
        events = F20_EVENT.findall(log)
        retry = mode == MSR_OFF and op not in EXEMPT
        expected_event = [('probe', f'{pc:08x}', f"{case['target']:08x}", '00001000')] if retry else []
        if corrupt and retry:
            expected_event = []
        if events != expected_event:
            errors.append(f'F20 expected={expected_event} observed={events}')
        if '[VEC-GATE] UNRESOLVED' in log or '[VEC-GATE] DISARMED:' in log:
            errors.append('permissive or disarmed vector route')
        if regs.get(2) != mode or regs.get(4) != (MSR_ON if retry else mode):
            errors.append('wrong MSR before or after the target')
        if route != 'interpreter':
            errors.extend(scorer['route_errors'](dict(case, target_pc=pc), route, log))
        readback = {i: regs[i] & masks.get(i, 0xffffffff) for i in sampled if i in regs}
        if mode == MSR_ON:
            baseline = readback
        elif readback != baseline:
            errors.append('readback differs from the matched enabled control')
        yield dict(name=name, op=op, route=route, mode=mode, exit=child.returncode,
                   actual=regs, readback=readback, events=events, expected_f20=expected_event,
                   target=case['target'], target_pc=pc, errors=errors,
                   env={key: value for key, value in env.items() if key.startswith('NS_')})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, default=HERE.parent / 'src/Unix/SheepShaver')
    parser.add_argument('--output', type=Path)
    parser.add_argument('--case')
    parser.add_argument('--corrupt-f20', action='store_true')
    args = parser.parse_args()
    g = runpy.run_path(str(GENERATOR))
    scorer = runpy.run_path(str(SCORER))
    cases = all_cases(g)
    if args.case:
        if args.case not in cases:
            parser.error(f'unknown opcode form {args.case}')
        cases = {args.case: cases[args.case]}
    if args.corrupt_f20 and (not args.case or args.case in EXEMPT):
        parser.error('--corrupt-f20 requires one nonexempt --case')
    binary = args.binary.resolve(strict=True)
    digest = hashlib.sha256(binary.read_bytes()).hexdigest()
    output = args.output.resolve() if args.output else Path(tempfile.mkdtemp(prefix='ss-vector-f20-'))
    if args.output:
        output.mkdir(parents=True, exist_ok=False)
    (output / 'prefs').write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
    source_head = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=HERE, text=True, timeout=60).strip()
    sources = (Path(__file__), GENERATOR, SCORER)
    manifest = dict(binary=str(binary), binary_sha256=digest, source_head=source_head,
                    source_sha256={p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in sources},
                    corrupt_f20=args.corrupt_f20, results=[])
    print(f'VECTOR-AVAILABILITY artifacts={output}', flush=True)
    prefs = output / 'prefs'
    jobs = conformance_pool.resolve_jobs()
    items = []
    for op, case in sorted(cases.items()):
        sampled = set(case['expected']) | set(case.get('bounds', {}))
        assert not {2, 4} & sampled
        routes = ['interpreter', 'jit']
        if not case['default_bridge'] and case.get('skip_env'):
            routes.append('forced-fallback')
        for route in routes:
            for mode in (MSR_ON, MSR_OFF):
                pc, program = make_program(g, case, mode)
                items.append((op, case, route, mode, pc, program, sampled))

    def prepare_item(item):
        op, case, route, mode, pc, program, _ = item
        env = {key: os.environ[key] for key in ('PATH', 'TMPDIR') if key in os.environ}
        env.update(NS_USE_JIT='0', NS_TEST_HEX=program,
                   NS_TEST_DUMP='1', NS_TEST_MSR=f'{MSR_ON:#x}',
                   NS_VEC_GATE='1', NS_FP_GATE='0', NS_LAZY_GATE_SPLIT='1')
        if route != 'interpreter':
            env.update(NS_TEST_JIT='1', NS_JIT_DEBUG_PC=f'{pc:08x}')
        if route == 'forced-fallback':
            env[case['skip_env']] = str(case['skip_value'])
        return [str(binary), '--config', str(prefs)], env

    def score_item(item, env, child, exc):
        op, case, route, mode, pc, _, sampled = item
        name = f'{op}-{route}-{mode:08x}'
        argv = [str(binary), '--config', str(prefs)]
        masks = case.get('masks', {})
        errors = []
        if isinstance(exc, subprocess.TimeoutExpired):
            text = lambda raw: raw.decode(errors='replace') if isinstance(raw, bytes) else (raw or '')
            child = subprocess.CompletedProcess(argv, 124, text(exc.stdout), text(exc.stderr))
            errors.append('fixture execution timed out')
        elif exc is not None:
            raise exc
        log = child.stdout + child.stderr
        if child.returncode:
            errors.append(f'exit={child.returncode}')
        try:
            regs = scorer['actual_fields'](child.stderr)
        except ValueError as err:
            errors.append(str(err))
            regs = {}
        events = F20_EVENT.findall(log)
        retry = mode == MSR_OFF and op not in EXEMPT
        expected_event = [('probe', f'{pc:08x}', f"{case['target']:08x}", '00001000')] if retry else []
        if args.corrupt_f20 and retry:
            expected_event = []
        if events != expected_event:
            errors.append(f'F20 expected={expected_event} observed={events}')
        if '[VEC-GATE] UNRESOLVED' in log or '[VEC-GATE] DISARMED:' in log:
            errors.append('permissive or disarmed vector route')
        if regs.get(2) != mode or regs.get(4) != (MSR_ON if retry else mode):
            errors.append('wrong MSR before or after the target')
        if route != 'interpreter':
            errors.extend(scorer['route_errors'](dict(case, target_pc=pc), route, log))
        readback = {i: regs[i] & masks.get(i, 0xffffffff) for i in sampled if i in regs}
        record = dict(name=name, op=op, route=route, mode=mode, exit=child.returncode,
                      actual=regs, readback=readback, events=events, expected_f20=expected_event,
                      target=case['target'], target_pc=pc, errors=errors,
                      env={key: value for key, value in env.items() if key.startswith('NS_')})
        return record, child.stdout, child.stderr

    baselines = {}
    with tempfile.TemporaryDirectory(prefix='ss-vector-f20-homes-') as home_dir:
        home_pool = conformance_pool.WorkerHomePool(home_dir, jobs)
        for item, (record, stdout, stderr) in conformance_pool.run_hex_batch(
            items,
            prepare_item,
            score_item,
            binary=binary,
            prefs=prefs,
            home_pool=home_pool,
            jobs=jobs,
            timeout=30,
        ):
            op, _, route, mode, _, _, _ = item
            (output / (record['name'] + '.stdout')).write_text(stdout)
            (output / (record['name'] + '.stderr')).write_text(stderr)
            if mode == MSR_ON:
                baselines[(op, route)] = record['readback']
            elif record['readback'] != baselines.get((op, route)):
                record['errors'].append('readback differs from the matched enabled control')
            manifest['results'].append(record)
            if record['errors']:
                print(record['name'], *record['errors'], sep='\n')
    results = manifest['results']
    failures = sum(bool(record['errors']) for record in results)
    manifest['binary_unchanged'] = hashlib.sha256(binary.read_bytes()).hexdigest() == digest
    (output / 'results.json').write_text(json.dumps(manifest, indent=2) + '\n')
    delivered = sum(len(record['events']) for record in results)
    print(f'VECTOR-AVAILABILITY forms={len(cases)} runs={len(results)} F20={delivered} failures={failures}')
    passed = not failures and manifest['binary_unchanged']
    if passed and not args.output:
        shutil.rmtree(output)
    return 0 if passed else 1


if __name__ == '__main__':
    raise SystemExit(main())
