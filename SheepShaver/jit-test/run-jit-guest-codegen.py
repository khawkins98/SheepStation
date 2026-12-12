#!/usr/bin/env python3
"""Guest-generated code through the AArch64 JIT: asset-free, no boot.

A PowerPC "generator" loop writes `li r3,k ; blr` into a buffer B, runs a variant's flush
sequence, calls B and stores r3 in out[k].  The program runs through powerpc_cpu::execute() with
the JIT active (private NS_TEST_JIT_GUEST_CODEGEN fixture in sheepshaver_glue.cpp), so the
dispatcher, the interpreter bridge that runs icbi/isync, and execute_icbi's cache_range
coalescing are all the code under test.  The generic NS_TEST_HEX + NS_TEST_JIT loop would hand
every icbi block to the interpreter and prove nothing about the JIT.

Every program first calls B once with `li r3,0` (prewarm), so a stale translation is visible as
0 rather than as a first compile of new bytes.

In-band witnesses in every run (a failure here is FATAL-HARNESS, never a pass):
  - buffer: B1 (and B2 in d) must hold a native JIT block after the program
    (ppc_jit_aarch64_has_block).  Without this a stale value could equally come from the
    interpreter's decode cache, which also keeps stale blocks when no icbi arrives;
  - survivor: the fixture compiles a far-away block S, rewrites it from the host with no
    invalidation, clears the interpreter decode cache after the program, and re-runs S.  The
    old value can then come only from the JIT's cache, which shows the JIT is live (for S).  It
    must read stale, and S must still be cached, unless the variant is expected to flush the
    whole JIT (h), where it must read fresh and be uncached;
  - compile attempts >= the number of fresh B values (each new value was compiled);
  - the program returns to the sentinel.

Each variant runs in two arms: `default` (production defaults: content reuse on) and `ledger`
(NS_JIT_PHASE_LEDGER=1, which refuses content reuse) so the phase ledger's blocks_invalidated
and chains_reverted are printed for the program alone.

Variants: a full dcbst/sync/icbi/isync; b icbi+sync, no isync; c no icbi; d two buffers on
different pages, icbi both, no isync; e identical bytes rewritten (content reuse); f B reached
by a direct `bl` (chain patch/revert); g one contiguous icbi run just over 1 MiB then isync,
XLATE NOT armed; h 10,000 rewrites in a 1 MiB code cache.

Oracle: variants a, d (B1), e, f, g, h ask for architecturally defined results.  b, c and d's
second buffer are CHARACTERISATION of today's emulator, not a statement about hardware: without
icbi the result is architecturally undefined (real hardware may run either the old or the new
code), and without isync the prefetched-instruction window is likewise not guaranteed; that a
real G4 usually tolerates a missing isync is SUSPECTED, not sourced.  These expectations pin
the emulator's choice, and were pre-registered from reading execute_icbi before the first run.

What this does NOT establish: anything under XLATE, including the >1 MiB icbi full-flush
fail-safe in ns_xlate_icbi_cross_alias: this harness has no page table, and arming XLATE in it
FAIL-STOPs the first guest store, so that path is UNMEASURED here.  Nor host FlushCodeCache,
any real guest JIT, multi-thread effects, or speed.
"""
import argparse, os, re, shutil, subprocess, sys, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--only', help='run only the named variant(s), comma-separated (a..h)')
p.add_argument('--output', type=Path, help='keep logs here (default: a temp dir)')
a = p.parse_args()

