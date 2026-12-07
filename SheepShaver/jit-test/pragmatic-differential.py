#!/usr/bin/env python3
"""Opt-in bounded PPC differential using real legacy JIT/handlers and Unicorn.

Independent method adaptation, no source copied from Ptolemy c5e4e005.
Frozen corpus v1: seeds 0..999, xorshift32, at most 63 words + appended blr.
Requires unicorn==2.1.4. No prefs, device initialization, ROM or disk input.
"""
import argparse
from concurrent.futures import ProcessPoolExecutor
import copy
import ctypes
from dataclasses import dataclass
import hashlib
import json
import os
import re
import time
import uuid
from pathlib import Path
import struct
import subprocess
import sys

BASE, ENTRY, TERMINAL, DATA = 0x10000000, 0x10004fc0, 0x10008000, 0x10001000
BUDGET = 256
FIELDS = ('gpr', 'cr', 'xer', 'lr', 'ctr', 'pc', 'msr', 'memory', 'steps')


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


# Only the reviewed macOS arm64 Unicorn 2.1.4 image is qualified. A package
# version alone cannot identify the core: LIBUNICORN_PATH precedes package libs.
ORACLE_SHA256 = '7207c8e3d7a63118fb0bca73e01816797fd51b1d8a39a4cbc7abfd562ee59c85'
ORACLE_CORE_VERSION = (2, 1, 33621247)


def loaded_image_path(lib):
    # Resolve a symbol from the actual CDLL handle through dyld, rather than
    # guessing its installation directory. Other loaders are deliberately
    # unqualified; even a compatible core must not publish an assumed identity.
    if sys.platform != 'darwin' or not isinstance(lib, ctypes.CDLL):
        raise RuntimeError('REFUSE unsupported oracle loader')

    class DlInfo(ctypes.Structure):
        _fields_ = [('filename', ctypes.c_char_p), ('base', ctypes.c_void_p),
                    ('symbol', ctypes.c_char_p), ('address', ctypes.c_void_p)]

    info = DlInfo()
    dladdr = ctypes.CDLL(None).dladdr
    dladdr.argtypes = [ctypes.c_void_p, ctypes.POINTER(DlInfo)]
    dladdr.restype = ctypes.c_int
    if not dladdr(ctypes.cast(lib.uc_version, ctypes.c_void_p), ctypes.byref(info)) or not info.filename:
        raise RuntimeError('REFUSE unresolved loaded oracle image')
    path = Path(os.fsdecode(info.filename))
    if not path.is_absolute():
        raise RuntimeError('REFUSE non-absolute loaded oracle image')
    return path.resolve(strict=True)


def oracle_identity():
    import unicorn
    from unicorn.unicorn_py3 import unicorn as binding
    try:
        if unicorn.__version__ != '2.1.4':
            raise RuntimeError('REFUSE unsupported oracle package version')
        lib = binding.uclib
        path = loaded_image_path(lib)
        # Require the loader's selected pathname and the symbol's image to agree.
        # This checks the selected on-disk file, not an in-memory image seal;
        # concurrent file replacement after dyld loading remains outside scope.
        selected = Path(os.fsdecode(lib._name)).resolve(strict=True)
        if selected != path:
            raise RuntimeError('REFUSE oracle CDLL/image path disagreement')
        digest = sha(path)
        core = tuple(unicorn.uc_version())
        if digest != ORACLE_SHA256 or core != ORACLE_CORE_VERSION:
            raise RuntimeError('REFUSE unsupported oracle file hash/core identity')
        return dict(oracle_version=unicorn.__version__, oracle_library=str(path),
                    oracle_cdll_name=os.fsdecode(lib._name), oracle_sha256=digest,
                    oracle_core_version=list(core),
                    oracle_path_binding='dladdr(CDLL uc_version); selected pathname agrees',
                    oracle_LIBUNICORN_PATH=os.environ.get('LIBUNICORN_PATH'))
    except (AttributeError, OSError, TypeError, ValueError) as exc:
        raise RuntimeError('REFUSE unresolved oracle loader identity: ' + str(exc)) from exc


@dataclass(frozen=True)
class Executable:
    path: Path
    sha256: str

    def verify(self):
        if sha(self.path) != self.sha256:
            raise RuntimeError('REFUSE owned executable snapshot changed')


def pin_executable(source, output):
    # Builds never target this owned read-only copy. Hash the exact bytes copied,
    # not a pathname that a subsequent make can replace between lane launches.
    data = source.read_bytes()
    path = output / 'executable' / 'SheepShaver'
    path.parent.mkdir()
    path.write_bytes(data)
    path.chmod(0o555)
    binary = Executable(path.resolve(), hashlib.sha256(data).hexdigest())
    binary.verify()
    return binary


