#!/usr/bin/env python3
"""#2053 regression: the NanoKernel's lazy FPR switch must not corrupt BlockMove.

The FP twin of run-vec-gate-lazy-switch.py (#2051). No boot, no installed guest.

What runs (NS_TEST_HEX):
  * ROM 9.0.1 BlockMove's forward FP copy loop, verbatim words 0x500f4e68..0x500f4e80
    (lfd f0; lfd f1; addi; stfd f0; stfd f1; addi; bdnz). The first iteration is split
    after its two `lfd`s; that iteration runs the same verbatim words without its
    `bdnz`, and CTR is preloaded one lower so the remaining iterations run the
    unmodified loop.
  * At the split, the NK's own lazy FP save, verbatim ROM 0x50323988..0x50323a5c, called
    with r6=ctx and r11 = an SRR1 image carrying FP, then an NK-style resume `rfi` with
    the r11 the save returns (FP cleared by its own `rlwinm r11,r11,0,19,17`). The save
    ends with `mffs f0`, so f0 holds the FPSCR image; FPSCR is seeded to 1 (RN=01) so
    that image cannot equal the copied bytes.
  * The NK's FPUnavailInt and FPR restore, verbatim ROM 0x50313da0..0x50313ec8 with no
    edits, installed in a synthetic KDP: SPRG0=K, SPRG3=K+0x360, [K+0x380]=handler,
    [K-0x14]=ctx, [K-4]=K.

Verdicts per engine (interpreter, then NS_TEST_JIT=1), copy sizes 0x20/0x40/0x80:
  gate off (control): the first destination doubleword must equal the NK save record's
      FPSCR slot [ctx+0xe0] and every other byte must be correct. Otherwise VOID.
  gate on (NS_FP_GATE=1): every byte correct, an in-band `[FP-GATE] F800 #1 kind=fp`
      line, and FPUnavailInt's own counter [K+0xe88] = 1.

Needs the decoded ROM image (sha256 0bc7a4a4...59d8); without it: UNMEASURED, exit 2.
"""
import hashlib
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROM_SHA = "0bc7a4a443a4780c4e9f13561301d881770e036684a8bb55dfdc1cd7546d59d8"
here = Path(__file__).resolve().parent
binary = Path(os.environ.get("SS_BIN", here.parent / "src/Unix/SheepShaver"))
sys.path.insert(0, str(here.parent / "tools"))
from sheeplib.dumps import dumps_root  # noqa: E402  (rom901_inventory.bin lives there, #3646)
rom_path = Path(os.environ.get("NS_VEC_GATE_ROM") or dumps_root() / "rom901_inventory.bin")
if not binary.is_file():
    print(f"UNMEASURED: no emulator binary at {binary} (run make build-ss)")
    sys.exit(2)
if not rom_path.is_file() or hashlib.sha256(rom_path.read_bytes()).hexdigest() != ROM_SHA:
    print(f"UNMEASURED: decoded ROM 9.0.1 image with sha256 {ROM_SHA} not found at {rom_path} "
          "(set NS_VEC_GATE_ROM)")
    sys.exit(2)
rom = rom_path.read_bytes()


def W(a):
    o = a - 0x50000000
    return struct.unpack(">I", rom[o:o + 4])[0]


def words(lo, hi):
    return [W(a) for a in range(lo, hi, 4)]