# ---- a tiny PowerPC assembler (only what the programs use) -----------------------------
def addi(d, s, imm): return (14 << 26) | (d << 21) | (s << 16) | (imm & 0xffff)
def addis(d, s, imm): return (15 << 26) | (d << 21) | (s << 16) | (imm & 0xffff)
def ori(d, s, u): return (24 << 26) | (s << 21) | (d << 16) | (u & 0xffff)
def or_(d, s, b): return (31 << 26) | (s << 21) | (d << 16) | (b << 11) | (444 << 1)
def stw(s, off, base): return (36 << 26) | (s << 21) | (base << 16) | (off & 0xffff)
def stwx(s, ra, rb): return (31 << 26) | (s << 21) | (ra << 16) | (rb << 11) | (151 << 1)
def slwi(d, s, n): return (21 << 26) | (s << 21) | (d << 16) | (n << 11) | ((31 - n) << 1)
def cmplw(ra, rb): return (31 << 26) | (ra << 16) | (rb << 11) | (32 << 1)
def cmplwi(ra, u): return (10 << 26) | (ra << 16) | (u & 0xffff)
def andi_(d, s, u): return (28 << 26) | (s << 21) | (d << 16) | (u & 0xffff)
def srwi(d, s, n): return (21 << 26) | (s << 21) | (d << 16) | ((32 - n) << 11) | (n << 6) | (31 << 1)
def beq(rel): return (16 << 26) | (12 << 21) | (2 << 16) | (rel & 0xfffc)
def bne(rel): return (16 << 26) | (4 << 21) | (2 << 16) | (rel & 0xfffc)
def ble(rel): return (16 << 26) | (4 << 21) | (1 << 16) | (rel & 0xfffc)   # bc 4,gt
def bdnz(rel): return (16 << 26) | (16 << 21) | (rel & 0xfffc)
def bl(rel): return (18 << 26) | (rel & 0x3fffffc) | 1
def mflr(d): return 0x7C0802A6 | (d << 21)
def mtlr(s): return 0x7C0803A6 | (s << 21)
def mtctr(s): return 0x7C0903A6 | (s << 21)
def dcbst(ra, rb): return (31 << 26) | (ra << 16) | (rb << 11) | (54 << 1)
def icbi(ra, rb): return (31 << 26) | (ra << 16) | (rb << 11) | (982 << 1)
def li32(d, v): return [addis(d, 0, v >> 16), ori(d, d, v & 0xffff)]
BCTRL, SYNC, ISYNC = 0x4E800421, 0x7C0004AC, 0x4C00012C
LIS_R3 = 0x3C600000          # lis r3,0; OR in (k >> 16)
ORI_R3 = 0x60630000          # ori r3,r3,0; OR in (k & 0xffff)
LI_R3 = 0x38600000           # li r3,0; OR in the immediate
BLR = 0x4E800020

RAM = 0                      # this fixture maps guest RAM at 0 (sheepshaver_glue.cpp test_base)
CODE = RAM + 0x4000          # where NS_TEST_HEX words land
OUT = RAM + 0x100000         # NS_TEST_GUEST_CODEGEN_OUT_OFF in the fixture
B1 = RAM + 0x300000          # generated-code buffer (NS_TEST_GUEST_CODEGEN_B1_OFF)
B2 = RAM + 0x302000          # (NS_TEST_GUEST_CODEGEN_B2_OFF) second buffer, a different page and never contiguous with B1
B2_TAG = 0x1000              # B2 returns k | 0x1000 so its values cannot be confused with B1's
BIG_LINES = 0x8001           # (g) 0x8001 * 32 bytes = 1 MiB + 32: just over the 1 MiB fail-safe

# Registers: r31=B1 r30=OUT r27=B2 r22=B2 outputs r26=`li r3,0` r25=blr r28=N r29=k r24=saved LR