class Random:
    # Defined here rather than random.Random so the corpus does not drift with
    # Python's distribution helpers. All arithmetic wraps to unsigned 32 bits.
    def __init__(self, seed):
        self.x = (seed ^ 0x9e3779b9) & 0xffffffff

    def next(self):
        x = self.x
        x ^= (x << 13) & 0xffffffff
        x ^= x >> 17
        x ^= (x << 5) & 0xffffffff
        self.x = x & 0xffffffff
        return self.x


def generate(seed):
    rng = Random(seed)
    gpr = [rng.next() for _ in range(32)]
    gpr[1] = DATA
    state = gpr + [rng.next(), rng.next() & 0xe000007f, TERMINAL, rng.next() % 5]
    memory = bytes(rng.next() & 255 for _ in range(256)).hex()
    # Carry input, source/destination aliasing, dependent operations and RAM
    # are present in every case, even if later randomly selected branches skip.
    words = [0x38630001, 0x7c831a15, 0x7ca42115, 0x90610000, 0x80c10000]
    length = 24 + rng.next() % 40
    while len(words) < length:
        i = len(words)
        d, a, b = [3 + rng.next() % 8 for _ in range(3)]
        kind = rng.next() % 9
        if kind == 0:
            op = (14, 15, 12, 13)[rng.next() % 4]
            word = op << 26 | d << 21 | a << 16 | rng.next() & 0xffff
        elif kind == 1:
            op = (24, 26, 28)[rng.next() % 3]
            word = op << 26 | d << 21 | a << 16 | rng.next() & 0xffff
        elif kind == 2:
            xo = (266, 10, 138, 40, 8, 136, 104)[rng.next() % 7]
            if xo == 104:
                b = 0
            word = 31 << 26 | d << 21 | a << 16 | b << 11 | xo << 1
            word |= (rng.next() & 1) << 10 | rng.next() & 1  # OE and Rc
        elif kind == 3:
            xo = (28, 444, 316)[rng.next() % 3]
            word = 31 << 26 | d << 21 | a << 16 | b << 11 | xo << 1 | rng.next() & 1
        elif kind == 4:
            op = (10, 11)[rng.next() % 2]
            word = op << 26 | (rng.next() % 8) << 23 | a << 16 | rng.next() & 0xffff
        elif kind == 5:
            op = (32, 36)[rng.next() % 2]
            word = op << 26 | d << 21 | 1 << 16 | (rng.next() % 64) * 4
        elif kind == 6:
            bo = (4, 12, 16, 18)[rng.next() % 4]
            delta = 1 + rng.next() % min(4, length-i)
            word = 16 << 26 | bo << 21 | (rng.next() % 32) << 16 | delta * 4
        elif kind == 7:
            word = 18 << 26 | (1 + rng.next() % min(4, length-i)) * 4
        else:
            word = 21 << 26 | d << 21 | a << 16 | (rng.next() % 32) << 11
            word |= (rng.next() % 32) << 6 | (rng.next() % 32) << 1 | rng.next() & 1
        words.append(word)
    return dict(seed=seed, words=words, state=state, memory=memory)


