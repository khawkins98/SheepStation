#!/usr/bin/env python3
"""#3008: the decode cache must drop every block whose span overlaps an invalidated range.

Asset-free, no boot.  Each case is one guest program run through the opcode harness
(NS_TEST_HEX) on the interpreter lane (NS_USE_JIT=0 is forced by the harness), which is the
decode-cache lane: blocks are predecoded once and re-run from the cache.

Every program: (1) calls each target block once, so it is decoded and cached; (2) rewrites one
word of it with stw; (3) invalidates through a named entry point (icbi + isync, a discontiguous
icbi, a contiguous icbi loop over a multi-line, page-sized or >128 KiB range); (4) calls the
block again and keeps the register the rewritten word sets.  Expected: the NEW word's effect.

In-band control in every program: a survivor block far from every invalidated range is also
rewritten, WITHOUT any icbi.  It must still run its OLD word.  That proves both that this lane
really runs from the decode cache (an uncached lane would see the new word everywhere and
make every pass vacuous: reported FATAL-HARNESS, not PASS) and that the fix does not drop
blocks that do not overlap (over-invalidation).  Two boundary cases put a block one word before
and one word after the invalidated line; both must survive too.

The census case runs one program with NS_DECODE_CACHE_STALE_CENSUS=1 and asserts the receipt
counts the survivor's stale words as "no icbi" (guest wrote code without flushing) and none as
"after flush"; the same program with the switch unset must print no census line.

What this does NOT establish: anything about the AArch64 JIT (its range kill is span-based and
has its own fixture, test-jit-chain-invalidation), translated (XLATE IR=1) blocks, the alias
pages XLATE adds to an icbi, or a host range (FlushCodeCache); those reach the same
clear_range(), whose bucket walk is the code under test here.
"""
import argparse, os, re, shutil, subprocess, sys, tempfile
from pathlib import Path

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--binary', type=Path, required=True)
p.add_argument('--only', help='run only the named case(s), comma-separated')
a = p.parse_args()
here = Path(__file__).resolve().parent
hdr = here.parent / 'src/kpx_cpu/src/cpu/ppc/ppc-blockinfo.hpp'
m = re.search(r'DECODE_MAX_INSNS\s*=\s*(\d+)', hdr.read_text())
MAX = int(m.group(1)) if m else 128   # on a tree without the constant: the value #3008 adds

# ---- a tiny PowerPC assembler (only what the programs use) -----------------------------
def addi(d, s, imm): return (14 << 26) | (d << 21) | (s << 16) | (imm & 0xffff)
def li(d, imm): return addi(d, 0, imm)
def lis(d, imm): return (15 << 26) | (d << 21) | (imm & 0xffff)
def ori(d, s, u): return (24 << 26) | (s << 21) | (d << 16) | (u & 0xffff)
def stw(s, off, base): return (36 << 26) | (s << 21) | (base << 16) | (off & 0xffff)
def b(rel): return (18 << 26) | (rel & 0x3fffffc)
def bl(rel): return b(rel) | 1
def bdnz(rel): return (16 << 26) | (16 << 21) | (rel & 0xfffc)
def mflr(d): return 0x7C0802A6 | (d << 21)
def mtlr(s): return 0x7C0803A6 | (s << 21)
def mtctr(s): return 0x7C0903A6 | (s << 21)
def icbi(ra, rb): return (31 << 26) | (ra << 16) | (rb << 11) | (982 << 1)
def mr(d, s): return (31 << 26) | (s << 21) | (d << 16) | (s << 11) | (444 << 1)
BLR, ISYNC, NOP = 0x4E800020, 0x4C00012C, 0x60000000
INC5 = addi(5, 5, 1)

L = 0xC00          # the invalidated 32-byte line, as a byte offset from the program start
SURV = 0x700       # survivor block: never inside any invalidated range
STUB = 0x780       # `li r4,2; blr`: target of a blr rewritten into `b STUB`
DECOY = 0x7c0      # `blr`, called right after every invalidation (see run_case)
WORDS = 1024       # the harness accepts at most 1024 words
BASE_REG, SAVE_LR = 29, 30
R29_AT = 8         # r29 = program start + 8 (bl +4; mflr r29)


