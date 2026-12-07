#!/usr/bin/env python3
"""Out-of-band cached-source ADD defect qualification; never a shipping hook.

--patch emits a reviewed one-site patch only. Apply/build with the external
control receipt tool, then restore source before the ordinary acceptance gates.
--clean/--mutant run immutable snapshots and retain the actual reduction.
"""
import argparse
import copy
import difflib
import json
from pathlib import Path
import runpy
import re
import struct

HERE = Path(__file__).resolve().parent
m = runpy.run_path(str(HERE/'pragmatic-differential.py'))
EMITTER = 'SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp'
ORIGINAL = '''\t\tcase 266: /* add / add. */
\t\t{\tint hA = ra_load(ra); int hB = ra_load(rb); int hD = ra_store(rd);
\t\t\temit32(0x0B000000 | (hB << 16) | (hA << 5) | hD); /* ADD Wd,Wn,Wm */'''
DEFECT = '''\t\tcase 266: /* add / add. */
\t\t{\t/* EXTERNAL POSITIVE CONTROL: corrupt only dirty cached-source consumption. */
            bool defect = ra == rb && ra_ppc_to_host[ra] >= 0 &&
                ra_dirty[ra_ppc_to_host[ra] - RA_FIRST_REG];
            int hA = ra_load(ra); int hB = ra_load(rb); int hD = ra_store(rd);
\t\t\temit32((defect ? 0x4B000000 : 0x0B000000) | (hB << 16) | (hA << 5) | hD);'''


def require_mutant_replay(case, certificate, result):
    if (result['first_divergence']['native'] != ['gpr',4] or
        result['mismatch']['native'] != ['gpr'] or result['mismatch']['interpreter'] or
        result['reference']['gpr'][4] != 12 or result['native']['gpr'][4] != 0):
        raise RuntimeError('retained mutant replay lost exact injected GPR4 failure')
    fresh = m['dependency_certificate'](case,result)
    if not m['same_dependency'](certificate,fresh):
        raise RuntimeError('retained mutant replay lost dependency certificate')
    return fresh