def oracle(case):
    import unicorn as uc
    from unicorn import ppc_const as p
    identity = oracle_identity()
    cpu = uc.Uc(uc.UC_ARCH_PPC, uc.UC_MODE_PPC32 | uc.UC_MODE_BIG_ENDIAN)
    cpu.ctl_set_cpu_model(p.UC_CPU_PPC32_750_V3_1)
    cpu.mem_map(BASE, 0x10000)
    cpu.mem_write(ENTRY, b''.join(struct.pack('>I', w) for w in case['words'] + [0x4e800020]))
    cpu.mem_write(TERMINAL, struct.pack('>I', 0x18000001))
    cpu.mem_write(DATA, bytes.fromhex(case['memory']))
    regs = [getattr(p, 'UC_PPC_REG_%d' % i) for i in range(32)]
    # Unicorn 2.1.4's XER register API touches env->xer but not split SO/OV/CA.
    # Transport architecturally through SPR 1, preserving all defined bits.
    # MPC750UM/D section 2.1 (SPR access); upstream 2.1.4
    # qemu/target/ppc/unicorn.c reg_read/reg_write UC_PPC_REG_XER.
    # These setup/capture instructions are outside the counted test program.
    cpu.mem_write(BASE+0x2000, struct.pack('>II', 0x7c0103a6, 0x7c0102a6))
    cpu.reg_write(p.UC_PPC_REG_0, case['state'][33])
    cpu.emu_start(BASE+0x2000, BASE+0x2004, count=1)
    for reg, value in zip(regs, case['state']):
        cpu.reg_write(reg, value)
    for reg, value in zip((p.UC_PPC_REG_CR, p.UC_PPC_REG_LR, p.UC_PPC_REG_CTR), (case['state'][32], case['state'][34], case['state'][35])):
        cpu.reg_write(reg, value)
    cpu.reg_write(p.UC_PPC_REG_MSR, 0)
    trace = []
    def step(cpu, pc, size, user):
        if not ENTRY <= pc <= ENTRY + 4*len(case['words']):
            raise RuntimeError('oracle escaped code extent')
        trace.append(pc)
    hook = cpu.hook_add(uc.UC_HOOK_CODE, step)
    cpu.emu_start(ENTRY, TERMINAL, timeout=2_000_000, count=BUDGET)
    if cpu.reg_read(p.UC_PPC_REG_PC) != TERMINAL or len(trace) >= BUDGET:
        raise RuntimeError('oracle did not terminate within budget')
    result = dict(gpr=[cpu.reg_read(r) for r in regs], pc=cpu.reg_read(p.UC_PPC_REG_PC),
                  msr=cpu.reg_read(p.UC_PPC_REG_MSR), memory=bytes(cpu.mem_read(DATA, 256)).hex(), steps=len(trace))
    for name in ('cr', 'lr', 'ctr'):
        result[name] = cpu.reg_read(getattr(p, 'UC_PPC_REG_' + name.upper()))
    cpu.hook_del(hook)
    result['xer_api_raw'] = cpu.reg_read(p.UC_PPC_REG_XER)
    cpu.emu_start(BASE+0x2004, BASE+0x2008, count=1)
    result['xer'] = cpu.reg_read(p.UC_PPC_REG_0)
    if oracle_identity() != identity:
        raise RuntimeError('REFUSE oracle identity changed during case')
    result['oracle_identity'] = identity
    return result, trace


def oracle_transport_regression():
    # Fixed architectural answers, independent of either NewSheep lane.
    # addo. sets OV for signed overflow, SO is sticky, CA is untouched;
    # CR0 records signed result and XER.SO (MPC750UM/D 2.3.4.1.1).
    receipts = []
    for xer, a, b, expected_xer, expected_cr in (
        (0, 0x7fffffff, 1, 0xc0000000, 0x90000000),
        (0xe0000041, 1, 1, 0xa0000041, 0x50000000),
    ):
        case = generate(0)
        case['words'] = [0x7c642e15]  # addo. r3,r4,r5
        case['state'][4:6] = [a, b]
        case['state'][32:34] = [0, xer]
        result, _ = oracle(case)
        if result['xer'] != expected_xer or result['cr'] != expected_cr:
            raise RuntimeError('XER oracle transport regression failed')
        receipts.append(dict(initial_xer=xer, expected_xer=expected_xer,
                             expected_cr=expected_cr, observed=result))
    for value in (0x80000041, 0x40000041, 0x20000041):
        case = generate(0)
        case['words'] = [0x60000000]
        case['state'][33] = value
        result, _ = oracle(case)
        if result['xer'] != value or result['gpr'] != case['state'][:32]:
            raise RuntimeError('asymmetric XER transport/state preservation failed')
        receipts.append(dict(initial_xer=value, expected_xer=value, observed=result))
    return receipts


def validate_state(state, native):
    wanted = 'legacy-native' if native else 'interpreter-bridge'
    if state['lane'] != wanted or state['pc'] != TERMINAL or not 0 < state['steps'] < BUDGET:
        raise RuntimeError('lane/termination witness absent')
    if native and (not state['native_calls'] or state['max_block'] < 2):
        raise RuntimeError('native multi-instruction coverage absent')
    if not native and state['bridges'] != state['steps']:
        raise RuntimeError('interpreter handler witness absent')
    if not 0 <= state['fallback'] <= state['bridges'] <= state['steps']:
        raise RuntimeError('interpreter accounting does not conserve')
    if (state['outer_fallback'] != state['fallback'] or
        state['inline_bridges'] != (state['bridges']-state['fallback'] if native else 0) or
        state['interpreter_steps'] != (0 if native else state['bridges']) or
        state['bridges'] != state['outer_fallback'] + state['inline_bridges'] + state['interpreter_steps']):
        raise RuntimeError('outer/inline/interpreter accounting does not conserve')
    if state['native_steps'] != state['steps'] - state['bridges']:
        raise RuntimeError('native semantic accounting does not conserve')