def addi(r, a, i): return 0x38000000 | (r << 21) | (a << 16) | (i & 0xFFFF)
def li(r, i): return addi(r, 0, i)
def lis(r, i): return 0x3C000000 | (r << 21) | (i & 0xFFFF)
def ori(r, i): return 0x60000000 | (r << 21) | (r << 16) | (i & 0xFFFF)
def stw(r, d, a): return 0x90000000 | (r << 21) | (a << 16) | (d & 0xFFFF)
def lwz(r, d, a): return 0x80000000 | (r << 21) | (a << 16) | (d & 0xFFFF)
def stb(r, d, a): return 0x98000000 | (r << 21) | (a << 16) | (d & 0xFFFF)
def stmw(r, d, a): return 0xBC000000 | (r << 21) | (a << 16) | (d & 0xFFFF)
def lmw(r, d, a): return 0xB8000000 | (r << 21) | (a << 16) | (d & 0xFFFF)
def mtspr(spr, r): return 0x7C0003A6 | (r << 21) | ((spr & 0x1F) << 16) | ((spr >> 5) << 11)
def mfspr(r, spr): return 0x7C0002A6 | (r << 21) | ((spr & 0x1F) << 16) | ((spr >> 5) << 11)
def mtmsr(r): return 0x7C000124 | (r << 21)
def mfmsr(r): return 0x7C0000A6 | (r << 21)
def mfcr(r): return 0x7C000026 | (r << 21)
def mtcr(r): return 0x7C0FF120 | (r << 21)
def bdnz(d): return 0x42000000 | (d & 0xFFFC)
def mtfsfi(crf, imm): return 0xFC00010C | (crf << 23) | (imm << 12)
def b_rel(frm, to, link=False): return 0x48000000 | ((to - frm) & 0x03FFFFFC) | (1 if link else 0)
ISYNC, RFI = 0x4C00012C, 0x4C000064
SPRG0, SPRG3, SRR0, SRR1, CTR, LR = 272, 275, 26, 27, 9, 8


def li32(r, v): return [lis(r, (v >> 16) & 0xFFFF), ori(r, v & 0xFFFF)]


CODE = 0x10004000
K, CTX = 0x10200000, 0x10210000
src = [(0x11 + 0x1D * i) & 0xFF for i in range(0x200)]


