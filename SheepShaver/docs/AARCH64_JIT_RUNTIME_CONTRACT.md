# SheepShaver AArch64 JIT Runtime Contract

## Purpose

This contract defines what compiled code, dispatch, and fallbacks may assume about state at every
boundary. It is not a bring-up diary or frontier log. A booting workload does not excuse a violation.

## Design rules

Prefer explicit architectural state, bounded block-local optimization, and observable helper and
fallback boundaries over hidden cross-block state. Add sophistication only after the simpler design
is correct, measured and insufficient. The expensive JIT failures so far came from invisible
ownership: stale flags, registers assumed live across helpers, source/destination aliasing, cache
targets surviving invalidation, and host state mistaken for guest state. A locally redundant load or
writeback is cheaper than silent corruption that appears many blocks later.

1. Architectural state has one owner and is materialized at every externally visible boundary.
2. Load all guest sources before assigning or storing a destination.
3. Flush lazy flags and registers before interpreter fallback, helper calls that observe them,
   block exits, exceptions and code-cache transitions.
4. Treat helper calls as ABI barriers unless a documented contract proves otherwise.
5. Register allocation begins block-local. Cross-block pinning requires an explicit chain-entry,
   invalidation, exception and fallback ABI.
6. A gate is an experiment or rollout mechanism, not the final design. Give it a default, evidence
   and a retirement condition.
7. Keep the interpreter as the semantic oracle, while accounting for replay artifacts such as
   guest-memory RMW and timer starvation.
8. Verify emitted machine instructions and use non-vacuous differential operands.

Block boundaries remain the default coherence point. Preserve Mixed Mode, MMU, `icbi`/`isync` and
interpreter-fallback semantics; do not turn a frequent branch into a native fast path without
proving its full transition contract. Measure execution-weighted cost before adding persistent
state, and prefer changes that stay easy to disable, inspect and compare against the interpreter.

**Acceptance.** Every handler loads all sources before destination allocation, preserves helper-call
ABI state, flushes lazy architectural state before reads and exits, and has a non-vacuous
differential vector. Boot success never substitutes for opcode parity, and synthetic time or forged
guest state never qualifies a JIT result. Coverage counts belong to the harness (`make
harness-count`, `NS_HARNESS_BATCH=1 make test-jit`).