def run_lane(binary, case, native, evidence=None, overrides=None):
    # Minimal owned child environment; no ambient diagnostic, prefs, or runtime
    # lane can contaminate these inputs. The opcode entry precedes prefs startup.
    env = {k: os.environ[k] for k in ('PATH', 'TMPDIR') if k in os.environ}
    env.update(NS_TEST_PRAGMATIC='1', NS_USE_JIT='0', NS_TEST_JIT=str(int(native)),
               NS_ICOUNT_EXACT='1', NS_JIT_NO_CHAIN='1', NS_TEST_DUMP='1',
               NS_TEST_HEX=' '.join('%08x' % w for w in case['words']),
               NS_TEST_PRAGMATIC_STATE=' '.join('%08x' % w for w in case['state']),
               NS_TEST_PRAGMATIC_MEMORY=case['memory'])
    if overrides:
        env.update(overrides)  # Only explicitly owned control calls supply this.
    binary.verify()
    proc = subprocess.run([str(binary.path)], env=env, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=30)
    log = ('PRAGMATIC-BINARY: sha256=%s path=%s\n' % (binary.sha256, binary.path)).encode() + proc.stdout + proc.stderr
    if evidence:
        evidence.with_suffix('.native.log' if native else '.interpreter.log').write_bytes(log)
    binary.verify()
    rows = [line[len(b'PRAGMATIC-STATE: '):] for line in log.splitlines() if line.startswith(b'PRAGMATIC-STATE: ')]
    if proc.returncode or len(rows) != 1:
        raise RuntimeError('adapter refused/failed rc=%s: %s' % (proc.returncode, log[-2000:].decode(errors='replace')))
    state = json.loads(rows[0])
    state['binary_sha256'] = binary.sha256
    state['native_steps'] = state['steps'] - state['bridges']
    events = []
    for line in log.decode(errors='replace').splitlines():
        if line.startswith('PRAGMATIC-BLOCK: '):
            m = re.fullmatch(r'PRAGMATIC-BLOCK: pc=([0-9a-f]+) next=([0-9a-f]+) ppc=(\d+) bytes=(\d+) executed=(\d+) bridges=(\d+)', line)
            if not m:
                raise RuntimeError('malformed native block witness')
            pc, end, static, size, executed, bridges = m.groups()
            events.append(dict(pc=int(pc,16), next=int(end,16), static=int(static), bytes=int(size), executed=int(executed), bridges=int(bridges), native=True))
        elif line.startswith('PRAGMATIC-STEP: '):
            m = re.fullmatch(r'PRAGMATIC-STEP: pc=([0-9a-f]+) next=([0-9a-f]+)', line)
            if not m:
                raise RuntimeError('malformed interpreter step witness')
            events.append(dict(pc=int(m[1],16), next=int(m[2],16), executed=1, bridges=1, native=False))
    state['events'] = events
    validate_state(state, native)
    return state, log


def differences(a, b):
    return [field for field in FIELDS if a[field] != b[field]]


def divergent_element(a, b):
    for field in FIELDS:
        if a[field] == b[field]:
            continue
        if field == 'gpr':
            return [field, next(i for i in range(32) if a[field][i] != b[field][i])]
        if field == 'memory':
            return [field, next(i for i in range(256) if a[field][2*i:2*i+2] != b[field][2*i:2*i+2])]
        return [field, None]
    return None


def evaluate(binary, case, evidence=None):
    reference, trace = oracle(case)
    interp, ilog = run_lane(binary, case, False, evidence)
    native, nlog = run_lane(binary, case, True, evidence)
    for state in (interp, native):
        validate_events(state, case, trace)
    mismatch = {'interpreter': differences(reference, interp), 'native': differences(reference, native)}
    first = {lane: divergent_element(reference, state) for lane, state in
             (('interpreter', interp), ('native', native))}
    return dict(reference=reference, trace=trace, interpreter=interp, native=native,
                mismatch=mismatch, first_divergence=first), ilog, nlog


def evaluate_job(job):
    binary, case, prefix = job
    try:
        return evaluate(binary, case, prefix), None
    except Exception as exc:
        return None, dict(seed=case['seed'], error=str(exc))


