#!/usr/bin/env python3
"""PPC-LE lane: the MSR[LE]=1 interpreter model (NS_PPC_LE_MODEL=munge), docs/PPC-LE-MODE.md.

Asset-free, no boot. Each arm is one opcode-harness program (NS_TEST_HEX):

  BE prologue   r31 = 0x10006000 (data), big-endian stores seed the data page, index
                registers are set, then SRR0/SRR1 + rfi enter little-endian code.
  LE body       laid out as a G4 fetches it: the word for PC lives at PC^4, so each
                doubleword holds its two instructions swapped. It ends with an rfi
                back to big-endian (MSR[LE]=0).
  BE epilogue   big-endian loads read the data page back into GPRs, so the REGDUMP
                shows the PHYSICAL image the LE stores produced.

Expected values are hand-derived from the manual rules (PEM 3.1.4, Table 3-2: XOR 7/6/4/0
by size, fetch at PC^4, per-byte split across a doubleword; AltiVec PEM 3.1.4; alignment
cases from the 7400/7450 manuals). Every expected LE value differs from what the same
program gives if MSR[LE] were ignored, so a model that ignores LE fails every arm.

Each arm runs on the interpreter (NS_TEST_JIT unset) and through the JIT driver
(NS_TEST_JIT=1, which must hand LE code to the interpreter); the two REGDUMPs must be
identical. In-band liveness: every munge arm must print "[PPC-LE] FETCH #1" (an LE fetch
happened), every alignment arm "[PPC-LE] ALIGN #1".

Controls: explicit stop and the G3 default must refuse the first LE fetch with a STOP line and no
REGDUMP; an invalid NS_PPC_LE_MODEL must be REFUSED and behave as `stop`.

NOT covered here: DSI delivery from LE code (DAR de-munging) and the canonical data
route; MMIO from LE code; a booted guest.
"""
import argparse, os, re, subprocess, sys, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--only', help='comma-separated arm names')
a = p.parse_args()

CODE = 0x10004000
DATA = 0x10006000
BE_MSR = 0x02003032          # VEC|FP|ME|IR|DR|RI, IP=0 (alignment vector = physical 0x600)
LE_MSR = BE_MSR | 1