def program_stress(v, n):
    """10^5-cycle SMC stress generator (scenario inspired by Bill Cavalieri's
    sheepforce SheepBench; reference only) checking r3==k on every cycle in-guest
    so n=100,000 completes without exceeding NS_TEST_GUEST_CODEGEN_MAX_WORDS."""
    w = [mflr(24)]
    w += li32(31, B1) + li32(30, OUT) + li32(28, n) + li32(29, 1)
    w += li32(26, LIS_R3) + li32(27, ORI_R3) + li32(25, BLR)
    w += [addi(21, 0, 0), addi(22, 0, 0), addi(23, 0, 0), addi(20, 0, 0)]

    def call_b1():
        if v == 'j':
            here = CODE + 4 * len(w)
            return [bl(B1 - here)]
        return [mtctr(31), BCTRL]

    # Prewarm B1 = lis r3,0 ; ori r3,r3,0 ; blr -> out[0] == 0
    w += [stw(26, 0, 31), stw(27, 4, 31), stw(25, 8, 31)]
    w += call_b1()
    w += [stw(3, 0, 30)]

    loop = len(w)
    w += [srwi(4, 29, 16), or_(4, 26, 4), stw(4, 0, 31)]
    w += [andi_(4, 29, 0xffff), or_(4, 27, 4), stw(4, 4, 31)]
    w += [stw(25, 8, 31)]
    w += [dcbst(0, 31), SYNC, icbi(0, 31), ISYNC]
    w += call_b1()
    w += [cmplw(3, 29)]
    beq_idx = len(w)
    w += [0]
    w += [cmplwi(21, 0)]
    bne_idx = len(w)
    w += [0]
    w += [or_(22, 29, 29), or_(23, 3, 3)]
    inc_idx = len(w)
    w[bne_idx] = bne(4 * (inc_idx - bne_idx))
    w += [addi(21, 21, 1)]
    after_idx = len(w)
    w[beq_idx] = beq(4 * (after_idx - beq_idx))
    w += [addi(20, 20, 1), addi(29, 29, 1), cmplw(29, 28)]
    w += [ble(4 * (loop - len(w)))]
    w += [stw(21, 4, 30), stw(22, 8, 30), stw(23, 12, 30), stw(20, 16, 30), mtlr(24)]
    assert len(w) <= 1024
    return w


def program(v, n):
    """Return the generator words for variant v with n iterations."""
    if v in ('i', 'j'):
        return program_stress(v, n)
    w = [mflr(24)]
    w += li32(31, B1) + li32(30, OUT) + li32(27, B2) + li32(22, OUT + 4 * (n + 1))
    w += li32(26, LI_R3) + li32(25, BLR) + li32(28, n) + li32(29, 1)
    if v == 'g':
        w += li32(23, BIG_LINES)
    two = v == 'd'
    # Prewarm: B1 = li r3,0 (and B2 = li r3,0x1000), called once and recorded at out[0].
    w += [stw(26, 0, 31), stw(25, 4, 31)]
    if two:
        w += [addi(4, 26, B2_TAG), stw(4, 0, 27), stw(25, 4, 27)]

    def call_b1():
        if v == 'f':
            here = CODE + 4 * len(w)
            return [bl(B1 - here)]
        return [mtctr(31), BCTRL]
    w += call_b1()
    w += [stw(3, 0, 30)]
    if two:
        w += [mtctr(27), BCTRL, stw(3, 0, 22)]
    loop = len(w)
    w += [addi(4, 26, 7)] if v == 'e' else [or_(4, 26, 29)]
    w += [stw(4, 0, 31), stw(25, 4, 31)]
    if two:
        w += [addi(6, 29, B2_TAG), or_(4, 26, 6), stw(4, 0, 27), stw(25, 4, 27)]
    if v in ('a', 'e', 'f', 'h'):
        w += [dcbst(0, 31), SYNC, icbi(0, 31), ISYNC]
    elif v == 'b':
        w += [dcbst(0, 31), SYNC, icbi(0, 31), SYNC]
    elif v == 'c':
        w += [dcbst(0, 31), SYNC]                  # data flush only, no icbi/isync
    elif v == 'd':
        w += [dcbst(0, 31), dcbst(0, 27), SYNC, icbi(0, 31), icbi(0, 27), SYNC]
    elif v == 'g':
        # One contiguous icbi run over [B1, B1 + 1 MiB + 32), then isync: execute_icbi merges
        # it into one range, committed at isync.
        w += [dcbst(0, 31), SYNC, addi(7, 31, 0), mtctr(23)]
        top = len(w)
        w += [icbi(0, 7), addi(7, 7, 32)]
        w += [bdnz(4 * (top - len(w)))]
        w += [ISYNC]
    w += call_b1()
    w += [slwi(5, 29, 2), stwx(3, 30, 5)]
    if two:
        w += [mtctr(27), BCTRL, stwx(3, 22, 5)]
    w += [addi(29, 29, 1), cmplw(29, 28)]
    w += [ble(4 * (loop - len(w)))]
    w += [mtlr(24)]                                # the harness appends the final blr
    assert len(w) <= 1024
    return w


