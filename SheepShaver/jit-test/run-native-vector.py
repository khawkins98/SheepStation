#!/usr/bin/env python3
"""Declared synthetic native-vector fixtures; no installed OS or recovery claim.

Each owned process initializes its page table, code and DSI stop handler before
cpu->execute. A precise helper must use nonidentity physical backing and abandon
the poisoned native successor on faults. Artifacts remain available for review.
"""
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import argparse

# #2210 step 2: the explicit --ab-only, --fast-route-only, --observer-pair and
# --observer-reference modes armed the retired research synthesizer
# (NS_M18_VECTOR_LANE) with custom physical-F20 handlers. They were retired, not
# migrated: the genuine NS_VEC_GATE route enters only an admitted NK handler named
# by SPRG3, so those handlers, the raw-route fast edge and the excursion observer
# have no genuine-path counterpart. See VECTOR-LANE-COMPATIBILITY.md for the lost
# coverage. The parser takes no options, so an old flag is an argparse error,
# never a silent default-mode run.
parser = argparse.ArgumentParser()
args = parser.parse_args()

root = Path(__file__).resolve().parents[1]
binary = root / 'src/Unix/SheepShaver'
binary_before = hashlib.sha256(binary.read_bytes()).hexdigest()
artifact = Path(tempfile.mkdtemp(prefix='ns-native-vector-'))
(artifact / 'source.diff').write_bytes(subprocess.check_output(['git', 'diff', 'HEAD', '--'], cwd=root, timeout=60))
(artifact / 'source.head').write_bytes(subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=root, timeout=60))
(artifact / 'config.h').write_bytes((root / 'src/Unix/config.h').read_bytes())
(artifact / 'runner.py').write_bytes(Path(__file__).read_bytes())
cases = ('load', 'store', 'load-miss', 'store-miss', 'store-protect', 'identity-protect',
         'load-real', 'store-real', 'store-authority', 'load-lowmem', 'store-lowmem',
         'load-remap', 'store-remap')
