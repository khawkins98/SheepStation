# Coherent Memory VM-on — Retroactive Design Note ([#2871](https://github.com/khawkins98/NewSheep/issues/2871) / [#3386](https://github.com/khawkins98/NewSheep/issues/3386))

**Status:** Retroactive design note written on 2026-11-27 against `origin/main` (`2a0a10991`),
fulfilling [#3386](https://github.com/khawkins98/NewSheep/issues/3386) Item 4 after Coherent
Memory VM-on Phases A and B ([#3367](https://github.com/khawkins98/NewSheep/pull/3367),
[#3369](https://github.com/khawkins98/NewSheep/pull/3369),
[#3372](https://github.com/khawkins98/NewSheep/pull/3372),
[#3374](https://github.com/khawkins98/NewSheep/pull/3374),
[#3377](https://github.com/khawkins98/NewSheep/pull/3377),
[#3379](https://github.com/khawkins98/NewSheep/pull/3379),
[#3381](https://github.com/khawkins98/NewSheep/pull/3381),
[#3384](https://github.com/khawkins98/NewSheep/pull/3384),
[#3385](https://github.com/khawkins98/NewSheep/pull/3385),
[#3391](https://github.com/khawkins98/NewSheep/pull/3391),
[#3397](https://github.com/khawkins98/NewSheep/pull/3397)) landed on `main`. Because this note
was written after the code landed rather than before, treat it as an implementation-checked
contract record, not a pre-code design approval.

**Owning programme:** [#2871](https://github.com/khawkins98/NewSheep/issues/2871) (Coherent
Memory); review and retirement gate: [#3386](https://github.com/khawkins98/NewSheep/issues/3386).

**Default since 2026-11-28 ([#3451](https://github.com/khawkins98/NewSheep/issues/3451), PR
[#3459](https://github.com/khawkins98/NewSheep/pull/3459)):** the guest's VM request is honoured by
default inside this note's scope, so the regime described here is what an unset
`NS_M18_GUEST_VM_OFF` runs on exact `v02.28` at 128/256/512 MiB, whether or not the guest then
starts VM. The policy is published once (`SheepShaver/src/include/ns_guest_vm.h`) and receipted as
`[VM-STATE] policy=... source=...`. VM-off Coherent remains for 64 MiB, the other out-of-scope
cases, and an explicit `NS_M18_GUEST_VM_OFF=1`, which timing, A/B and baselined lanes pin.

## 1. What Coherent VM-on does under XLATE

Under Coherent Memory (`NS_ARCHITECTURE=coherent`, default for exact `v02.28` under both VM-off
and VM-on since [#3381](https://github.com/khawkins98/NewSheep/pull/3381)), the real Trampoline,
Open Firmware, and NanoKernel run, and every translated guest memory access goes through one
software MMU contract (`NS_M18_XLATE=1`, `SheepShaver/src/include/guest_xlate.h` and
`guest_tlb.h`):

- **Unified translation across all execution lanes:** interpreter data/fetch, legacy AArch64 JIT
  (`emit_xlate_fast_hit`, see [WP6 design](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/2026-11-20-XLATE-FAST-HIT.md)), `ijit`, and host HLE
  accessors (`vm_do_get_real_address_width()` inside DR=1 handler scope) all resolve effective
  addresses against the guest's own DBATs, HTAB, and NanoKernel `FlatPageList`, mapping directly
  to host RAM/backing without the Routed Memory reconciliation stack (`NS_M18_NK_WINDOW_SPLIT`,
  DR=1 routes, gap-1/gap-2 views).
- **Miss-only fallback apertures (Stage 1, [#3367](https://github.com/khawkins98/NewSheep/issues/3367)):** real-mode/unmapped device, ROM, and
  explicitly registered apertures (`forge-kdp-edp` `[0x68ff0000, 0x69000000)`, etc.) serve only
  when the guest's own page map does not hold a translation; guest-mapped RAM pages always follow
  the guest page map.
- **Wired low memory and discontiguous HLE spans (Stages 2–3, [#3369](https://github.com/khawkins98/NewSheep/issues/3369) / [#3372](https://github.com/khawkins98/NewSheep/issues/3372)):** low memory pages
  `[0x00000000, 0x00003000)` are verified and aliased coherently at `S1-LOWMEM` activation, and
  multi-page HLE buffers (ExtFS, audio, clipboard, drivers) translate page-by-page via
  `hle_guest_span.h` / `vm_guest_buffer.h` rather than assuming physical contiguity.
- **`FlatPageList` + HTAB `R|C` dirtying and bounded `icbi` cross-alias (Stages 3–4, [#3372](https://github.com/khawkins98/NewSheep/issues/3372) / [#3374](https://github.com/khawkins98/NewSheep/issues/3374)):**
  HLE writes that miss HTAB and resolve via `FlatPageList` atomically set 68040 `Used|Modified`
  and linked HTAB `R|C` bits (`guest_tlb_flat_page_resolve_and_dirty()` in `guest_tlb.h`), and
  `icbi` invalidations propagate across bounded PA->EA aliases so swapped/remapped code pages
  cannot execute stale translations.
- **Independent `v02.28` DSI/ISI handler recipes ([#3377](https://github.com/khawkins98/NewSheep/issues/3377)):** Coherent VM-on carries its own
  `v02.28` DSI/ISI handler rows rather than borrowing `v02.27` offsets.
- **Admission bounds and escape hatches ([#3379](https://github.com/khawkins98/NewSheep/issues/3379) / [#3381](https://github.com/khawkins98/NewSheep/issues/3381), `ns_architecture.h`):**
  - Default-ON under guest-controlled VM (an unset `NS_M18_GUEST_VM_OFF` in scope since [#3451](https://github.com/khawkins98/NewSheep/issues/3451),
    or explicit `=0`) for exact `v02.28` across **128 / 256 / 512 MiB**
    (`architecture=coherent`, `vm=on [WP3-K Stage 6]`).
  - `64 MiB` and `producer_only` remain refused under VM-on.
  - Non-`v02.28` ROMs (such as `v02.27`) run Coherent Memory VM-off on a best-effort basis:
    `main_unix.cpp` logs `[ARCHITECTURE] architecture=coherent source=<default|env|pref> rom=other
    vm=off ... [best-effort outside exact v02.28]` (`ns_architecture.h`), while
    `ns_guest_vm_decide()` (`ns_guest_vm.h`) logs `[VM-STATE] policy=hybrid
    source=default(out-of-scope: rom-not-exact-v02.28)` unless `NS_M18_GUEST_VM_OFF=0` explicitly
    requests VM-on (which itself requires explicit `NS_ARCHITECTURE=coherent` or fails closed with
    `[WP3-EDP] REFUSED`). `v02.13` and `v02.21` remain refused for VM-on; `v02.24` is out of scope.
  - **Retired Routed fallbacks (`#2871 Phase C`, `#3509`/`#3510`):** `NS_M18_COHERENT_VM_ON=0`
    was removed (zero live C++ readers), `NS_ARCHITECTURE=routed` is refused with
    `[ARCHITECTURE] REFUSED` and treated as unset (`coherent`), and `ns_m18_vm_shadow_publish()`
    returns `false` (`[NW-VM-SHADOW] RETIRED`). To run hybrid guest VM-off inside Coherent
    VM-on's scope, set `NS_M18_GUEST_VM_OFF=1`.

## 2. What the NanoKernel expects of the page map

Under Mac OS 9.2.2 (`v02.28`) with Virtual Memory enabled, the NanoKernel and `ptch 420` rely on
four page-map invariants that Coherent VM-on must preserve:

1. **HTAB + `FlatPageList` (`KDP+0x6b0`, `KDP+0x6a8`) coherency:** The NanoKernel treats the
   68040 `FlatPageList` as authoritative for residency (`M68pdResident`), write protection, and
   `Used`/`Modified` tracking, and links active entries into the PPC HTAB (`M68pdInHTAB`, PTE
   index in bits 0..19). Any host HLE write into a guest-mapped page must set `Used|Modified` in
   the `FlatPageList` descriptor and `R|C` in the linked HTAB PTE before writing, or VM paging
   can discard modified pages without writing them back to the backing store.
2. **Live KDP / InfoRecord alias (`[0x68ff2000, 0x68ff4000)`, [#3372](https://github.com/khawkins98/NewSheep/issues/3372)):** The guest reads
   InfoRecords and KDP fields through the `[0x68ff2000, 0x68ff4000)` window; Coherent VM-on maps
   that window directly to `[live_kdp - 0x1000, live_kdp + 0x1000)` (`ns_kdp_inforec_alias.h`)
   so reads see live NanoKernel state instead of stale forge copies. `live_kdp` is the per-boot
   NanoKernel identity (`nk_kdp_identity.h`), not a fresh derivation from the current SDR1:
   supervisor code may install its own HTAB without moving KDP (Virtual PC 6.1 does), and the
   alias re-points only when that identity moves.
3. **One-page EDP redirect at `0x68fff000` (WP3-K Stage 6, `edp-one-page`):** The 68k DR
   emulator and NanoKernel share the live EmulatorData Page (`EDP`) rather than a shadowed forge
   page. Under Coherent VM-on, `main_unix.cpp` automatically arms WP3-K Stage 6 (`edp-one-page`,
   `edp_redirect.cpp` / `ns_wp3.h`), redirecting the forge EDP page `0x68fff000`
   (`NS_EDP_REDIRECT_FORGE_EDP`, `edp_redirect.h`) to the live guest EDP frame (identity KDP
   `+0x1000`) while
   leaving VM-off Coherent (64 MiB, or explicit `NS_M18_GUEST_VM_OFF=1`) unchanged (where
   Stage 6 remains opt-in).
4. **Opt-in one-page IRP redirect (WP3-K Stage 8, `NS_WP3=...,irp-one-page`, [#3391](https://github.com/khawkins98/NewSheep/issues/3391)):** Default
   OFF; provides a 4 KiB XLATE redirect (`ns_irp_redirect.h`) for the live IRP aperture to
   replace K2's remap on Coherent runs as Phase C preparation.

## 3. Nested `execute_68k()` in User mode with preserved VBR (`r28`) and `CR2.SO`

### Why the change was needed ([#3385](https://github.com/khawkins98/NewSheep/issues/3385))

Under Coherent VM-on, host ExtFS I/O (`shared/extfs.cpp`) can receive an unfaulted multi-page
guest `ioBuffer` (`>16 KiB`) whose pages are not yet resident in the `FlatPageList`.
`ExtfsVmHoldGuard` faults and pins the span via a nested 68k `_MemoryDispatch` (`0xa05c`,
`HoldMemory` / `UnholdMemory`) call through `Execute68kTrap()` -> `sheepshaver_cpu::execute_68k()`.
Following [#3397](https://github.com/khawkins98/NewSheep/pull/3397), `ExtfsVmHoldGuard` narrows
refusal before `HoldMemory` to nonzero 68k interrupt priority level (`(ReadMacInt32(XLM_68K_R25) & 7u) != 0`)
only: Mac OS Virtual Memory requires memory touched at interrupt time to be held beforehand, so a
correctly written completion-routine or deferred-task caller hits the resident fast path with zero
traps, whereas an unheld buffer at interrupt time is the caller's bug (`ipl != 0` skips
`HoldMemory` and fails closed via `extfs_fields_ok() -> paramErr`). App-level async reads/writes
(`ioTrap & kAsyncMask` at IPL 0) with paged-out buffers are legitimate (request type is not
execution context) and call `HoldMemory` normally; bounded `holds`, `async_ipl0_holds`, and
`irq_skips` counters are emitted in `[EXTFS-VM-HOLD]` logs and `[EXTFS-VM-HOLD] SUMMARY` at
`ExtFSExit()` so live runs explicitly show whether either path fired (including when `0`).

Legacy `execute_68k()` unconditionally forced `CR2.SO=1` (68k Supervisor mode) and `gpr(28)=0`
(VBR=0). Under VM-on, when `HoldMemory` touched an unfaulted page (`tst.b (%a0)`), the 68k DR
emulator raised vector 2 (Bus Error) and vectored through `[VBR + 0x08]`. With `VBR=0`, it
jumped to lowmem `[0x00000008]` instead of `ptch 420`'s live page-fault handler, aborting the
guest with `AF0=0001 dsBusError`.

### Contract and exact gating (`ns_execute_68k_should_preserve_vbr()`)

`ns_execute_68k_should_preserve_vbr()` (`SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp:7848`)
preserves the caller's live 68k DR VBR (`gpr(28)`) and privilege mode (`CR2.SO`) **only** when
all of the following hold:

- NewWorld machine profile (`MachineProfileIsNewWorld()`)
- Coherent VM-on active (`ns_coherent_vmon_active`)
- Entered from the 68k DR F-line EmulOp bridge (`emul_op_from_dr_68k_ == true`, set solely by
  `try_fline_emulop_bridge()` passing `preserve_entry_cr = true` to `execute_emul_op()`)
- Caller's live VBR is non-zero, 4-byte aligned, and has a 256-byte table fully within guest RAM

All other callers — native PPC callers, VM-off, pre-StartVM (`VBR=0`), OldWorld, and `newclassic`
— keep the legacy `CR2.SO=1` / `gpr(28)=0` setup.

### Static audit and live witness summary

A full static audit of all 13 `Execute68k` / `Execute68kTrap` call sites
([#3386#issuecomment-7225544285](https://github.com/khawkins98/NewSheep/issues/3386#issuecomment-7225544285),
archived at `/Users/Shared/macemu/dumps/i3386-execute68k-extfs-20261127/STATIC-AUDIT.md`) found
zero reachable privileged 68k thunks under NewWorld Coherent VM-on; the one `Execute68k` site
wrapping `sheepshaver_glue.cpp:25258` is fenced off from NewWorld at line 25243.

Across a 5-arm live witness on `a75191c38` (`extfs-128m`, `extfs-512m`, `appleworks-256m`,
`audio-256m`, `clipboard-simpletext-256m`), **33,034 / 33,034** nested `execute_68k()` calls
entered in User mode with preserved VBR (`from_dr_68k = keep_vbr = keep_user = 1`), with zero
`HLE-REFUSED`, zero `dsPrivErr`, and clean `DSErr` / `POWERDOWN` across all 5 arms.

## 4. Verified `vec 8` disassembly (`ptch 420` at `vbr+0xbce` and `[VBR+0x20]`)

> **Explicit departure from pre-registered rule:** The pre-registered witness in
> [#3386#issuecomment-7225262052](https://github.com/khawkins98/NewSheep/issues/3386#issuecomment-7225262052)
> specified `vec8 > 0 = FAIL`. Live `extfs-128m` and `extfs-512m` arms recorded **2** nested
> `vec 8` (`r6=00000020`, Privilege Violation) dispatches per arm (1 per `HoldMemory` call) at
> `pc68k = vbr + 0xbce` (`0x002e877e` on 128 MiB `--extfs`, `0x0031871e` on 512 MiB `--extfs`),
> followed by 6× `vec 2` (`r6=0000b008`, Bus Error) dispatches at `pc68k = vbr - 0x3274`.
> Accepting these `vec 8` dispatches is an **explicit departure** from that pre-registered rule,
> grounded solely in the runtime M68040 disassembly verified below.

Captured via single-attach read-only `lldb` walk of the live NanoKernel `FlatPageList` + HTAB on
`origin/main` (`2a0a10991`, `v02.28`, Coherent VM-on, 128 MiB, `KDP PA=0x07efe000`,
`SDR1=0x07f0000f`, `LIVE_VBR=0x002e7ae0` -> `PA=0x002ebae0`; independently disassembled with both
`m68k-elf-objdump -D -b binary -m m68k:68040 -EB` and `cstool m68k40`; full dump archived at
`/Users/Shared/macemu/dumps/i3386-execute68k-extfs-20261127/ptch420-vec8-disasm.txt`):

- **Archive note:** the original byte-level `m68k` listings of this section are not reproduced
  here. They are preserved unchanged in the private development archive at
  [`docs/planning/2026-11-27-COHERENT-VM-ON-DESIGN.md` at `0ecba9cf1`](https://github.com/khawkins98/NewSheep/blob/0ecba9cf1a8e68b3d5ed828a939f1d7b5f46c16d/docs/planning/2026-11-27-COHERENT-VM-ON-DESIGN.md).
  The prose below states what each fragment does; nothing in the finding depends on the listing
  text beyond the single instructions named inline.
- **Runtime VBR entries:**
  - `[VBR + 0x08]` (vector 2, Bus Error) = `0x002e7988` (`vbr - 0x158`)
  - `[VBR + 0x20]` (vector 8, Privilege Violation) = `0x002e86f2` (`vbr + 0xc12`), installed by a
    short routine at `vbr + 0xbf4` that loads the handler address (PC-relative), reads the VBR
    with `movec`, stores the address into the vector 8 slot at offset `0x20`, and returns.
- **Entry gate at `vbr + 0xbcc` (`0x002e86ac`), called by `_MemoryDispatch` (`0xa05c`, `vbr + 0x608`):**
  the gate saves `%d7` in `%d0`, then executes `move.w %sr, %d7` (opcode `0x40c7`) at
  `vbr + 0xbce` (`0x002e86ae`). That instruction is privileged on the 68040 in User mode, so it is
  the **deliberate `vec 8` trap**. After the handler returns in Supervisor mode, the gate swaps
  `%d7` and `%d0` back and tests bit 13 of the status register it just read (the Supervisor
  bit). If the caller was already in Supervisor mode it returns straight to `_MemoryDispatch`.
  Otherwise it migrates the return PC from the user stack to the supervisor stack: it reserves a
  longword on the supervisor stack, saves `%a0`, loads the user stack pointer into `%a0`
  (`move.l %usp, %a0`), copies the return PC at `(%a0)` into the reserved supervisor-stack slot
  (post-incrementing `%a0` past it), writes the advanced `%a0` back to `%usp`, restores `%a0`,
  and then returns. The effect is
  that `_MemoryDispatch` always continues in Supervisor mode.
- **`[VBR + 0x20]` Privilege Violation handler (`vbr + 0xc12`, `0x002e86f2`) and elevation branch
  (`vbr + 0xeee`, `0x002e89ce`):** on entry the handler duplicates the stacked SR at the top of
  the frame (`move.w (%sp), -(%sp)`), saves `%a0` and `%d0` on the stack, fetches the stacked faulting PC (at `12(%sp)` after those pushes, with the SR at `10(%sp)`), reads the faulting opcode through it (leaving
  `%a0` = faulting PC + 2), and compares that opcode against `0x40c7` (`cmpi.w #$40c7`). A match
  branches to the elevation branch. That branch copies the saved SR into `%d7` with the trace
  bits cleared, then builds the exact address `vbr + 0xbd0` (the PC + 2 of the gate's trapping
  instruction) with a PC-relative `lea` and compares it with the faulting PC + 2. Only when they
  are equal (the trap came from `vbr + 0xbce`) does it set the Supervisor bit (bit 5 of the high
  SR byte) in the SR saved on the stack; any other origin emulates the SR read without
  elevating. Both paths then branch to `vbr + 0x1004`, which leads to the common `rte` exit at `vbr + 0x1018`. This PC check is
  what makes the gate **PC-authenticated**.
- **Independent confirmations:**
  1. In the `v02.28` ROM's 68k DR emulator (`0x6806ca5c..0x6806ca84`), opcode `0x40c7` is
     explicitly special-cased (`cmplwi cr7, r6, 0x40c7`, branching to the path that loads
     `r6 = 0x20`) to raise `vec 8` unconditionally even before testing `[VBR + 0x20]` against
     the ROM default.
  2. In `HoldMemory`, the code at `vbr - 0x3276` (`0x002e486a`) copies a page address into
     `%a0`, touches it with a byte test (`tst.b (%a0)`), and advances by 4096 bytes per
     iteration, confirming that the 6x `vec 2` events at `vbr - 0x3274` are `HoldMemory`'s own
     per-page touch loop faulting each unfaulted page in.

**Conclusion:** `vec 8` at `vbr + 0xbce` is **VERIFIED** as `ptch 420`'s deliberate,
PC-authenticated User->Supervisor entry gate for `_MemoryDispatch` (`0xa05c`), not an accidental
privilege fault in user-mode nested `execute_68k()`.

## 5. WP3 Stage 6 / `rfi-latch` disposition ([#3386](https://github.com/khawkins98/NewSheep/issues/3386) Item 6) and open follow-ups

- **VM-on `edp-one-page` with Stage 6-aware `rfi-latch` (`mode=one-page`, [#3398](https://github.com/khawkins98/NewSheep/issues/3398)):** Originally
  `ns_wp3.h` refused to combine `edp-one-page` with `rfi-latch` because `#3237` assumed two
  distinct EDP pages (`live_edp != forge_edp`), so Phase B landed with `rfi_latch=off` under
  Stage 6 (+10.93% host instructions on the pre-[#3398](https://github.com/khawkins98/NewSheep/issues/3398) VM-on vs. VM-off work-count A/B at
  `/Users/Shared/macemu/dumps/coherent-vmon-work-ab-20261127/README.md`). Under Stage 6, once
  `ns_edp_stage6_armed` activates (`ns_edp_redirect_live_edp == live_edp`), live and forge EDP are
  the same page, so K6 IPL mirroring and K8 SWI mailbox mirroring are identity no-ops.
  [#3398](https://github.com/khawkins98/NewSheep/issues/3398#issuecomment-7229401819) added
  `ns_wp3_rfi_latch_try_seal_one_page()` (`sealed_edp_live == live_edp`, `k6_enabled=false`,
  `k8_enabled=false`, preserving the legacy `NS_M18_EDP_REDIRECT=1` interlock and explicit `NS_WP3`
  opt-out) and re-certified WP3 at `#3258` breadth under Coherent VM-on (`15/15` live boots PASS,
  archived at `/Users/Shared/macemu/dumps/i3398-wp3-vmon-recert-20261127/README.md`): matched A/B
  `ri_instructions` flat within control spread (`+1.24%` pre-registered `n=2`, `+0.50%` across
  `n=3` vs. `3.31%` control-only spread) with host `ri_cycles` `-1.08%` and `cycles/block` `-3.19%`
  improved in `3/3` pairs, plus `128/256/512 MiB` cold boots, SimpleText, AppleWorks 6.2 (`40,960`
  replacements), 4-leg Coherent VM-on lifecycle (`mode=one-page` on all 4 legs under host
  `NS_M18_GUEST_VM_OFF=0`), and default VM-off `vmoff-two-page` regression (`ipl=1 swi=1`
  unchanged). `rfi-latch` is therefore kept **default ON** alongside `edp-one-page` under Coherent
  VM-on. Unmeasured boundaries: exclusive wall-clock benchmarks, Photoshop 7.0.1 interactive VM-on
  smoke, non-`v02.28` ROMs, and legacy Routed VM-on profiles.
- **Sound-panel harness flap:** The 2-tick Finder/Sound `[APP]` flap encountered during `#3386`
  audio witness attempt 1 (same class as `#3388`) is tracked separately in
  [#3399](https://github.com/khawkins98/NewSheep/issues/3399).

## 6. Standing limits and Phase C gate

- **Witness scope:** The 5-arm live witness exercised `Execute68kTrap()` and `ExtfsVmHoldGuard`
  across 128/256/512 MiB; other `Execute68k` callers outside those workloads are statically
  audited only.
- **Phase C soak gate (COMPLETED 2026-11-29):** The historical soak gate had held Routed Memory
  (`NS_M18_COHERENT_VM_ON=0` / `NS_ARCHITECTURE=routed`) until both `#3386` closed (`2026-11-28`)
  and one week of VM-on soak passed. Phase C retirement of Routed Memory (`NS_ARCHITECTURE=routed`,
  `NS_M18_COHERENT_VM_ON`, `NS_M18_LOWMEM_COHERENT`, narrow-DR1/NK-window split, and
  `ns_m18_vm_shadow_publish()`) subsequently shipped across `#3506`, `#3509`, and `#3510`
  (2026-11-29). Note that `K2` remains required while non-Coherent/non-`v02.28` or Stage 8
  boundaries apply (see [`2026-11-13-CPU-CONTRACT-UNIFICATION.md`](2026-11-13-CPU-CONTRACT-UNIFICATION.md#stage-8-opt-in-irp-one-page-qualification-and-k9-disposition-2026-11-27-3401)).