class Prog:
    def __init__(self):
        self.mem = {}
        self.main = []

    def put(self, off, words):
        for i, w in enumerate(words):
            o = off + 4 * i
            assert 0x200 <= o < WORDS * 4 and o not in self.mem, hex(o)
            self.mem[o] = w

    def emit(self, *ws): self.main.extend(ws)

    def here(self): return 4 * len(self.main)

    def call(self, target): self.emit(bl(target - self.here()))

    def store(self, off, word):
        self.emit(lis(7, word >> 16), ori(7, 7, word & 0xffff), stw(7, off - R29_AT, BASE_REG))

    def icbi_at(self, off):
        self.emit(addi(8, BASE_REG, off - R29_AT), icbi(0, 8))

    def icbi_loop(self, off, lines):
        assert lines < 0x8000
        self.emit(li(9, lines), mtctr(9), addi(8, BASE_REG, off - R29_AT),
                  icbi(0, 8), addi(8, 8, 32), bdnz(-8))

    def words(self):
        assert len(self.main) * 4 <= 0x200, 'main overflows into the block area'
        out = list(self.main) + [NOP] * (0x200 // 4 - len(self.main))
        top = max(self.mem) // 4 + 1
        for i in range(0x200 // 4, top):
            out.append(self.mem.get(4 * i, NOP))
        return out


def straight(n): return [INC5] * n


def run_case(c):
    """c: dict name, blocks [(off, words)], entries [off], patches [(off, word)],
    flush callable(prog), expect {reg: value}."""
    pr = Prog()
    pr.emit(mflr(SAVE_LR), bl(4), mflr(BASE_REG))
    pr.put(SURV, [li(6, 1), BLR])
    pr.put(STUB, [li(4, 2), BLR])
    pr.put(DECOY, [BLR])
    for off, ws in c['blocks']:
        pr.put(off, ws)
    for e in c['entries']:
        pr.call(e)                        # first execution: decode and cache
    pr.call(SURV)
    for off, w in c['patches']:
        pr.store(off, w)
    pr.store(SURV, li(6, 2))              # rewritten, never invalidated
    c['flush'](pr)
    # The first block after an invalidation is always decoded afresh, without a cache
    # lookup (the SPCFLAG_JIT_EXEC_RETURN break re-enters the decode loop), which would
    # hide a stale block reached first.  So the first block is a decoy; the target blocks
    # are then reached by the ordinary block-to-block lookup, as stale code is in a boot.
    pr.call(DECOY)
    for i, e in enumerate(c['entries']):
        pr.emit(li(4, 0))
        pr.call(e)
        pr.emit(mr(11 + i, 4))
    pr.emit(li(6, 0))
    pr.call(SURV)
    # Return explicitly: the words after main are padding and fixture blocks, so falling
    # through would run them once more, uncached, and corrupt the registers read here.
    pr.emit(mtlr(SAVE_LR), BLR)
    return pr.words()


def flush_line(*lines, isync=True):
    def f(pr):
        for ln in lines:
            pr.icbi_at(ln)
        if isync:
            pr.emit(ISYNC)
    return f


def flush_loop(off, lines):
    def f(pr):
        pr.icbi_loop(off, lines)
        pr.emit(ISYNC)
    return f


P_OLD, P_NEW = li(4, 1), li(4, 2)


def to_stub(at): return b(STUB - at)


CASES = [
    # The #3008 defect: starts in line L-1, last non-branch word in L.
    dict(name='ends-in-line', blocks=[(L - 16, straight(4) + [P_OLD, BLR])], entries=[L - 16],
         patches=[(L, P_NEW)], flush=flush_line(L), expect={11: 2}),
    dict(name='starts-in-line-ends-in-line', blocks=[(L + 8, [P_OLD, BLR])], entries=[L + 8],
         patches=[(L + 8, P_NEW)], flush=flush_line(L), expect={11: 2}),
    dict(name='starts-in-line-ends-beyond', blocks=[(L + 24, [P_OLD] + straight(4) + [BLR])],
         entries=[L + 24], patches=[(L + 24, P_NEW)], flush=flush_line(L), expect={11: 2}),
    dict(name='spans-line', blocks=[(L - 16, straight(6) + [P_OLD] + straight(8) + [BLR])],
         entries=[L - 16], patches=[(L + 8, P_NEW)], flush=flush_line(L), expect={11: 2}),
    # Last word exactly on the line's first / last word: the blr becomes `b STUB`.
    dict(name='ends-on-line-first-word', blocks=[(L - 16, [P_OLD] + straight(3) + [BLR])],
         entries=[L - 16], patches=[(L, to_stub(L))], flush=flush_line(L), expect={11: 2}),
    dict(name='ends-on-line-last-word', blocks=[(L - 16, [P_OLD] + straight(10) + [BLR])],
         entries=[L - 16], patches=[(L + 28, to_stub(L + 28))], flush=flush_line(L), expect={11: 2}),
    # A block of exactly DECODE_MAX_INSNS words whose last word is the line's first word.
    dict(name='max-length-block', blocks=[(L - 4 * (MAX - 1), straight(MAX - 1) + [P_OLD, BLR])],
         entries=[L - 4 * (MAX - 1)], patches=[(L, P_NEW)], flush=flush_line(L), expect={11: 2}),
    # Longer than the maximum: the decoder must split it, or the back-scan cannot reach it.
    dict(name='longer-than-max', blocks=[(L - 4 * (MAX + 8), straight(MAX + 8) + [P_OLD, BLR])],
         entries=[L - 4 * (MAX + 8)], patches=[(L, P_NEW)], flush=flush_line(L), expect={11: 2}),
    # Two blocks from different entry PCs sharing the rewritten tail: both must go.
    dict(name='shared-tail', blocks=[(L - 16, straight(4) + [P_OLD, BLR])],
         entries=[L - 16, L - 8], patches=[(L, P_NEW)], flush=flush_line(L), expect={11: 2, 12: 2}),
    # Contiguous icbi over four lines: one range [L, L+128) committed by isync (dcbf-style).
    dict(name='multi-line-range',
         blocks=[(L - 16, straight(4) + straight(16) + [P_OLD, BLR])],
         entries=[L - 16], patches=[(L + 64, P_NEW)],
         flush=flush_line(L, L + 32, L + 64, L + 96), expect={11: 2}),
    # One page: 128 contiguous lines from L.
    dict(name='page-range', blocks=[(L - 16, straight(4) + [P_OLD, BLR])], entries=[L - 16],
         patches=[(L, P_NEW)], flush=flush_loop(L, 128), expect={11: 2}),
    # 4097 lines = 128 KiB + 32: more words than the cache has hash buckets.  The second
    # block starts inside the range but not in its first line.
    dict(name='range-over-128k',
         blocks=[(L - 16, straight(4) + [P_OLD, BLR]), (L + 64, [P_OLD, BLR])],
         entries=[L - 16, L + 64], patches=[(L, P_NEW), (L + 64, P_NEW)],
         flush=flush_loop(L, 4097), expect={11: 2, 12: 2}),
    # icbi L then icbi of a far line: the discontiguous icbi commits [L, L+32) by itself
    # (execute_icbi source_kind 2); no isync before the re-execution.
    dict(name='discontiguous-icbi', blocks=[(L - 16, straight(4) + [P_OLD, BLR])],
         entries=[L - 16], patches=[(L, P_NEW)], flush=flush_line(L, L + 0x200, isync=False),
         expect={11: 2}),
    # Neighbours: a block ending one word before L and one starting one line after L, both
    # rewritten without an icbi of their own line.  They must survive (run the OLD word).
    dict(name='neighbour-before-survives', blocks=[(L - 16, [P_OLD] + straight(2) + [BLR])],
         entries=[L - 16], patches=[(L - 4, to_stub(L - 4))], flush=flush_line(L), expect={11: 1}),
    dict(name='neighbour-after-survives', blocks=[(L + 32, [P_OLD, INC5, BLR])],
         entries=[L + 32], patches=[(L + 32, P_NEW)], flush=flush_line(L), expect={11: 1}),
]

GPR = re.compile(r' GPR(\d+)=([0-9A-Fa-f]{8})')
work = Path(tempfile.mkdtemp(prefix='dcache-span-'))
(work / 'home').mkdir()
base_env = {k: v for k, v in os.environ.items() if not k.startswith('NS_')}
base_env.update(HOME=str(work / 'home'), NS_TEST_DUMP='1')


def execute(words, extra=None):
    env = dict(base_env, NS_TEST_HEX=' '.join('%08x' % w for w in words))
    env.update(extra or {})
    q = subprocess.run([str(a.binary.resolve())], env=env, capture_output=True, text=True,
                       timeout=120)
    text = q.stdout + q.stderr
    line = next((l for l in text.splitlines() if l.startswith('REGDUMP:')), None)
    return q.returncode, text, ({int(r): int(v, 16) for r, v in GPR.findall(line)} if line else None)


only = set(a.only.split(',')) if a.only else None
fails, fatal, passed = [], [], 0
for c in CASES:
    if only and c['name'] not in only:
        continue
    rc, text, regs = execute(run_case(c))
    if regs is None:
        fatal.append(c['name']); print(f'DCACHE-SPAN {c["name"]} FATAL-HARNESS no REGDUMP rc={rc}')
        (work / f'{c["name"]}.log').write_text(text)
        continue
    if regs.get(6) != 1:
        # The survivor ran its new word: this lane is not running cached blocks, or the
        # invalidation dropped a block it does not overlap.  Not a pass either way.
        fails.append(c['name'])
        print(f'DCACHE-SPAN {c["name"]} FAIL survivor r6={regs.get(6)} (want 1: cached and not dropped)')
        continue
    bad = {r: regs.get(r) for r, v in c['expect'].items() if regs.get(r) != v}
    if bad:
        fails.append(c['name'])
        print(f'DCACHE-SPAN {c["name"]} FAIL got {bad} want {c["expect"]}')
    else:
        passed += 1
        print(f'DCACHE-SPAN {c["name"]} PASS {c["expect"]} survivor=1')

# Census: armed, the survivor's stale word is counted as "no icbi" and nothing as "after
# flush"; unarmed, no census line at all (the receipt also prints if anything was counted
# while off, so a census that counts when off fails here).
if not only or 'census' in only:
    def census(case):
        rc, text, regs = execute(run_case(case), {'NS_DECODE_CACHE_STALE_CENSUS': '1'})
        cm = re.search(r'\[DCACHE-STALE-CENSUS\] armed=1 .*', text)
        return (cm.group(0) if cm else None,
                {k: int(v) for k, v in re.findall(r'(\w+)=(\d+)', cm.group(0))} if cm else {})
    line, v = census(CASES[0])
    # The survivor's rewritten word is stale with no icbi (in-band positive control for the
    # census itself); the rewritten target word was invalidated, so nothing is after_flush.
    ok = (line is not None and v.get('stale_no_icbi', 0) >= 1 and
          v.get('stale_after_flush', -1) == 0 and v.get('words_checked', 0) > 0 and
          v.get('ranges_isync', 0) == 1)
    # The longer-than-max program must be cut at the cap (the decoder's length rule fired).
    line2, v2 = census(next(c for c in CASES if c['name'] == 'longer-than-max'))
    ok2 = line2 is not None and v2.get('capped_blocks', 0) >= 1 and v2.get('stale_after_flush', -1) == 0
    rc0, text0, _ = execute(run_case(CASES[0]))
    off_quiet = '[DCACHE-STALE-CENSUS]' not in text0
    if ok and ok2 and off_quiet:
        passed += 1
        print(f'DCACHE-SPAN census PASS {line[:220]} | capped_blocks={v2.get("capped_blocks")}')
    else:
        fails.append('census')
        print(f'DCACHE-SPAN census FAIL armed_line={line!r} longer_than_max={line2!r} '
              f'off_quiet={off_quiet}')

ok = not fails and not fatal
if ok:
    shutil.rmtree(work, ignore_errors=True)   # kept on failure, for the per-case logs
print(f'METRIC decode-cache-span pass={passed} fail={len(fails)} fatal={len(fatal)} '
      f'max_insns={MAX}' + ('' if ok else f' work={work}'))
sys.exit(0 if ok else 1)