def main():
    ap = argparse.ArgumentParser(__doc__)
    ap.add_argument('--patch', type=Path)
    ap.add_argument('--clean', type=Path)
    ap.add_argument('--mutant', type=Path)
    ap.add_argument('--output', type=Path)
    args = ap.parse_args()
    if args.patch:
        source = (HERE.parent.parent/EMITTER).read_text()
        if source.count(ORIGINAL) != 1:
            raise RuntimeError('REFUSE emitter source anchor drift')
        args.patch.write_text(''.join(difflib.unified_diff(source.splitlines(True), source.replace(ORIGINAL, DEFECT).splitlines(True), fromfile='a/'+EMITTER, tofile='b/'+EMITTER)))
        return
    if not all((args.clean, args.mutant, args.output)):
        ap.error('require --patch or --clean/--mutant/--output')
    args.output.mkdir(parents=True, exist_ok=False)
    clean_dir, mutant_dir = args.output/'clean', args.output/'mutant'
    clean_dir.mkdir(); mutant_dir.mkdir()
    clean = m['pin_executable'](args.clean, clean_dir)
    mutant = m['pin_executable'](args.mutant, mutant_dir)
    if clean.sha256 == mutant.sha256:
        raise RuntimeError('REFUSE defect executable equals clean executable')
    case = m['generate'](0)
    # Only r3 -> r4 carries the failure. Padding has unrelated reaching defs.
    case['state'][3] = 5
    case['words'] = [0x38e70002, 0x39080003, 0x38630001, 0x39290004,
                     0x7c831a14, 0x394a0005, 0x396b0006, 0x60000000]
    baseline, _, _ = m['evaluate'](clean, case, args.output/'clean-original')
    if any(baseline['mismatch'].values()):
        raise RuntimeError('clean positive-control program disagrees')
    original, _, _ = m['evaluate'](mutant, case, args.output/'mutant-original')
    if original['first_divergence']['native'] != ['gpr',4] or original['mismatch']['interpreter']:
        raise RuntimeError('injected cached-source defect did not produce native GPR4 divergence')
    reduced, certificate = m['minimize'](mutant, case, original)
    if not certificate['complete']:
        raise RuntimeError('dependency reduction hit its bound')
    if reduced['words'] != [0x38630001, 0x7c831a14] or reduced['instruction_ids'] != [2,4]:
        raise RuntimeError('dependency control did not reduce to actual producer/consumer')
    (args.output/'counterexample.json').write_text(json.dumps(reduced,indent=2)+'\n')
    reduced = json.loads((args.output/'counterexample.json').read_text())
    clean_reduced, _, _ = m['evaluate'](clean, reduced, args.output/'clean-reduced')
    mutant_reduced, _, _ = m['evaluate'](mutant, reduced, args.output/'mutant-reduced')
    certificate['replayed'] = require_mutant_replay(reduced,certificate['original'],mutant_reduced)
    if any(clean_reduced['mismatch'].values()):
        raise RuntimeError('clean reduced program disagrees')
    # This differential confirms the injected defect needs the same-block dirty
    # producer; padding provides an unrelated multi-op witness after deletion.
    removed = copy.deepcopy(case)
    removed['words'] = m['delete_word'](case['words'],2)
    without_producer, _, _ = m['evaluate'](mutant, removed, args.output/'mutant-no-producer')
    if any(without_producer['mismatch'].values()):
        raise RuntimeError('mutant defect survives producer removal')
    for name, binary, program in (('clean-original',clean,case),('mutant-original',mutant,case),('clean-reduced',clean,reduced),('mutant-reduced',mutant,reduced)):
        state, log = m['run_lane'](binary,program,True,args.output/(name+'-dump'),{'NS_JIT_DUMP_ARM64':hex(m['ENTRY'])})
        checked = (clean_reduced if program is reduced else baseline) if binary is clean else (mutant_reduced if program is reduced else original)
        if m['differences'](checked['native'],state):
            raise RuntimeError('native dump replay changed architectural result')
        m['validate_events'](state,program,checked['trace'])
        match = re.search(rb'\[JIT-DUMP-ARM64\].*?\n((?:  \+[0-9a-f]+:[^\n]+\n?)+)', log)
        if not match:
            raise RuntimeError('native lowering dump absent')
        words = re.findall(rb'\b[0-9a-f]{8}\b',match[1])
        data = b''.join(struct.pack('<I',int(w,16)) for w in words)
        (args.output/(name+'.arm64')).write_bytes(data)
        # Optional analysis tool is mandatory for this explicit native control,
        # never a dependency of the portable fixture integrity tests.
        import capstone
        cs=capstone.Cs(capstone.CS_ARCH_ARM64,capstone.CS_MODE_LITTLE_ENDIAN)
        decoded=list(cs.disasm(data,0))
        if sum(ins.size for ins in decoded) != len(data):
            raise RuntimeError('incomplete native dump disassembly')
        (args.output/(name+'.asm')).write_text(''.join('%04x: %s %s\n' % (i.address,i.mnemonic,i.op_str) for i in decoded))
    # The range switch is checked at block ENTRY, not inside a compiled block.
    # Force the whole prefix through the consumer so each dispatch starts in
    # the range; this includes the producer and is not consumer-only isolation.
    forced = {'NS_JIT_INTERP_RANGE': '%x-%x' % (m['ENTRY'],m['ENTRY']+20)}
    reference,_=m['oracle'](case)
    bridge,log=m['run_lane'](mutant,case,True,args.output/'mutant-dependency-prefix-bridge',forced)
    if m['differences'](reference,bridge) or bridge['outer_fallback'] != 5:
        raise RuntimeError('forced dependency-prefix fallback did not remove mutant failure')
    (args.output/'case.json').write_text(json.dumps(case,indent=2)+'\n')
    (args.output/'counterexample.json').write_text(json.dumps(reduced,indent=2)+'\n')
    (args.output/'certificate.json').write_text(json.dumps(certificate,indent=2)+'\n')
    (args.output/'results.json').write_text(json.dumps(dict(status='PASS',clean_sha256=clean.sha256,mutant_sha256=mutant.sha256,
        original=original,clean_original=baseline,clean_reduced=clean_reduced,
        mutant_reduced=mutant_reduced,without_producer=without_producer,forced_dependency_prefix=bridge,
        scope='injected cache-hit defect only; no production defect or general optimizer attribution'),indent=2)+'\n')
    print('PPC-DEPENDENCY-CONTROL: PASS original=8 reduced=2 element=gpr[4] ids=2,4 producer-removal=agrees')


if __name__ == '__main__':
    main()
