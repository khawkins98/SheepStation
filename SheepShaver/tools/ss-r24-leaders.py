#!/usr/bin/env python3
"""ss-r24-leaders.py -- canonicalize an r24 fetch-position stream into 68k
INSTRUCTION LEADERS, so two differently-sampled traces become comparable.

    THE PROBLEM THIS SOLVES (2026-07-14, cost: one wrong "first divergence")

r24 is the 68k PC *inside* the DR (the PPC-coded 68k emulator). It is NOT a
per-instruction program counter -- it is a FETCH POINTER that advances as the DR
consumes the opcode word and then each extension word. Both of our instruments
sample it at PPC-BLOCK ENTRY:

    HEAVY  : ppc-cpu.cpp, at JIT block entry
    ORACLE : qemu-r24-plugin.c, at TCG translated-block entry

So each instrument sees only the SUBSET of fetch positions that happen to fall on
ITS backend's block boundaries -- and the two backends split the DR's operand-fetch
code differently. MEASURED: at the 10-byte instruction

    0x5000ac16  20 70 81 f2 68 ff ef d0 00 08   movea.l ([$68ffefd0],$8), a0

QEMU samples r24 = ac18, ac1a, ac1e, ac20 (four fetch positions) while HEAVY
samples ac18, ac1a, ac20 (three). HEAVY's stream is an exact SUBSEQUENCE of the
oracle's. Diffed raw, that reads as a "divergence at 0x5000ac18". It is not: the
guest executed the SAME instruction on both machines. Proof: 0x5000ac1e appears
ZERO times in 133,603,910 HEAVY samples -- a behavioural difference would show up
on some visit; a missing block boundary never does.

    => RAW r24 ADJACENCY IS NOT COMPARABLE ACROSS THE TWO INSTRUMENTS.
       Only the sequence of INSTRUCTION LEADERS is.

    THE CANONICALIZATION -- FOLLOW THE CONTROL FLOW, DO NOT SUBTRACT 2

A first attempt used "a new instruction's first sample is leader+2, so leader =
sample - 2". THAT IS WRONG, and it manufactured a second false divergence within
the hour. A sample can land on ANY of an instruction's fetch positions --
INCLUDING the leader itself, when the instrument samples a BRANCH TARGET before
the opcode word is consumed (r24 = target). Measured: the oracle sampled r24 =
0x5000ad68 (the target of `bra.b` at 0x5000ad62), and "leader = s-2" turned that
into 0x5000ad66 -- an address that is NOT AN INSTRUCTION START AT ALL (0x5000ad64
is 4 bytes long, so the next leader is 0x5000ad68). An invented leader looked
exactly like a real control-flow divergence.

So we RECONSTRUCT THE PATH instead, using the ROM as ground truth. Hold a current
leader L (decoded: length, and -- for a DIRECT branch -- its target T):

    s in [L, L+len)   -> a fetch position of L. Same instruction; consume.
    s == L + len      -> the fetch pointer has reached the next instruction:
                         FALLTHROUGH. L := L + len.
    s in [T, T+len_T] -> the branch was TAKEN. L := T.
    otherwise         -> an unresolved transfer (an INDIRECT jmp/jsr/rts, whose
                         target the ROM alone cannot predict). L := s, counted as
                         an unresolved resync and reported.

Now a sample is only ever *evidence about which instruction is executing*, never
an instruction itself -- which is what it always was. The result is invariant to
sampling density AND to whether an instrument happens to catch the leader or a
later fetch word, so the two traces become genuinely comparable.

VALIDATION: on the R4 window this collapses the oracle's and HEAVY's differently
sampled streams to IDENTICAL leader sequences, and it can no longer emit a leader
that is not a legal instruction start.

    LIMITS -- read before trusting an answer

  * Needs the bytes. ROM (0x50000000+) comes from NS_DUMP_ROM. A 68k PC outside
    the supplied image (RAM code at 0x000xxxxx / 0x100xxxxx) CANNOT be
    canonicalized; such samples are passed through and COUNTED, and the count is
    printed. If that count is large, the answer is not trustworthy -- get the
    bytes.
  * A sample that fits no instruction is reported as a RESYNC (a new leader).
    That is normal on a jump and suspicious in bulk.
"""

import sys

try:
    import capstone
except ImportError:
    sys.exit('need capstone: pip3 install capstone')

ROM_BASE = 0x50000000