def fallback_control(binary, output):
    receipts = []
    for seed in (0, 3):
        case = generate(seed)
        reference, _ = oracle(case)
        baseline, _ = run_lane(binary, case, True, output / ('fallback-baseline-%d' % seed))
        forced, _ = run_lane(binary, case, True, output / ('fallback-forced-%d' % seed),
                             {'NS_JIT_INTERP_RANGE': '%x-%x' % (ENTRY, ENTRY+4)})
        if (differences(reference, forced) or forced['outer_fallback'] != 1 or
            forced['inline_bridges'] != baseline['inline_bridges'] or
            forced['bridges'] != baseline['bridges']+1):
            raise RuntimeError('forced outer/inline fallback conservation failed')
        receipts.append(dict(seed=seed, baseline=baseline, forced=forced))
    # Pinning control: alter only an owned disposable copy and require refusal
    # before launch. The input build path and measured snapshot stay untouched.
    altered = output / 'altered-executable-control'
    altered.write_bytes(binary.path.read_bytes()+b'corruption-control')
    try:
        Executable(altered, binary.sha256).verify()
    except RuntimeError:
        pass
    else:
        raise RuntimeError('binary corruption control survived')
    mutable_source = output / 'mutable-input-control'
    mutable_source.write_bytes(binary.path.read_bytes())
    container = output / 'binding-control'
    container.mkdir()
    independent_copy = pin_executable(mutable_source, container)
    mutable_source.write_bytes(b'not an executable: original-path replacement control')
    state, _ = run_lane(independent_copy, generate(0), True, output / 'binding-control-result')
    reference, _ = oracle(generate(0))
    if differences(reference, state):
        raise RuntimeError('owned executable did not survive original-path replacement')
    (output/'binary-controls.json').write_text(json.dumps(dict(
        corrupt_snapshot_refused=True, original_path_replacement_isolated=True,
        launched_sha256=state['binary_sha256']),indent=2)+'\n')
    elements = []
    for field, indices in (('gpr', (3, 4)), ('memory', (0, 1))):
        for index in indices:
            bad = copy.deepcopy(state)
            if field == 'gpr':
                bad[field][index] ^= 1
            else:
                memory = bytearray.fromhex(bad[field])
                memory[index] ^= 1
                bad[field] = memory.hex()
            element = divergent_element(reference, bad)
            if element != [field, index]:
                raise RuntimeError('exact divergent element control failed')
            elements.append(element)
    (output/'element-controls.json').write_text(json.dumps(dict(
        distinct_elements=elements, scope='comparator element controls only; native dependency qualification is a separate injected-defect experiment'),indent=2)+'\n')
    return receipts


def delete_word(words, index):
    # Relocate only the admitted relative forward branches. An edge targeting the
    # removed word now targets its successor, keeping minimization executable.
    result = []
    for i, word in enumerate(words):
        if i == index:
            continue
        op = word >> 26
        if op in (16, 18):
            mask = 0xfffc if op == 16 else 0x03fffffc
            target = i + (word & mask) // 4
            new_i = i - (i > index)
            new_target = target - (target > index)
            word = (word & ~mask) | ((new_target-new_i)*4)
            if new_target <= new_i:
                word = 0x60000000
        result.append(word)
    return result


def validate_events(state, case, trace):
    # Partition the independently executed trajectory by actual dispatch returns.
    # This proves counts/entry/exit, not intermediate native register values.
    offset = 0
    for event in state['events']:
        n = event['executed']
        segment = trace[offset:offset+n]
        after = trace[offset+n] if offset+n < len(trace) else TERMINAL
        if not segment or segment[0] != event['pc'] or event['next'] != after:
            raise RuntimeError('dispatch trajectory witness disagrees with reference')
        if event['native'] and (not 0 < n <= event['static'] or not 0 <= event['bridges'] <= n):
            raise RuntimeError('invalid native event accounting')
        offset += n
    if offset != len(trace) or offset != state['steps']:
        raise RuntimeError('dispatch trajectory count does not conserve')
    native = [e for e in state['events'] if e['native']]
    if (max((e['executed'] for e in native if not e['bridges']),default=0) != state['max_block'] or
        len(native) != state['native_calls'] or
        sum(e['bridges'] for e in native) != state['inline_bridges'] or
        sum(not e['native'] for e in state['events']) != state['outer_fallback'] + state['interpreter_steps'] or
        sum(e['executed']-e['bridges'] for e in native) != state['native_steps']):
        raise RuntimeError('dispatch/native/bridge accounting does not conserve')


def gpr_effect(word):
    """Deliberately small pure-GPR slice domain; no flags, memory or control."""
    op, d, a, b = word >> 26, (word >> 21) & 31, (word >> 16) & 31, (word >> 11) & 31
    if op in (14, 15):
        return d, ([] if a == 0 else [a])
    if op in (24, 26):
        return a, [d]
    if op == 21 and not word & 1:
        return a, [d]
    if op == 31 and not word & 0x401:  # OE/Rc change architectural dependencies.
        xo = (word >> 1) & 1023
        if xo in (266, 40):
            return d, [a, b]
        if xo == 104:
            return d, [a]
        if xo in (28, 444, 316):
            return a, [d, b]
    raise RuntimeError('UNMEASURED reduction: outside pure-GPR dependency domain')


