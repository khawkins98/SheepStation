#!/usr/bin/env python3
"""#334: the JIT-addressed register prefix must not depend on KPX_MAX_CPUS.

The AArch64 JIT reads and writes `powerpc_registers` through hardcoded byte offsets
(PPCR_* and PPC_JIT_PPCR_*). ppc-cpu.cpp pins many of them with static_asserts, but only
for the CPU count the emulator is built with, and that is 1. This test compiles the real
header for counts 1 and 2, needs no configured tree, and compares:

  1. every JIT offset constant, taken from the JIT sources, with the real field offset;
  2. the remaining (not JIT-addressed) fields between the two counts;
  3. that the lwarx/stwcx. reservation is an instance member, one per CPU, at both counts.

A new PPCR_* constant with no entry in JIT_FIELDS fails the test, so it cannot go unchecked.
The negative control restores the old static reservation members and must be rejected.

DELIBERATE LIMIT: this proves layout only. It does not show that two CPUs can run, that
reservations are coherent between them, or that a KPX_MAX_CPUS=2 emulator works.
"""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile
import unittest

SRC = Path(__file__).resolve().parents[2] / 'src'
CPU = SRC / 'kpx_cpu' / 'src'
JIT_DIR = CPU / 'cpu' / 'jit' / 'aarch64'
REGISTERS = CPU / 'cpu' / 'ppc' / 'ppc-registers.hpp'

DEFINE = re.compile(r'^[ \t]*#define[ \t]+((?:PPC_JIT_)?PPCR_\w+)(\(n\))?[ \t]+\S.*$', re.M)
NOT_OFFSETS = {'PPCR_SPCFLAGS_POLL_MASK'}

# JIT constant -> (field, element size for the (n) macros, XER byte setter)
JIT_FIELDS = {
    'PPCR_GPR': ('gpr', 4, None),
    'PPCR_GPR_HI': ('gpr_hi', 4, None),
    'PPCR_FPR': ('fpr', 8, None),
    'PPCR_VR': ('vr', 16, None),
    'PPCR_CR': ('cr', 0, None),
    'PPCR_XER': ('xer', 0, None),
    'PPCR_XER_SO': ('xer', 0, 'x.set_so(v)'),
    'PPCR_XER_OV': ('xer', 0, 'x.set_ov(v); x.set_so(0)'),
    'PPCR_XER_CA': ('xer', 0, 'x.set_ca(v)'),
    'PPCR_XER_CNT': ('xer', 0, 'x.set_count(v)'),
    'PPCR_XER_CMP': ('xer', 0, 'x.set_compare(v)'),
    'PPCR_VRSAVE': ('vrsave', 0, None),
    'PPCR_FPSCR': ('fpscr', 0, None),
    'PPCR_LR': ('lr', 0, None),
    'PPCR_CTR': ('ctr', 0, None),
    'PPCR_PC': ('pc', 0, None),
    'PPCR_SPCFLAGS': ('spcflags', 0, None),
    'PPCR_RESERVE_VALID': ('reserve_valid', 0, None),
    'PPCR_RESERVE_ADDR': ('reserve_addr', 0, None),
    'PPCR_SPRG0': ('sprg', 0, None),
    'PPCR_SRR0': ('srr0', 0, None),
    'PPCR_SRR1': ('srr1', 0, None),
    'PPCR_SR0': ('sr', 0, None),
    'PPCR_MSR': ('msr', 0, None),
    'PPCR_VSCR': ('vscr', 0, None),
    'PPC_JIT_PPCR_RAS_TOP': ('ras_top', 0, None),
    'PPC_JIT_PPCR_RAS_RING': ('ras_ring', 0, None),
}
OTHER_FIELDS = ('sdr1', 'bat', 'high_bat', 'dsisr', 'dar', 'hid0', 'thrm1', 'thrm2', 'thrm3',
                'tau_pad0', 'tau_sample_start_tb', 'tau_sample_armed', 'tau_irq_pending')
STATIC = -1  # printed for a static member, which has no offset

FIXTURE_HEAD = r'''
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <type_traits>
typedef uint8_t uint8; typedef uint16_t uint16; typedef uint32_t uint32; typedef uint64_t uint64;
typedef int8_t int8; typedef int16_t int16; typedef int32_t int32; typedef int64_t int64;
typedef uintptr_t uintptr;
#include "cpu/ppc/ppc-registers.hpp"

// A template, so that offsetof on a static member is discarded instead of ill-formed.
#define FIELD(f) \
template<class R> long off_##f() { \
    if constexpr (std::is_member_object_pointer<decltype(&R::f)>::value) \
        return (long)offsetof(R, f); \
    else \
        return -1; \
}
template<class F> long xer_byte(F set) {
    powerpc_xer_register x;
    set(x, 0x5a);
    unsigned char b[sizeof x];
    std::memcpy(b, &x, sizeof x);
    for (size_t i = 0; i < sizeof x; i++) if (b[i] == 0x5a) return (long)i;
    return -1000;
}
'''


def jit_constants():
    """Return {name: (is_macro_of_n, define line)} for every JIT register offset."""
    found = {}
    for path in sorted(JIT_DIR.iterdir()):
        if path.suffix not in ('.h', '.hpp', '.cpp', '.inc'):
            continue
        for m in DEFINE.finditer(path.read_text(encoding='utf-8')):
            if m.group(1) in NOT_OFFSETS:
                continue
            if m.group(1) in found:
                raise AssertionError(f'{m.group(1)} is defined twice in {JIT_DIR}')
            found[m.group(1)] = (bool(m.group(2)), m.group(0))
    return found


