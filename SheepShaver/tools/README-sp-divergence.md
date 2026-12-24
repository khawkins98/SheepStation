# SP-divergence tooling ([#269](https://github.com/khawkins98/NewSheep/issues/269)) — 68k stack-pointer first-divergence diff

The round-2 advisory panel's core method fix: **"no theory until you name the
first divergent tuple (68k PC, A7, bytes written)."** This is the reusable tool
that operationalizes the `(68k PC, A7)` half — a HEAVY 68k-A7 trajectory tracer,
a QEMU-9.0.1-oracle 68k-A7 capture in the same format, and a diff harness that
aligns the two boots on the 68k instruction stream and prints the **first wrong
stack event**.

It is the SP-annotated sibling of the existing `r24-pathdiff.py` / `ss-oracle-traj.py`
trajectory tools (see `README-pathdiff.md`, `README-trajdiff.md`).

---

## The A7 register — DISASM-CONFIRMED (do not trust the "gpr[23]" comments)

The DR / 68LC040 emulator holds the 68k **A7 (stack pointer) in PPC `gpr(1)`**,
NOT `gpr(23)`. The many `A0-A7 = gpr[16..23]` comments in the codebase are a myth
for A7 specifically. Confirmed by disassembling the live arena (`NS_M18_PAGED_READ`):

| Arena PC | Instruction | Meaning |
|---|---|---|
| `0x6806e9b4` | `lwz r1,0(r24)` | reset continuation loads the 68k reset **SSP** (low-mem `[0]`) into **r1** |
| `0x6806e9b8` | `lwz r24,4(r24)` | …and the reset PC into r24 |
| `0x6806e968` | `li r23,0` | **r23 is cleared to 0** — this is why prior probes saw "gpr[23] reads 0" |
| `0x6806d7cc` | `sthu r4,-8(r1)` | 68k exception-frame push (predecrement **r1**) |
| `0x6806d7d0` | `stw r24,2(r1)` | store the 68k return PC on the 68k stack (**r1**) |
| `0x6806d7b0` / `0x6806d7b4` | `stw r1,0x48(r31)` / `lwz r1,0x4c(r31)` | MixedMode **SP-swap** (r31 = EmulatorData) |

`A0-A6 = gpr[16..22]` do follow the `r16..` convention; **A7 is the exception**.
A live HEAVY trace confirms it empirically: `gpr(1)` yields 2,988 distinct,
plausible RAM stack pointers (`0x00100000`, `0x17ffexxx`, …) over a boot — a
genuinely moving SP, not the near-constant/zero a wrong register would give.

Because both emulators run the **same** 9.0.1 ROM 68LC040 emulator, A7 lives in
the same PPC register on QEMU too — the capture is symmetric.

---

## 1. HEAVY side — `NS_DR_A7_TRACE`

Gated diagnostic in `src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp` (`a7trace_record`),
default-OFF, HEAVY-only, byte-identical when unset (`make test-jit` = 100).

```
NS_DR_A7_TRACE=/tmp/heavy_a7.txt     # per-transition file (non-wrapping)
NS_DR_A7_TRACE=1                     # stream to stderr
NS_DR_A7_TRACE_SPONLY=1              # only emit when A7 CHANGED (stack-affecting
                                     #   ops: link/unlk/pea/jsr/bsr/rts/movem) —
                                     #   keeps volume sane per the panel
```

One record per genuine 68k-instruction transition (deduped on the 68k PC), taken
only while the running PPC block is inside the DR emulator arena
`[0x68060000,0x68070000)` (so r24/r1 are a live 68k PC/SP, never a stale-register
A-trap excursion). Flushed at atexit and on the SIGSEGV crash path.

Format: `# ns-dr-a7-trace v1 …` header, then `<seq> <68k_pc> <a7>` per line.

Use the committed HEAVY control and add only this observer:

```
ns_a7_trace="$(mktemp "${TMPDIR:-/tmp}/newsheep-a7.XXXXXX")"
SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline --label a7 --timeout 45 \
  --setenv "NS_DR_A7_TRACE=$ns_a7_trace"
```

The wrapper owns timeout cleanup. For an early stop, verify and signal the exact lease PID; never
kill by name.

## 2. QEMU oracle side — `NS_R24_A7=1`

Extends `tools/qemu-r24-plugin.c` (the existing r24 trajectory plugin). Build:

```
cc -O2 -fPIC -shared -Wl,-undefined,dynamic_lookup -I/opt/homebrew/include \
   $(pkg-config --cflags glib-2.0) SheepShaver/tools/qemu_oracle/qemu-r24-plugin.c \
   $(pkg-config --libs glib-2.0) -o /tmp/qemu-r24-plugin.so
```

Boot the 9.0.1-ROM oracle via the rig, streaming the SP-annotated trajectory:

```
QEMU_EXTRA_ARGS="-plugin /tmp/qemu-r24-plugin.so -d plugin" \
  NS_R24_A7=1 NS_R24_STREAM=/tmp/qemu_a7.txt \
  SheepShaver/tools/qemu_oracle/qemu-rig.sh --timeout 120
```

`NS_R24_A7=1` adds the A7(=r1) column: `<index> <block_pc> <r24> <a7> <rep>`.
The default block-gate `[0x68060000,0x68070000]` keeps it "mostly signal".
The rig's OpenBIOS CD boot is flaky (~2/3 stall before the 68k ROM starts); if
the stream has ~0 genuine-68k records, RETRY the rig. Kill QEMU by PID.

## 3. The diff harness — `ss-sp-divergence.py`

```
tools/ss-sp-divergence.py /tmp/heavy_a7.txt /tmp/qemu_a7.txt [options]
  --anchor 0xPC     shared 68k PC to align both streams on (default 0x5000002a reset)
  --window N        max excursion length tolerated before declaring a fork (default 64)
  --context K       records of context printed on each side (default 8)
  --ignore-a7       PC-fork detection only (skip A7 comparison)
```

- **Address normalization**: ROM-band 68k PCs are rebased to the canonical
  `0x50000000` base (QEMU mac99 `0xffc0xxxx` → `0x50xxxxxx`, i.e. `−0xafc00000`);
  RAM PCs (`0x00xxxxxx`/`0x10xxxxxx`, identical on both sides) are left untouched.
- **Interrupt asynchrony**: HEAVY injects synthetic EXT interrupts the oracle
  lacks. On a PC mismatch the aligner scans a bounded window on either side for a
  re-sync (an excursion that returns to the common PC) and labels the skip an
  excursion; only a mismatch that does NOT re-sync is a true fork.
- **Reports the FIRST DIVERGENCE**: either an **A7 mismatch at a common 68k PC**
  (the first wrong stack event) or a **68k-PC fork**, with a context window on
  each side. Exit code 2 on divergence, 0 if the overlap agrees.

Self-tests (synthetic) cover the rebase, the A7-mismatch report, the injected-EXT
excursion tolerance, and the no-A7 (PC-only) fallback.

### Caveats / precision

- A7 is sampled at the **first** block-entry for each new 68k PC (the dispatch-loop
  head), i.e. the stack pointer **before** that instruction executes — a
  well-defined point on both sides. Block decomposition can still differ slightly
  between HEAVY (JIT block-entry) and QEMU (per-translated-block); treat an
  **isolated, self-healing** A7 mismatch with suspicion and prefer the **PC-fork**
  signal, which is the most robust. `--ignore-a7` gives the pure PC diff.
- Behavioral/PC oracle only — QEMU device-MMIO addresses do NOT transfer; the 68k
  PC and A7 do (they are guest registers running the same ROM emulator).
