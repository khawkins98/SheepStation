#!/usr/bin/env python3
"""Compile exact production admission/helper/codec composition; no PPC CPU runner."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

TESTS_DIR = Path(__file__).resolve().parent
HERE = TESTS_DIR.parent


def function(text, name):
    matches = list(re.finditer(r'^static inline [^\n]*\b' + name + r'\(', text, re.M))
    if len(matches) != 1:
        raise RuntimeError(f'{name}: expected one definition, got {len(matches)}')
    start = matches[0].start()
    brace = text.index('{', start)
    depth = 0
    # Braces in comments/string literals cannot terminate an extracted function.
    lexer = re.compile(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|[{}]', re.S)
    for token in lexer.finditer(text, brace):
        if token.group() == '{':
            depth += 1
        elif token.group() == '}':
            depth -= 1
            if depth == 0:
                return text[start:token.end()] + '\n'
    raise RuntimeError(f'{name}: missing closing brace')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--expect-red', action='store_true')
    parser.add_argument('--keep', type=Path, help='exclusive, previously absent artifact directory')
    args = parser.parse_args()
    production = HERE.parent / 'kpx_cpu/src/cpu/ppc/ppc-execute.cpp'
    text = production.read_text()
    names = ['ppc_data_shadow_address', 'ppc_data_arena_shadow_pointers',
             'ppc_data_arena_shadow_ready_or_fatal', 'ppc_data_arena_shadow_read',
             'ppc_data_arena_shadow_write', 'ppc_data_mmio_span',
             'ppc_data_mmio_fatal', 'ppc_data_mmio_read', 'ppc_data_mmio_write']
    pieces = [function(text, name) for name in names]
    begin, end = '#define DEFINE_PPC_DATA_ACCESS(SIZE, TYPE)', 'DEFINE_PPC_DATA_ACCESS(4, uint32)'
    if text.count(begin) != 1 or text.count(end) != 1:
        raise RuntimeError('scalar macro extraction boundary drift')
    pieces.append(text[text.index(begin):text.index(end)+len(end)] + '\n')
    pieces.append(function(text, 'ppc_data_needs_canonical_dr1'))
    cpu_header = HERE.parent / 'include/cpu_emulation.h'
    cpu = cpu_header.read_text()
    memory_begin = '// Mac memory access functions\n#if EMULATED_PPC'
    memory_end = '\n#else\nstatic inline uint32 ReadMacInt8'
    if cpu.count(memory_begin) != 1 or cpu.count(memory_end) != 1:
        raise RuntimeError('EMULATED_PPC accessor branch boundary drift')
    mac = function(cpu[cpu.index(memory_begin):cpu.index(memory_end)], 'Mac2HostAddr')
    # Strip unrelated session diagnostics before any lazy production env latch.
    env = {k: v for k, v in os.environ.items() if not k.startswith(('NS_', 'SHEEP'))}
    env['NS_MACHINE'] = 'newworld'
    env['NS_M18_HTAB_FAULT'] = '0'
    env['NS_M18_NK_NAMESPACE_EARLY_AUTHORITY'] = '0'
    def run(work):
        (work / 'actual_subpage.inc').write_text('\n'.join(pieces))
        (work / 'actual_mac2host.inc').write_text(mac)
        units = ['paged_mmu_live.cpp', 'paged_mmu.cpp', 'vm_data_realm.cpp',
                 'namespace_admission.cpp', 'mmio_bus.cpp']
        command = shlex.split(os.environ.get('CXX', 'clang++')) + [
            '-std=c++11', '-Wall', '-Wextra', '-g', '-DMACHINE_PROFILE_STANDALONE_TEST',
            '-include', 'cstdint', '-include', 'cstring', '-include', 'cstdlib',
            '-include', 'cstdio', '-include', 'cassert', '-I'+str(HERE.parent/'include'),
            '-I'+str(HERE.parent/'kpx_cpu/src'), '-I'+str(work),
            str(TESTS_DIR/'test_subpage_physical.cpp')]
        command += [str(HERE/u) for u in units] + ['-o', str(work/'test_subpage_physical')]
        for path in [production, cpu_header, HERE.parent/'kpx_cpu/src/cpu/vm.hpp',
                     TESTS_DIR/'test_subpage_physical.cpp', HERE/'machine_profile.cpp',
                     Path(__file__), *[HERE/u for u in units],
                     work/'actual_subpage.inc', work/'actual_mac2host.inc']:
            print('SHA256', hashlib.sha256(path.read_bytes()).hexdigest(), path, flush=True)
        print('EXTRACTED', ','.join(names), '+ scalar macro + actual admission + Mac2HostAddr', flush=True)
        print('COMPILE', shlex.join(command), flush=True)
        subprocess.run(command, check=True, env=env, timeout=120)
        subprocess.run([str(work/'test_subpage_physical')] + (['--expect-red'] if args.expect_red else []), check=True, env=env, timeout=120)
    if args.keep:
        args.keep.mkdir(parents=False, exist_ok=False)
        run(args.keep.resolve())
    else:
        with tempfile.TemporaryDirectory(prefix='ns-subpage-physical-') as tmp:
            run(Path(tmp))


if __name__ == '__main__':
    main()
