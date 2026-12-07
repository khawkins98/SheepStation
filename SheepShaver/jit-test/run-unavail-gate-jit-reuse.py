#!/usr/bin/env python3
"""#1286/#2053/#2210: unavailable guards must work inside cached JIT blocks.

The A64 JIT compiles FP and AltiVec words natively while NS_FP_GATE / NS_VEC_GATE is armed,
behind one MSR test per block (ppc-jit.cpp pjit_unavail_gate_emit_check). The block cache is
keyed by PC only, so the risk is a block compiled with MSR[FP]=1 being reused after the guest
clears MSR[FP] and running its FP word natively, with no FP Unavailable. This runner builds
exactly that sequence. No boot, no ROM image.

Program (NS_TEST_HEX): a subroutine S = {unit load; unit store; blr} copies 8 (FP) or 16
(AltiVec) bytes from r1+0x1000 to r1+0x1010. main turns the unit ON (mtmsr), calls S three
times, turns it OFF, calls S once more, and loads the copied bytes into GPRs for REGDUMP.
There is no NK vector table in the fixture (SPRG3=0), so the gated wrapper cannot deliver:
it prints `[FP-GATE]/[VEC-GATE] UNRESOLVED ... pc=<S word>` and runs the word permissively.
That UNRESOLVED line is the in-band witness that the gated wrapper was reached.

Verdicts, per unit (fp, vec) and engine (interpreter, NS_TEST_JIT=1), gate armed:
  * exactly two UNRESOLVED lines, for S's two words, all printed after the OFF switch
    (none while ON), and the copied bytes correct (permissive execution);
  * JIT only: NS_JIT_DEBUG_PC=S shows S compiled ONCE (the ON-time block was reused for the
    OFF call, so the OFF call's UNRESOLVED came from that block's own MSR test), with no
    `compile_one FALLBACK` for S's first word (it was compiled natively), and the exit
    summary's jit_msr_tests >= 1;
  * independence: with only the OTHER unit's gate armed, zero UNRESOLVED lines for this unit.
Gate unarmed (control): zero gate lines, bytes correct. Every arm must exit 0.

The F20 fixture below also installs an admitted shared entry with a synthetic guest
continuation. It checks exception state, a guest source update, and the retried copy.
"""
import os
import platform
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

here = Path(__file__).resolve().parent
binary = Path(os.environ.get("SS_BIN", here.parent / "src/Unix/SheepShaver"))
if not binary.is_file():
    print(f"UNMEASURED: no emulator binary at {binary} (run make build-ss)")
    sys.exit(2)


def addi(r, a, i): return 0x38000000 | (r << 21) | (a << 16) | (i & 0xFFFF)
def li(r, i): return addi(r, 0, i)
def lis(r, i): return 0x3C000000 | (r << 21) | (i & 0xFFFF)
def ori(r, i): return 0x60000000 | (r << 21) | (r << 16) | (i & 0xFFFF)
def oris(r, a, i): return 0x64000000 | (a << 21) | (r << 16) | (i & 0xFFFF)
def stw(r, d, a): return 0x90000000 | (r << 21) | (a << 16) | (d & 0xFFFF)
def lwz(r, d, a): return 0x80000000 | (r << 21) | (a << 16) | (d & 0xFFFF)
def mtspr(spr, r): return 0x7C0003A6 | (r << 21) | ((spr & 0x1F) << 16) | ((spr >> 5) << 11)
def mfspr(r, spr): return 0x7C0002A6 | (r << 21) | ((spr & 0x1F) << 16) | ((spr >> 5) << 11)
def mtmsr(r): return 0x7C000124 | (r << 21)
def mfmsr(r): return 0x7C0000A6 | (r << 21)
def lfd(f, d, a): return 0xC8000000 | (f << 21) | (a << 16) | (d & 0xFFFF)
def stfd(f, d, a): return 0xD8000000 | (f << 21) | (a << 16) | (d & 0xFFFF)
def lvx(v, a, b): return 0x7C0000CE | (v << 21) | (a << 16) | (b << 11)
def stvx(v, a, b): return 0x7C0001CE | (v << 21) | (a << 16) | (b << 11)
def b_rel(frm, to, link=False): return 0x48000000 | ((to - frm) & 0x03FFFFFC) | (1 if link else 0)
def li32(r, v): return [lis(r, (v >> 16) & 0xFFFF), ori(r, v & 0xFFFF)]