class Leaders:
    """Fold r24 fetch positions -> 68k instruction leaders."""

    def __init__(self, rom_bytes, rom_base=ROM_BASE):
        self.rom = rom_bytes
        self.base = rom_base
        self.md = capstone.Cs(capstone.CS_ARCH_M68K, capstone.CS_MODE_M68K_040)
        self.md.detail = True
        self._ins = {}          # leader -> (length, direct_branch_target or None)
        self.unknown = 0        # samples outside the image
        self.taken = 0          # resolved taken direct branches
        self.unresolved = 0     # indirect transfers (jmp/jsr/rts): target assumed = s

    # Control-flow classification. Getting this wrong FABRICATES PATHS: an early
    # version did not know `jmp (a6)` was a transfer at all, walked straight
    # THROUGH it into the following bytes, and manufactured a 10-instruction
    # "common prefix" that the guest never executed -- complete with a plausible
    # "first divergence" at the end of it. This ROM uses a continuation-passing
    # convention (a6 = return address, `bra.l` calls, `jmp (a6)` returns), so
    # indirect transfers are EVERYWHERE. Never fall through one.
    _COND = ('bhi', 'bls', 'bcc', 'bcs', 'bne', 'beq', 'bvc', 'bvs', 'bpl',
             'bmi', 'bge', 'blt', 'bgt', 'ble', 'bhs', 'blo',
             'dbt', 'dbf', 'dbra', 'dbhi', 'dbls', 'dbcc', 'dbcs', 'dbne',
             'dbeq', 'dbvc', 'dbvs', 'dbpl', 'dbmi', 'dbge', 'dblt', 'dbgt', 'dble')
    _UNCOND = ('bra', 'bsr')                       # target encoded in the insn
    _OPAQUE = ('jmp', 'jsr', 'rts', 'rte', 'rtr', 'rtd', 'trap', 'trapv',
               'illegal', 'reset', 'stop')          # target NOT computable here

    # kind: 'lin' | 'cond' | 'uncond' | 'opaque'
    def decode(self, leader):
        """(length, target|None, kind) for the instruction at `leader`."""
        if leader in self._ins:
            return self._ins[leader]
        off = leader - self.base
        if off < 0 or off + 24 > len(self.rom):
            return (None, None, 'opaque')
        for insn in self.md.disasm(self.rom[off:off + 24], leader, count=1):
            m = insn.mnemonic.split('.')[0]
            tgt, kind = None, 'lin'
            if m in self._COND or m in self._UNCOND:
                kind = 'cond' if m in self._COND else 'uncond'
                try:
                    op = insn.operands[-1]
                    if op.type == capstone.m68k.M68K_OP_BR_DISP:
                        tgt = insn.address + op.br_disp.disp + 2
                    elif op.type == capstone.m68k.M68K_OP_IMM:
                        tgt = op.imm
                except Exception:
                    tgt = None
                if tgt is None:
                    kind = 'opaque'      # a branch we cannot resolve is opaque
            elif m in self._OPAQUE:
                kind = 'opaque'
            self._ins[leader] = (insn.size, tgt, kind)
            return self._ins[leader]
        return (None, None, 'opaque')

    def ilen(self, leader):
        return self.decode(leader)[0]

    def canon(self, samples, start_leader=None):
        """r24 fetch positions -> the reconstructed 68k INSTRUCTION-LEADER path.

        A sample is EVIDENCE about which instruction is executing -- never an
        instruction itself. See the module docstring for why "leader = s - 2" is
        wrong (it invents leaders that are not instruction starts).

        start_leader: seed for a stream whose first sample is known to belong to a
        given instruction (e.g. an oracle stream ARMED at an anchor). Without it
        the first sample is ambiguous -- it could be the leader or a later fetch
        word -- and we assume the leader. Any resulting error is local: the path
        follower resyncs, and the `unresolved` counter exposes it."""
        out, cur = [], None
        if start_leader is not None and self.ilen(start_leader) is not None:
            cur = start_leader
            out.append(cur)

        def emit(leader):
            if not out or out[-1] != leader:
                out.append(leader)

        def holds(leader, s):
            """Is sample `s` a fetch position of the instruction at `leader`?

            INCLUSIVE of leader+n: after a 2-byte instruction's opcode is consumed
            the fetch pointer sits at leader+2 == leader+n, which is numerically
            the NEXT leader. Attribute it to the instruction being executed. Applied
            symmetrically to both traces, so they stay comparable; the following
            sample disambiguates."""
            n = self.ilen(leader)
            return n is not None and leader <= s <= leader + n

        def successors(leader):
            """Where control can go from `leader`. EMPTY for an opaque transfer --
            we must NOT guess, and must never fall through one."""
            n, tgt, kind = self.decode(leader)
            if n is None or kind == 'opaque':
                return []
            if kind == 'uncond':
                return [tgt]
            if kind == 'cond':
                return [tgt, leader + n]        # taken, not-taken
            return [leader + n]                 # linear

        def path_to(src, s, budget=64):
            """Shortest instruction path src -> (an instruction holding s), or None.
            Fills in instructions neither instrument sampled -- which is exactly
            what makes two differently-sampled traces reconstruct to the SAME path."""
            from collections import deque
            q, seen = deque([(src, [])]), {src}
            while q and budget > 0:
                node, path = q.popleft()
                for nxt in successors(node):
                    if nxt is None or nxt in seen:
                        continue
                    budget -= 1
                    if budget <= 0:
                        return None
                    p = path + [nxt]
                    if holds(nxt, s):
                        return p
                    if len(p) < 12:
                        seen.add(nxt)
                        q.append((nxt, p))
            return None

        samples = list(samples)
        for idx, s in enumerate(samples):
            if not (self.base <= s < self.base + len(self.rom)):
                self.unknown += 1
                emit(s)                              # pass through, uncanonicalized
                cur = None
                continue

            # (1) STILL INSIDE the current instruction -- another fetch word.
            if cur is not None and holds(cur, s):
                continue

            # (2) SEARCH the CFG for the path from cur to the instruction holding s.
            if cur is not None:
                p = path_to(cur, s)
                if p is not None:
                    for node in p:
                        emit(node)
                    self.taken += 1
                    cur = p[-1]
                    continue

            # (3) RESYNC -- an OPAQUE transfer (jmp (a6) / jsr / rts; this ROM
            #     returns via `jmp (a6)`) or a cold start. We must guess the new
            #     leader from the sample, and THE SAMPLE IS NOT NECESSARILY THE
            #     LEADER: an instrument may catch the branch target T itself, or
            #     T+2 once the opcode word is consumed -- whichever way ITS block
            #     boundary fell. Guessing `cur = s` blindly makes the two traces
            #     resync 2 bytes apart at every indirect jump, which shows up as a
            #     flood of bogus "divergences" whose addresses differ by exactly 2.
            #
            #     Disambiguate with ONE sample of lookahead: pick the candidate
            #     leader that also explains the NEXT sample.
            #     ONE sample of lookahead is NOT enough: a mid-instruction address
            #     usually still decodes to *something* that chains for a step. So
            #     SCORE each candidate over the next few samples and take the one
            #     that explains the most of them. The true leader keeps explaining
            #     the trace; a phase-shifted one desynchronises fast.
            look = [samples[k] for k in range(idx + 1, min(idx + 7, len(samples)))
                    if self.base <= samples[k] < self.base + len(self.rom)]

            def score(cand):
                if self.ilen(cand) is None or not holds(cand, s):
                    return -1
                node, hits = cand, 0
                for t in look:
                    if holds(node, t):
                        hits += 1
                        continue
                    p = path_to(node, t, budget=24)
                    if p is None:
                        break                # desynchronised: stop scoring
                    hits += 1
                    node = p[-1]
                return hits

            best, best_score = None, -1
            for cand in (s, s - 2, s - 4):
                sc = score(cand)
                if sc > best_score:
                    best, best_score = cand, sc
            if best_score < 0:
                best = None
            self.unresolved += 1
            if best is None:
                self.unknown += 1
                emit(s)
                cur = None
                continue
            cur = best
            emit(cur)
        return out