def dependency_certificate(case, result):
    element = result['first_divergence']['native']
    if (not element or element[0] != 'gpr' or result['mismatch']['interpreter']):
        raise RuntimeError('UNMEASURED reduction: requires native-only GPR divergence')
    ids = case.get('instruction_ids', list(range(len(case['words']))))
    if len(ids) != len(case['words']) or len(set(ids)) != len(ids):
        raise RuntimeError('invalid stable instruction identities')
    # Forward-only cases execute each PC once. Restrict the *whole* program to
    # pure GPR straight-line operations: silently dropping a flag, address,
    # memory or control dependency would manufacture a stronger certificate.
    effects = [gpr_effect(word) for word in case['words']]
    expected = [ENTRY+4*i for i in range(len(case['words'])+1)]
    if result['trace'] != expected:
        raise RuntimeError('UNMEASURED reduction: non-linear trajectory')
    writers, nodes = {}, {}
    for i, (dest, reads) in enumerate(effects):
        edges = [(writers[r], r) for r in sorted(set(reads)) if r in writers]
        nodes[i] = dict(id=ids[i], word=case['words'][i], dest=dest,
                        reads=sorted(set(reads)), edges=edges)
        writers[dest] = i
    if element[1] not in writers:
        raise RuntimeError('UNMEASURED reduction: divergent GPR has no producer')
    required = set()
    def visit(i):
        if i in required:
            return
        required.add(i)
        for parent, _ in nodes[i]['edges']:
            visit(parent)
    visit(writers[element[1]])
    edges = sorted([ids[parent], ids[i], reg] for i in required for parent, reg in nodes[i]['edges'])
    if len(required) < 2 or not edges:
        raise RuntimeError('UNMEASURED reduction: no multi-instruction dependency')
    pcs = [ENTRY+4*i for i in sorted(required)]
    blocks = [e for e in result['native']['events'] if e['native'] and not e['bridges'] and
              (e['next'] == e['pc']+4*e['executed'] or
               (e['next'] == TERMINAL and e['pc']+4*(e['executed']-1) == ENTRY+4*len(case['words']))) and
              all(e['pc'] <= pc < e['pc']+4*e['executed'] for pc in pcs)]
    if len(blocks) != 1:
        raise RuntimeError('UNMEASURED reduction: dependency not in one executed bridge-free straight-line block')
    return dict(element=element, expected=result['reference']['gpr'][element[1]],
                nodes=[dict(id=ids[i], word=nodes[i]['word'], dest=nodes[i]['dest'], reads=nodes[i]['reads']) for i in sorted(required)],
                edges=edges, block=blocks[0],
                dynamic_instances=[dict(id=ids[i], pc=ENTRY+4*i, ordinal=i) for i in sorted(required)],
                scope='oracle GPR def-use; same executed bridge-free straight-line native block; no intermediate native value or optimization-causality claim')


def same_dependency(a, b):
    return all(a[key] == b[key] for key in ('element', 'expected', 'nodes', 'edges'))


def minimize(binary, case, original, max_attempts=128, max_seconds=120):
    candidate = copy.deepcopy(case)
    candidate.setdefault('instruction_ids', list(range(len(case['words']))))
    certificate = dependency_certificate(candidate, original)
    required = {node['id'] for node in certificate['nodes']}
    attempts, accepted = 0, []
    started = time.monotonic()
    complete = True
    changed = True
    while changed:
        changed = False
        for i in range(len(candidate['words'])):
            if attempts >= max_attempts or time.monotonic()-started >= max_seconds:
                complete = False
                break
            if candidate['instruction_ids'][i] in required:
                continue
            trial = dict(candidate, words=delete_word(candidate['words'], i),
                         instruction_ids=candidate['instruction_ids'][:i]+candidate['instruction_ids'][i+1:])
            attempts += 1
            try:
                result, _, _ = evaluate(binary, trial)
                current = dependency_certificate(trial, result)
            except Exception:
                continue  # Refusal/error is never accepted as a preserved failure.
            if same_dependency(certificate, current):
                accepted.append(candidate['instruction_ids'][i])
                candidate = trial
                changed = True
                break
    result, _, _ = evaluate(binary, candidate)
    final = dependency_certificate(candidate, result)
    if not same_dependency(certificate, final):
        raise RuntimeError('replayed reduction lost dependency certificate')
    return candidate, dict(complete=complete, attempts=attempts, removed_ids=accepted,
                           original=certificate, reduced=final)


