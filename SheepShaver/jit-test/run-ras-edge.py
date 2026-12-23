#!/usr/bin/env python3
"""#36 Wave 2: Ptolemy ras-jit.c edge tests + RAS census verification. Asset-free, no boot.

Upstream test-matrix inspiration:
  - Ptolemy (tests/ras-jit.c / dadanobel, GPL-2.0 reference; cases written fresh).
  - Dolphin Emulator Project (JitArm64 WriteBLRExit / JosJuice, GPL-2.0-or-later).
  - Box64 (BOX64_DYNAREC_CALLRET / ptitSeb & ksco, MIT).

Covers the 4 edge cases required before enabling Host Return-Address Stack (RAS)
for bl/blr, plus default-off NS_JIT_RAS_CENSUS=1 telemetry:
  1. icbi-caller-modified: callee overwrites caller's C+4 (icbi + isync) or range-invalidates
     C+4 while active, then returns via blr.
  2. full-cache-flush: full JIT code-cache flush while callee is active, then blr returns.
  3. tlbie-mtsr-remap: callee executes tlbie, mtsr, or MSR[PR] flip remapping caller's EA
     before blr returns.
  4. deep-recursion-longjmp-pic: 100-deep recursion (>64-entry ring), longjmp mismatched
     mtlr/blr, and bcl 20,31,.+4 PIC LR-grab with no matching blr.
  5. cross-thread-spcflags-loop: cross-thread spcflags arrival during a tight bl/blr loop
     (proves return edges never starve interrupt polling or leak host SP frames).
  6. ras-census: NS_JIT_RAS_CENSUS=1 reports exact bl/bcl/PIC/bclr match and bclr/bcctr
     split counts; default-off prints no [JIT-RAS-CENSUS] line.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--output', type=Path)
a = p.parse_args()
binary = a.binary.resolve()
out = a.output or Path(tempfile.mkdtemp(prefix='ras-edge-'))
out.mkdir(parents=True, exist_ok=True)
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
home = out / 'home'
home.mkdir(exist_ok=True)
clean = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
clean.update(HOME=str(home), NS_USE_JIT='0', NS_TEST_DUMP='1',
             NS_TEST_HEX='60000000', NS_TEST_JIT='1', NS_TEST_JIT_RAS_EDGE='1')

BASE_CASES = (
    'icbi-caller-modified',
    'full-cache-flush',
    'tlbie-mtsr-remap',
    'deep-recursion-longjmp-pic',
    'cross-thread-spcflags-loop',
    'host-ras-verify',
)


def run_arm(name, extra):
    q = subprocess.run([str(binary), '--config', str(prefs)], env={**clean, **extra},
                       capture_output=True, text=True, timeout=120)
    text = q.stdout + q.stderr
    (out / f'{name}.log').write_text(text)
    if q.returncode != 0:
        addr2line_out = ''
        objdump_out = ''
        fn_prologue = []
        fn_sp_writes = []
        fn_pre_stp = []
        m_fault = re.search(r'fault_off=0x([0-9a-f]+)', text)
        m_lr = re.search(r'lr_off=0x([0-9a-f]+)', text)
        addrs = []
        if m_fault:
            addrs.append(f'0x{m_fault.group(1)}')
        if m_lr:
            addrs.append(f'0x{m_lr.group(1)}')
        if addrs:
            try:
                a2l = subprocess.run(
                    ['addr2line', '-f', '-C', '-i', '-e', str(binary), *addrs],
                    capture_output=True, text=True, timeout=15,
                )
                addr2line_out = (a2l.stdout + a2l.stderr).strip()
            except Exception as e:
                addr2line_out = f'addr2line error: {e!r}'
        if m_fault:
            fault_off = int(m_fault.group(1), 16)
            start_addr = max(0, fault_off - 0x60)
            stop_addr = fault_off + 0x20
            try:
                od = subprocess.run(
                    ['objdump', '-d', f'--start-address=0x{start_addr:x}',
                     f'--stop-address=0x{stop_addr:x}', str(binary)],
                    capture_output=True, text=True, timeout=15,
                )
                objdump_out = (od.stdout + od.stderr).strip()
            except Exception as e:
                objdump_out = f'objdump error: {e!r}'
            start_fn = max(0, fault_off - 0x550)
            stop_fn = fault_off + 0x6000
            try:
                od2 = subprocess.run(
                    ['objdump', '-d', f'--start-address=0x{start_fn:x}',
                     f'--stop-address=0x{stop_fn:x}', str(binary)],
                    capture_output=True, text=True, timeout=15,
                )
                lines = (od2.stdout + od2.stderr).splitlines()
                header_idx = next(
                    (i for i, l in enumerate(lines) if '<_Z29ppc_jit_aarch64_test_ras_edge' in l),
                    None,
                )
                if header_idx is not None:
                    fn_lines = [lines[header_idx]]
                    for l in lines[header_idx + 1:]:
                        if re.match(r'^[0-9a-fA-F]+\s+<[^>]+>:', l):
                            break
                        fn_lines.append(l)
                else:
                    fn_lines = lines
                insn_lines = [l for l in fn_lines if re.match(r'^\s*[0-9a-fA-F]+:\s', l)]
                fn_prologue = (([fn_lines[0]] if header_idx is not None else []) + insn_lines[:40])
                sp_pat = re.compile(r'(?:sp,\s*#1(?:1[2-9]|2[0-9]|3[0-2])|\b[xw]28)\b')
                fn_sp_writes = [l for l in insn_lines if sp_pat.search(l)][:60]
                stp_idx = next(
                    (i for i, l in enumerate(insn_lines)
                     if re.search(r'\bstp\b.*\bx28\b.*\[sp,\s*#112\]', l)),
                    None,
                )
                if stp_idx is not None:
                    fn_pre_stp = insn_lines[max(0, stp_idx - 20):stp_idx + 1]
            except Exception as e:
                fn_prologue = [f'objdump fn error: {e!r}']
        if addr2line_out:
            print(f'[ras-edge {name}] addr2line:\n{addr2line_out}', file=sys.stderr)
        if objdump_out:
            print(f'[ras-edge {name}] objdump:\n{objdump_out}', file=sys.stderr)
        if fn_prologue:
            print(f'[ras-edge {name}] fn_prologue:\n' + '\n'.join(fn_prologue), file=sys.stderr)
        if fn_pre_stp:
            print(f'[ras-edge {name}] fn_pre_stp:\n' + '\n'.join(fn_pre_stp), file=sys.stderr)
        if fn_sp_writes:
            print(f'[ras-edge {name}] fn_sp_112_132_x28:\n' + '\n'.join(fn_sp_writes), file=sys.stderr)
        assert q.returncode == 0, (
            name,
            q.returncode,
            [l for l in text.splitlines() if 'FAIL' in l or 'JIT-RAS-EDGE' in l or 'JIT-HOST-RAS' in l],
            addr2line_out,
            objdump_out,
            fn_prologue,
            fn_pre_stp,
            fn_sp_writes,
            text[-2000:],
        )
    assert '[JIT-RAS-EDGE-SELFTEST] PASS\n' in text, (
        name,
        [l for l in text.splitlines() if 'FAIL' in l or 'JIT-RAS-EDGE' in l or 'JIT-HOST-RAS' in l],
        text[-3000:],
    )
    assert 'GPR3=00000001' in text, (name, text[-1000:])
    for case in BASE_CASES:
        assert f'[JIT-RAS-EDGE-SELFTEST] case={case} PASS' in text, (name, case)
    return text


# TODO(temporary): repeat 10x to reliably trigger and diagnose the ~25% Linux ARM64 SIGSEGV;
# revert to a single run_arm('default', {}) once the root cause is fixed.
for _ in range(10):
    text_default = run_arm('default', {})
assert '[JIT-RAS-CENSUS]' not in text_default, 'default-off NS_JIT_RAS_CENSUS emitted output'
assert '[JIT-HOST-RAS] phase=selftest armed=1 ' in text_default, text_default[-2000:]
print(f'ras-edge default (NS_JIT_HOST_RAS=1): PASS ({len(BASE_CASES)} cases, census silent when off)')

text_ras_off = run_arm('ras-off', {'NS_JIT_HOST_RAS': '0'})
assert '[JIT-HOST-RAS] phase=selftest armed=0 sites_bl=0 sites_blr=0 pushes=0 hits=0 ' in text_ras_off, text_ras_off[-2000:]
print(f'ras-edge ras-off (NS_JIT_HOST_RAS=0 rollback): PASS ({len(BASE_CASES)} cases)')

text_reuse_off = run_arm('reuse-off', {'NS_JIT_CONTENT_REUSE': '0'})
print(f'ras-edge reuse-off: PASS ({len(BASE_CASES)} cases)')

text_census = run_arm('census-on', {'NS_JIT_RAS_CENSUS': '1'})
assert '[JIT-RAS-EDGE-SELFTEST] case=ras-census PASS' in text_census, text_census[-2000:]
assert '[JIT-RAS-CENSUS] phase=selftest ' in text_census, text_census[-2000:]
assert 'pushes_bl=5 ' in text_census and 'skipped_pic_bcl=3 ' in text_census, text_census[-2000:]
assert 'bclr_total=5 global_match=5 ' in text_census, text_census[-2000:]
assert 'ilk_rom_bcctr=1' in text_census, text_census[-2000:]
print(f'ras-edge census-on: PASS ({len(BASE_CASES) + 1} cases, [JIT-RAS-CENSUS] verified)')

print(f'JIT RAS edge + Host RAS + census fixture: PASS (logs {out})')
