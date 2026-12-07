#!/usr/bin/env python3
"""#1286/#1937 regression: the NanoKernel's lazy VR switch must not corrupt BlockMove.

What runs (NS_TEST_HEX, no boot, no installed guest):
  * ROM 9.0.1 BlockMove's misaligned AltiVec copy, verbatim words 0x500f4f88..0x500f507c,
    split after `lvsl` exactly where the #1937 exit dumps show the NK save was taken.
  * At the split, the NK's own lazy VR save, verbatim ROM 0x50323c90..0x50323e48, called
    with SRR1[VEC]=1 and followed by the NK-style resume `rfi` with the SRR1 image the
    save routine returns (VEC cleared by its own `rlwinm r11,r11,0,7,5`).
  * The NK's own F20 entry and restore, verbatim ROM 0x50314180..0x5031425c and
    0x50323a60..0x50323e48, installed in a synthetic KDP: SPRG0=K, SPRG3=K+0x360,
    [K+0x39c]=entry, [K-0x14]=ctx, [ctx+0xd8]=save area, [K-4]=K.

Deviations from verbatim, all outside the path a passing run takes: the entry's
`bl 0x50323a60` is relocated to the island copy of that routine, and the two
no-save-area exits (`bl 0x50313d40`, `b 0x50312ab4`) are replaced by illegal words
so taking them fails loudly instead of branching into unrelated harness bytes.

Arms and verdicts (per engine: interpreter, then NS_TEST_JIT=1):
  gate off (control): every copied 16-byte unit must equal the #1937 lane function
      {vA[0] x14, vB[1], vA[12]}. Otherwise the control did not reproduce the bug and
      the run is VOID, not a pass.
  gate on (NS_VEC_GATE=1): every unit must equal the source, the log must carry an
      in-band `[VEC-GATE] F20 #1 kind=shared` line, and the NK entry's own counter
      [K+0xed4] must read 1, which only the handler's post-restore tail writes.

Needs the decoded ROM image (sha256 0bc7a4a4...59d8). Without it this prints
UNMEASURED and exits 2; that is not a pass.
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


# Encoders (big-endian PPC words).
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
def cmpwi(cr, r, i): return 0x2C000000 | (cr << 23) | (r << 16) | (i & 0xFFFF)
def bdnz(d): return 0x42000000 | (d & 0xFFFC)
def lvx(v, a, b): return 0x7C0000CE | (v << 21) | (a << 16) | (b << 11)
def mtvscr(vb): return 0x10000644 | (vb << 11)
def b_rel(frm, to, link=False): return 0x48000000 | ((to - frm) & 0x03FFFFFC) | (1 if link else 0)
ISYNC, RFI, ILLEGAL = 0x4C00012C, 0x4C000064, 0x00000000
SPRG0, SPRG3, SRR0, SRR1, VRSAVE, CTR, LR = 272, 275, 26, 27, 256, 9, 8


def li32(r, v): return [lis(r, (v >> 16) & 0xFFFF), ori(r, v & 0xFFFF)]


CODE = 0x10004000                    # harness: test_base + code_offset
K, CTX, SAVE_AREA = 0x10200000, 0x10210000, 0x10220000
L = 0x90                             # copy length used by the #1937 repro
src = [(0x11 + 0x1D * i) & 0xFF for i in range(0x200)]


def build(sh):
    prog = [0]                       # word 0: b main (patched below)
    i1 = CODE + 4 * len(prog)
    island1 = words(0x50314180, 0x50314260)          # F20 path + shared F00/F20 entry
    prog += island1
    i2 = CODE + 4 * len(prog)
    prog += words(0x50323a60, 0x50323e4c)            # VR restore ... VR save ... blr
    entry = i1 + (0x50314240 - 0x50314180)
    save = i2 + (0x50323c90 - 0x50323a60)
    restore = i2
    k_bl = (0x503141bc - 0x50314180) // 4
    assert island1[k_bl] >> 26 == 18 and island1[k_bl] & 1
    prog[1 + k_bl] = b_rel(i1 + 4 * k_bl, restore, link=True)
    for rom_a in (0x50314230, 0x50314238):            # no-save-area exits: fail loudly
        prog[1 + (rom_a - 0x50314180) // 4] = ILLEGAL
    main = CODE + 4 * len(prog)
    prog[0] = b_rel(CODE, main)
    m = []
    m += [mfspr(20, LR), stw(20, 0x2F0C, 1)]          # harness return address
    m += li32(20, 0x02003000) + [mtmsr(20), ISYNC]    # VEC|FP|ME, IP=IR=DR=EE=0
    # VSCR = 0x518c, the value found in the #1937 save record.
    m += [li(23, 0), stw(23, 0x600, 1), stw(23, 0x604, 1), stw(23, 0x608, 1)]
    m += li32(23, 0x518C) + [stw(23, 0x60C, 1), li(23, 0x600), lvx(9, 1, 23), mtvscr(9)]
    # Source pattern at r1+0x1000.
    m += [addi(20, 1, 0x1000), li(21, 0x200), mtspr(CTR, 21), li(22, 0x11),
          stb(22, 0, 20), addi(20, 20, 1), addi(22, 22, 0x1D), bdnz(-12)]
    # Synthetic KDP and context the NK entry reads.
    m += li32(20, K) + li32(21, CTX) + li32(22, SAVE_AREA) + li32(23, entry)
    m += [stw(20, -4, 20), stw(21, -0x14, 20), stw(22, 0xD8, 21), stw(23, 0x39C, 20)]
    m += [mtspr(SPRG0, 20), addi(21, 20, 0x360), mtspr(SPRG3, 21)]
    m += li32(20, 0xFF000000) + [mtspr(VRSAVE, 20)]  # BlockMove marks v0-v7 live
    # BlockMove, first half (ends right after lvsl).
    m += [addi(3, 1, 0x1000 + sh), addi(4, 1, 0x2000), li(5, L), cmpwi(7, 4, 0)]
    m += words(0x500F4F88, 0x500F4FA8)
    # NK lazy switch-out: park the task's registers, run the NK VR save with
    # r6=ctx and r11=an SRR1 image carrying VEC, then resume through rfi.
    m += [stw(0, 0x2F00, 1), stmw(2, 0x3000, 1), mfcr(20), stw(20, 0x2F04, 1),
          mfspr(20, CTR), stw(20, 0x2F08, 1)]
    m += li32(6, CTX) + [mfmsr(11)]
    here_pc = main + 4 * len(m)
    m += [b_rel(here_pc, save, link=True)]
    resume_fixup = len(m)
    m += [0, 0, mtspr(SRR0, 20), mtspr(SRR1, 11)]
    m += [lwz(20, 0x2F04, 1), mtcr(20), lwz(20, 0x2F08, 1), mtspr(CTR, 20),
          lwz(0, 0x2F00, 1), lmw(2, 0x3000, 1), RFI]
    resume = main + 4 * len(m)
    m[resume_fixup:resume_fixup + 2] = li32(20, resume)
    # BlockMove, second half: its next vector word is where F20 must be taken.
    m += words(0x500F4FA8, 0x500F507C)
    for k in range(L // 16):
        m += [li(23, 0x2000 + 16 * k), lvx(10 + k, 1, 23)]
    m += li32(20, K) + [lwz(25, 0xED4, 20), mfmsr(26)]
    m += [lwz(20, 0x2F0C, 1), mtspr(LR, 20)]
    prog += m
    assert len(prog) <= 1023, len(prog)
    return " ".join("%08X" % w for w in prog)


def run(sh, gate, jit, home):
    env = {k: v for k, v in os.environ.items() if not k.startswith("NS_")}
    env.update(HOME=str(home), NS_USE_JIT="0", NS_TEST_HEX=build(sh), NS_TEST_DUMP="1")
    if gate:
        env["NS_VEC_GATE"] = "1"
    if jit:
        env["NS_TEST_JIT"] = "1"
    p = subprocess.run([str(binary), "--config", str(home / "prefs")], env=env,
                       capture_output=True, text=True, timeout=60)
    out = p.stdout + p.stderr
    dumps = [l for l in out.splitlines() if l.startswith("REGDUMP:")]
    if not dumps:
        return None, out
    d = dict(t.split("=", 1) for t in dumps[-1].split()[1:] if "=" in t)
    return d, out


def main():
    home = Path(tempfile.mkdtemp(prefix="ns-vec-gate-"))
    (home / "prefs").write_text("nogui true\nnosound true\nnocdrom true\nnoclipconversion true\n"
                                "ramsize 16777216\n")
    failures, void = [], []
    for jit in (0, 1):
        lane = "JIT   " if jit else "interp"
        for gate in (0, 1):
            for sh in (1, 4, 8, 12, 13):
                d, out = run(sh, gate, jit, home)
                if d is None:
                    failures.append(f"{lane} gate={gate} sh={sh}: no REGDUMP")
                    (home / f"fail-{jit}-{gate}-{sh}.log").write_text(out)
                    continue
                ok = dmg = other = 0
                for k in range(L // 16):
                    u = bytes.fromhex(d["VR%d" % (10 + k)])
                    s0, a0 = sh + 16 * k, 16 * k
                    if u == bytes(src[s0:s0 + 16]):
                        ok += 1
                    elif u == bytes([src[a0]] * 14 + [src[a0 + 17], src[a0 + 12]]):
                        dmg += 1
                    else:
                        other += 1
                gpr = {k: v for k, v in d.items() if re.fullmatch(r"(GPR|R|r)\d+", k)}
                counter = next((int(v, 16) for k, v in gpr.items()
                                if re.sub(r"\D", "", k) == "25"), None)
                f20 = len(re.findall(r"\[VEC-GATE\] F20 #\d+ kind=shared", out))
                armed = "[VEC-GATE] armed" in out
                units = L // 16
                line = (f"{lane} gate={gate} sh={sh:2d} units={units} correct={ok} "
                        f"lane-function={dmg} other={other} nk_counter={counter} f20_lines={f20}")
                print(line)
                (home / f"run-{jit}-{gate}-{sh}.log").write_text(out)
                if gate == 0:
                    if dmg != units or armed or f20:
                        void.append(line)
                else:
                    if not (ok == units and armed and f20 >= 1 and counter == 1):
                        failures.append(line)
    print(f"logs: {home}")
    if void:
        print("VOID: the gate-off control did not reproduce the #1937 lane function:")
        print("\n".join("  " + v for v in void))
        return 3
    if failures:
        print("FAIL:")
        print("\n".join("  " + f for f in failures))
        return 1
    print("PASS: gate off reproduces the splat through the verbatim NK save (control); "
          "gate on delivers F20 to the NK entry, which restores v0 (10/10 arms x 9 units)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