def validate_build_receipt(path, binary):
    receipt = json.loads(path.read_text())
    if (receipt.get('schema_version') != 1 or not receipt.get('complete') or
        receipt.get('status') != 'PASS' or not receipt.get('source_endpoint_equal') or
        receipt.get('exit_status') != 0):
        raise RuntimeError('REFUSE incomplete/failed build provenance')
    before, after = receipt['source'], receipt['source_finish']
    head = subprocess.check_output(['git','rev-parse','HEAD'],text=True, timeout=300).strip()
    delta = hashlib.sha256(subprocess.check_output(['git','diff','--no-ext-diff','--no-textconv','--binary','--full-index','HEAD','--','.'], timeout=300)).hexdigest()
    for source in (before, after):
        if (source['head'] != dict(status='MEASURED', value=head) or
            source['tracked_delta'].get('sha256') != delta):
            raise RuntimeError('REFUSE build source identity differs from checkout')
    if not any(g.get('name') == 'build-ss' and g.get('status') == 'PASS' and g.get('exit_status') == 0 for g in receipt['gates']):
        raise RuntimeError('REFUSE missing successful build-ss gate')
    if not any(b.get('stage') == 'after-build:build-ss' and b.get('status') == 'MEASURED' and
               b.get('sha256') == sha(binary) for b in receipt['binary_observations']):
        raise RuntimeError('REFUSE executable differs from build observation')
    return receipt