results = []
physical = bytes((0x23 + 11 * b) & 255 for b in range(48))
second_physical = bytes((0x6b + 7 * b) & 255 for b in range(48))
identity = bytes((0xd7 - 3 * b) & 255 for b in range(48))
payload = bytes((0x93 + 13 * b) & 255 for b in range(16))
lowmem = bytes((0x37 + 17 * b) & 255 for b in range(16))
for case in cases:
    remap = case.endswith('-remap')
    load = case.startswith('load')
    entry = '500f50e4' if load else '500f50f8'
    words = [0x39290020, 0x38600014 if load else 0x38800014, 0x70e7ffff, 0x10410c84,
             0x7c4918ce if load else 0x7c4921ce,
             0x42400014, 0x10621484, 0x916c0000, 0x3929ffe0, 0x4bffffdc, 0x90e80000, 0x4e800020]
    # Published shadow mandates canonical I-JIT in existing production policy.
    # Its NS_USE_JIT=0 sibling is unsupported, not an interpreter PASS.
    for jit in ((1,) if case == 'store-authority' else (0, 1)):
        run = artifact / f'{case}.{jit}'
        run.mkdir()
        prefs = run / 'prefs'
        prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
        env = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
        env.update(HOME=str(run), SDL_VIDEODRIVER='dummy', NS_TEST_HEX='60000000',
                   # #2210: the genuine MSR[VEC] gate replaces the retired research
                   # lane. The opcode harness keeps it off by default
                   # (vec_unavailable_nk.h opcode_harness), so arm it explicitly: the
                   # receipt below must show the gate reached with VEC enabled and
                   # nothing delivered or refused. NS_FP_GATE stays at its harness
                   # default (off); the fixture's handler is not FP-enabled.
                   NS_VEC_GATE='1',
                   NS_TEST_DATA_MMU='native-vector', NS_TEST_DATA_MMU_CASE=case,
                   NS_TEST_DATA_MMU_OUT=str(run / 'raw'), NS_GUEST_DATA_MMU='1',
                   NS_TEST_DUMP='1', NS_TEST_JIT=str(jit), NS_USE_JIT=str(jit),
                   NS_JIT_DEBUG_PC='500f50e4' if case.startswith('load') else '500f50f8',
                   NS_M18_NK_COPY_ACCESS='0', NS_M18_NK_COPY_DSISR_FORCE_ADMIT='0',
                   NS_M18_NK_NAMESPACE_EARLY_AUTHORITY='0', NS_M18_HTAB_FAULT='0',
                   NS_JIT_ROM_SIZE='400000', NS_JIT_CACHE_KB='1024')
        if remap and jit:
            # Existing emitted execution counters do not flush the cache or
            # substitute a different entry. Compilation logs alone cannot
            # establish that the second access actually reused the block.
            env.update(NS_JIT_PROFILE=str(run / 'profile'), NS_JIT_PROFILE_PC=entry)
        if remap:
            (run / 'declared.json').write_text(json.dumps(dict(
                entry=entry, words=[f'{w:08x}' for w in words], ea='10012120',
                initial_r9='100120ef', final_r9='1001210f', index='00000014', ctr_initial=2,
                initial_pte1='00200002', guest_replacement_pte1='00201002',
                first_physical=physical.hex(), second_physical=second_physical.hex(),
                identity=identity.hex(), payload=payload.hex(),
                scope='synthetic emulator revalidation; not hardware TLB maintenance'), indent=2) + '\n')
        child_before = hashlib.sha256(binary.read_bytes()).hexdigest()
        if child_before != binary_before:
            raise SystemExit('binary drift before child; no child launched')
        (run / 'launch.json').write_text(json.dumps(dict(
            binary=str(binary), binary_sha256=child_before,
            argv=[str(binary), '--config', str(prefs)],
            env={k: v for k, v in env.items() if k.startswith(('NS_', 'SDL_')) or k == 'HOME'},
            prefs_sha256=hashlib.sha256(prefs.read_bytes()).hexdigest()), indent=2) + '\n')
        with (run / 'log').open('w') as log:
            process = subprocess.Popen([str(binary), '--config', str(prefs)], env=env,
                                       stdout=log, stderr=subprocess.STDOUT)
            timeout = False
            try:
                status = process.wait(timeout=12)
            except subprocess.TimeoutExpired:
                timeout = True
                process.terminate()
                try:
                    status = process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    process.kill()
                    status = process.wait(timeout=3)
        log = (run / 'log').read_text()
        (run/'status.json').write_text(json.dumps(dict(pid=process.pid,status=status,timeout=timeout,reaped=process.returncode is not None),indent=2)+'\n')
        checks = {'process': status == 0 and not timeout}
        raw = (run / 'raw').read_text() if (run / 'raw').exists() else ''
        fields = dict(re.findall(r'(\w+)=([^\s]+)', raw))
        required = ('scope', 'after', 'physical', 'identity', 'vr', 'lowmem',
                    'poison', 'gpr7', 'cr', 'pte1', 'dar', 'srr0', 'srr1', 'dsisr', 'msr', 'pc', 'pvr')
        if remap:
            required += ('first_vr', 'second_physical', 'ctr', 'gpr9', 'source')
        checks['receipt'] = all(key in fields for key in required)
        if checks['receipt']:
            # #2210 step 3: the research lane's vector_outcome label went with the lane
            # (step 2 had already pinned it to 0 here). The enabled-path observation
            # comes from the genuine gate (gate_enabled_path below).
            checks['model_vec_enabled'] = fields['pvr'] == '000c0209'
            fault = 'miss' in case or 'protect' in case
            checks['scope'] = fields['scope'] == '1' and fields['after'] == '0'
            expected_phys = physical[:16] + payload + physical[32:] if case in ('store', 'store-authority', 'store-remap') else physical
            checks['physical'] = fields['physical'].strip('"') == expected_phys.hex()
            expected_identity = identity[:16] + payload + identity[32:] if case == 'store-real' else identity
            checks['identity'] = fields['identity'].strip('"') == expected_identity.hex()
            checks['vr'] = fields['vr'] == (second_physical[16:32] if case == 'load-remap' else physical[16:32] if case == 'load' else identity[16:32] if case == 'load-real' else lowmem if case == 'load-lowmem' else payload).hex()
            checks['lowmem'] = fields['lowmem'].strip('"') == (payload if case == 'store-lowmem' else lowmem).hex()
            checks['poison'] = fields['poison'] == ('00000000' if fault else '00001357')
            checks['dirty_gpr_cr'] = fields['gpr7'] == '00001357' and fields['cr'].startswith('4')
            checks['rc'] = fields['pte1'] == (
                # MPC7400UM Table 5-8: matched PTE protection sets R, not C.
                '10012100' if case == 'identity-protect' else
                '00200100' if case == 'store-protect' else
                '00201182' if case == 'store-remap' else
                '00201102' if case == 'load-remap' else
                '00200182' if case in ('store', 'store-authority') else
                '00200102' if case == 'load' else '00200002')
            checks['fault_state'] = (fields['dar'] == '10012120' and
                fields['srr0'] == ('500f50f4' if case.startswith('load') else '500f5108') and
                fields['srr1'] == '02000010' and fields['msr'] == '00000000' and
                fields['pc'] == '00f132d0' and fields['dsisr'] ==
                ('40000000' if case == 'load-miss' else '42000000' if case == 'store-miss' else '0a000000')) if fault else fields['dar'] == '00000000'
            if remap:
                expected_second = second_physical if load else second_physical[:16] + payload + second_physical[32:]
                checks['second_physical'] = fields['second_physical'].strip('"') == expected_second.hex()
                checks['first_load'] = not load or fields['first_vr'] == physical[16:32].hex()
                checks['guest_count_same_operand'] = fields['ctr'] == '00000000' and fields['gpr9'] == '1001210f'
                checks['terminal'] = fields['pc'] == '10008000' and fields['msr'] == '02000010'
                checks['declared_code'] = fields['source'].strip('"') == ''.join(f'{w:08x}' for w in words)
        rows = [line for line in log.splitlines() if line.startswith('[NATIVE-VECTOR-ADMISSION]')]
        # The handler may issue scalar accesses too; the exact pin must have
        # exactly one admission and all historic authority inputs must be zero.
        pin = '500f50f4' if case.startswith('load') else '500f5108'
        rows = [line for line in rows if f'pc={pin} ' in line]
        zero_fields = ('arena', 'early', 'opcode_test', 'force')
        one_fields = ('native', 'family_lease')
        if case == 'store-authority':
            one_fields += ('shadow', 'production', 'instruction_lease')
        else:
            zero_fields += ('shadow', 'production', 'instruction_lease')
        checks['admission'] = len(rows) == (2 if remap else 1) and all(
            all(f'{field}=0' in row for field in zero_fields) and
            all(f'{field}=1' in row for field in one_fields) for row in rows)
        if remap:
            checks['same_access_twice'] = len(rows) == 2 and all(
                f'op={"7c4918ce" if load else "7c4921ce"} ea=10012120 width=16 write={0 if load else 1} ' in row for row in rows)
            if jit:
                profile = (run / 'profile').read_text() if (run / 'profile').exists() else ''
                # Profile lines have two spaces of indentation; strip only
                # indentation, never accept a different PC or aggregate count.
                checks['cached_block_twice'] = len(re.findall(rf'^\s*{entry} : 2 generated / [0-9]+ full-dispatch entries$', profile, re.M)) == 1
                checks['single_compilation'] = log.count(f'JIT-DBG {entry}: compiled n=5 complete=1') == 1
                checks['single_fallback'] = log.count(f'JIT-DBG {entry}: compile_one FALLBACK->inline-interp at +0x10 op={"7c4918ce" if load else "7c4921ce"}') == 1
        # Genuine-gate enabled path: the gate armed once from env with only the vector
        # unit wrapping decode entries, and nothing was delivered or refused. A gated word run
        # with MSR[VEC] clear would print F20 or UNRESOLVED and count here. Limit: the wrapper counts only VEC-clear
        # decisions, so this does NOT prove a wrapped word ran; the data checks
        # above own execution. Not an F20 delivery witness either
        # (run-unavail-gate-jit-reuse.py owns that).
        summary = re.findall(r'^\[VEC-GATE\] summary delivered_shared=(\d+) delivered_probe=(\d+) '
                             r'delivered_fp=\d+ no_save_area=\d+ ctx_unread=\d+ nested=\d+ '
                             r'refused_msr=(\d+) refused_no_table=(\d+) refused_no_handler=(\d+) '
                             r'refused_unknown_handler=(\d+) ', log, re.M)
        checks['gate_enabled_path'] = (log.count('[VEC-GATE] armed (env)') == 1 and
            len(re.findall(r'^\[VEC-GATE\] wrapped [1-9]\d* decode entries \(vec=1 fp=0\)', log, re.M)) == 1 and
            summary == [('0',) * 6] and '[VEC-GATE] F20 ' not in log and
            '[VEC-GATE] UNRESOLVED' not in log and '[VEC-GATE] REFUSED' not in log)
        checks['jit_bridge'] = not jit or (
            '[IJIT] canonical translation cache' in log if case == 'store-authority' else
            'FALLBACK->inline-interp' in log and f'op={"7c4918ce" if case.startswith("load") else "7c4921ce"}' in log)
        ok = all(checks.values())
        results.append(dict(case=case, jit=jit, pid=process.pid, reaped=True, status=status, timeout=timeout,
                            verdict='PASS' if ok else 'FAIL', checks=checks))
        print(f'NATIVE-VECTOR {case}.{jit} {"PASS" if ok else "FAIL"} ' +
              ','.join(k for k, v in checks.items() if not v), flush=True)
binary_after = hashlib.sha256(binary.read_bytes()).hexdigest()
(artifact / 'results.json').write_text(json.dumps(dict(
    binary_sha256_before=binary_before, binary_sha256_after=binary_after,
    binary_unchanged=binary_before == binary_after, mode='existing',
    selected_binary=str(binary),
    unmeasured={'store-authority.0': 'existing published-shadow policy mandates canonical I-JIT'},
    results=results), indent=2) + '\n')
print(f'ARTIFACTS={artifact}')
print('NATIVE-VECTOR store-authority.0 UNMEASURED existing published-shadow policy mandates canonical I-JIT')
raise SystemExit(0 if binary_before == binary_after and all(r['verdict'] == 'PASS' for r in results) else 3)