# ---- pre-registered expectations ---------------------------------------------------------
# Each is a function of k (1..n) giving the expected B1 (and B2) value.  Written from
# ppc-execute.cpp execute_icbi/execute_isync before the first run:
#  - icbi grows cache_range only when the new line starts exactly at its end; otherwise it
#    commits the pending range first.  isync commits whatever is pending.
#  - So (b): at k=1 the range is only pending when B1 is called -> the prewarm translation runs
#    (0).  At every later k the next `icbi B1` is NOT contiguous with the pending [B1,B1+32)
#    (it starts at B1, not B1+32), so it commits that range after this iteration's store and B1
#    is fresh.  So "out[k] == k-1 for every k" does not follow from the code.
#  - (c): nothing ever invalidates B1, so its prewarm translation runs for every k.
#  - (d): `icbi B1` commits the B2 range left pending by the previous iteration, `icbi B2`
#    commits B1's.  B1 is always fresh; B2 is stale (0x1000) only at k=1.
fresh = lambda k: k
EXPECT = {
    # name: (n, extra env, B1 rule, B2 rule or None, survivor, characterisation?)
    'a': (64, {}, fresh, None, 'stale', False),
    # (b) and (c) document CURRENT behaviour, NOT real-hardware behaviour.
    'b': (64, {}, lambda k: 0 if k == 1 else k, None, 'stale', True),
    'c': (64, {}, lambda k: 0, None, 'stale', True),
    # (d) B2 likewise documents current behaviour only.
    'd': (64, {}, fresh, lambda k: B2_TAG if k == 1 else B2_TAG | k, 'stale', True),
    'e': (64, {}, lambda k: 7, None, 'stale', False),
    'f': (64, {}, fresh, None, 'stale', False),
    # (g) XLATE not armed: the >1 MiB range is one ordinary range invalidation, so B is fresh
    # and nothing outside the range (the survivor) is dropped; no full flush.
    'g': (3, {}, fresh, None, 'stale', False),
    # (h) stress: a 1 MiB cache must force at least one full reset; output stays correct and
    # the survivor is recompiled fresh after the reset.
    'h': (10000, {'NS_JIT_CACHE_KB': '1024'}, fresh, None, 'fresh', False),
    # (i)/(j) 10^5-cycle single-address MakeDataExecutable stress (Bill Cavalieri / sheepforce
    # SheepBench scenario only, reference only): indirect bctrl/blr (i) and chained direct bl (j).
    'i': (100000, {}, fresh, None, 'stale', False),
    'j': (100000, {}, fresh, None, 'stale', False),
}

# Checked before any temp dir exists.  A SKIP is UNMEASURED, not a pass (the fixture and the
# AArch64 JIT exist only on arm64).
if os.uname().machine not in ('arm64', 'aarch64'):
    print('JIT-GUEST-CODEGEN SKIP UNMEASURED: requires an arm64 host (AArch64 JIT)')
    sys.exit(0)

out = a.output or Path(tempfile.mkdtemp(prefix='jit-guest-codegen-'))
out.mkdir(parents=True, exist_ok=True)
prefs = out / 'private.prefs'
prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
home = out / 'home'
home.mkdir(exist_ok=True)
clean = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
clean['HOME'] = str(home)

only = set(a.only.split(',')) if a.only else None
failures = []


def kv(line, key):
    m = re.search(r'\b' + re.escape(key) + r'=(-?\w+)', line)
    return m and m[1]