def main():
    parser = argparse.ArgumentParser(__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--seeds', type=int, default=1000)
    parser.add_argument('--jobs', type=int, choices=(1, 2), default=1,
                        help='bounded functional-only case workers; no timing claim')
    parser.add_argument('--case', type=Path, help='replay retained input instead of corpus')
    parser.add_argument('--minimize', action='store_true', help='reduce native-only pure-GPR straight-line dependency failure; unsupported paths refuse')
    parser.add_argument('--build-receipt', type=Path, required=True, help='successful gates invocation.json with matching source and after-build binary observation')
    args = parser.parse_args()
    started = time.monotonic()
    args.binary = args.binary.resolve()
    checkout = Path(subprocess.check_output(['git','rev-parse','--show-toplevel'],text=True, timeout=300).strip()).resolve()
    if not args.output.is_absolute() or args.output.resolve().is_relative_to(checkout):
        raise SystemExit('REFUSE output must be an absolute owned directory outside checkout')
    args.output.mkdir(parents=True, exist_ok=False)
    identity = oracle_identity()
    build = validate_build_receipt(args.build_receipt, args.binary)
    cases = [json.loads(args.case.read_text())] if args.case else [generate(i) for i in range(args.seeds)]
    if not 1 <= args.seeds <= 1000:
        raise SystemExit('REFUSE seeds must be in 1..1000')
    if not cases:
        raise SystemExit('REFUSE empty corpus')
    binary = pin_executable(args.binary, args.output)
    corpus = json.dumps(cases, sort_keys=True, separators=(',', ':')) + '\n'
    if not args.case and args.seeds == 1000 and hashlib.sha256(corpus.encode()).hexdigest() != 'e76b3110da2a0deb10129cf42f5a9363c36ea4f6b9e617deb94b4c66ef8c5b5b':
        raise RuntimeError('REFUSE frozen corpus identity drift')
    (args.output/'corpus.json').write_text(corpus)
    (args.output/'measured-driver.py').write_bytes(Path(__file__).read_bytes())
    (args.output/'oracle-transport-regression.json').write_text(json.dumps(oracle_transport_regression(),indent=2)+'\n')
    paths = subprocess.check_output(['git','ls-files','--cached','--others','--exclude-standard'],text=True, timeout=300).splitlines()
    sources = {path: sha(path) for path in paths if Path(path).is_file()}
    (args.output/'source-manifest.json').write_text(json.dumps(sources,indent=2)+'\n')
    (args.output/'build-receipt.json').write_text(json.dumps(build,indent=2)+'\n')
    manifest = dict(run_id=str(uuid.uuid4()), build_receipt_sha256=sha(args.build_receipt), generator='xorshift32-v1', generator_sha256=sha(__file__),
                    corpus_sha256=hashlib.sha256(corpus.encode()).hexdigest(),
                    binary=str(binary.path), binary_sha256=binary.sha256,
                    binary_input=str(args.binary),
                    binary_binding='owned read-only snapshot; SHA256 checked before and after every child',
                    source_provenance='checkout-only inventory; not attestation that --binary was built from this checkout',
                    **identity, model='750_v3.1', msr=0,
                    masks='all 32 bits exact; initial XER only 0xe000007f; no normalization',
                    budget=BUDGET, terminal=TERMINAL, entry=ENTRY, bounded_memory=[DATA,256],
                    source_head=subprocess.check_output(['git','rev-parse','HEAD'],text=True, timeout=300).strip(),
                    source_diff_sha256=hashlib.sha256(subprocess.check_output(['git','diff','HEAD'], timeout=300)).hexdigest(),
                    argv=sys.argv)
    (args.output/'manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
    (args.output/'fallback-controls.json').write_text(json.dumps(fallback_control(binary,args.output),indent=2)+'\n')
    results, errors, failures, controls = [], [], [], {}
    jobs = [(binary, case, args.output / ('seed-%04d' % case['seed'])) for case in cases]
    executor = ProcessPoolExecutor(max_workers=args.jobs) if args.jobs > 1 else None
    outcomes = executor.map(evaluate_job, jobs) if executor else map(evaluate_job, jobs)
    for number, (case, (outcome, error)) in enumerate(zip(cases, outcomes)):
        prefix = args.output / ('seed-%04d' % case['seed'])
        try:
            if error:
                raise RuntimeError(error['error'])
            result, ilog, nlog = outcome
            if result['reference']['oracle_identity'] != identity:
                raise RuntimeError('REFUSE worker oracle identity differs from manifest')
            prefix.with_suffix('.interpreter.log').write_bytes(ilog)
            prefix.with_suffix('.native.log').write_bytes(nlog)
            result['seed'] = case['seed']
            prefix.with_suffix('.json').write_text(json.dumps(result,indent=2)+'\n')
            results.append(result)
            if any(result['mismatch'].values()):
                failures.append(case)
                if args.minimize and len(failures) == 1:
                    try:
                        reduced, reduction = minimize(binary, case, result)
                    except RuntimeError as exc:
                        (args.output/'reduction-refused.json').write_text(json.dumps(dict(status='UNMEASURED',reason=str(exc)),indent=2)+'\n')
                        continue
                    (args.output/'counterexample.json').write_text(json.dumps(reduced,indent=2)+'\n')
                    minimized, mi, mn = evaluate(binary,reduced)
                    (args.output/'counterexample-result.json').write_text(json.dumps(dict(minimized,reduction=reduction),indent=2)+'\n')
                    (args.output/'counterexample.interpreter.log').write_bytes(mi)
                    (args.output/'counterexample.native.log').write_bytes(mn)
            elif not controls:
                # Post-execution comparator controls, not production mutations.
                # All four corruptions must disagree with the real reference.
                for field in ('gpr','cr','xer','memory'):
                    bad = copy.deepcopy(result['native'])
                    if field == 'gpr':
                        bad[field][3] ^= 1
                    elif field == 'memory':
                        bad[field] = ('%02x' % (int(bad[field][:2],16)^1)) + bad[field][2:]
                    else:
                        bad[field] ^= 0x20000000 if field == 'xer' else 1
                    controls[field] = differences(result['reference'],bad) == [field]
                (args.output/'negative-controls.json').write_text(json.dumps(controls,indent=2)+'\n')
                witness_controls = {}
                for key, value in (('pc', TERMINAL+4), ('lane', 'interpreter-bridge'),
                                   ('steps', BUDGET), ('native_calls', 0), ('max_block', 1)):
                    bad = dict(result['native'], **{key: value})
                    try:
                        validate_state(bad, True)
                    except RuntimeError:
                        witness_controls[key] = True
                    else:
                        witness_controls[key] = False
                if not all(witness_controls.values()):
                    raise RuntimeError('witness negative control survived')
                (args.output/'witness-controls.json').write_text(json.dumps(witness_controls,indent=2)+'\n')
        except Exception as exc:
            errors.append(dict(seed=case['seed'],error=str(exc)))
        if (number+1) % 100 == 0:
            print('completed=%d/%d fail=%d unmeasured=%d' % (number+1,len(cases),len(failures),len(errors)),flush=True)
    if executor:
        executor.shutdown()
    binary.verify()
    validate_build_receipt(args.build_receipt, args.binary)
    if oracle_identity() != identity:
        raise RuntimeError('REFUSE oracle identity changed during run')
    summary = dict(status='FAIL' if failures else 'UNMEASURED' if errors or not all(controls.values()) or len(controls)!=4 else 'PASS',
                   denominator=len(cases), executed=len(results), passed=len(results)-len(failures),
                   failed=len(failures), unmeasured=len(errors), negative_controls=controls, errors=errors,
                   mixed_native_programs=sum(bool(r['native']['bridges'] or r['native']['fallback']) for r in results),
                   max_native_block=max((r['native']['max_block'] for r in results),default=0),
                   elapsed_seconds=time.monotonic()-started,
                   native_steps=sum(r['native']['native_steps'] for r in results),
                   native_calls=sum(r['native']['native_calls'] for r in results),
                   interpreted_steps=sum(r['native']['bridges'] for r in results),
                   outer_fallback=sum(r['native']['outer_fallback'] for r in results),
                   inline_bridges=sum(r['native']['inline_bridges'] for r in results))
    (args.output/'summary.json').write_text(json.dumps(summary,indent=2)+'\n')
    print(json.dumps(summary,indent=2))
    return 0 if summary['status']=='PASS' else 1


if __name__ == '__main__':
    sys.exit(main())