def fixture(constants):
    fields = sorted({f for f, _, _ in JIT_FIELDS.values()} | set(OTHER_FIELDS))
    out = [FIXTURE_HEAD]
    out += [line for _, line in constants.values()]
    out += [f'FIELD({f})' for f in fields]
    out.append('#if KPX_MAX_CPUS != 1\nFIELD(reserve_data)\n#endif')
    out.append('int main() {\n    typedef powerpc_registers R;')
    for name, (indexed, _) in constants.items():
        field, size, setter = JIT_FIELDS[name]
        actual = f'off_{field}<R>()'
        if setter:
            actual += f' + xer_byte([](powerpc_xer_register &x, int v) {{ {setter}; }})'
        for n in ((0, 31) if indexed else (None,)):
            macro = name if n is None else f'{name}({n})'
            step = 0 if n is None else n * size
            out.append(f'    printf("jit {macro} %ld %ld\\n", (long)({macro}), {actual} + {step}L);')
    for f in OTHER_FIELDS:
        out.append(f'    printf("other {f} 0 %ld\\n", off_{f}<R>());')
    out.append('    printf("other prefix_end 0 %ld\\n", (long)(offsetof(R, ras_ring) + sizeof(R::ras_ring)));')
    out.append('''#if KPX_MAX_CPUS != 1
    printf("tail reserve_data 0 %ld\\n", off_reserve_data<R>());
#endif
    return 0;
}''')
    return '\n'.join(out) + '\n'


def layout(cpus, header_text=None, constants=None):
    """Compile the header for `cpus` and return [(kind, name, jit, actual)]."""
    constants = constants or jit_constants()
    compiler = os.environ.get('CXX_FOR_TESTS') or shutil.which('clang++') or shutil.which('c++')
    if not compiler:
        raise AssertionError('no C++ compiler: the register layout is UNMEASURED')
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        includes = [f'-I{CPU}']
        if header_text is not None:
            shadow = root / 'shadow' / 'cpu' / 'ppc'
            shadow.mkdir(parents=True)
            (shadow / 'ppc-registers.hpp').write_text(header_text, encoding='utf-8')
            includes.insert(0, f'-I{root / "shadow"}')
        (root / 'layout.cpp').write_text(fixture(constants), encoding='utf-8')
        build = subprocess.run(
            [compiler, '-std=c++17', '-Wno-invalid-offsetof', f'-DKPX_MAX_CPUS={cpus}', *includes,
             str(root / 'layout.cpp'), '-o', str(root / 'layout')],
            capture_output=True, text=True, timeout=120)
        if build.returncode:
            raise AssertionError(f'KPX_MAX_CPUS={cpus} does not compile:\n{build.stderr}')
        run = subprocess.run([str(root / 'layout')], capture_output=True, text=True, check=True,
                             timeout=30)
    rows = []
    for line in run.stdout.splitlines():
        kind, name, jit, actual = line.split()
        rows.append((kind, name, int(jit), int(actual)))
    return rows


def violations(header_text=None):
    """Every way the two layouts break the JIT contract, as readable strings."""
    constants = jit_constants()
    by_count = {n: layout(n, header_text, constants) for n in (1, 2)}
    bad = []
    for n, rows in by_count.items():
        for kind, name, jit, actual in rows:
            if kind == 'jit' and jit != actual:
                where = 'a static member' if actual == STATIC else actual
                bad.append(f'KPX_MAX_CPUS={n}: {name}: JIT uses {jit}, field is {where}')
    one = {name: actual for kind, name, _, actual in by_count[1] if kind == 'other'}
    for kind, name, _, actual in by_count[2]:
        if kind == 'other' and actual != one[name]:
            bad.append(f'{name}: {one[name]} with one CPU, {actual} with two')
        if kind == 'tail' and actual < one['prefix_end']:
            where = 'is a static member' if actual == STATIC else f'at {actual} is inside the shared prefix'
            bad.append(f'{name} {where}')
    return bad


def restore_old_layout(text):
    """Put back the reservation block as it was before #334."""
    new = '\tuint32 reserve_valid;\n\tuint32 reserve_addr;\n'
    if text.count(new) != 1:
        raise AssertionError('reservation fields moved: update the negative control')
    old = ('#if KPX_MAX_CPUS == 1\n' + new + '#else\n\tstatic uint32 reserve_valid;\n'
           '\tstatic uint32 reserve_addr;\n#endif\n')
    return text.replace(new, old)


class VcpuRegisterLayout(unittest.TestCase):
    maxDiff = None

    def test_every_jit_constant_is_mapped(self):
        self.assertEqual(set(jit_constants()), set(JIT_FIELDS))

    def test_layout_matches_jit_for_one_and_two_cpus(self):
        self.assertEqual(violations(), [])

    def test_old_static_reservation_is_rejected(self):
        bad = violations(restore_old_layout(REGISTERS.read_text(encoding='utf-8')))
        self.assertFalse([b for b in bad if b.startswith('KPX_MAX_CPUS=1')], bad)
        for expected in ('KPX_MAX_CPUS=2: PPCR_RESERVE_VALID: JIT uses 1060, field is a static member',
                         'KPX_MAX_CPUS=2: PPCR_SPRG0: JIT uses 1068, field is 1060',
                         'KPX_MAX_CPUS=2: PPCR_MSR: JIT uses 1224, field is 1216'):
            self.assertIn(expected, bad)


if __name__ == '__main__':
    unittest.main()