def run(name, arm):
    n, extra, rule1, rule2, surv_want, charac = EXPECT[name]
    v = name
    words = program(v, n)
    stress = v in ('i', 'j')
    nout = 5 if stress else (2 * (n + 1) if rule2 else n + 1)
    env = dict(clean, NS_TEST_HEX=' '.join('%08x' % x for x in words), NS_TEST_JIT='1',
               NS_TEST_JIT_GUEST_CODEGEN=str(nout), **extra)
    if arm == 'ledger':
        env['NS_JIT_PHASE_LEDGER'] = '1'
    tag = f'{name}.{arm}'
    try:
        q = subprocess.run([str(a.binary), '--config', str(prefs)], env=env,
                           capture_output=True, text=True, timeout=300)
    except subprocess.TimeoutExpired as e:
        def _s(x): return x.decode(errors='replace') if isinstance(x, bytes) else (x or '')
        (out / f'{tag}.log').write_text(_s(e.stdout) + _s(e.stderr))
        print(f'JIT-GUEST-CODEGEN {tag} FATAL-HARNESS timeout after 300 s')
        failures.append(tag)
        return
    text = q.stdout + q.stderr
    (out / f'{tag}.log').write_text(text)
    problems, fatal = [], []
    if q.returncode != 0:
        fatal.append(f'rc={q.returncode}')
    if '[JIT-GUEST-CODEGEN-SELFTEST] PASS' not in text:
        fatal.append('fixture did not PASS (sentinel/survivor-first/native)')
    head = next((l for l in text.splitlines() if l.startswith('[JIT-GUEST-CODEGEN] end_pc=')), '')
    surv = next((l for l in text.splitlines() if l.startswith('[JIT-GUEST-CODEGEN] survivor')), '')
    led = next((l for l in text.splitlines() if l.startswith('[JIT-GUEST-CODEGEN] ledger')), '')
    bufs = next((l for l in text.splitlines() if l.startswith('[JIT-GUEST-CODEGEN] buffers')), '')
    vals = []
    for l in text.splitlines():
        if l.startswith('[JIT-GUEST-CODEGEN-OUT] '):
            vals += [int(x, 16) for x in l.split()[2:]]
    if len(vals) != nout or not head or not surv or not bufs:
        fatal.append(f'missing receipts (out words {len(vals)}/{nout})')
        print(f'JIT-GUEST-CODEGEN {tag} FATAL-HARNESS {"; ".join(fatal)}')
        failures.append(tag)
        return
    # In-band witnesses.
    blocks = int(kv(head, 'blocks_after'))   # block-pool high-water mark: informational only
    compiles = int(kv(head, 'compiles'))
    sv = kv(surv, 'verdict')
    cached = kv(surv, 'cached_after')
    b1n, b2n = kv(bufs, 'b1_native'), kv(bufs, 'b2_native')
    # The buffer witness: every value judged below must come from a native B block.
    if b1n != '1':
        fatal.append(f'b1_native={b1n}: B1 is not a JIT block')
    if rule2 and b2n != '1':
        fatal.append(f'b2_native={b2n}: B2 is not a JIT block')
    if sv != surv_want and not (stress and int(kv(head, 'forced_flushes')) > 0 and sv == 'fresh'):
        fatal.append(f'survivor={sv} want={surv_want}')
    # S is still cached exactly when it ran stale; a fresh S was flushed (h, or cache-full stress).
    want_cached = '1' if sv == 'stale' else '0'
    if cached != want_cached:
        fatal.append(f'survivor cached_after={cached} inconsistent with survivor={sv}')
    # Output against the pre-registered rules.
    if stress:
        prewarm, bad_cnt, first_k, first_got, completed = vals[0], vals[1], vals[2], vals[3], vals[4]
        if prewarm != 0:
            problems.append(f'prewarm out[0]={prewarm:#x}')
        if completed != n:
            problems.append(f'completed={completed} != {n}')
        if bad_cnt != 0:
            problems.append(f'mismatches={bad_cnt} first_bad=(k={first_k}, got={first_got:#x})')
        fresh1 = completed - bad_cnt
        summary = f'B1 fresh={fresh1} mismatches={bad_cnt} of {n}'
    else:
        b1 = vals[:n + 1]
        if b1[0] != 0:
            problems.append(f'prewarm out[0]={b1[0]:#x}')
        bad1 = [k for k in range(1, n + 1) if b1[k] != rule1(k)]
        fresh1 = sum(1 for k in range(1, n + 1) if b1[k] == (7 if v == 'e' else k))
        stale1 = sum(1 for k in range(1, n + 1) if b1[k] == 0)
        summary = f'B1 fresh={fresh1} stale={stale1} of {n}'
        if bad1:
            problems.append('B1 mismatch k=' + ','.join(f'{k}:{b1[k]:#x}' for k in bad1[:8]))
        if rule2:
            b2 = vals[n + 1:]
            bad2 = [k for k in range(1, n + 1) if b2[k] != rule2(k)]
            fresh2 = sum(1 for k in range(1, n + 1) if b2[k] == B2_TAG | k)
            summary += f' B2 fresh={fresh2} stale={n - fresh2}'
            if b2[0] != B2_TAG:
                problems.append(f'B2 prewarm={b2[0]:#x}')
            if bad2:
                problems.append('B2 mismatch k=' + ','.join(f'{k}:{b2[k]:#x}' for k in bad2[:8]))
    # Each new value B returned needs its own compile.  e with reuse on revives instead, so it
    # needs only one; its ledger arm refuses reuse and must compile every time.
    need = 1 if (v == 'e' and arm == 'default') else max(fresh1, 1)
    if compiles < need:
        fatal.append(f'compiles={compiles} < {need}')
    forced = int(kv(head, 'forced_flushes'))
    flushes = int(kv(head, 'cache_flushes'))
    summary += f' b1_native={b1n}' + (f' b2_native={b2n}' if rule2 else '')
    summary += f' survivor={sv} blocks={blocks} compiles={compiles} forced_flushes={forced} cache_flushes={flushes}'
    # Variant-specific mechanism witnesses.
    if v == 'h' and forced < 1:
        problems.append('no forced flush under NS_JIT_CACHE_KB=1024')
    if v == 'g' and flushes != 0:
        problems.append(f'unarmed >1MiB range flushed the JIT ({flushes})')
    if v == 'e' and arm == 'default':
        m = re.search(r'\[JIT-CONTENT-REUSE\] mode=on .* reuse_hit=(\d+)', text)
        hits = int(m[1]) if m else -1
        summary += f' reuse_hit={hits}'
        if hits < n - 1:
            problems.append(f'reuse_hit={hits} < {n - 1}')
        if compiles >= n:
            problems.append(f'compiles={compiles}: identical bytes were recompiled, not revived')
    if led:
        bi, cr = int(kv(led, 'blocks_invalidated')), int(kv(led, 'chains_reverted'))
        summary += f' blocks_invalidated={bi} chains_reverted={cr}'
        if v in ('f', 'j') and cr < (n if v == 'j' else 1):
            problems.append(f'chains_reverted={cr} through a patched bl chain')
        if v in ('a', 'f', 'i', 'j') and bi < n:
            problems.append(f'blocks_invalidated={bi} < {n}')
        if v == 'c' and bi != 0:
            problems.append(f'blocks_invalidated={bi} with no icbi')
    elif arm == 'ledger':
        fatal.append('ledger arm printed no ledger line')
    kind = 'CHARACTERISATION' if charac else 'ARCH'
    if fatal:
        print(f'JIT-GUEST-CODEGEN {tag} FATAL-HARNESS {"; ".join(fatal)} | {summary}')
        failures.append(tag)
    elif problems:
        print(f'JIT-GUEST-CODEGEN {tag} FAIL [{kind}] {"; ".join(problems)} | {summary}')
        failures.append(tag)
    else:
        print(f'JIT-GUEST-CODEGEN {tag} PASS [{kind}] {summary}')


for name in EXPECT:
    if only and name not in only:
        continue
    for arm in ('default', 'ledger'):
        run(name, arm)
if failures:
    print(f'JIT-GUEST-CODEGEN FAIL {len(failures)} arm(s): {" ".join(failures)} (logs: {out})')
    sys.exit(1)
if not a.output:   # logs are kept on failure or when asked for; ~0.5 MB otherwise
    shutil.rmtree(out, ignore_errors=True)
print('JIT-GUEST-CODEGEN PASS (XLATE=UNMEASURED guest=UNRUN speed=UNMEASURED)')