ISYNC, BLR = 0x4C00012C, 0x4E800020
SPRG0, SPRG1, SPRG2, SPRG3 = range(272, 276)
LR, SRR0, SRR1 = 8, 26, 27
CODE = 0x10004000
MSR_ME, MSR_FP, MSR_VEC = 0x1000, 0x2000, 0x02000000
SRC = bytes((0x21 + 0x35 * i) & 0xFF for i in range(16))


def build(unit):
    prog = [0]
    s_pc = CODE + 4 * len(prog)
    if unit == "fp":
        prog += [lfd(1, 0, 3), stfd(1, 0x10, 3), BLR]
        on, n = MSR_ME | MSR_FP, 8
    else:
        prog += [lvx(1, 0, 3), stvx(1, 4, 3), BLR]     # r4 = 0x10
        on, n = MSR_ME | MSR_VEC, 16
    main = CODE + 4 * len(prog)
    prog[0] = b_rel(CODE, main)
    m = [mfspr(20, LR), stw(20, 0x2F0C, 1), li(20, 0), mtspr(SPRG3, 20)]
    m += [addi(3, 1, 0x1000), li(4, 0x10), li(0, 0)]
    for i in range(0, 16, 4):                            # seed source, clear destination
        m += li32(21, struct.unpack(">I", SRC[i:i + 4])[0]) + [stw(21, i, 3), stw(0, 0x10 + i, 3)]
    m += li32(20, on) + [mtmsr(20), ISYNC]
    for _ in range(3):
        m += [b_rel(main + 4 * len(m), s_pc, link=True)]
    m += li32(20, MSR_ME) + [mtmsr(20), ISYNC]
    m += li32(22, 0x0FF0CAFE)                            # ON/OFF boundary marker in REGDUMP only
    m += [b_rel(main + 4 * len(m), s_pc, link=True)]
    m += [lwz(16 + i // 4, 0x10 + i, 3) for i in range(0, 16, 4)]
    m += [lwz(20, 0x2F0C, 1), mtspr(LR, 20), BLR]
    prog += m
    return " ".join("%08X" % w for w in prog), s_pc, n


def run(hexprog, s_pc, gates, jit, home):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(HOME=str(home), NS_USE_JIT="0", NS_TEST_HEX=hexprog, NS_TEST_DUMP="1",
               NS_JIT_DEBUG_PC="%08x" % s_pc)
    env.update(gates)
    if jit:
        env["NS_TEST_JIT"] = "1"
    p = subprocess.run([str(binary), "--config", str(home / "prefs")], env=env,
                       capture_output=True, text=True, timeout=60)
    return p.stdout + p.stderr, p.returncode


def regdump(out):
    dumps = [l for l in out.splitlines() if l.startswith("REGDUMP:")]
    if not dumps:
        return None
    return dict(t.split("=", 1) for t in dumps[-1].split()[1:] if "=" in t)


def gpr(d, n):
    for k, v in d.items():
        if re.fullmatch(r"(GPR|R|r)%d" % n, k):
            return int(v, 16)
    raise KeyError(n)


# The guest follows the production F20 table lookup at SPRG3+0x3c.
KDP = 0x10200000
WARM_WORD, FAULT_WORD, RETRY_WORD = 0xBEEFBEEF, 0xBAD0BAD0, 0xF120F120
RFI = 0x4C000064
# Outcome enum in vec_unavailable_nk.h, as printed by the production gate.
UNSUPPORTED_MSR, NO_TABLE, NO_HANDLER, UNKNOWN_HANDLER = 1, 2, 3, 4
# MSR[IP]: the exception prefix bit. With IP=1 hardware vectors to 0xFFF00F20
# (firmware), not to the NK's low stub, so the genuine gate refuses the route.
MSR_IP = 0x40


def build_delivery(arm):
    prog = [0, lvx(1, 0, 3), stvx(1, 4, 3), BLR]
    copy_pc = CODE + 4
    handler_pc = CODE + 4 * len(prog)
    # Shared-entry signature already admitted by vec_unavailable_nk.h. The
    # continuation records the state the production dispatcher gave the guest.
    entry = [mtspr(LR, 1), mfspr(1, SPRG0), stw(8, -0x280, 1),
             stw(13, -0x284, 1), mfspr(8, LR), 0x7DA00026, 0x2C080F20]
    if arm == "unknown-prefix":
        entry[0] = 0x60000000  # nop changes the identity while leaving the slot readable
    prog += entry
    prog += [addi(24, 24, 1), mfspr(20, SRR0), mfspr(21, SRR1),
             lwz(22, 0x10, 3), addi(23, 8, 0)]
    # A prematurely executed stvx clobbers the destination sentinel. Updating
    # the source here also makes any load from before the handler stale.
    prog += li32(26, RETRY_WORD) + [stw(26, 0, 3)]
    prog += [oris(26, 21, MSR_VEC >> 16), mtspr(SRR1, 26), mfspr(26, SPRG2), mtspr(LR, 26),
             lwz(8, -0x280, 1), lwz(13, -0x284, 1), mfspr(1, SPRG1), RFI]
    main_pc = CODE + 4 * len(prog)
    prog[0] = b_rel(CODE, main_pc)
    m = [mfspr(26, LR), stw(26, 0x2F0C, 1), addi(3, 1, 0x1000), li(4, 0x10)]
    m += li32(26, KDP) + li32(27, handler_pc) + [mtspr(SPRG0, 26), stw(27, 0x39C, 26)]
    table = {"missing-table": 0, "missing-backing": 0x20000000}.get(arm, KDP + 0x360)
    m += li32(26, table) + [mtspr(SPRG3, 26)]
    for offset, word in enumerate((WARM_WORD, *struct.unpack(">III", SRC[4:]))):
        m += li32(26, word) + [stw(26, 4 * offset, 3)]
    m += li32(26, MSR_ME | MSR_VEC) + [mtmsr(26), ISYNC]
    for _ in range(3):
        m += [b_rel(main_pc + 4 * len(m), copy_pc, link=True)]
    # Read back the warm copy before changing the source and resetting the
    # destination. A first compilation with VEC already off is insufficient.
    m += [lwz(27, 0x10, 3)]
    m += li32(26, FAULT_WORD) + [stw(26, 0, 3)]
    m += [li(reg, 0) for reg in (0, 20, 21, 22, 23, 24)]
    m += [stw(0, i, 3) for i in range(0x10, 0x20, 4)]
    if arm == "ip1":
        # #2210: the retired research lane synthesized a raw 0xFFF00F20 entry here
        # (run-vector-unavailable.py lvx/stvx-ip1*). The genuine gate's contract is
        # UnsupportedMsr: count the refusal, enter no handler, execute permissively.
        m += li32(26, MSR_ME | MSR_IP) + [mtmsr(26), ISYNC]
    elif arm != "unit-enabled":
        m += [li(26, MSR_ME), mtmsr(26), ISYNC]
    m += [b_rel(main_pc + 4 * len(m), copy_pc, link=True), mfmsr(25)]
    m += [lwz(16 + i // 4, 0x10 + i, 3) for i in range(0, 16, 4)]
    m += [lwz(26, 0x2F0C, 1), mtspr(LR, 26), BLR]
    return " ".join(f"{word:08x}" for word in prog + m), copy_pc, handler_pc


def check_delivery(jit, home):
    failures = []
    for arm in ("delivered", "unit-enabled", "opt-out", "missing-table",
                "missing-backing", "unknown-prefix", "ip1"):
        hexprog, copy_pc, handler_pc = build_delivery(arm)
        gate = {"NS_VEC_GATE": "0" if arm == "opt-out" else "1"}
        out, rc = run(hexprog, copy_pc, gate, jit, home)
        log = home / f"run-delivery-{int(jit)}-{arm}.log"
        log.write_text(out)
        delivered = arm == "delivered"
        expected_refusals = {
            "missing-table": [(NO_TABLE, copy_pc), (NO_TABLE, copy_pc + 4)],
            "missing-backing": [(NO_HANDLER, copy_pc), (NO_HANDLER, copy_pc + 4)],
            "unknown-prefix": [(UNKNOWN_HANDLER, copy_pc)],
            "ip1": [(UNSUPPORTED_MSR, copy_pc), (UNSUPPORTED_MSR, copy_pc + 4)],
        }.get(arm, [])
        refusals = [(int(code), int(pc, 16)) for code, pc in re.findall(
            r"\[VEC-GATE\] UNRESOLVED #\d+ outcome=(\d+) pc=([0-9a-f]+)", out)]
        deliveries = re.findall(
            r"\[VEC-GATE\] F20 #\d+ kind=(\w+) pc=([0-9a-f]+).* handler=([0-9a-f]+)", out)
        expected_delivery = [("shared", f"{copy_pc:08x}", f"{handler_pc:08x}")] if delivered else []
        d = regdump(out)
        ok = rc == 0 and d is not None and deliveries == expected_delivery
        ok &= refusals == expected_refusals
        ok &= ("[VEC-GATE] DISARMED:" in out) == (arm == "unknown-prefix")
        if arm == "opt-out":
            ok &= "[VEC-GATE] off:" in out and "[VEC-GATE] summary" not in out
        if arm == "ip1":
            # Both refusals are counted as refused_msr, never as a delivery.
            summary = re.search(r"\[VEC-GATE\] summary delivered_shared=(\d+) delivered_probe=(\d+) "
                                r".* refused_msr=(\d+) ", out)
            ok &= summary is not None and summary.groups() == ("0", "0", "2")
        if d is not None:
            # r16-r19: copy result. r20-r24: handler SRR0, SRR1, destination
            # before retry, entry tag, and count. r25: MSR after the call.
            # r27: destination before the OFF switch.
            expected = (
                RETRY_WORD if delivered else FAULT_WORD, *struct.unpack(">III", SRC[4:]),
                copy_pc if delivered else 0, MSR_ME if delivered else 0, 0,
                0xF20 if delivered else 0, int(delivered),
                MSR_ME | (MSR_VEC if delivered or arm == "unit-enabled" else 0)
                | (MSR_IP if arm == "ip1" else 0),
                WARM_WORD,
            )
            actual = tuple(gpr(d, r) for r in (*range(16, 26), 27))
            ok &= actual == expected
            if not ok:
                print(f"  expected={[hex(word) for word in expected]} actual={[hex(word) for word in actual]}")
        if jit and delivered:
            # The same native load/store block must take the OFF edge and
            # resume after rfi. Recompiling could hide a stale warm block.
            ok &= out.count(f"JIT-DBG {copy_pc:08x}: source +0 op=") == 1
            debug = f"JIT-DBG {copy_pc:08x}:"
            before_f20, _, after_f20 = out.partition("[VEC-GATE] F20 #1")
            ok &= f"{debug} compiled n=3 complete=1" in before_f20
            ok &= f"{debug} cache HIT complete=1" in after_f20
            ok &= f"{debug} compile_one FALLBACK->inline-interp" not in out
            sites = re.search(r"\[VEC-GATE\] summary .*jit_msr_tests=(\d+)", out)
            ok &= sites is not None and int(sites.group(1)) > 0
        label = f"F20 {'JIT' if jit else 'interpreter'} {arm}"
        print(f"{label}: {'PASS' if ok else 'FAIL'} (rc={rc}, F20={deliveries}, refusals={refusals})")
        if not ok:
            failures.append(f"{label}: {log}")
    return failures


def main():
    home = Path(tempfile.mkdtemp(prefix="ns-gate-jit-reuse-"))
    (home / "prefs").write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\n"
                                "ramsize 16777216\n")
    failures = []
    # Only A64 builds have the native NS_TEST_JIT driver for these guards. Decide from
    # the emulator binary, not platform.machine(): a Rosetta or Intel-Homebrew python3
    # on Apple Silicon reports x86_64 while SheepShaver is arm64, and would otherwise
    # skip the JIT lane on the very host that can run it. A skipped lane makes the
    # whole run UNMEASURED (exit 2), never PASS, so plain make test-jit cannot go
    # green without the native F20 and FP/vector reuse checks.
    file_desc = subprocess.run(["file", "-b", str(binary)], capture_output=True,
                               text=True, timeout=60).stdout
    native = "arm64" in file_desc or "aarch64" in file_desc.lower()
    jit_modes = (False, True) if native else (False,)
    if not native:
        print(f"UNMEASURED: native F20/FP checks need an AArch64 binary ({file_desc.strip()})")
    gate_env = {"fp": "NS_FP_GATE", "vec": "NS_VEC_GATE"}
    tag = {"fp": r"\[FP-GATE\]", "vec": r"\[VEC-GATE\]"}
    for unit in ("fp", "vec"):
        hexprog, s_pc, n = build(unit)
        other = "vec" if unit == "fp" else "fp"
        for jit in jit_modes:
            lane = "JIT   " if jit else "interp"
            for arm, gates in (("armed", [gate_env[unit]]), ("other-only", [gate_env[other]]),
                               ("unarmed", [])):
                out, rc = run(hexprog, s_pc, dict.fromkeys(gates, "1"), jit, home)
                (home / f"run-{unit}-{int(jit)}-{arm}.log").write_text(out)
                d = regdump(out)
                if d is None:
                    failures.append(f"{unit} {lane} {arm}: no REGDUMP")
                    continue
                dst = b"".join(struct.pack(">I", gpr(d, 16 + i)) for i in range(4))[:n]
                unres = re.findall(tag[unit] + r" UNRESOLVED #\d+ outcome=\d+ pc=([0-9a-f]{8})", out)
                compiles = len(re.findall(r"JIT-DBG %08x: source \+0 op=" % s_pc, out))
                fallback = len(re.findall(r"JIT-DBG %08x: compile_one FALLBACK->inline-interp at \+0 "
                                          % s_pc, out))
                msr_tests = re.search(tag[unit] + r" summary .*jit_msr_tests=(\d+)", out)
                msr_tests = int(msr_tests.group(1)) if msr_tests else None
                line = (f"{unit:3} {lane} {arm:10} rc={rc} bytes_ok={dst == SRC[:n]} unresolved={unres} "
                        f"S_compiles={compiles} S_word0_fallback={fallback} jit_msr_tests={msr_tests}")
                print(line)
                # rc: the exit summary runs after REGDUMP; a crash there (a guest read after
                # RAM is unmapped) is invisible to every byte check above.
                ok = dst == SRC[:n] and rc == 0
                if arm == "armed":
                    ok &= unres == ["%08x" % s_pc, "%08x" % (s_pc + 4)]
                    if jit:
                        ok &= compiles == 1 and fallback == 0 and (msr_tests or 0) >= 1
                else:
                    ok &= not unres
                if not ok:
                    failures.append(line)
    for jit in jit_modes:
        failures.extend(check_delivery(jit, home))
    print(f"logs: {home}")
    if failures:
        print("FAIL:")
        print("\n".join("  " + f for f in failures))
        return 1
    if not native:
        print("UNMEASURED: interpreter lanes passed; A64 JIT lanes did not run")
        return 2
    print("PASS: gated FP/vector checks and genuine F20 handler/RFI/retry "
          "(interpreter and A64 JIT)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
