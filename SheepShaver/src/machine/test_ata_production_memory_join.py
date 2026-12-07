#!/usr/bin/env python3
"""Exact production DMA/VM/native-memory composition; synthetic host RAM only."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent


def function(text, name):
    # Same lexical-brace approach as test_subpage_physical, extended to static
    # non-inline functions. No production body rewrites.
    pattern = r'^(?:static (?:inline )?|void )[^\n{;]*\b' + re.escape(name) + r'\('
    starts = []
    for match in re.finditer(pattern, text, re.M):
        brace = text.index('{', match.start())
        if ';' not in text[match.start():brace]:
            starts.append((match.start(), brace))
    if len(starts) != 1:
        raise RuntimeError(f'{name}: expected one definition, got {len(starts)}')
    start, brace = starts[0]
    lexer = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|[{}]', re.S)
    depth = 0
    for token in lexer.finditer(text, brace):
        if token.group() == '{':
            depth += 1
        elif token.group() == '}':
            depth -= 1
            if not depth:
                return text[start:token.end()] + '\n'
    raise RuntimeError(f'{name}: missing closing brace')


def run(work, core_only):
    main_path = HERE.parent / 'Unix/main_unix.cpp'
    cpu_path = HERE.parent / 'include/cpu_emulation.h'
    main, cpu = main_path.read_text(), cpu_path.read_text()
    cpu_begin = '// Mac memory access functions\n#if EMULATED_PPC'
    cpu_end = '\n#else\nstatic inline uint32 ReadMacInt8'
    if cpu.count(cpu_begin) != 1 or cpu.count(cpu_end) != 1:
        raise RuntimeError('EMULATED_PPC accessor extraction boundary drift')
    cpu = cpu[cpu.index(cpu_begin):cpu.index(cpu_end)]
    pieces = {
        'actual_ata_memory.inc': function(main, 'ata_dbdma_memory'),
        'actual_mac2host.inc': function(cpu, 'Mac2HostAddr'),
    }
    for name, content in pieces.items():
        (work / name).write_text(content)
    units = [HERE / name for name in ['dev_dbdma.cpp', 'paged_mmu.cpp', 'paged_mmu_live.cpp',
             'guest_data_mmu.cpp', 'core99_native_aperture.cpp', 'mmio_bus.cpp',
             'machine_profile.cpp', 'namespace_admission.cpp', 'vm_data_realm.cpp']]
    units += [HERE.parent / 'kpx_cpu/guest_data_mmu_live.cpp']
    source = HERE / 'test_ata_production_memory_join.cpp'
    command = shlex.split(os.environ.get('CXX', 'clang++')) + [
        '-std=c++11', '-Wall', '-Wextra', '-g', '-pthread', '-DMACHINE_PROFILE_STANDALONE_TEST',
        '-I'+str(HERE.parent/'include'), '-I'+str(HERE.parent/'kpx_cpu'),
        '-I'+str(HERE.parent/'kpx_cpu/src'), '-I'+str(HERE), '-I'+str(work), str(source),
        *map(str, units), '-o', str(work/'test_ata_production_memory_join')]
    paths = [main_path, cpu_path, source, Path(__file__), *units,
             HERE.parent/'kpx_cpu/src/cpu/vm.hpp',
             HERE.parent/'kpx_cpu/guest_data_mmu_live_platform.h',
             HERE.parent/'kpx_cpu/core99_native_execution_live.hpp',
             HERE.parent/'include/core99_native_route.hpp',
             HERE.parent/'include/guest_data_mmu_live.hpp',
             HERE.parent/'include/guest_data_mmu.hpp',
             HERE.parent/'include/paged_mmu.h', HERE.parent/'include/paged_mmu_live.h',
             HERE.parent/'include/core99_native_aperture.h', HERE.parent/'include/dev_dbdma.h',
             *[work/name for name in pieces]]
    hashes = {str(path): hashlib.sha256(path.read_bytes()).hexdigest() for path in paths}
    (work/'source-hashes.json').write_text(json.dumps(hashes, indent=2)+'\n')
    env = {k:v for k,v in os.environ.items() if not k.startswith(('NS_', 'SHEEP'))}
    env['NS_MACHINE'] = 'newworld'
    # This compiler bypasses the configured app Makefile, so observe the same
    # host measurement lease before starting it (ordinary functional boots do
    # not hold this lease). A blocked admission is not a test result.
    subprocess.run([str(HERE.parent.parent/'tools/ns-measurement-lease.sh'),
                    'wait', '--who', 'test_ata_production_memory_join'], check=True)
    print('COMPILE', shlex.join(command), flush=True)
    result = {'compile_exit': subprocess.run(command, env=env, timeout=120).returncode}
    if result['compile_exit'] != 0:
        result['status'] = 'COMPILE_FAILURE_NOT_RED'
        (work/'result.json').write_text(json.dumps(result, indent=2)+'\n')
        return 2
    print('COMPILE SUCCESS; actual extracted bodies and production linked components', flush=True)
    result['binary_sha256'] = hashlib.sha256((work/'test_ata_production_memory_join').read_bytes()).hexdigest()
    statuses = []
    cases = [(name, [name], {}) for name in ['identity', 'nonidentity']]
    if not core_only:
        cases += [(name, [name], {}) for name in ['nonzero', 'context', 'bounds']]
    for label, args, overrides in cases:
        outcome = subprocess.run([str(work/'test_ata_production_memory_join'), *args],
                                 env={**env, **overrides}, capture_output=True, text=True, timeout=30)
        (work/(label+'.stdout')).write_text(outcome.stdout)
        (work/(label+'.stderr')).write_text(outcome.stderr)
        print(label, 'EXIT', outcome.returncode, flush=True)
        print(outcome.stdout, end='', flush=True)
        print(outcome.stderr, end='', flush=True)
        result[label+'_exit'] = outcome.returncode
        statuses.append(outcome)
    result['status'] = ('RED' if statuses[0].returncode == 0 and statuses[1].returncode == 1
                        and 'RESULT RED wrong_source=1 wrong_write=1' in statuses[1].stdout
                        else 'GREEN' if all(s.returncode == 0 and 'RESULT GREEN' in s.stdout
                                            for s in statuses) else 'FAILED_CONTROL_OR_UNQUALIFIED')
    (work/'result.json').write_text(json.dumps(result, indent=2)+'\n')
    return 0 if result['status'] == 'GREEN' else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--keep', type=Path, help='exclusive new evidence directory')
    parser.add_argument('--core-only', action='store_true',
                        help='only identity/nonidentity desired-contract arms')
    args = parser.parse_args()
    if args.keep:
        args.keep.mkdir(parents=False, exist_ok=False)
        return run(args.keep.resolve(), args.core_only)
    with tempfile.TemporaryDirectory(prefix='ns-ata-memory-join-') as tmp:
        return run(Path(tmp), args.core_only)


if __name__ == '__main__':
    raise SystemExit(main())