**Open directions.** Rare or complex opcode coverage only when a real workload or differential
vector needs it; lazy CR0 only after its flush and scratch hazards are closed; tighter fallback and
invalidation contracts without hiding state from diagnostics. The fixed two-target indirect cache
investigated in [#451](https://github.com/khawkins98/NewSheep/issues/451) was rejected by PR
[#470](https://github.com/khawkins98/NewSheep/issues/470); any successor starts with
target-distribution and miss-cost data. Dispatch thinning is tracked in
[`CPU-DISPATCH-THINNING`](../../docs/planning/2026-11-12-CPU-DISPATCH-THINNING.md).

---

## Scope

Primary implementation files:

- `SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp` — block compiler
- `SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.h` — public API
- `SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/jit-target-cache.hpp` — RWX cache and icache flush
- `SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp` — kpx_cpu execute loop and JIT dispatch
- `SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp` — SIGSEGV handler, test harness

---

## Terms

### Architectural state

State that the interpreter and the rest of the emulator are allowed to observe directly.

- `regs.pc` (at struct offset PPCR_PC = 1052)
- `regs.gpr[0..31]` (offsets 0..124)
- `regs.gpr_hi[0..31]` (offsets 128..252, G5/PPC64 upper halves)
- `regs.fpr[0..31]` (offsets 256..511, 64-bit doubles)
- `regs.cr` (offset PPCR_CR = 1024)
- `regs.xer` as bytes: SO (1028), OV (1029), CA (1030), byte_count (1031)
- `regs.fpscr` (offset PPCR_FPSCR = 1040)
- `regs.lr` (offset PPCR_LR = 1044)
- `regs.ctr` (offset PPCR_CTR = 1048)

### Virtual state

State held in ARM64 registers and not yet written to `regs`. Both **GPR register allocation** (P1:
8 LRU-evicted slots in `x21`–`x28`; arena blocks pre-allocate `r24` into `x21` per P8) and **FP
register allocation** (P5b: 8 LRU-evicted slots in `V16`–`V23`) are active inside compiled blocks;
`RA HOST-REGISTER INVARIANT (#1925)` requires the upper 32 bits of cached integer slots to remain
zero-extended. `ra_flush_all()` materializes dirty GPR and FP slots to `[RSTATE, #offset]` at block
boundaries and before ABI helper calls. Lazy CR0 scaffolding remains disabled (`lazy_update_cr0()`
emits `emit_update_cr0()` directly; `lazy_flush_cr0()` stays as a barrier hook).

### Materialized state

Architectural state written back to the struct so that the interpreter or fallback paths may
safely observe it.

### Boundary

Any transition after which compiled code cannot assume exclusive state ownership:

- block exit (epilogue emitted)
- one-instruction interpreter bridge (`compile_one` returns false → `emit_inline_interp_call` + `emit_bare_epilogue`; block stays `complete = true`)
- C helper / runtime bridge `BLR` inside a block (MMIO `BL`-thunk, `ns_m18_emulop_fline_bridge`, canonical scalar realm classifier, or opt-in observers; caller flushes and/or resets cached registers)
- block terminator (blr, b, bclr, bcctr, bc* with Rc)
- EMUL_OP trap (opcode 6 class) — falls through `emit_inline_interp_call` (except arena F-line EMUL_OPs handled by `emit_emulop_fline_bridge`)
- JIT disabled explicitly with `NS_USE_JIT=0` → interpreter handles entire block

---

## Register and state model

### 1. ABI

Generated blocks are called as:

```c
void compiled_block(void *regs);
```

`x0` on entry = pointer to `powerpc_registers` struct.
The prologue moves x0 to x20 (callee-saved):

```
STP   FP, LR, [SP, #-16]!
STP   x19, x20, [SP, #-16]!   // x20 = RSTATE
STP   x21..x28, ...
MOV   x20, x0
```

The epilogue restores and returns:

```
LDP   x27, x28, [SP], #16
...
LDP   FP, LR, [SP], #16
RET
```

Callee-saved host registers x19–x28 are always preserved across the block boundary.
Scratch registers x0–x3 (RTMP0/1/2/3) are caller-saved and have no meaning at block entry or exit.

### 2. PC model

The sole PC representation is `regs.pc` at PPCR_PC.

**At block entry**: PPCR_PC = block start PC (set by the kpx_cpu interpreter's last `increment_pc`).

**During block execution**: PPCR_PC is NOT updated per-instruction. It retains the block entry value.

**At block exit:** `emit_epilogue_with_pc(next_pc)` writes the next instruction, either after the
block or at a taken branch target.

**Consequence:** A mid-block fault leaves PPCR_PC at entry. SIGSEGV restarts there and the
interpreter re-executes the block: restartability is block-, not instruction-, granular.

**Rule**: No path may read PPCR_PC mid-block and assume it reflects the currently executing
instruction. Only the block entry PC is valid mid-block.

### 3. Flag model

**CR0:** materialized immediately. `lazy_update_cr0()` remains but is disabled after a boot
regression and calls `emit_update_cr0()` directly.

**XER and FPSCR** are always materialised immediately.

- Instructions with RC=1 call `emit_update_cr0()` and update PPCR_CR directly.
- Every carry-setting instruction calls `emit_write_xer_ca_from_carry()` which writes PPCR_XER_CA.
- FPSCR rounding mode is synced to ARM64 FPCR on `mtfsfi`/`mtfsf`/`mtfsb0`/`mtfsb1`.

**Contract:** CR, XER.CA, XER.SO, and FPSCR are architectural at every boundary.
`lazy_flush_cr0()` remains a harmless epilogue compatibility hook.

**Rule**: Any new opcode handler that modifies CR, XER, or FPSCR must materialize those values
before the emit function returns. There is no active deferred materialization mechanism.

### 4. GPR & FP register model

Handlers load/store GPRs through RA-backed `emit_load_gpr(rd, n)` / `emit_store_gpr(rs, n)`:
active GPR register allocation (P1) holds up to 8 hot PPC GPRs in `x21`–`x28` with LRU eviction
and dirty writeback to `[RSTATE, #PPCR_GPR(n)]` (`ra_evict` / `ra_flush_all()`; arena blocks
pre-allocate `r24` into `x21` per P8). Active FP register allocation (P5b) similarly caches up to 8
FPRs in `V16`–`V23` (`emit_load_fpr` / `emit_store_fpr`, flushed by `ra_fp_flush_all()` inside
`ra_flush_all()`). (`emit_load_gpr64` / `emit_store_gpr64` bypass the integer RA and are unreachable
on 32-bit Mac OS 8/9.) Both allocators are on by default in `ppc-jit.cpp` (`ra_load`/`ra_store` and
`ra_fp_load`/`ra_fp_store`), with a flush at every block exit.

**Contract**: At every block boundary, inline interpreter bridge (`emit_inline_interp_call`), and
C helper `BLR` across which host registers are not preserved, all cached GPRs and FPRs are flushed
and architectural in `regs`.

---

## Block lifecycle contract

### Block compiler entry (`ppc_jit_aarch64_compile`)

**Preconditions**:
- `pc` is a valid PPC address within `[ram, ram + ramsize)`
- `ram` and `ramsize` are consistent with the current MAC RAM mapping
- The actual aligned cache span and write cursor are valid, with the complete
  block reserve available after any entry-time flush (see byte budget below).

**What the compiler does**:
1. Emits prologue (callee-save, x20 = regs ptr)
2. Fetches PPC instructions from `ram[pc - (uint32_t)(uintptr_t)ram]`
3. For each instruction, calls `compile_one(op, cur_pc)`
4. If `compile_one` fails: flushes architectural state, calls the one-instruction
   interpreter bridge, emits a bare epilogue, and stops with `complete = true`
5. If block terminator hit: emits terminator epilogue, stops
6. After an instruction-ceiling, byte-budget or fetch-range run-off: uses an explicit exit-state flag
   (not a generated-word heuristic), emits `emit_epilogue_with_pc(cur_pc)`, and
   marks the cached diagnostic block incomplete
7. Flushes icache for the generated code range
8. Returns `ppc_jit_block` with {code, code_size, ppc_start_pc, ppc_end_pc, n_insns, complete}

**Postconditions**:
- Generated code is executable
- `out->complete = true` iff every represented instruction has exact native or
  inline-interpreter semantics and the block has an authoritative exit
- `out->complete = false` for a truncated/run-off block; it is cached for
  diagnostics/fallback but is not executable through dispatch or chaining

### Code-cache byte budget

This source-qualified implementation has [bounded evidence and exclusions](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-VECTOR-OBSERVER-AUTHENTIC-20260908.md#same-store-observer-and-byte-budget--private-host-qualification).
A PPC instruction-count ceiling alone is not a byte bound:
`lmw`/`stmw` expand to32 accesses, and logger/probe code also occupies the cache.

The certificate bounds one `compile_one` invocation, including partial
fallback emission, by **M=105340B**. Caller overhead adds1024B:
**I=align4(max(M,512)+1024)=106364B**, with entry **P=1024B** and finalization
**E=256B**. These are conservative source-derived bounds, not measured maxima.

| Resolved instrumentation | Reserve R | Admission threshold B=R−I−E | PPC ceiling |
|---|---:|---:|---:|
| Both primary/prehistory loggers off |524288|417668|512|
| Either logger armed |589824|483204|16|
| Primary logger and routing observer armed |720896|614276|16|

Usage starts at the actual emitted `code_start`, including the prologue; P<B.
Legacy checks before fetching each successor, canonical before its next live
instruction probe. An admitted iteration starts below B and emits at most I,
leaving E for a real continuation. Never flush midway through a block. Validate
actual capacity again after an entry flush; final `bytes<=R` diagnostics detect
a broken certificate but do not replace the pre-emission proof.

Legacy byte truncation leaves the successor unconsumed and uses the existing
incomplete-block continuation: do not dispatch or chain it as a complete block.
Canonical retains its existing immediate-use/session and successor semantics;
no byte split widens data or instruction authority. Emitter changes require
updating the finite helper/loop certificate and qualification, not simply
increasing the reserve. Certificate provenance is in the linked evidence owner.

### Block execution path

In `ppc-cpu.cpp` (inside `powerpc_cpu::execute`, at the `pdi_execute` label):

```
1. Check `NS_USE_JIT=0` diagnostic override (or active copy-access custody frame) — if off, goto skip_jit
2. Fast lookup via `ppc_jit_aarch64_xlate_lookup()` (when `xl_class == 2`) and `ppc_jit_aarch64_lookup_fast(pc())`; on miss, call `ppc_jit_aarch64_compile(pc(), RAMBaseHost, RAMSize, &jblk)`
3. If compilation failed or `!jblk.complete`: goto `skip_jit` (interpreter handles it)
4. Call `fn(regs_ptr())` — executes the compiled block (including direct chains and jump-cache hops)
5. Validate PC: if `jit_pc` is outside RAM/ROM range, log, invalidate the block, and fall back
6. Check spcflags (interrupts, cache invalidation)
7. Fast-dispatch to the next JIT block if cached/complete (or continue via the interpreter block cache)
```

**Contract on step 4**: On return from fn(), PPCR_PC is the next PC to execute.
All GPRs, CR, XER, FPR, LR, CTR are architectural.

**Contract on step 5**: PC validation is a containment guard, not an expected code path.
A compiled block that sets PC to an illegal value is a compiler bug.

### Interpreter fallback contract

When `jblk.complete == false`, the dispatch loop calls `goto skip_jit` and the interpreter
executes the block instead. No state from the partial compilation attempt is observable —
the JIT only modifies the code cache, not the register struct, during compilation.

The interpreter starts from the same `pc()` value the JIT would have started from.
The two paths are observationally equivalent for any block that reaches this fallback.

When `skip_jit` completes an interpreted block (`block_pc != pc()`), it hands execution back to
`pdi_execute` as soon as `pc()` re-enters the JIT's compilable domain: static RAM/ROM/arena via
`ppc_jit_aarch64_is_compilable()`, or under armed Coherent Memory (`NS_M18_XLATE=1`,
`NS_JIT_XLATE_HIGH_VA_HANDOFF` default on) any 4-byte-aligned `MSR[IR]=1, MSR[LE]=0` mapped guest
VA `< 0x50000000` whose live fetch-class memo entry (or `ns_xlate_dcache_gate` cold-memo validation)
resolves to a guest RAM frame and is not cached incomplete under that `xl_key`. Jumping directly to
`pdi_execute` with deferred `ns_xlate_dcache_gate` (resolved only if Site 1 declines back into
`skip_jit`) avoids both duplicate `block_info` allocations and redundant C-TLB walks on repeated
returns from `SheepMem` native thunks.

---

## Gates — ownership and intent

### Gate 1: `NS_USE_JIT=0` environment variable

**Location**: `ppc-cpu.cpp` in `powerpc_cpu::execute` (`pdi_execute:` label, line ~40798: `!jit_runtime_enabled()` / active copy-access custody → `goto skip_jit`)

**Classification**: DIAGNOSTIC OVERRIDE — JIT is enabled by default when compiled in.

**What it protects**: Ability to force interpreter-only execution for debugging and comparison.

⚠ **Scope (2026-09-23, [#1938](https://github.com/khawkins98/NewSheep/issues/1938) review):** the gate sends execution to the `skip_jit` cached
decode-block interpreter only. `do_interpret` is a separate interpreter lane. On a VM-on run,
post-publish non-arena PCs still route to `do_instruction_jit`, which prints
`[GUEST-IJIT] FATAL route requested while NS_USE_JIT=0` and aborts. So this is not a single
interpreter lane, and it is not a usable VM-on control.

**Invariant guarded**: Interpreter/JIT build parity (Invariant 5 from JIT-APPROACH-RESET).

**Expiry condition**: Keep as a runtime escape hatch while the JIT remains experimental.

**Replacement**: None needed for production packaging; default execution uses the JIT and `NS_USE_JIT=0` is opt-out.

**Proof workload**: boot-to-desktop + Speedometer benchmark green.

---

### Gate 2: `blk.complete` check in ppc-cpu.cpp

**Location**: `ppc-cpu.cpp` in `powerpc_cpu::execute` (`pdi_execute:` site 1 at line ~40914 and fast-dispatch site 2 at line ~42249): `if (!ijit_owner_exact && !fn && ppc_jit_aarch64_compile(pc(), RAMBaseHost, RAMSize, &jblk) && jblk.complete)`

**Classification**: CONTAINMENT — prevents executing incomplete/truncated blocks natively.

**What it protects:** blocks aborted or truncated before an authoritative exit (for example, an
instruction-ceiling or code-cache byte-budget run-off or an empty fetch at offset 0). When
`compile_one` rejects an individual opcode inside a block, `ppc_jit_aarch64_compile` now emits an
inline `emit_inline_interp_call` bridge plus `emit_bare_epilogue` and keeps `jblk.complete = true`;
when `jblk.complete == false`, generated code is not executed and `skip_jit` starts the interpreter
from the original block entry PC. This protects barriers and fallback paths such as `sc`, `tw`,
`twi`/`tdi`, `lswx`/`stswx`, and unknown SPR access.

**Invariant guarded**: Exact fallback semantics for privileged, trap, runtime-helper, and
unimplemented instructions.

**Relaxation:** keep this gate. Partial native execution needs proof that every `return false` is
resumable, not a barrier requiring interpretation from the original block entry.

**Proof workload**: opcode harness, targeted fallback probes, and boot-to-desktop workloads.

---

### Gate 3: `compile_one` returning false

**Location**: `ppc-jit.cpp` — every unrecognized opcode returns false.

**Classification:** permanent semantic exclusion for unimplemented opcodes; diagnostic for
opcodes that should be native.

**What it protects**: Prevents executing incorrect code for unimplemented instructions.

**Rule**: Every `return false` path in `compile_one` should have a comment classifying it as:
- `/* UNIMPLEMENTED: [opcode name] — not yet native, interpreter handles */`
- `/* EXCLUDED: [reason] — permanent interpreter delegation */`
- `/* FALLBACK: [reason] — exact interpreter/privileged/trap semantics required */`

The audit classifies the highest-risk fallback paths; classify each fallback site when touched.

---

### Gate 4: EMUL_OP class (opcode 6) — no handler in compile_one

**Location**: `ppc-jit.cpp` — opcode 6 has no case in the switch, returns false.

**Classification**: PERMANENT SEMANTIC EXCLUSION — EMUL_OP blocks invoke the Mac OS emulation
layer and are not amenable to native inline codegen without a full helper infrastructure.

**Invariant guarded:** the exact-runtime-helper/block-barrier pattern. EMUL_OP always uses the
interpreter and forms a clean barrier.

**Status**: Correct and permanent. Do not attempt to inline EMUL_OP without a full
barrier-and-helper framework.

---

## Block cache and direct-chain invalidation

**Status**: ✅ IMPLEMENTED (Phase 4b, 2026-04).

The JIT uses a hash block cache with **65,536** buckets (`JIT_BC_BUCKETS`) and a **524,288**-entry
physical metadata pool (`JIT_BC_POOL`; default active cap `JIT_BC_POOL_REUSE_DEFAULT = 524,288` when
content reuse `#2601` is on, `JIT_BC_POOL_DEFAULT = 131,072` when off, overridable via
`NS_JIT_BLOCK_POOL`), alongside fixed direct lookup arrays `g_direct_rom` (`1M` entries) and
`g_direct_arena` (`256K` entries). Lookup is keyed by `uint32_t ppc_pc` (or `(xl_key, xl_host)`
via `ppc_jit_aarch64_xlate_lookup()` for translated RAM blocks); each entry also retains the number
of contiguous PPC source instructions represented by the generated block.

Direct block chaining has a separate **1,048,576**-site registry (`JIT_CHAIN_SITE_POOL` /
`JIT_CHAIN_SITE_POOL_DEFAULT = 1,048,576`, overridable via `NS_JIT_CHAIN_POOL`). Every chainable exit
is a reversible seven-word island: slot 0 is either `B chain_code` or the first
standard epilogue `LDP`, and the remaining five `LDP`s plus `RET` are always
present. Compile-time chains and later back-patches therefore share the same
reversion representation.

`B`/`BL` reach +-128 MiB and the default cache is 256 MiB. A link that cannot reach its target
branches to a **far-link veneer** (`jit_chain_link_offset`, `NS_JIT_CHAIN_VENEER`, default on): one
word, `B chain_code`, in a 16,384-slot pool after the shared stubs at the cache midpoint. The
contract:

- A slot is keyed by the target's host `chain_code` and never changes within a cache generation.
  Host code addresses are not reused before a full reset, so a slot is an alias for that address,
  not for a guest PC. Never retarget a slot in place.
- Unlinking stays at the site: every revert path below restores the site word and needs no
  knowledge of veneers. A full reset, which rewinds the write cursor, drops the whole pool; a
  metadata-only rollover keeps the code bytes and therefore the pool.
- The slot is written and invalidated from the instruction cache before the site word is written.
- `B` clobbers no register or flag and keeps the `X30` a Host RAS `BL` sets, so guards, entry
  polls and instruction charges are those of a direct link.
- With no free slot, or when either end cannot reach the pool (possible only above 256 MiB, or for
  the tail of a block in the last 128 KiB), the site keeps its dispatcher exit and
  `reach_misses` counts it. Caches of 128 MiB or less have no pool.
- Far links also chain blocks that skip the entry poll (68k emulator ranges). Those edges used to
  exit to the dispatcher, which polls, so a loop spanning both cache halves can lose its only
  poll: the same accepted risk as near links
  ([#2289](https://github.com/khawkins98/NewSheep/issues/2289)). `far_edges=` in the
  `[JIT-CHAIN-SKIPPOLL]` exit line counts them.

`make test-jit-chain-veneer` owns this behavior.

`icbi`/`isync` range invalidation follows this order:

1. Identify live blocks whose full source span `[pc, pc + 4*n_insns)` overlaps
   the invalidated half-open range, using widened arithmetic.
2. Restore the first `LDP` at every live inbound site targeting a victim block.
3. Explicitly flush the changed host instruction range, then restore execute
   protection.
4. Mark every overlapping block dead so the next lookup recompiles it.

`NS_JIT_INVALIDATION_PROFILE=1` is the default-off lifecycle provenance observer for this funnel.
It counts raw half-open range requests before decode-cache page rounding/JIT consumption, reports
unique arena pages intersected, and carries a same-run guest-RAM hit count plus first RAM range.
An arena zero is evidence only when the armed report and RAM positive control are both present.
The deterministic counter/report contract is shared with `make test-jit-invalidation-profile`;
the remaining source audit deliberately owns only call-site topology (eager arm, one authoritative
funnel, no hot-path environment parse, and effect-before-ledger ordering). Keeping those roles
separate prevents a green state-unit test from hiding a disconnected production recorder.

The block metadata pool is preflighted before code emission. It must never be
cleared inside insertion after a caller has emitted chain sites; an unexpected
post-emission insertion failure retires the generated block and performs a full
flush rather than handing untracked code to execution. Chain-site saturation is
fail-closed: new exits retain their ordinary dispatcher epilogue. Cumulative
high-water/drop/patch/revert telemetry makes that degradation visible.

`NS_JIT_PROFILE` retains two distinct default-off entry observables. The historical generated-body
counter sits after the shared entry poll and before the body, and therefore counts both
ABI-dispatched and chained block bodies. `[JIT-DISPATCH-PROFILE] full-dispatch-block-entries` is incremented after the ABI prologue
but before every chain entry, so it counts only calls through `code_start`/the C dispatcher. Their
difference is the chained-body count. Use the full-dispatch counter—not the historical total—to
test whether a chaining experiment actually removed dispatcher round trips; neither is a wall-clock
speed claim.

The CPU-thread-only `ppc_jit_aarch64_profile_counts` accessor reads an existing
exact-PC slot without allocating, enabling/resetting profiling or changing code.
Profiling off, PC zero, absent slot or null output means unavailable, not a
measured zero. It is a synchronous observation, not a cross-thread snapshot or
a replacement for owner/scope and ordered guest-state checks. An ABI-call hook
alone cannot witness a later chained execution of the same original block.

`make test-jit-dispatch-profile-native` owns this distinction behaviorally. It executes the same
native chain workload with profiling off and on, requires positive ABI and chained controls, and
checks `generated = full-dispatch + chained`. The residual source audit owns only cold environment
parsing and the `phase_auto_site` exclusion that prevents an automatic phase observer from adding
a second full-dispatch count.

Only complete entries publish `chain_code` or satisfy waiting sites. This mirrors
the dispatcher's `complete` gate: a direct chain must never make a partial/run-off
translation executable. CPU cache invalidation invokes the AArch64 full-span
range scan exactly once; unpatched sites are rejected before target lookup.

The behavioral gate is `make test-jit-chain-invalidation`. On native arm64 it
warms both compile-time and runtime-backpatched chains into a target spanning a
page boundary, invalidates only the interior next-page word, verifies the caller
returns without stale target effects, then recompiles and observes the mutation.
It also proves an incomplete 512-nop run-off is not chainable and uses a reduced
effective metadata limit to execute pre-emission exhaustion and fail-closed
post-emission insertion behaviorally.

Previous concern (now resolved): early prototype builds lacked block reuse and could fill their
4 MB code cache and fall back to the interpreter; `origin/main` defaults to a **256 MB** code
cache (`262144` KB, overridable via `jitcachesize` / `NS_JIT_CACHE_KB`) with block reuse,
content reuse (`#2601`), and span invalidation.

---

## Helper contract

An unimplemented opcode may call `ppc_jit_interp_one` for one guest instruction after flushing
state. The bridge advances authoritative PC and immediately takes a bare epilogue, so every helper
call is a full barrier. EMUL_OP retains its separate bridge/side-exit contract.

If helpers are added in the future, they must be classified as H1 (exact + mandatory barrier)
unless explicitly proven to be H2 (continuation allowed after proof of state consistency).

---

## Fault recovery contract

### Scenario: fault in compiled code

If a compiled block faults (e.g., bad memory address from a LDR/STR in compiled code):
1. The host SIGSEGV fires at the ARM64 instruction that faulted.
2. `sigsegv_handler()` in `sheepshaver_glue.cpp` is called.
3. The handler checks `cpu->pc()` (reads PPCR_PC) to determine if we are in a Mac fault context.
4. PPCR_PC = block entry PC (see PC model above).
5. The handler can correctly identify the Mac context and either handle (known ROM faults) or dump+quit.

For an unhandled generated-cache fault, the dump preserves `a64-insn` and `x0/x1/x19/x20`.
The raw instruction, guest offset, and host base distinguish bad codegen from a clobbered operand.
The cache-range check precedes the raw read, so non-JIT faults cannot dereference arbitrary PCs.

### Restartability guarantee

A compiled block restarts from entry PC; the interpreter re-executes it cleanly. Handlers are
atomic from the struct's perspective, so partial commits are impossible.

**Rule**: Any future instruction handler that spans multiple struct writes must either:
1. Be atomic from a fault perspective (all writes or none), OR
2. Emit an explicit PC update mid-handler to enable per-write restartability.

---

## PC contract at dispatch loop boundaries

### Before JIT call (`fn(regs_ptr())`)

- `pc()` = `regs.pc` = current block entry PC (correct, set by interpreter's last `increment_pc`)
- All GPRs, CR, XER, LR, CTR = architectural

### After JIT call returns

- `pc()` = `regs.pc` = next PC to execute (set by epilogue)
- All GPRs, CR, XER, FPR, LR, CTR = architectural

### After fallback to interpreter

- `pc()` = same value as before JIT call (JIT compilation does not modify struct)
- All state = unchanged from pre-JIT-call

---

## Opcode classification

All PPC opcodes handled by the JIT are in one of three categories:

### Category A: Full inline codegen

The opcode is fully handled natively. On exit from the handler, all modified architectural
state is materialized. Examples: add, sub, or, and, ld/st, compare, branch.

### Category B: Interpreter delegation (compile_one returns false)

The opcode terminates the block. The interpreter handles it. This is the correct and safe
pattern for all unimplemented or barrier-worthy classes. Examples: EMUL_OP (opcode 6),
unimplemented AltiVec, unimplemented FPU families.

### Category C: Inline interpreter bridge and C helper dispatch

Implemented in two forms in `ppc-jit.cpp`:

- **Mandatory-barrier one-instruction bridge (`emit_inline_interp_call` → `ppc_jit_interp_one`):**
  when `compile_one` returns `false` (or a canonical data op must fall back), the compiler flushes
  CR0 and both GPR/FP register caches (`lazy_flush_cr0()`, `ra_flush_all()`), calls
  `ppc_jit_interp_one(op, cur_pc)`, and immediately terminates the block with `emit_bare_epilogue()`,
  keeping `jblk.complete = true`.
- **Dedicated runtime C helper calls inside blocks:** bridges such as `emit_emulop_fline_bridge`
  (`ns_m18_emulop_fline_bridge`), canonical scalar data-realm checks/faults
  (`ppc_jit_canonical_scalar_realm` / `ppc_jit_canonical_scalar_fatal`), runtime MMIO `BL`-thunk
  handlers, and opt-in observers invoke C helpers via `BLR` with explicit CR0/RA flush and host-cache
  reset (`ra_reset()` / `ra_fp_reset()` / `ra_flush_all()`) where execution resumes past the call.

---

## Invariant summary table

| # | Invariant | SheepShaver PPC JIT status |
|---|---|---|
| 1 | Exactly one authoritative PC at each boundary | ✅ PPCR_PC is the single source of truth. Written at block exit by epilogue. Block entry PC is stale mid-block (see note). |
| 2 | Lazy flags valid only while ownership is unambiguous | ✅ CR0 is currently immediate (lazy scaffolding disabled); `lazy_flush_cr0()` remains a compatibility hook. XER/FPSCR always immediate. |
| 3 | Helper calls are semantic barriers | ✅ One-instruction interpreter bridges flush state and end the block immediately; mid-block C helpers flush/reset host RA state across `BLR`. |
| 4 | Block chaining must not bypass validation | ✅ Compile-time and runtime sites use one reversible epilogue island; only complete targets are published; full-span invalidation restores inbound sites before evicting victims. |
| 5 | Interpreter and JIT builds agree on shared semantics | ✅ Opcode harness `score=100` (query the current count with `make harness-count`). `bcl` LR update fixed (2026-05). Full parity for all simple BO patterns. |
| 6 | Fault recovery: restartable from coherent state | ✅ Block-level restartability. PPCR_PC = block entry on fault. Interpreter re-runs block. |
| 7 | Every exception path chooses exact model or barrier | ✅ EMUL_OP and unhandled opcodes → inline `ppc_jit_interp_one` bridge / interpreter delegation. |

---

## Known weak seams

### Weak seam 1: ~~No block address cache~~ ✅ RESOLVED (Phase 4b)

Hash block cache (`JIT_BC_BUCKETS = 65,536` buckets / `JIT_BC_POOL = 524,288` physical entries;
default active cap `524,288` with content reuse on, `131,072` when off) implemented alongside direct
`g_direct_rom` (`1M`) / `g_direct_arena` (`256K`) tables. Compiled blocks are reused on subsequent
visits. See `jit_bc_heads` / `jit_bc_pool` in `ppc-jit.cpp`.

### Weak seam 2: Partial-block execution remains disabled

`jblk.complete` is still required before native execution. This is intentionally conservative:
some `return false` paths are semantic barriers, not merely unimplemented inline code. Enabling
partial-block execution would require auditing every fallback site and proving resumability.

### Weak seam 3: PC validation guard after JIT call may mask compiler bugs

The PC range check after `fn(regs_ptr())` silently skips blocks that set an out-of-range PC.
This can mask JIT compiler bugs. It should log the occurrence rather than silently continuing.

### Weak seam 4: Fallback classification coverage

Some lower-risk `return false` paths still lack comments distinguishing unimplemented, permanent
exclusion, and exact-semantics fallback.

### Weak seam 5: FPSCR sync coverage

FPSCR rounding mode is synced on `mtfsfi`/`mtfsf`/`mtfsb0`/`mtfsb1`. It is not verified
that all ARM64 FP instructions correctly observe the rounding mode. This should be audited
systematically against the FPSCR-to-FPCR mapping.

### Weak seam 6: `bcl` with combined CTR+condition (`lk=1`) falls to interpreter

The `bc` handler falls back for combined CTR+condition `lk=1` (`if (lk) return false`). The three
simpler paths call `emit_save_lr_if_link(pc, lk)`; the combined path remains delegated pending a helper.

---

## Contributor checklist

Before changing the JIT compiler, dispatch path, or fallback behavior:

1. Which boundary is being changed?
2. Is PPCR_PC authoritative at that boundary after the change?
3. Are CR and XER still materialized before the changed boundary?
4. Can the interpreter resume safely if the JIT path fails at that point?
5. Does this change affect the behavior of interpreter-only builds?
6. Which golden workload proves the change is safe?

If any answer is unclear, the change is not ready.
