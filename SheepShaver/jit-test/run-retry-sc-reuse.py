#!/usr/bin/env python3
"""Private native SC-body lifecycle and interpreter differential; no guest media."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--binary', type=Path, required=True)
parser.add_argument('--output', type=Path)
parser.add_argument('--retry-line-index', choices=('0', '1'),
                    help='Explicit selector control for combined body/edge tests')
args = parser.parse_args()
binary = args.binary.resolve()
root = Path(__file__).resolve().parents[2]
out = args.output or Path(tempfile.mkdtemp(prefix='retry-sc-reuse-'))
out.mkdir(parents=True, exist_ok=True)
prefs = out / 'private.prefs'
prefs.write_text('ramsize 16777216\n')
clean = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
base = dict(NS_TEST_HEX='60000000', NS_TEST_DUMP='1', NS_TEST_JIT='1',
            NS_TEST_JIT_RETRY_SC_REUSE='1', NS_MACHINE='newworld',
            NS_EXC_ENTRY='0x00f1c000,0x00f1c000,0x00f1c000', NS_EXC_BARE='1',
            NS_NW_DEC_PUBLISHED='0', NS_M18_NK_SUPERVISOR='0',
            NS_JIT_RETRY_SC_INCOMING_DISPATCH='0')
if args.retry_line_index is not None:
    base['NS_JIT_RETRY_LINE_INDEX'] = args.retry_line_index
# Same pins as run-exc.sh: this tests architectural exception entry on private
# RAM, not a booted guest's published KDP/SC handler. Missing pins are refusals.
assert base['NS_M18_NK_SUPERVISOR'] == '0' and base['NS_NW_DEC_PUBLISHED'] == '0'
results = []
ordinary = {}


def run(name, extra, effective):
    env = {k:v for k,v in {**clean, **base, **extra}.items() if v is not None}
    proc = subprocess.run([str(binary), '--config', str(prefs)], env=env,
                          text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          timeout=90)
    (out / (name + '.log')).write_text(proc.stdout)
    (out / (name + '.env.json')).write_text(json.dumps({k:v for k,v in {**base, **extra}.items() if v is not None}, indent=2) + '\n')
    assert proc.returncode == 0, (name, proc.returncode)
    assert '[JIT-RETRY-SC-STATE] memory=PASS' in proc.stdout, name
    assert proc.stdout.count('[JIT-RETRY-SC-SELFTEST] PASS\n') == 1, name
    assert '[JIT-RETRY-SC-SELFTEST] full-state=PASS pc=00f1c000 srr0=00f15924' in proc.stdout, name
    m = re.search(r'lifecycle=PASS arm=(\d) reused=(\d+).*body_bytes=(\d+)', proc.stdout)
    assert m and int(m[1]) == effective, (name, 'arm receipt')
    assert int(m[2]) == ((8 if extra.get("NS_JIT_PHASE_LEDGER")=="1" else 7) if effective else 0), (name, 'reuse witness')
    if extra.get('NS_ICOUNT_EXACT') == '1':
        assert 'native_icount=3 armed=1 expected=3' in proc.stdout, name
    if extra.get('NS_JIT_INVALIDATION_SHADOW_AUDIT') == '1':
        assert '[JIT-INVALIDATION-SHADOW] summary=PASS' in proc.stdout, name
    if extra.get('NS_JIT_RETRY_SC_REUSE') == '1' and not effective:
        assert 'requested=1 effective=0 observer_refused=1' in proc.stdout, name
    incoming = env.get('NS_JIT_RETRY_SC_INCOMING_DISPATCH') in (None,'1')
    assert f'[JIT-RETRY-SC-INCOMING-SELFTEST] arm={int(incoming)} target_insns=2 caller_native=PASS' in proc.stdout, name
    if incoming:
        assert '[JIT-RETRY-SC-INCOMING] ARMED target=00f1591c default=on block-shape=unchanged' in proc.stdout, name
        assert 'pending_guard=PASS other_target=PASS' in proc.stdout, name
        decisions = re.search(r'\[JIT-RETRY-SC-INCOMING\] epilogues=(\d+) publications=(\d+) phase=cumulative counts=decisions-not-executions', proc.stdout)
        assert decisions and int(decisions[1]) > 0 and int(decisions[2]) > 0, name
    else:
        assert '[JIT-RETRY-SC-INCOMING] ARMED' not in proc.stdout, name
    regdump = '\n'.join(l for l in proc.stdout.splitlines() if l.startswith('REGDUMP'))
    assert regdump, name
    results.append(dict(name=name, effective=effective, reused=int(m[2]), body_bytes=int(m[3]),
                        status='PASS'))
    return regdump


for mode in ('0', '2'):
    for icount in ('0', '1'):
        common = dict(NS_JIT_INVALIDATION_INDEXED=mode, NS_ICOUNT_EXACT=icount)
        if mode == '2':
            common['NS_JIT_INVALIDATION_SHADOW_AUDIT'] = '1'
        c = run(f'index{mode}-icount{icount}-off', {**common, 'NS_JIT_RETRY_SC_REUSE': '0'}, 0)
        t = run(f'index{mode}-icount{icount}-on', {**common, 'NS_JIT_RETRY_SC_REUSE': '1'}, 1)
        assert c == t, ('ON/OFF REGDUMP', mode, icount)
        ordinary[(mode, icount)] = (c, t, results[-1]['body_bytes'])
# Incoming suppression must preserve the same two-word SC body and all reuse
# decisions in both invalidation selectors, with exact ICOUNT emission on/off.
for mode in ('0', '2'):
    for icount in ('0', '1'):
        common = dict(NS_JIT_INVALIDATION_INDEXED=mode, NS_ICOUNT_EXACT=icount,
                      NS_JIT_RETRY_SC_INCOMING_DISPATCH='1')
        if mode == '2': common['NS_JIT_INVALIDATION_SHADOW_AUDIT'] = '1'
        c = run(f'incoming-index{mode}-icount{icount}-reuse0', {**common, 'NS_JIT_RETRY_SC_REUSE': '0'}, 0)
        t = run(f'incoming-index{mode}-icount{icount}-reuse1', {**common, 'NS_JIT_RETRY_SC_REUSE': '1'}, 1)
        assert c == t, ('incoming ON/OFF reuse REGDUMP', mode, icount)
        baseline_c, baseline_t, baseline_bytes = ordinary[(mode, icount)]
        # Incoming ON executes three additional real caller controls (two live
        # targets and one injected pending site). Do not mistake this larger
        # fixture workload for a runtime ICOUNT mismatch. The final caller+SC
        # transition separately requires exactly three counted instructions.
        def architecture(dump): return re.sub(r' ICOUNT=\d+', '', dump)
        assert architecture(c) == architecture(baseline_c) and architecture(t) == architecture(baseline_t), ('incoming policy full state', mode, icount)
        if icount == '1':
            count = lambda dump: int(re.search(r' ICOUNT=(\d+)', dump)[1])
            assert count(c) - count(baseline_c) == 3 and count(t) - count(baseline_t) == 3, ('extra fixture calls', mode)
        assert results[-1]['body_bytes'] == baseline_bytes, ('unchanged SC body size', mode, icount)
run('incoming-literal-refusal', dict(NS_JIT_RETRY_SC_REUSE='1',
    NS_JIT_RETRY_SC_INCOMING_DISPATCH='true'), 1)
for enabled in ('0', '1'):
    run(f'ledger-{enabled}', dict(NS_JIT_RETRY_SC_REUSE=enabled, NS_JIT_PHASE_LEDGER='1'), int(enabled))
    text=(out/f'ledger-{enabled}.log').read_text()
    phase=json.loads(re.search(r'\[JIT-RETRY-SC-PHASE\] (.+)',text)[1])
    rpc=json.loads(re.search(r'\[JIT-RETRY-SC-PHASE-RPC\] (.+)',text)[1])
    assert phase['qualified'] and rpc['retrySc']==phase
    assert (phase['constructors'],phase['revived'],phase['refused'])==((1,1,2) if enabled=='1' else (2,0,0))
    assert '[JIT-RETRY-SC-PHASE-SELFTEST] PASS' in text
run('ledger-incoming', dict(NS_JIT_RETRY_SC_REUSE='1', NS_JIT_RETRY_SC_INCOMING_DISPATCH='1', NS_JIT_PHASE_LEDGER='1'), 1)
for control in ('NS_JIT_PROFILE', 'NS_JIT_NATIVE_MAP', 'NS_JIT_FATAL_MAP',
                'NS_M18_2043_PIO_ASSOC',
                'NS_M18_2043_CDEF16_PRODUCER', 'NS_M18_2043_WDEF_RETURN',
                'NS_M18_2043_WDEF_RESOURCE'):
    value = str(out / control) if control in ('NS_JIT_PROFILE', 'NS_JIT_NATIVE_MAP') else '1'
    run('refuse-' + control, {'NS_JIT_RETRY_SC_REUSE': '1', control: value}, 0)
for pc in ('0x00f1591c', '0x00f15920'):
    run('refuse-indirect-' + pc, dict(NS_JIT_RETRY_SC_REUSE='1', NS_JIT_INDIRECT_PROFILE=pc), 0)
run('refuse-target-words', dict(NS_JIT_RETRY_SC_REUSE='1',
    NS_JIT_TARGET_WORDS='0x12345678', NS_JIT_TARGET_WORDS_FOLLOW='8'), 0)
run('refuse-pointer-chase', dict(NS_JIT_RETRY_SC_REUSE='1', NS_JIT_POINTER_CHASE_ONCE='1'), 0)
# A nonliteral spelling must not arm the experiment.
for spelling in ('', 'true', '01', ' 1', '1 '):
    run('literal-refusal-'+repr(spelling),dict(NS_JIT_RETRY_SC_REUSE=spelling),0)
# None removes a setting, distinguishing unset defaults from literal arms.
common=dict(NS_JIT_INVALIDATION_INDEXED='2',NS_ICOUNT_EXACT='1',NS_JIT_INVALIDATION_SHADOW_AUDIT='1')
baseline_c,baseline_t,baseline_bytes=ordinary[('2','1')]
for name,controls,effective,incoming in (
    ('unset-both',dict(NS_JIT_RETRY_SC_REUSE=None,NS_JIT_RETRY_SC_INCOMING_DISPATCH=None),1,1),
    ('literal-both',dict(NS_JIT_RETRY_SC_REUSE='1',NS_JIT_RETRY_SC_INCOMING_DISPATCH='1'),1,1),
    ('reuse-unset-incoming0',dict(NS_JIT_RETRY_SC_REUSE=None,NS_JIT_RETRY_SC_INCOMING_DISPATCH='0'),1,0),
    *[(f'reuse-optout-{i}',dict(NS_JIT_RETRY_SC_REUSE=v,NS_JIT_RETRY_SC_INCOMING_DISPATCH=None),0,1) for i,v in enumerate(('0','','true','01',' 1','1 '))],
    *[(f'incoming-optout-{i}',dict(NS_JIT_RETRY_SC_REUSE=None,NS_JIT_RETRY_SC_INCOMING_DISPATCH=v),1,0) for i,v in enumerate(('0','','true','01',' 1','1 '))],
):
    dump=run('default-'+name,{**common,**controls},effective)
    baseline=baseline_t if effective else baseline_c
    assert architecture(dump)==architecture(baseline),('default full-state parity',name)
    count=lambda d:int(re.search(r' ICOUNT=(\d+)',d)[1])
    assert count(dump)-count(baseline)==3*incoming,('default exact caller counts',name)
    assert results[-1]['body_bytes']==baseline_bytes,('default unchanged body',name)


manifest = dict(status='PASS', binary=str(binary), sha256=hashlib.sha256(binary.read_bytes()).hexdigest(),
                source=subprocess.check_output(['git', '-C', str(root), 'rev-parse', 'HEAD'], text=True, timeout=60).strip(),
                source_dirty=bool(subprocess.check_output(['git', '-C', str(root), 'status', '--porcelain'], text=True, timeout=60).strip()),
                cases=results, guest_boot='UNRUN', speed='UNMEASURED')
(out / 'result.json').write_text(json.dumps(manifest, indent=2) + '\n')
print(f'RETRY-SC-REUSE PASS {len(results)} native cases; artifacts={out}')