def build(L):
    prog = [0]
    handler = CODE + 4 * len(prog)
    prog += words(0x50313DA0, 0x50313ECC)              # FPUnavailInt ... restore ... blr
    save = CODE + 4 * len(prog)
    prog += words(0x50323988, 0x50323A60)              # NK lazy FP save ... blr
    main = CODE + 4 * len(prog)
    prog[0] = b_rel(CODE, main)
    m = [mfspr(20, LR), stw(20, 0x2F0C, 1)]
    m += li32(20, 0x00003000) + [mtmsr(20), ISYNC]     # FP|ME, IP=IR=DR=EE=0
    m += [mtfsfi(7, 1)]                                # FPSCR[RN]=01 -> mffs image != data
    m += [addi(20, 1, 0x1000), li(21, 0x200), mtspr(CTR, 21), li(22, 0x11),
          stb(22, 0, 20), addi(20, 20, 1), addi(22, 22, 0x1D), bdnz(-12)]
    m += li32(20, K) + li32(21, CTX) + li32(23, handler)
    m += [stw(20, -4, 20), stw(21, -0x14, 20), stw(23, 0x380, 20)]
    m += [mtspr(SPRG0, 20), addi(21, 20, 0x360), mtspr(SPRG3, 21)]
    m += [addi(3, 1, 0x1000), addi(4, 1, 0x2000), li(9, L // 16 - 1), mtspr(CTR, 9)]
    m += words(0x500F4E68, 0x500F4E74)                 # lfd f0; lfd f1; addi r3
    m += [stw(0, 0x2F00, 1), stmw(2, 0x3000, 1), mfcr(20), stw(20, 0x2F04, 1),
          mfspr(20, CTR), stw(20, 0x2F08, 1)]
    m += li32(6, CTX) + [mfmsr(11)]
    m += [b_rel(main + 4 * len(m), save, link=True)]
    fix = len(m)
    m += [0, 0, mtspr(SRR0, 20), mtspr(SRR1, 11)]
    m += [lwz(20, 0x2F04, 1), mtcr(20), lwz(20, 0x2F08, 1), mtspr(CTR, 20),
          lwz(0, 0x2F00, 1), lmw(2, 0x3000, 1), RFI]
    m[fix:fix + 2] = li32(20, main + 4 * len(m))
    m += words(0x500F4E74, 0x500F4E80)                 # stfd f0; stfd f1; addi r4
    if L > 16:
        m += words(0x500F4E68, 0x500F4E84)             # the unmodified loop, CTR = L/16-1
    m += [lwz(20, 0x2F0C, 1), mtspr(LR, 20)]
    m += li32(9, K) + [lwz(13, 0xE88, 9)] + li32(9, CTX) + [lwz(14, 0xE0, 9), lwz(15, 0xE4, 9)]
    m += [lmw(16, 0x2000, 1)]                          # first 0x40 destination bytes
    prog += m
    assert len(prog) <= 1023, len(prog)
    return " ".join("%08X" % w for w in prog)


def run(L, gate, jit, home):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(HOME=str(home), NS_USE_JIT="0", NS_TEST_HEX=build(L), NS_TEST_DUMP="1")
    if gate:
        env["NS_FP_GATE"] = "1"
    if jit:
        env["NS_TEST_JIT"] = "1"
    p = subprocess.run([str(binary), "--config", str(home / "prefs")], env=env,
                       capture_output=True, text=True, timeout=60)
    out = p.stdout + p.stderr
    dumps = [l for l in out.splitlines() if l.startswith("REGDUMP:")]
    if not dumps:
        return None, out
    return dict(t.split("=", 1) for t in dumps[-1].split()[1:] if "=" in t), out


def gpr(d, n):
    for k, v in d.items():
        if re.fullmatch(r"(GPR|R|r)%d" % n, k):
            return int(v, 16)
    raise KeyError(n)


def main():
    home = Path(tempfile.mkdtemp(prefix="ns-fp-gate-"))
    (home / "prefs").write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\n"
                                "ramsize 16777216\n")
    failures, void = [], []
    for jit in (0, 1):
        lane = "JIT   " if jit else "interp"
        for gate in (0, 1):
            for L in (0x20, 0x40, 0x80):
                d, out = run(L, gate, jit, home)
                (home / f"run-{jit}-{gate}-{L:x}.log").write_text(out)
                if d is None:
                    failures.append(f"{lane} gate={gate} L={L:#x}: no REGDUMP")
                    continue
                n = min(L, 0x40)
                dst = b"".join(struct.pack(">I", gpr(d, 16 + i)) for i in range(n // 4))
                good = bytes(src[:n])
                fpscr_img = struct.pack(">II", gpr(d, 14), gpr(d, 15))
                counter = gpr(d, 13)
                bad = [i for i in range(n) if dst[i] != good[i]]
                f800 = len(re.findall(r"\[FP-GATE\] F800 #\d+ kind=fp", out))
                armed = "[FP-GATE] armed" in out
                line = (f"{lane} gate={gate} L={L:#04x} checked={n} wrong_bytes={len(bad)} "
                        f"first_dword={dst[:8].hex()} save_fpscr_slot={fpscr_img.hex()} "
                        f"nk_counter={counter} f800_lines={f800}")
                print(line)
                if gate == 0:
                    if not (dst[:8] == fpscr_img != good[:8] and dst[8:] == good[8:]
                            and not armed and not f800):
                        void.append(line)
                elif not (not bad and armed and f800 >= 1 and counter == 1):
                    failures.append(line)
    print(f"logs: {home}")
    if void:
        print("VOID: the gate-off control did not reproduce the stale-f0 stfd:")
        print("\n".join("  " + v for v in void))
        return 3
    if failures:
        print("FAIL:")
        print("\n".join("  " + f for f in failures))
        return 1
    print("PASS: gate off writes the NK save's FPSCR image through the first stfd (control); "
          "gate on delivers 0x800 to FPUnavailInt, which restores f0 (6/6 arms)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