# ---- a minimal assembler (only what the arms use) ----
def D(op, rt, ra, d): return (op << 26) | (rt << 21) | (ra << 16) | (d & 0xffff)
def X(rt, ra, rb, xo, rc=0): return (31 << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (xo << 1) | rc
def li(rt, v): return D(14, rt, 0, v)
def lis(rt, v): return D(15, rt, 0, v)
def ori(ra, rs, v): return D(24, rs, ra, v)
def addi(rt, ra, v): return D(14, rt, ra, v)
def mulli(rt, ra, v): return D(7, rt, ra, v)
def mfmsr(rt): return X(rt, 0, 0, 83)
def mfcr(rt): return X(rt, 0, 0, 19)
def spr_field(spr): return ((spr & 31) << 5) | (spr >> 5)
def mfspr(rt, spr): return (31 << 26) | (rt << 21) | (spr_field(spr) << 11) | (339 << 1)
def mtspr(spr, rs): return (31 << 26) | (rs << 21) | (spr_field(spr) << 11) | (467 << 1)
def rlwinm(ra, rs, sh, mb, me): return (21 << 26) | (rs << 21) | (ra << 16) | (sh << 11) | (mb << 6) | (me << 1)
RFI = (19 << 26) | (50 << 1)
NOP = ori(0, 0, 0)
SRR0, SRR1 = 26, 27
OPS = dict(lwz=32, lwzu=33, lbz=34, lbzu=35, stw=36, stwu=37, stb=38, stbu=39, lhz=40,
           lhzu=41, lha=42, lhau=43, sth=44, sthu=45, lmw=46, stmw=47, lfs=48, lfsu=49,
           lfd=50, lfdu=51, stfs=52, stfsu=53, stfd=54, stfdu=55)
def dform(name, rt, ra, d): return D(OPS[name], rt, ra, d)
XO = dict(lwzx=23, lbzx=87, stwx=151, lwzux=55, lwbrx=534, lhbrx=790, stwbrx=662,
          sthbrx=918, lwarx=20, lswi=597, lswx=533, stswi=725, stswx=661, stfiwx=983,
          lfdx=599, lvx=103, lvxl=359, stvx=231, lvebx=7, lvehx=39, lvewx=71, stvebx=135,
          stvehx=167, stvewx=199, lvsl=6, lvsr=38)
def xform(name, rt, ra, rb): return X(rt, ra, rb, XO[name])
def stwcx(rs, ra, rb): return X(rs, ra, rb, 150, 1)


def set32(r, v):
    return [lis(r, (v >> 16) & 0xffff), ori(r, r, v & 0xffff)]


def be_store_words(pairs):
    """Big-endian stw of (offset, value) into the data page, via r30."""
    out = []
    for off, val in pairs:
        out += set32(30, val) + [dform('stw', 30, 31, off)]
    return out


def program(prologue, le_body, epilogue, mtmsr=False):
    """Lay out prologue (BE), le_body (LE, pair-swapped), epilogue (BE)."""
    words = set32(31, DATA) + prologue
    if mtmsr:
        # Keep the LE body in the same straight-line sequence, so a stale
        # cached BE tail changes the arithmetic even if no memory op runs.
        assert not prologue
        words += [mfmsr(4), ori(4, 4, 1), NOP, X(4, 0, 0, 146)]
        le_start = CODE + 4 * len(words)
    else:
        enter = 7  # lis/ori r3, mtspr srr0, mfmsr r4, ori r4,r4,1, mtspr srr1, rfi
        pad = (len(words) + enter) % 2
        le_start = CODE + 4 * (len(words) + enter + pad)
        words += set32(3, le_start) + [mtspr(SRR0, 3), mfmsr(4), ori(4, 4, 1), mtspr(SRR1, 4), RFI]
        words += [NOP] * pad
    exit_seq = [mfmsr(5), rlwinm(5, 5, 0, 0, 30), mtspr(SRR1, 5), None, None, mtspr(SRR0, 6), RFI]
    body = list(le_body)
    if (len(body) + len(exit_seq)) % 2:
        body.append(NOP)
    n_le = len(body) + len(exit_seq)
    epi_addr = le_start + 4 * n_le
    exit_seq[3:5] = set32(6, epi_addr)
    le = body + exit_seq
    assert len(le) % 2 == 0
    for i in range(0, len(le), 2):    # the word fetched at PC lives at PC^4
        words += [le[i + 1], le[i]]
    words += epilogue
    return ' '.join('%08X' % w for w in words)


def run(hexstr, extra_env, jit):
    env = dict(os.environ)
    for k in list(env):
        if k.startswith('NS_'):
            del env[k]
    env.update(NS_TEST_DUMP='1', NS_TEST_HEX=hexstr)
    if 'NS_TEST_INSTRUCTION_MMU' not in extra_env:
        env['NS_TEST_MSR'] = '0x%08x' % BE_MSR
    if jit:
        env['NS_TEST_JIT'] = '1'
    env.update(extra_env)
    try:
        r = subprocess.run([str(a.binary)], env=env, capture_output=True, text=True, timeout=60)
    except subprocess.TimeoutExpired as e:   # a broken model can spin: a FAIL, not a crash
        dec = lambda b: b.decode(errors='replace') if isinstance(b, bytes) else (b or '')
        out = dec(e.stdout) + dec(e.stderr)
        return -999, out + '\n[LE-LANE] TIMEOUT', None
    out = r.stdout + r.stderr
    m = re.search(r'^REGDUMP:.*$', out, re.M)
    return r.returncode, out, (m.group(0) if m else None)


def fields(regdump):
    return dict(kv.split('=', 1) for kv in regdump.split()[1:])


ARMS = []
def arm(name, prologue, le_body, epilogue, expect, env=None, witness='[PPC-LE] FETCH #1', mtmsr=False):
    ARMS.append((name, program(prologue, le_body, epilogue, mtmsr), expect,
                 dict(env or {}), witness))


def h(v): return '%08x' % v

# fetch: a dependency chain whose result depends on executing the LE words in LE order
# (li 5; mulli 3; addi 1 -> 16). Read as BE pairs it would run mulli before li.
fetch_body = [li(10, 5), mulli(10, 10, 3), addi(10, 10, 1), mfmsr(11)]
for name in ('fetch', 'mtmsr'):
    arm(name, [], fetch_body, [mfmsr(12)],
        {'GPR10': h(16), 'GPR11': h(LE_MSR), 'GPR12': h(BE_MSR)}, mtmsr=name == 'mtmsr')

SEED = [(0, 0x00112233), (4, 0x44556677), (8, 0x8899AABB), (12, 0xCCDDEEFF)]

# word: aligned word loads/stores use EA^4.
arm('word', be_store_words(SEED) + set32(12, 0xAABBCCDD),
    [dform('lwz', 10, 31, 0), dform('lwz', 11, 31, 4), dform('stw', 12, 31, 16)],
    [dform('lwz', 13, 31, 20), dform('lwz', 14, 31, 16)],
    {'GPR10': '44556677', 'GPR11': '00112233', 'GPR13': 'aabbccdd', 'GPR14': '00000000'})

# half/byte: EA^6 / EA^7, lha sign extension, sth/stb placement.
arm('halfbyte', be_store_words(SEED) + [li(15, 0x1234), li(16, 0x5A)],
    [dform('lbz', 10, 31, 0), dform('lbz', 11, 31, 5), dform('lhz', 12, 31, 0),
     dform('lhz', 13, 31, 6), dform('lha', 14, 31, 10), dform('sth', 15, 31, 16),
     dform('stb', 16, 31, 25)],
    [dform('lwz', 20, 31, 20), dform('lwz', 21, 31, 28)],
    {'GPR10': h(0x77), 'GPR11': h(0x22), 'GPR12': h(0x6677), 'GPR13': h(0x0011),
     'GPR14': 'ffffccdd', 'GPR20': h(0x1234), 'GPR21': h(0x5A00)})

# misaligned inside one doubleword: one contiguous BE access at (EA&~7)+8-(EA&7)-size.
arm('misaligned', be_store_words(SEED) + set32(12, 0xAABBCCDD) + set32(29, DATA),
    [dform('lwz', 10, 31, 1), dform('lhz', 11, 31, 3), dform('stw', 12, 31, 33),
     dform('lwzu', 13, 29, 1)],
    [dform('lwz', 20, 31, 32), dform('lwz', 21, 31, 36)],
    {'GPR10': '33445566', 'GPR11': h(0x3344), 'GPR20': h(0xAA), 'GPR21': 'bbccdd00',
     'GPR13': '33445566', 'GPR29': h(DATA + 1)})

# split: a word crossing a doubleword goes byte by byte to EA^7 (PEM 3.1.4.2: a word at 5
# lands on bytes 2,1,0 and 0x0F).
arm('split', be_store_words(SEED) + set32(12, 0xAABBCCDD),
    [dform('lwz', 10, 31, 5), dform('lwz', 11, 31, 6), dform('stw', 12, 31, 37),
     dform('lhz', 13, 31, 7)],
    [dform('lwz', 20, 31, 32), dform('lwz', 21, 31, 44)],
    {'GPR10': 'ff001122', 'GPR11': 'eeff0011', 'GPR20': 'bbccdd00', 'GPR21': h(0xAA),
     'GPR13': h(0xFF00)})

# byte-reverse: munged by size, then reversed (so LE brx behaves like a BE access).
arm('brx', be_store_words(SEED) + set32(12, 0xAABBCCDD) + [li(13, 0x1234), li(9, 0),
                                                         li(8, 16), li(7, 24)],
    [xform('lwbrx', 10, 31, 9), xform('lhbrx', 11, 31, 9), xform('stwbrx', 12, 31, 8),
     xform('sthbrx', 13, 31, 7)],
    [dform('lwz', 20, 31, 20), dform('lwz', 21, 31, 28)],
    {'GPR10': '77665544', 'GPR11': h(0x7766), 'GPR20': 'ddccbbaa', 'GPR21': h(0x3412)})

# FP: lfd XOR 0, lfs XOR 4, stfiwx low word, and a word-aligned double split per byte.
arm('fp', be_store_words([(0, 0x3FF80000), (4, 0), (12, 0x40200000), (40, 0x01020304),
                          (44, 0x05060708)]) + [li(9, 32)],
    [dform('lfd', 1, 31, 0), dform('lfs', 2, 31, 8), dform('stfd', 1, 31, 16),
     dform('stfs', 2, 31, 24), dform('lfd', 3, 31, 40), xform('stfiwx', 3, 31, 9),
     dform('lfd', 4, 31, 4)],
    [dform('lwz', 20, 31, 16), dform('lwz', 21, 31, 28), dform('lwz', 22, 31, 36)],
    {'FPR1': '3ff8000000000000', 'FPR2': '4004000000000000', 'FPR3': '0102030405060708',
     'FPR4': '402000003ff80000', 'GPR20': '3ff80000', 'GPR21': '40200000',
     'GPR22': '05060708'})

# lwarx/stwcx.: word munge, reservation on the architectural EA, CR0 EQ on success.
arm('reserve', be_store_words(SEED[:2]) + set32(12, 0xAABBCCDD) + [li(9, 0)],
    [xform('lwarx', 10, 31, 9), stwcx(12, 31, 9), mfcr(11)],
    [dform('lwz', 20, 31, 4)],
    {'GPR10': '44556677', 'GPR11': '20000000', 'GPR20': 'aabbccdd'})

# AltiVec: lvx/stvx swap doublewords; element forms munge by size into mirrored slots;
# lvsl is byte-order independent.
arm('altivec', be_store_words(SEED) + [li(9, 0), li(8, 4), li(7, 2), li(6, 1), li(5, 3),
                                       li(14, 16), li(15, 36), li(16, 49), li(17, 66)],
    [xform('lvx', 1, 31, 9), xform('stvx', 1, 31, 14), xform('lvewx', 2, 31, 8),
     xform('lvehx', 3, 31, 7), xform('lvebx', 4, 31, 6), xform('stvewx', 2, 31, 15),
     xform('stvebx', 4, 31, 16), xform('stvehx', 3, 31, 17), xform('lvsl', 5, 31, 5)],
    [dform('lwz', 20, 31, 16), dform('lwz', 21, 31, 24), dform('lwz', 22, 31, 32),
     dform('lwz', 23, 31, 52), dform('lwz', 24, 31, 68)],
    {'VR1': '8899aabbccddeeff0011223344556677', 'VR2': '000000000000000000112233' + '00000000',
     'VR3': '00000000000000000000000044550000', 'VR4': '00000000000000000000000000006600',
     'VR5': '030405060708090a0b0c0d0e0f101112',
     'GPR20': '00112233', 'GPR21': '8899aabb', 'GPR22': '00112233', 'GPR23': '00006600',
     'GPR24': '44550000'})


def align_dsisr(insn):
    """PEM Table 6-14 restated independently of exc_core.h (IBM bit numbers)."""
    bit = lambda n: (insn >> (31 - n)) & 1
    ds = 0
    def put(dsbit, v): return v << (31 - dsbit)
    for k in range(10):                       # insn 6-15 -> DSISR 22-31
        ds |= put(22 + k, bit(6 + k))
    if insn >> 26 == 31:
        ds |= put(15, bit(29)) | put(16, bit(30)) | put(17, bit(25))
        for k in range(4): ds |= put(18 + k, bit(21 + k))
    else:
        ds |= put(17, bit(5))
        for k in range(4): ds |= put(18 + k, bit(1 + k))
    return ds


def align_arm(name, prologue, insn, ea):
    # The handler (NS_TEST_ALIGN_STUB) records DAR/DSISR/SRR0/SRR1/MSR in r20-r24 and
    # resumes at SRR0+4 in LE, where `li r26,0x77` proves the rfi went back to LE code.
    # r28 must stay 0: the trapping instruction had no effect.
    pro = prologue
    words_before = len(set32(31, DATA) + pro)
    enter = 7
    pad = (words_before + enter) % 2
    le_start = CODE + 4 * (words_before + enter + pad)
    arm(name, pro, [insn, li(26, 0x77)], [],
        {'GPR20': h(ea), 'GPR21': h(align_dsisr(insn)), 'GPR22': h(le_start),
         'GPR23': h(LE_MSR & 0x0200FFFF), 'GPR24': h(LE_MSR & ~0x0204EF36 & ~1),
         'GPR26': h(0x77), 'GPR28': h(0), 'FPR5': '0000000000000000'},
        # NS_JIT_NO_ROM=1: the harness has ROMBase=0, so the JIT would claim the lowmem
        # stub page as "ROM" and compile it from a host range it does not own. Harness
        # artifact only; the LE code itself is still diverted by the dispatcher.
        env={'NS_TEST_ALIGN_STUB': '1', 'NS_JIT_NO_ROM': '1'}, witness='[PPC-LE] ALIGN #1')

SEEDP = be_store_words(SEED) + [li(9, 8), li(8, 2)]
# The foreign fixture returns to r30 after saving the interrupted registers.
# Two setup pairs plus seven entry words and a pad place the LE body at +48.
arm('foreign-align', set32(30, CODE + 52), [dform('lmw', 28, 31, 0), li(26, 0x77)], [],
    {'GPR20': h(1), 'GPR21': h(CODE + 48), 'GPR22': h(LE_MSR & 0x0200FFFF),
     'GPR24': h(DATA), 'GPR25': h(0x600), 'GPR26': h(0x77),
     'GPR28': h(0x624), 'GPR29': h(0x10101180)},
    env={'NS_MACHINE': 'newworld', 'NS_EXC_BARE': '1', 'NS_TEST_GUEST_VECTORS': 'foreign',
         'NS_M18_PAGED_MMU': '0', 'NS_TEST_EXC_STUB': '1'},
    witness='[EXC-GUEST-VEC] vec=0600 realm=foreign')
align_arm('align-lmw', SEEDP, dform('lmw', 28, 31, 0), DATA)
align_arm('align-stmw', SEEDP, dform('stmw', 28, 31, 4), DATA + 4)
align_arm('align-lswi', SEEDP, xform('lswi', 28, 31, 4), DATA)
align_arm('align-lswx', SEEDP, xform('lswx', 28, 31, 9), DATA + 8)
align_arm('align-stswi', SEEDP, xform('stswi', 28, 31, 4), DATA)
align_arm('align-stswx', SEEDP, xform('stswx', 28, 31, 9), DATA + 8)
align_arm('align-lfd', SEEDP, dform('lfd', 5, 31, 2), DATA + 2)
align_arm('align-lwarx', SEEDP, xform('lwarx', 28, 31, 8), DATA + 2)
align_arm('align-stwcx', SEEDP, stwcx(28, 31, 8), DATA + 2)

only = set(a.only.split(',')) if a.only else None
passed = failed = 0
for name, hexstr, expect, env, witness in ARMS:
    if only and name not in only:
        continue
    dumps = {}
    for mode in ('interp', 'jit'):
        rc, out, rd = run(hexstr, env, mode == 'jit')
        ok = rc == 0 and rd is not None and witness in out
        bad = []
        # Dispatcher witness: at least one edge diverted LE code away from the caches/JIT.
        m = re.search(r'\[PPC-LE\] SUMMARY .* diverts=(\d+)', out)
        if not m or int(m.group(1)) < 1:
            bad.append('no-dispatcher-divert')
        # JIT-mode witness: the JIT really ran native BE code in this process, so the
        # cross-mode equality is not two interpreter runs.
        if mode == 'jit':
            m = re.search(r'native blocks executed=(\d+)', out)
            if not m or int(m.group(1)) < 1:
                bad.append('no-native-block')
        ok = ok and not bad
        if ok:
            f = fields(rd)
            for k, v in expect.items():
                if f.get(k) != v:
                    bad.append('%s=%s(want %s)' % (k, f.get(k), v))
            ok = not bad
        dumps[mode] = rd
        if ok:
            passed += 1
            print('LE-VECTOR %s.%s PASS' % (name, mode))
        else:
            failed += 1
            stops = [l for l in out.splitlines() if 'PPC-LE' in l or 'FATAL' in l][:4]
            print('LE-VECTOR %s.%s FAIL rc=%d witness=%d %s %s' %
                  (name, mode, rc, witness in out, ' '.join(bad), ' | '.join(stops)))
    if dumps['interp'] != dumps['jit']:
        failed += 1
        print('LE-VECTOR %s.cross FAIL interp and jit REGDUMPs differ' % name)
    else:
        passed += 1
        print('LE-VECTOR %s.cross PASS' % name)

# Canonical PTE protection fault. The BE handler repairs PP and retries
# the pair in LE. An unmunged retry sees the return sentinel and skips r5.
for foreign in (False, True):
    case = 'foreign-le-protection-rfi' if foreign else 'le-protection-rfi'
    if only and case not in only:
        continue
    with tempfile.TemporaryDirectory() as work:
        sidecar = Path(work) / 'raw'
        sentinel = (6 << 26) | 1  # POWERPC_EXEC_RETURN
        step = addi(5, 5, 1)
        rc, out, rd = run('%08x %08x' % (step, sentinel), dict(
            NS_PPC_LE_MODEL='munge', NS_TEST_INSTRUCTION_MMU='le-protection-rfi',
            NS_TEST_INSTRUCTION_MMU_OUT=str(sidecar), NS_GUEST_INSTRUCTION_MMU='1',
            **({'NS_TEST_MMU_FOREIGN_SDR1': '1', 'NS_TEST_MMU_FOREIGN_VECTORS': '1'}
               if foreign else {})), False)
        tokens = set(sidecar.read_text().split()) if sidecar.exists() else set()
        expected = {'scenario=le-protection-rfi', 'route_enabled=1', 'scope_entered=1',
                    'physical_a0=' + h(sentinel), 'physical_a1=' + h(step),
                    'pte_a1=00200102', 'handler_count=00000001', 'gpr5=00000001',
                    'pc=10012124', 'msr=00000021', 'srr0=10012120', 'srr1=08000021'}
        if foreign:
            expected.remove('handler_count=00000001')
            expected.add('handler_count=00000000')
        routed = '[EXC-GUEST-VEC] vec=0400 realm=foreign pc=10012120 srr0=10012120' in out
        if rc == 0 and rd and routed == foreign and '[PPC-LE] FETCH #1' in out and expected <= tokens:
            passed += 1
            print('LE-VECTOR %s PASS' % case)
        else:
            failed += 1
            print('LE-VECTOR %s FAIL rc=%d missing=%s' %
                  (case, rc, sorted(expected - tokens)))
            print(out[-1200:])

# Controls: G3 and explicit stop halt at the first LE fetch; an invalid model is refused.
if not only or 'stop' in only:
    for label, env, idx, pc in (('stop-g3', {'NS_CPU_MODEL': 'g3'}, 0, CODE + 40),
                                ('stop-invalid', {'NS_PPC_LE_MODEL': 'byteswap'}, 0, CODE + 40),
                                ('stop-mtmsr', {'NS_PPC_LE_MODEL': 'stop'}, 1, CODE + 24)):
        rc, out, rd = run(ARMS[idx][1], env, False)
        ok = (rc != 0 and rd is None and
              'reason=le-fetch-under-stop-model model=stop pc=' + h(pc) in out and
              (('[PPC-LE] REFUSED NS_PPC_LE_MODEL=byteswap' in out) == (label == 'stop-invalid')))
        if ok:
            passed += 1
            print('LE-VECTOR %s PASS' % label)
        else:
            failed += 1
            print('LE-VECTOR %s FAIL rc=%d regdump=%d' % (label, rc, rd is not None))

print('METRIC le-mode pass=%d fail=%d total=%d' % (passed, failed, passed + failed))
sys.exit(0 if failed == 0 else 1)