def load_rom(path):
    with open(path, 'rb') as f:
        return f.read()


if __name__ == '__main__':
    # smoke test: canonicalize the R4 window by hand
    rom = load_rom(sys.argv[1] if len(sys.argv) > 1 else '/tmp/101-rom901.bin')
    L = Leaders(rom)
    oracle = [0x5000ac14, 0x5000ac18, 0x5000ac1a, 0x5000ac1e, 0x5000ac20,
              0x5000ac22, 0x5000ac26, 0x5000ac28, 0x5000ac2a]
    heavy = [0x5000ac14, 0x5000ac18, 0x5000ac1a, 0x5000ac20,
             0x5000ac22, 0x5000ac26, 0x5000ac2a]
    # the R4 window, plus the ad5e table-search tail that produced the SECOND
    # false divergence (the oracle samples the bra TARGET 0x5000ad68 directly)
    oracle += [0x5000ad5e, 0x5000ad60, 0x5000ad62, 0x5000ad68, 0x5000ad6a]
    heavy += [0x5000ad5e, 0x5000ad62, 0x5000ad64, 0x5000ad6a]
    co = L.canon(oracle, start_leader=0x5000ac12)
    ch = L.canon(heavy, start_leader=0x5000ac12)
    print('oracle fetch  :', ' '.join(f'{p:08x}' for p in oracle))
    print('oracle leaders:', ' '.join(f'{p:08x}' for p in co))
    print('heavy  fetch  :', ' '.join(f'{p:08x}' for p in heavy))
    print('heavy  leaders:', ' '.join(f'{p:08x}' for p in ch))
    print('IDENTICAL' if co == ch else 'DIFFER  <-- if these differ the tool is broken')
    bad = [p for p in co + ch if L.decode(p)[0] is None]
    print(f'illegal leaders emitted: {len(bad)}  (must be 0)')
