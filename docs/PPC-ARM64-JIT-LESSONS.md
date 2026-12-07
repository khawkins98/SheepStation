# Lessons from PPC→ARM64 JIT: What We Actually Learned

This macOS ARM64 fork exposed PPC↔ARM64 gaps that affect any ARM64 JIT.

## The Bug Classes

### 1. Carry-Flag Semantics: PPC's Three-Operand Problem

PPC `subfe` and `adde` compute `~rA + rB + CA` and take carry from the full
33-bit result. ARM64 `ADDS` accepts two operands:

```
ADDS  result, operandA, operandB    ; sets carry from A+B
ADD   result, result, carry_in      ; adds CA but DOESN'T update carry
CSET  ca_out, CS                    ; reads carry from the ADDS — wrong!
```

`ADDS(A, B)` ignores `+CA`. With `subfe rX,rX,rX`, `~rX + rX` is always `0xFFFFFFFF` on ARM64,
so carry is always 0 and `CA` was wrong for all inputs.

**Fix:** compute in 64 bits (`UXTW + ADD X + ADD X`) and use bit 32 as carry-out.
⚠ *(Incomplete, found 2026-09-23 by [#1925](https://github.com/khawkins98/NewSheep/issues/1925) / PR [#1930](https://github.com/khawkins98/NewSheep/issues/1930): when the 64-bit sum is also the value kept in
the host register, bit 32 and above stay in the register. `addme` and `subfme` built this way left a
dirty upper half. Narrow the result to 32 bits after taking the carry. See lesson 5's addendum.)*

**Impact:** the ROM's 68k emulator uses `subfe` in address chains. Bad CA produced
wrong dispatch addresses and an infinite boot-time SCSI scan.

**Lesson**: any PPC instruction that reads AND writes CA in one operation
(subfe, adde, subfme, addme, subfze, addze) needs careful carry-chain
handling. Two-operand `ADDS` is only sufficient when there's no carry-in
term (addc, subfc, addic, subfic).

### 2. Register-Width Mismatch: 64-bit ARM64 vs 32-bit PPC

PPC's Time Base Register is a 64-bit counter split into two 32-bit halves:
TBL (lower, SPR 268) and TBU (upper, SPR 269). ARM64's equivalent
`CNTVCT_EL0` is a single 64-bit register. The JIT read CNTVCT_EL0 and
stored it as a 32-bit GPR — giving TBL and TBU identical values (both
the lower 32 bits).

Mac OS reads the time base using a standard polling pattern:
```
loop: mftb r3, TBU    ; read upper
      mftb r4, TBL    ; read lower
      mftb r5, TBU    ; read upper again
      cmplw r5, r3    ; upper changed?
      bne loop        ; retry if rollover during read
```

With TBU returning the same value as TBL, the consistency check always
passes — but the actual time value is garbage, causing timeouts and
scheduling logic to malfunction.

**Fix**: `LSR X, X, #32` for TBU reads; implicit W-register truncation
for TBL reads.

**Lesson**: any PPC SPR that maps to a differently-sized ARM64 system
register needs explicit width handling. Other candidates: DEC (decrementer),
DABR (data address breakpoint), and any MSR/SRR fields.

### 3. Emulator-in-Emulator: The DR Dispatch Cycle

The Mac ROM contains a PPC-coded 68k instruction emulator (the "DR emulator").
When the PPC JIT compiles this emulator, we get a three-level stack:
ARM64 native → PPC JIT → 68k emulation.

The DR emulator's interrupt gate (`bclr 5,8`) checks CR2.LT at a specific
point in its dispatch cycle. The JIT's block-boundary interrupt checks fire
at a different point — BETWEEN the dispatch head and the handler — setting
CR2.LT too early and causing the handler to be skipped.

This is a **semantic-boundary problem**: JIT block boundaries do not align with the
emulator dispatch cycle. Suppressing DR block-entry spcflags was required; `subfe`
carry was the actual blocker.

**Lesson**: when JIT-compiling an emulator dispatch loop, the JIT's
interrupt-check points must align with the emulated architecture's
interrupt delivery points. This is a known problem in emulator literature
(QEMU, Dolphin, and others all handle it with various strategies).

### 4. Cache Coherence: icbi/isync Deferred Invalidation

PPC's `icbi` (instruction cache block invalidate) and `isync` (instruction
synchronize) form a two-step protocol: `icbi` marks a cache line for
invalidation, `isync` commits the invalidation. When the JIT compiled both
as NOPs, self-modifying code (e.g., Mac OS extension loading) continued
executing stale JIT translations of the old code.

The naive fix — fall through to the interpreter for both — made `isync` a
block terminator. Since `isync` appears after every `mtmsr`/`mtspr` sequence
in OS code, this marked most of the ROM toolbox interpreter-only, causing a
42x slowdown. The shipped approach uses the single-instruction inline
interpreter bridge (`emit_inline_interp_call()` in `ppc-jit.cpp`): both
`icbi` (`case 982` at `:13318`) and `isync` (`case 150` at `:14724`) return
`false` from `compile_one()`, so the block compiler emits an inline call to
`ppc_jit_interp_one()` for that one word, ends the block there, and leaves it
marked complete rather than incomplete (`ppc-jit.cpp:22979-23011`); `execute_icbi()`
records the invalidated range, and `execute_isync()` (`ppc-execute.cpp:14912`)
calls `execute_invalidate_cache_range()` (reverting chain patches and
nullifying pool entries for affected PCs).

**Lesson**: instruction cache coherence on PPC is a two-phase protocol.
JIT compilers must handle both phases — not just the invalidation request
but also the commit fence — and the performance impact of the fence
instruction determines where in the pipeline the invalidation logic lives.

Pinball invalidated about 12 blocks per commit, yet scanned every chain link. Reusing
the target-PC hash preserved stale-chain overlap and cut chain-record visits ~91%.
That mechanism is verified; performance still needs a quiet-host A/B.

A bounded predecessor window avoids a second global scan. With a 512-word block cap,
overlap candidates start within 2,048 bytes before an invalid range; search there,
then fall back to the pool. Revalidate if the cap changes.

Controls must be literal. `NS_JIT_SKIP_XO=0` skips real XO31 `cmp`, so it is not
“skip none” and those measurements were invalid. The launcher uses `__UNSET__` and
checks launch provenance.

Graduate only with exact correctness and a qualified, non-inferior workload result; if
timing cannot qualify, require evidence of lower host work without topology amplification.
A local counter never excuses a qualified regression.

### 5. UXTW Addressing Mode: 32-bit Addresses in 64-bit Registers

PPC is a 32-bit architecture (in this emulator's mode). Guest addresses are
32-bit values stored in 64-bit ARM64 registers. Register-offset load/store
encodings like `LDR Xt, [Xbase, Xoffset, LSL #0]` use option=011 (LSL),
which treats `Xoffset` as a full 64-bit value. If the upper 32 bits of the
guest address register contain garbage, the effective address is wrong.

In practice, ARM64 W-register operations zero the upper 32 bits, so this
is usually safe. But as a defensive measure, using option=010 (UXTW,
zero-extend W to X) explicitly truncates to 32 bits. This costs zero extra
instructions (it's just a different encoding of the same load/store).

**Lesson**: when emulating a 32-bit architecture on a 64-bit host, prefer
explicit zero-extension in memory access encodings. The cost is zero and
it eliminates an entire class of potential bugs.

⚠ **Addendum 2026-09-23 ([#1925](https://github.com/khawkins98/NewSheep/issues/1925), fixed by PR [#1930](https://github.com/khawkins98/NewSheep/issues/1930)): "usually safe" was not safe.** Some producers
used X-form operations for 32-bit semantics, and each left bits above 31 in the host register that
caches a PPC GPR:
- `slw` was a 64-bit `LSLV`. The next 64-bit `LSRV` for `srw` shifted those bits back in:
  `li r5,-1; slw 4; srw 8` gave `0x0fffffff` instead of `0x00ffffff`.
- `addme` and `subfme` were 64-bit sums.
- `sraw` computed CA with a W-form shift, which is wrong for counts of 32 or more. It also wrote rA
  before re-reading rB.

The ROM harness found these ([#1914](https://github.com/khawkins98/NewSheep/issues/1914), three blocks of the OldWorld TNT ROM). PR [#1930](https://github.com/khawkins98/NewSheep/issues/1930) also noted that
the VM-shadow intersection test (`ADD X10,Xea,#width; CMP X10,X11`) relies on a clean upper half.
**The rule since [#1930](https://github.com/khawkins98/NewSheep/issues/1930): producers zero-extend.** Any host register that caches a PPC GPR holds a
zero upper half (the `RA HOST-REGISTER INVARIANT` comment at `ra_load`). UXTW at the memory access
stays as a second defence, not the only one. No guest boot was run for [#1930](https://github.com/khawkins98/NewSheep/issues/1930), so no boot symptom is
attributed to it.

<!-- CLAIM-REF: 1902-ROM-HARNESS-0760B0-IS-A-JIT-BRANCH-DEFECT status=WITHDRAWN -->
**Related lesson: the reference oracle can be the bug.** In the September ROM-harness work, every
mismatch cluster but one was on the harness side: `crorc`/`crnand`, the OE bit, the `bclr` mask, JIT
block chaining, and the odd-LR Mixed Mode handoff. See FALSIFICATION-LEDGER
`1902-ROM-HARNESS-0760B0-IS-A-JIT-BRANCH-DEFECT`. Clear the oracle and the block model before calling
a mismatch a JIT bug.

### 6. FP Multiply-Add Family: Sign Convention Mismatch

PPC and ARM64 both have fused multiply-add instructions, but their naming
conventions encode the negation differently:

- **PPC `fmsub`** (XO63 sub-opcode 28): computes `frA*frC - frB`
- **ARM64 `FMSUB`** (opcode 0x1F408000): computes `Da - Dn*Dm` (the OPPOSITE sign)

The natural mapping (`fmsub` -> `FMSUB`) is wrong. `PPC fmsub (a*c-b)` must
map to ARM64 `FNMSUB (n*m - a)`, and `PPC fnmsub (-(a*c-b) = b-a*c)` must
map to ARM64 `FMSUB (a - n*m)`. The swap applies identically to the
single-precision variants (fmsubs/fnmsubs).

The `fmadd`/`fnmadd` pair happened to map correctly because both architectures
agree on the addition case. Only the subtraction pair disagrees.

**Impact**: FP-heavy Mac OS extension-loading code produced wrong intermediate
values, causing the "Starting Up..." hang. This was one of two root causes
of the extension-loading hang (the other being bug class 7).

**Lesson**: when mapping FP multiply-add families between architectures,
verify the sign convention for EVERY variant independently. The names are
misleading -- `FMSUB` does not mean the same thing on PPC and ARM64.

### 7. CPU-Object State: Reservation and Time-Base Model

Some PPC instructions require state that lives in the CPU *object*, not in
the flat `powerpc_registers` struct the JIT operates on:

- **lwarx/stwcx.**: PPC's load-linked/store-conditional pair maintains a
  reservation address and flag in the CPU object. The JIT's regs struct has
  no reservation fields -- native codegen would need to emit loads/stores
  to the CPU object (via a saved pointer), adding complexity for instructions
  that appear rarely outside atomic loops.

- **mftb**: the CPU object maintains a time-base model that accounts for
  emulated clock scaling. Reading the raw ARM64 `CNTVCT_EL0` counter gives
  a value in host time units, not guest time units. The earlier fix (bug 2:
  LSR #32 for TBU) fixed the upper/lower split but still used the raw counter.

**Fix**: all three instructions return `false` from `compile_one()`, falling
through to the interpreter which has full access to the CPU object. The
performance cost is negligible -- lwarx/stwcx. are rare outside atomic CAS
loops, and mftb appears only in time-reading sequences (a handful per second).

**Lesson**: a JIT that operates on a flat register snapshot cannot natively
compile instructions that depend on non-register CPU state without either
(a) passing a CPU-object pointer into generated code, or (b) accepting the
interpreter fallback. For rare instructions, (b) is the right trade-off.

## The Investigation Method

Every bug was found using the same procedure:

1. **Binary search the code range** — use `NS_JIT_ROM_SIZE` or equivalent
   to narrow from megabytes to ~256 bytes of suspect code
2. **Decode the PPC opcodes** at the failing address using the JIT's own
   fetch-and-dump mechanism (the ROM is compressed; raw file reads don't work)
3. **Read the JIT codegen** for each decoded instruction — compare against
   the PPC architecture manual
4. **Fix and verify** — harness test (`make test-jit`, score=100) + boot test (VNC
   screenshot at 20s and 90s)

This method is mechanical and repeatable. Each bug takes 1-4 hours to find
once the binary search isolates the region. The hard part is recognizing
that a bug EXISTS (the symptoms are always "boot hangs" or "infinite loop"
with no crash or error message).

### Opcode-based binary search (session 7)

When the bug is in RAM (where addresses shift between boots due to extension
ASLR), address-range binary search fails. The opcode-based approach works:

1. **`NS_JIT_SKIP_OPC=<all 64>`**: force every primary opcode to the
   interpreter. If this passes, the bug is in native codegen.
2. **Remove opcodes from the skip list** in groups to find which opcode
   types must be native to trigger the bug.
3. **`NS_JIT_SKIP_XO=n,n,...`**: for XO31 (primary opcode 31) sub-opcodes,
   further narrow within the extended opcode space.
4. **`NS_JIT_SKIP_XO63=n,n,...`**: for XO63 (primary opcode 63) sub-opcodes,
   narrow within the FP extended opcode space.
5. **`NS_JIT_SKIP_SPR=n,n,...`**: for XO31 `mfspr`/`mtspr`, force only the
   named SPR numbers through the interpreter. This preserves same-binary
   isolation when a candidate handles one modeled SPR but LR/CTR/XER already
   have unrelated native implementations.

This method found bugs 7-8 (session 7): narrowed from "all 64 primary opcodes"
to "XO63 sub-opcode 30 (fnmsub)" and "XO31 sub-opcodes 20+150+371
(lwarx/stwcx./mftb)" in a single session.

**Pitfall**: "skip ALL opcodes" is not just "interpret every instruction" —
it also **terminates every block after one instruction**, returning to the
C dispatcher between each. This means spcflags are checked between every
instruction. If the bug is spcflags-related rather than codegen-related,
SKIP_ALL passes for the wrong reason.

### Memory dump comparison (session 7)

Compare JIT and interpreter memory states at the same boot phase:

1. Run both modes to a fixed wall-clock time (e.g., t=15s)
2. Dump guest RAM via lldb: `memory read --binary --outfile /tmp/jit_ram.bin`
3. Binary diff: `cmp -l jit_ram.bin interp_ram.bin | wc -l`
4. Focus on low-memory globals first (0x00-0x1000) — these are set early
   and are downstream indicators of boot progress
5. Narrow the time window (t=1s, 2s, 5s) to find when divergence starts

This identified that 1.7M bytes differ at t=15s, with low-memory globals
NULL under JIT (boot hadn't reached the code that writes them).

## What's NOT Apple-Specific

All seven bug classes affect any ARM64 platform:
- The `ADDS` carry semantics are architectural ARM64, not Apple Silicon
- `CNTVCT_EL0` is the same on Linux ARM64
- Block-boundary interrupt timing is a JIT design issue, not a platform one
- icbi/isync coherence is a PPC semantic requirement, not platform-dependent
- UXTW vs LSL addressing is an ARM64 encoding choice, not Apple-specific
- FP multiply-add sign conventions are defined by the ARM64 ISA, not Apple Silicon
- CPU-object state access (reservation, time base) is a JIT design constraint, not platform-specific

The only Apple-specific concern is `MAP_JIT` for code cache allocation
(required on macOS, not needed on Linux) and the `__PAGEZERO` 4GB mapping
that prevents low-address `REAL_ADDRESSING`.

## Current Status

> **Historical bring-up baseline vs. current product path (updated 2026-11-29):** The bug classes
> below were solved during the initial **OldWorld Mac OS 8.6** (`macos86_fresh.dsk`) ARM64 JIT
> bring-up. Today, SheepStation's supported product path is **universal Mac OS 9.2.2 (`v02.28`)**
> under Coherent Memory; OldWorld 8.6 remains available as a
> [softly deprecated, best-effort](newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy)
> path with its ARM64 JIT intact. Live `ppc-jit.cpp` status of the items below:

- **subfe/adde carry**: FIXED — all three-operand CA instructions use 64-bit sums
- **mftb TBU/TBL**: FIXED — `ppc-jit.cpp` (`case 371`) unconditionally returns `false`, routing every `mftb` through `emit_inline_interp_call()` → `ppc_jit_interp_one()` → `execute_mftbr()` (`ppc-execute.cpp`), which reads `VirtClockTB(&g_virt_clock)` when `ns_vclk_active() && VirtClockReady(&g_virt_clock)` or `get_tb_ticks()`
- **DR emulator timing**: FIXED — entry-poll suppression for ROM DR emulator (`jit_pc_in_dr_emulator`) and HEAVY/NewWorld arena emulator (`jit_pc_in_arena_emulator`) blocks
- **icbi/isync coherence**: FIXED — `isync` (`case 150` in `compile_one`) returns `false` and routes through `emit_inline_interp_call` so `execute_isync()` calls `execute_invalidate_cache_range()`, invalidating overwritten JIT blocks (including bounded PA->EA cross-aliases)
- **UXTW addressing**: FIXED — defensive zero-extension for register-offset mem access (and RA host-register zero-extension invariant `#1925` in active 8-slot GPR/FP register allocation)
- **fmsub/fnmsub encoding**: FIXED — swapped to correct ARM64 sign conventions
- **lwarx/stwcx./mftb fallback**: FIXED — inline interpreter bridge (`emit_inline_interp_call`) for CPU-object state
- **bcctr conditional**: EVOLVED — original HD-boot fix used interpreter fallback; `origin/main` now compiles taken even-CTR `bcctr` natively through the inline jump-cache stubs (`NS_JIT_JUMP_CACHE`, `NS_JIT_JUMP_CACHE_ARENA_BCCTR` C4 stage 3c, and `NS_JIT_JUMP_CACHE_RAM`, default ON) plus not-taken indirect fall-through (`NS_JIT_INDIRECT_FALLTHROUGH`), falling back to `emit_inline_interp_call` on miss, odd CTR, or non-chaining/refused forms
- **Configuration**: ROM=0x500000, chaining=1, 256 MB default code cache (`jitcachesize` / `NS_JIT_CACHE_KB`), `make test-jit` equivalence harness `score=100` (query the current vector count via `make -C SheepShaver harness-count`)
