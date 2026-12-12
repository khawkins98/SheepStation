# CPU contract unification (WP3 of [#2927](https://github.com/khawkins98/NewSheep/issues/2927)): design

**Status (`origin/main`, updated 2026-11-29):** design written 2026-11-13 for work package WP3 of
[#2927](https://github.com/khawkins98/NewSheep/issues/2927). On live `origin/main`
([`ns_wp3.h`](../../SheepShaver/src/include/ns_wp3.h) and `ppc-jit.cpp`):
- **C4 dispatch thinning:** implemented and **default ON** (`NS_JIT_JUMP_CACHE`,
  `NS_JIT_JUMP_CACHE_ARENA`, `NS_JIT_JUMP_CACHE_ARENA_BCCTR` stage 3c, `NS_JIT_JUMP_CACHE_RAM`,
  and `NS_JIT_JUMP_CACHE_RAM_IR0`).
- **WP3 Phase 1 (`#3116`/`#3220`) & `rfi-latch` (`#3237`):** **default ON** (`no-dec-ipl-copy` when
  `NS_M18_EDP_REDIRECT=0`, `line`, `apply`, `trap-latch`, `rfi-latch`). `NS_WP3=none` is retired/refused
  because interrupt-line handling (`line`) and the Stage 3 shared applier (`apply`) are permanent.
- **WP3-K Stage 6 (`edp-one-page`) & Stage 8 (`irp-one-page`):** `edp-one-page` auto-arms under
  Coherent VM-on (`main_unix.cpp`) and stays opt-in under VM-off; `irp-one-page` (`#3391`/`#3401`)
  is implemented opt-in. Stage 4 (`no-host-latch`), Stage 5, and Stage 7 remain pending/unimplemented.
- Note that Routed Memory (`NS_ARCHITECTURE=routed`) referenced in the historical November notes
  below was retired on `2026-11-29` (`#3509`/`#3510`).

The section below retains the original 2026-11-13 sequencing rationale alongside later per-stage
measurement notes. **Original 2026-11-13 sequencing:** dispatch thinning C4
stage 2, then C4 stage 3
([dispatch-thinning design](2026-11-12-CPU-DISPATCH-THINNING.md#c4-design-inline-jump-cache-in-four-stages)),
land first; WP3 stages 1-3 come after them. **Purpose:** the inventory, the proposed mechanism and
the staged PR list with pre-registered count predictions that WP3 PRs are judged against.
**Retire** when WP3 closes: move this file to `docs/archive/` with a pointer to the result.
Background: [thin-layer principle](../ARCHITECTURE.md#design-principle-as-thin-as-necessary),
[Epicycle decision](EPICYCLE-DECISION.md).

**Corrected after measurement.** The first draft assumed that the guest's own page map joins all
three forged logical pages to the NanoKernel's physical pages. A decode of the guest's page map
(M1, below) showed that this holds for two pages and not for the third, and that one seeding rule
in the draft was wrong. The corrections are made in place and listed in
[Corrections after measurement](#corrections-after-measurement).

**Sources.** The draft was written from `origin/main` at `0adac8c59`; function names below were
re-checked against `origin/main` at `8849701e2`, and line numbers were dropped. Measured input:
four tripwire boots (r1-r4) in
`/Users/Shared/macemu/dumps/epicycle-v2-2886-20261107-f9dg2ajs/lead-20261112-wp2-tripwires/`,
all on one arm: universal 9.2.2 installer CD (read-only) x v02.28 ROM x Coherent Memory x guest VM
off x JIT on, profile `newworld-native-product-v0228`. "To READY" is the tripwire's `when=READY`
table; "to exit" is the `when=exit` table of r2-r4, which ended at the wrapper timeout after about
four minutes of idle Finder. **No tripwire boot includes an application launch, an install or a
guest Shut Down.** The draft and the M1 report are in
`/Users/Shared/macemu/dumps/epicycle-v2-2886-20261107-f9dg2ajs/lead-20261113-wp3-design/`.

**Labels.** VERIFIED: read in the code at the commit above, or a number in a named boot log or
dump. SUSPECTED: inference, not tested. REPORTED: taken from a repo document without
re-deriving it. ESTIMATED: arithmetic on measured numbers. DESIGNED: proposed, nothing measured.
Every count is n=1 per boot on the one arm above unless a line says otherwise.

**Terms.** *KDP* is the NanoKernel's kernel data page. *EDP* is the EmulatorData page that the 68k
emulator uses. *IRP* is the interrupt record page. A *forge* page is a host page that main serves
at a fixed logical address instead of the guest's own page; the *live* page is the NanoKernel's
real physical page. The *arena* is the logical range where the 68k emulator's code runs
(`0x6806xxxx`).

File shorthand: **G** `SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp`, **C**
`.../cpu/ppc/ppc-cpu.cpp`, **X** `.../cpu/ppc/ppc-execute.cpp`, **J**
`.../cpu/jit/aarch64/ppc-jit.cpp`, **MU** `SheepShaver/src/Unix/main_unix.cpp`, **EC**
`SheepShaver/src/machine/exc_core.cpp`, **RP** `SheepShaver/src/rom_patches.cpp`.

## Conclusion

Main's CPU keeps three facts in more than one place and reconciles the copies by hand:

1. **"These logical pages are the NanoKernel's own pages."** The 68k emulator addresses its EDP at
   logical `0x68fff000`, the KDP at `0x68ffe000` and the IRP at `0x68ff4000`. Main serves each from
   a forge host page, keeps the live page separately, and runs ten default-on mechanisms between
   them: one router and nine reconcilers. The guest's own page map sends `0x68fff000` and
   `0x68ffe000` to the live pages (VERIFIED, one dump from another branch, see
   [M1](#m1-result-the-guests-page-map)). It does **not** map `0x68ff4000` at all: the guest maps
   the live IRP only at `0x5fffe000`.
2. **"An interrupt is pending and may be delivered now."** Three host sources, four extra
   guest-visible copies of one of them, the same three-way OR written out at ten sites, and four
   separate re-presentation mechanisms, each added because a pending interrupt was once lost or
   once stormed.
3. **"Enter the NanoKernel handler for exception class X."** One six-register transition (SPRG1,
   SPRG2, SRR0, SRR1, MSR, PC) written out eleven times in three files on the live paths, and
   twice more on dead ones.

**37 non-architectural mechanisms are inventoried; 27 are live on the supported arm**, and those
27 implement the three contracts above: kernel data pages 10, pending-interrupt state 9,
exception entry 8 (VERIFIED by reading; table below).

**Value.** WP3 has no performance value: its stages move about 0.01% of host instructions to READY
(ESTIMATED). Its value is reliability: it would close the stale-copy class of boot wall for the
pages it unifies, and make interrupt re-presentation and exception entry each one tested
function. It does not fix the nested-interrupt cascades or the Cuda/ADB race
([below](#what-it-does-not-close)).

WP3 splits into two tracks with different risk:

- **WP3-D (delivery and pending state):** small, mostly behaviour-neutral refactors that leave one
  pending predicate, one place where a held interrupt is re-presented, and one function that
  applies an exception entry. Applies to every arm. Low risk, low direct value; it builds the
  single seam WP4 needs.
- **WP3-K (kernel data, one view):** under Coherent Memory only, serve the forged logical pages
  from the live pages for every lane, then delete the copiers. This is where the reliability value
  is. For the EDP and KDP the M1 decode says the guest's own translation could serve them; for the
  IRP the design needs redoing.

## How delivery works today (VERIFIED by reading)

**Async interrupts already use SRR0/SRR1.** `powerpc_cpu::check_spcflags()` (C) is the only place
an external or decrementer interrupt is delivered. Under the NanoKernel-supervisor gate (on for
this arm) it calls `deliver_ext_injection_nk()` (G) and then `deliver_pending_dec_exception()` (G).
Each computes the architectural transition with the pure function `ExcEnter()` (EC), writes SRR0,
SRR1 and MSR, and sets PC. The target is not architectural: instead of entering the physical vector
at `0x500` or `0x900` and letting the guest's seven-instruction stub run, the host reads the handler
address from the guest's vector table (`[SPRG3+0x14]` for external, `[SPRG3+0x24]` for decrementer)
and performs the stub's two visible effects itself (`SPRG1 := r1`, `SPRG2 := LR`). `sc`, program
traps, DSI, ISI and FP/AltiVec-unavailable use the same shape. So on this arm main has no "forged
interrupt" in the old SheepShaver sense: the legacy nested-execute entry `sheepshaver_cpu::interrupt()`
returns at its first line, and the `HandleInterrupt()` fall-through writes no guest state on
NewWorld (its `MODE_68K` and `MODE_NATIVE` arms are fenced).

**When delivery may happen.** `ExcDeliveryDecision()` (EC) allows it only when a source is
pending, `execute_depth == 1` and MSR[EE] is set. `check_spcflags()` runs only from the C
dispatcher between JIT blocks and from the interpreter loops, so the restart PC is always a block
start and no JIT block ever delivers. Emitted code only decides whether to return to C: every
chained block entry tests `spcflags & 0x0F` (`emit_entry_spcflags_poll`, J), except blocks in the
ROM DR-emulator range and the arena (`jit_pc_skips_entry_poll`, J), which reach the dispatcher
through their indirect branches. [#2952](https://github.com/khawkins98/NewSheep/issues/2952) (merged) adds one more test, `spcflags & ~JIT_EXEC_RETURN`,
on the not-taken arm of a conditional `bclr`/`bcctr` before it chains.

**How a held interrupt comes back.** Nothing tests "pending and EE" continuously. A host thread
sets the TRIGGER flag when a source asserts; a first poll promotes TRIGGER to HANDLE; a second poll
decides. If that poll finds EE clear or the depth above 1, HANDLE is consumed and the interrupt is
remembered only in its source latch. It is presented again by one of: a kick in `mtmsr` when EE
rises (X), a kick in `rfi` when EE rises (X), a kick after each nested `execute()` returns (four
sites in G), a 60 Hz retry from the tick thread (MU), or a bounded re-arm of HANDLE in the DEC
delivery function (G). The comments at those sites record the boots that needed each one.

**Where the 68k side learns of an interrupt.** The NanoKernel posts a level to its live EDP at
`+0x70` and sets a CR bit in the saved context. The emulator, whose `r31` points at the forge EDP
page, reads the level byte at forge `+0x71` (address codex rows `0x6806d248` and `0x00f24524`). So
the level must be copied from the live page to the forge page before the NanoKernel's `rfi`
returns into the emulator. That copy is row K6. It is where contract 1 and contract 2 meet.

## Inventory

Counts are from r4 unless a range is given; ranges are over r1-r4 to READY and r2-r4 to exit.

### Kernel data: one page kept as two (contract 1)

| ID | Where | What it writes or routes | Who reads it | Tripwire row and count | The other copy | Label |
|---|---|---|---|---|---|---|
| K1 | X `ppc_data_shadow_address`; XLATE aperture `forge-kdp-edp` (registered in X, table in `guest_data_mmu_live.cpp`) | Routes any access to `[0x68ff0000, +64K)` to the forge host page, from any PC, before the guest's translation is consulted | Arena 68k emulator through `r31`; host C++ through `KERNEL_DATA_BASE` | `aperture.forge-kdp-edp.data` 1,166 to READY, 106,257 to exit, every sampled serve unmapped in the paged-MMU shadow. `forge.access.edp_vs_live` 12 hits at 4 sites (`680d0d68`, `680695ec`, `6806d770`, `680ff208`), all differ. Native JIT accesses are not counted | Live KDP `0x0fdfe000`, live EDP `0x0fdff000` | VERIFIED (code, counts). "Unmapped" means never faulted in for KDP and EDP, and genuinely unmapped for the IRP page (M1) |
| K2 | G `ns_m18_irp_alias` (`NS_M18_IRP_ALIAS=1`, set by the profile) | Host `mach_vm_remap`: the 16 KiB granule at `0x68ff4000` in the arena's host view is aliased onto the live IRP; every other lane keeps the forge page | 68k level-2 handler reads PendingInts at `0x68ff4f28` (codex); NanoKernel writes live `0x0fdf4f28` | `forge.access.irp_granule_natmem_vs_emu`: not reached | Forge IRP page. Three neighbouring pages are aliased as collateral ([#2041](https://github.com/khawkins98/NewSheep/issues/2041)); M1 shows those three (`0x68ff5000`-`0x68ff7fff`) do map to the live pages in the guest's map | VERIFIED (code, r4 log). M1: the guest never defines `0x68ff4000`, so K2 aliases a page only forge pointers reach |
| K3 | G `ns_nk_republish_ecb_live` | Once: copies 4 KiB forge EDP over live EDP, then restores the live context block it saved | NanoKernel, at every later context switch | none | Forge EDP | VERIFIED (code, r4 log) |
| K4 | G `ns_vec_gate_vsa_handoff` | Once: moves the AltiVec save-area pointer live `+0x1d8` to forge `+0x1d8` and zeroes the live cell | Emulator Mixed Mode setup at `0x6806dde8` | none | Live EDP `+0x1d8` | VERIFIED (code, r4 log) |
| K5 | G, inside `deliver_pending_dec_exception` | Copies the interrupt-level halfword `EDP+0x70` live to forge, or forge to live, when one side changed | Emulator take decision `0x6806d248` (forge `+0x71`); NanoKernel (live) | `forge.copy.ipl_dec`: changed 0 of 1,678 / 2,254 / 2,318 / 1,750 to READY; 0 of 38,036 / 37,351 / 36,521 to exit | K6 does the same cell | VERIFIED (code, counts, n=4 boots) |
| K6 | X `ns_m18_ipl_mirror_ext_rfi`, called from `execute_rfi` | At the NanoKernel's common restore `rfi` (`0x00f24524`): copies `EDP+0x70` live to forge | Same as K5 | `forge.copy.ipl_rfi`: changed 9,750-10,380 of 915,034-1,044,918 to READY (about 1%); 44,232 of 2,588,449 to exit | K5 | VERIFIED |
| K7 | G `ns_m18_swi_mailbox_publish_layout` | Once: copies the software-interrupt table offset forge `+0x1c8` to live | NanoKernel SetEvent | none | Forge `+0x1c8` | VERIFIED (code, r4 log) |
| K8 | G `ns_m18_swi_mailbox_deliver`, called from `execute_rfi` | At the same `rfi`, when returning to the arena: copies the active software-interrupt level `+0x1d0` and one event slot live to forge | Emulator mailbox read near `0x6806d3e4` | `forge.copy.swi_mailbox`: changed 2,373-3,234 of 478,620-543,788 to READY | Live `+0x1d0` and slots | VERIFIED |
| K9 | G `ns_m18_hwinfo_publish` (three callers) | Copies interrupt-table pointers from the live record into the forge hardware-info record | ROM HardwareInit reads the forge record (per a G comment about the neighbouring VIAIntVect cell) | none | Live record | VERIFIED (code, r4 log); what still reads the forge record after K2: UNKNOWN |
| K10 | X, on every taken program trap: `ns_nk_republish_ecb_live` and `ns_m18_heavy_resume_redirect` (G); `ns_m18_lowmem_alias` at DEC delivery | Re-seeds 68k low-memory words and launch-context fields; installs the low-memory alias | 68k emulator | none | Guest-authored values | VERIFIED that the calls exist. How often they write: not measured (the hook census reports about 600k re-seeds per boot, REPORTED) |
| K11 | Hnfo pending mirror; VIAIntVect publish; `NS_M18_DR_CR2_INJECT` (in `HandleInterrupt`); EDP fast-mem; EDP page-map alias | Earlier attempts at the same reconciliation | - | - | - | VERIFIED off on the arm (each reads an env flag the profile does not set) |
| K12 | `include/edp_redirect.h`, `machine/edp_redirect.cpp` (`NS_M18_EDP_REDIRECT`, [#1620](https://github.com/khawkins98/NewSheep/issues/1620)) | A software "one EDP page" for Routed Memory: redirects every lane's access to the live page and skips K3, K7, K8 | - | - | - | VERIFIED off. Coherent Memory refuses to start with it (`ns_xlate_env_refusal`, MU). Never run with guest VM off (REPORTED, [I1883 review](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1883-EDP-REDIRECT-REVIEW.md)) |

### Pending state (contract 2)

| ID | Where | State | Who reads it | Count | The other copy | Label |
|---|---|---|---|---|---|---|
| P1 | VirtClock DEC latch (`VirtClockDECPending`) | One-shot latch set by the timer, cleared on delivery | Host only | `delivered_dec` 36,521 to exit | - | VERIFIED |
| P2 | G `exc_ext_pending_flag` | OpenPIC output level, held until the guest acknowledges | Host only | `delivered_ext` 42,330 to exit | - | VERIFIED |
| P3 | G `exc_host_irq_input` | Once-per-edge latch set by `SetInterruptFlag` | Host only | `edges=1 consumed=1 deasserts=0` in r2, r3 and r4 | P4 | VERIFIED (count). Whether that one edge matters: UNKNOWN |
| P4 | MU `SetInterruptFlag` and its apply function | The legacy `InterruptFlags` word; a byte at guest `0x3f00+vector`; a one-time write of two cells in the live IRP; OpenPIC input `0x3f` | OpenPIC model reads the low-memory byte as the line level | none | Four representations of the event P3 latches | VERIFIED (code) |
| P5 | C, in `check_spcflags` | TRIGGER flag promoted to HANDLE flag: delivery needs two polls | Dispatcher and JIT entry polls | none | - | VERIFIED |
| P6 | X, C and MU: `g_exc_deferred_ee_edge` | Latch that holds delivery while the PC is inside the patched ROM "EE riser" stub or its reload window | `check_spcflags` | `irq.held_riser_window` 0 with 17,167 checks to READY and 126,881 to exit; `[IRQ-CONSUME] deferred=0 held=0 fired=0` in r2-r4 | - | VERIFIED. A zero over four boots does not bound a rare race |
| P7 | G `exc_native_rearm_used` | Budget for re-arming HANDLE while a native window defers delivery | DEC delivery | `deferred_native=0` | - | VERIFIED unreachable on the arm: the run-mode test is skipped when the route is published, and DEC delivery is entered only with the DEC latch set |
| P8 | Ten sites in X, G, C and MU | The expression "DEC latch OR PIC level OR host latch" written out ten times | - | - | Each site is a copy of the list of sources | VERIFIED |
| P9 | MU, the 60 Hz tick thread | 60 Hz retry: kick the CPU if the deferred-edge latch or the DEC latch is still set | - | not counted | Backstop for the edge kicks | VERIFIED (code). How often it is the poll that delivers: UNKNOWN |

### Applying an exception entry (contract 3)

| ID | Where | Class and handler source | Extra guest writes at the seam | Count to exit (r4) | Label |
|---|---|---|---|---|---|
| D1 | G `deliver_ext_injection_nk` | External; `[SPRG3+0x14]` | K9 | 42,330 | VERIFIED |
| D2 | G `deliver_pending_dec_exception` | Decrementer; `[SPRG3+0x24]` | K5, K9, K10 | 36,521 | VERIFIED |
| D3 | X `execute_syscall` (NanoKernel route and legacy), plus a shim in G | `sc`; live `KDP+0x390` at the time of this table. Since 2026-12-12 the NanoKernel route enters current `[SPRG3+0x30]` with the stub's r1/LR (`NS_EXC_SC_VIA_SPRG3=0` restores `KDP+0x390`) | none; r1 and LR on the SPRG3 route | 1,513,999 | VERIFIED (count measured on the `KDP+0x390` route) |
| D4 | X `execute_illegal` trap branch (three register writers), plus a shim in G | Program trap; `KDP+0x37c` | K10 | 2,371,683 | VERIFIED |
| D5 | X (macro and scalar forms), plan from `guest_dsi_live.cpp` | DSI; `[SPRG3+0x0c]` with a prologue check | DAR, DSISR | not in the tripwire table | VERIFIED (code) |
| D6 | C `guest_isi_apply_plan`, plan from `guest_isi_live.cpp` | ISI; per-ROM recipe | none | not in the table | VERIFIED (code) |
| D7 | C `execute_vec_gated` | FP and AltiVec unavailable; SPRG3 table slots | r1 and LR | not in the table | VERIFIED (code) |
| D8 | G `HandleInterrupt` fall-through | Reached at any HANDLE poll that delivered nothing. On NewWorld: host event pump and an S1a check only | none | not counted | VERIFIED |
| D9 | The EXT branch inside the DEC function; the legacy KDP register-save shim in the DEC function; an older vector-unavailable plan in C; G `sheepshaver_cpu::interrupt()` | Paths for NewWorld with the supervisor gate off, v02.27, or `paravirtual` | - | 0 | SUSPECTED dead on the arm (the EXT branch needs the DEC latch clear inside a function entered only with it set) |

### Timing and placement rules, and context switches

| ID | Where | Rule | Count | Disposition |
|---|---|---|---|---|
| T1 | EC `ExcDeliveryDecision` | No async delivery unless `execute_depth == 1` | `deferred_depth=0` to exit (counted in the DEC function only; the EXT function does not count its depth deferrals) | WP4 |
| T2 | J `jit_pc_skips_entry_poll` | No entry poll in the ROM DR-emulator range or the arena | `irq.delivered_at_arena_pc` 5,536-6,484 and `irq.delivered_other_pc` 5,732-5,950 to READY: half of deliveries have an arena restart PC | WP4 |
| T3 | RP (riser window export) and X (`mtmsr` handler) | The ROM "EE riser" patch raises EE with `mtmsr` before the context reload finishes; P6 then emulates the atomicity the original `rfi` had | see P6 | WP4 |
| T4 | X (`mtmsr`, `rfi`), G (four nested-return sites) | EE-rise and nested-return kicks | not counted | WP3-D stage 2 |
| N1 | G `execute_68k`, `execute_macos_code`, `execute_ppc` | Nested `execute()` from an EmulOp or native op | not counted | Stays (SheepShaver's design) |
| N2 | J (JIT hook) and C (interpreter twin) | The EmulOp F-line bridge, with its admission rule written twice | `[EMULOP-BRIDGE-D1]` non-measurement in r4 | Stays; the doubled rule is noted below |
| N3 | `$AF0` DSErrCode, `_SysError` | No host writer found in G, C, X, MU, RP or `emul_op.cpp`; every site reads or logs | - | Not a forge. VERIFIED by grep of those six files only |

**Count.** Live on the supported arm: K1-K10 (10), P1-P9 (9), D1-D8 (8): **27**. Off or dead on
the arm: K11 (five mechanisms), K12 (one), D9 (four paths): 10. Total **37**. T1-T4 and N1-N3 are
rules and design features, counted separately.

## Which are the same contract, and which stay

**Same contract, implemented more than once.**

- **K2 through K10 are nine reconcilers for the one mapping K1 denies.** Each was added after a
  specific wall (the `edp_redirect.h` header counts thirteen copies, including the off ones). If
  the forged logical pages were the live pages, K3-K8 would have nothing to copy and K9 would have
  no forge record to publish to. K5 and K6 are the closest duplicates: the same halfword, the same
  direction, two seams. *Corrected:* the draft said K2 would become "an ordinary translation". It
  cannot as designed, because the guest has no translation for `0x68ff4000` (M1).
- **P3 and P4 are one event in five places** (a flags word, a latch, a guest byte, two record
  cells, a PIC input). On the arm the latch fired once per boot.
- **P8 is one predicate written ten times** (the tenth, in MU, tests the DEC latch alone). Adding
  the host latch as a source meant editing every site; the comments still say "M7: + host latch"
  at each.
- **T4, P5, P7 and P9 are four answers to one question:** when must a held interrupt be offered
  again? The answer is "when EE rises, when depth returns to 1, or when a source asserts". Today it
  is spread over six kick sites, a two-step flag, a budget and a timer.
- **D1 through D7 are one transition, written eleven times.** Each writes SPRG1, SPRG2, SRR0, SRR1,
  MSR and then PC, from a handler address the host resolved. They differ only in the table slot,
  in whether SRR0 is the next or the current instruction, and in two classes writing extra
  registers (DAR/DSISR; r1/LR).
- **N2** is one admission rule written in the JIT and again in the interpreter. [#2336](https://github.com/khawkins98/NewSheep/issues/2336) was the two
  disagreeing about who bridges depth 1 with the JIT off.

**Distinct, and stay separate.**

- The host sources P1, P2 and (until measured) P3. A one-shot latch and a held level are different
  devices; only the predicate over them should be single.
- Nested `execute()` (N1), the EmulOp bridge (N2), `EXEC_RETURN`, VirtClock: SheepShaver's design,
  listed as staying on [#2927](https://github.com/khawkins98/NewSheep/issues/2927).
- Host-resolved handlers, the depth rule T1, the arena no-poll rule T2 and the riser hold T3. They
  are real departures from hardware, but each needs the architectural vector path first. They are
  WP4.
- K1 for host C++ readers of `KERNEL_DATA_BASE`: a separate, larger audit (the [#1620](https://github.com/khawkins98/NewSheep/issues/1620) plan called
  it T1b).

## The proposed mechanism (DESIGNED)

### WP3-D: delivery and pending state

**One source of truth.** A small pure type in `exc_core`, `ExcAsyncLines`, holds the source bits
(DEC latch, PIC level, host latch) and exposes one function, `ExcAsyncPending()`. Every P8 site
calls it, and no site names a source.

**One re-presentation point.** One function, `exc_async_reconsider()`, sets TRIGGER when
`ExcAsyncPending()` is true. It is called from exactly three places, one per event that can turn
"held" into "deliverable":

1. a source asserts (today's `TriggerInterrupt()`, unchanged);
2. MSR[EE] goes from 0 to 1, tested inside `set_msr_architectural()` (X), the only function that
   writes `regs().msr` after cold start (VERIFIED by grep of X, C and G: one assignment in it, plus
   the cold-start value in C);
3. `execute_depth` returns to 1, tested at the single decrement in `execute()` (C).

This replaces the six T4 sites. The riser special case stays inside call 2 until WP4 removes the
riser patch.

**One delivery function.** `check_spcflags()` keeps its HANDLE arm but calls one `deliver_async()`:
the unchanged `ExcDeliveryDecision()`, the unchanged order (DEC before EXT, for the reason recorded
in the DEC delivery function), one vector lookup keyed by class, then the applier.

**One applier.** `ExcApplyEntry(cpu, transition, class)` is the only code that writes SPRG1,
SPRG2, SRR0, SRR1 and MSR for an exception entry, with PC written last. D1-D7 all call it. It is the
seam WP4 changes: today its first step is "resolve the handler from the guest's table and do the
stub's two SPR writes"; WP4 replaces that step with "PC := the physical vector".

**Invariants a reviewer can check in the diff.**

- **I1, one word.** Emitted code tests only the existing `spcflags` word. WP3 adds no second
  pending word, no new bit in the JIT's poll mask, and no test in emitted code or on the
  dispatcher's fast edge. [#2952](https://github.com/khawkins98/NewSheep/issues/2952)'s not-taken exit and the entry poll therefore see a WP3 kick
  exactly as they see today's, because the kick sets the same TRIGGER bit. [#2951](https://github.com/khawkins98/NewSheep/issues/2951)'s observer mask is
  not involved: new counters sit only in C slow paths behind `ns_ct_on()`.
- **I2, boundary only.** `ExcApplyEntry` runs only where guest state is fully in
  `powerpc_registers`: inside `check_spcflags()` for async classes, inside a bridged instruction
  handler for sync classes. No JIT block applies an entry, and the restart PC is a block start.
  Native SRR moves ([#2942](https://github.com/khawkins98/NewSheep/issues/2942), merged) and SPRG moves ([#2950](https://github.com/khawkins98/NewSheep/issues/2950), open) are safe because those registers
  live in the register file on both sides and delivery never happens mid-block.
- **I3, the law.** After any of the three events above, on the CPU thread:
  `ExcAsyncPending() and EE and depth == 1` implies TRIGGER or HANDLE is set, or the riser latch is
  set. This becomes a law test in `test_exc_chain`.
- **I4, EE writers stay in C.** I3 holds only while `mtmsr` and `rfi` are bridged to their C
  handlers. The dispatch-thinning design already lists native `rfi` and `mtmsr` under "do not do";
  this design depends on that and says so in a comment at `set_msr_architectural()`.
- **I5, skip-poll ranges.** Arena and DR-emulator blocks still have no entry poll. Delivery latency
  there stays bounded by the next indirect exit's flags test (a jump-cache probe, [#2966](https://github.com/khawkins98/NewSheep/issues/2966) and [#2927](https://github.com/khawkins98/NewSheep/issues/2927) C4
  stages 3b/3c, or the C dispatcher) or the next [#2952](https://github.com/khawkins98/NewSheep/issues/2952) exit test. WP3 does not change T2.

**Interpreter lane (`NS_USE_JIT=0`).** It calls the same `check_spcflags()` after every block or
instruction and uses the same `mtmsr` and `rfi` handlers, so WP3-D needs nothing lane-specific.
It is not a clean boot lane (AGENTS.md), so acceptance there is the offline fixtures, not a boot.

**68k DR emulator path.** On the arm the ROM-range DR emulator does not run (`jDR=0`); the emulator
runs in the arena (`jARN` 138.7M blocks to READY). It needs the level byte visible at forge
`EDP+0x71` before the NanoKernel's `rfi` returns into it (K6, a contract-1 item), and no delivery
inside a 68k instruction (T2). WP3-D changes neither.

**Coherent versus Routed.** WP3-D has no memory-model dependence: its guest reads are the vector
table through `nk_kdp_read32`, by physical address, in both. It applies to all arms.

### WP3-K: kernel data, one view

**Target.** For the forged logical pages, every lane (arena JIT code, the interpreter,
`jit_interp_one`, host C++ accessors) gets the bytes of the live page. Then the copiers K3-K9 are
deleted.

**Mechanism for the EDP and KDP under Coherent Memory.** The forge window is an XLATE aperture,
which means "serve flat, do not translate". M1 shows the guest's own page map already sends
`0x68fff000` and `0x68ffe000` to the live pages, and that the hashed page table simply has no entry
for them because main never lets these accesses fault (VERIFIED in one dump; see M1 for its arm).
So the preferred end state is to delete the aperture entry for those pages and let translation
serve them, with the NanoKernel filling the page-table entry on first fault as it does on QEMU.
The fallback, if translation cannot be used, is a second kind of aperture entry, *redirect to a
physical page*. It keeps a single translator (so it does not trip the "competing partial
translator" refusal that blocks K12) and reuses the lookup every lane already performs.

**Seeding at activation.** Before the switch-over, the forge page holds values the live page does
not. The draft reused K12's rule "live non-zero wins, live zero takes the forge word". **That rule
is wrong for EDP `+0x700` to `+0xa58`** (M1): there the forge holds the 68k emulator's own writes
(`+0x720`, `+0x7b4` and the handler table at `+0x7fc`-`+0xa58`), and the live page holds the host's
early seed or pre-init zeros. Stage 6 needs "forge wins in `[+0x700, +0xa58)`", or the seed and
copy order fixed first so the live page receives the emulator's writes.

**The IRP page needs redesign.** The draft gave `0x68ff4000` a redirect entry to the live IRP
frame. The guest does not map `0x68ff4000`; it maps the live IRP at `0x5fffe000`, and the
`0x68ff4000`/`0x68ff4f00` addresses come from pointers in the forge KDP (M1). The question is no
longer how to translate that page but who still follows those forge pointers, and whether they
should be given the guest's own `0x5fffe000` address instead. Not designed.

**Routed (legacy) Memory.** Not ported. Routed keeps its copiers until it is retired; K12 is its
equivalent and stays default-off. This is a cost (see [Value](#value-and-risk)).

**What changes for the JIT.** Arena blocks add the arena host base to the guest address inline,
which is why native accesses to the forge window are invisible to the tripwire today. One view has
to hold there too: either a guard on the window in the arena address former (a few instructions on
every arena data access, a hot-path cost to count before accepting) or pointing the arena's host
mapping of that guest page at the live page. The second is what K2 does, and its 16 KiB collateral
problem ([#2041](https://github.com/khawkins98/NewSheep/issues/2041)) is the reason not to copy it blindly: the EDP page shares a host granule with
`0x68ffc000`, `0x68ffd000` and the KDP page. The QEMU oracle found `0x68ffc000` and `0x68ffd000`
untranslated in emulator context, which refuted a four-page host share for [#1620](https://github.com/khawkins98/NewSheep/issues/1620)
([ledger `1620-OPTION-A-FOUR-PAGE-SHARE-IS-FAITHFUL`](../dev/FALSIFICATION-LEDGER.md)). Which route is
right is open; stage 5 sizes it.

## WP3 and WP4: where the line is

**WP3 ends when every remaining departure from hardware has exactly one owner:** pending state has
one predicate and one re-presentation point; exception entry has one applier whose only
non-architectural act is resolving the handler; under Coherent Memory each unified page has one
copy.

**WP4 is then four changes, each in one named place:**

1. `ExcApplyEntry` enters the physical vector and lets the guest's stub run. This needs the vector
   page intact. Ledger entry `1248-THE-COLLISION-IS-ONE-VECTOR` records that the 68k Toolbox trap
   table overlaps seven exception vectors in the shared low page. Under Coherent Memory low memory
   starts at physical `0x4000` (VERIFIED in the M1 dump), so the physical vectors are probably
   intact after S1a activates (SUSPECTED). WP4 starts by measuring it.
2. Remove the EE-riser ROM patch and run the NanoKernel's own `rfi` tail; P6 and T3 go with it.
3. Allow polls inside the arena (T2), once a real vector entry is shown to preserve the CR field the
   68k handlers carry.
4. Raise program exceptions for illegal and privileged instructions instead of the lenient paths.

WP4 also owns the depth rule T1 and anything about *when* a source asserts.

### WP4 return-context witness, 2026-11-23

[PR #3275](https://github.com/khawkins98/NewSheep/pull/3275), landed as `4145ef2f9`, adds the default-off
`NS_WP4_EXT_CONTEXT=1` witness. Within a sampled sustained physical EXT, it joins retired
full-switch scalar operands and the physical host words actually used, both KDP and TCB
publications of a late replacement, final PC/SP loads and the immediate committed RFI. A matched
receipt identifies that final ContextBlock and those PC/SP suppliers; it does not establish
execution after commit.

**VERIFIED on the diagnostic arm:** Mac OS 9.2.2 / exact v02.28 / Coherent Memory / guest VM off /
private installed productivity-disk clones, JIT with `NS_JIT_INTERP_RANGE=00f24450-00f24900`
forced in both control and armed runs. Each pair used one binary, native NVRAM, sustained EXT and
arena polls; only the context observer differed. All four lifecycles below passed with authentic
shutdown, emulator exit 0 and clean DSErr.

| Candidate | Control changed destinations / context receipts | Armed late matches / unmeasured receipts | Evidence |
|---|---|---|---|
| Original `0a5ae4fb2` | 76 / 0 | 9 / 93 | [Original result](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7086234621) |
| Integrated `1ddb4dfe0` | 80 / 0 | 1 / 127 | [Final result](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7092903932) |

Each cell is n=1. The final armed run had 155 changed-destination samples and reached the observer's
128-receipt cap; samples after the cap are outside its coverage. Both armed runs matched the same transition
shape, with zero complete mismatches. These are coverage counts, not a performance comparison or
proof of other transition shapes. Direct full-switch, MSR provenance, post-commit execution, DEC
return state and unforced JIT operands were **UNMEASURED in these forced-range pairs**.
The normal-JIT follow-up below supplies a separate, bounded operand result. WP4 default promotion remains on hold
in [#3256](https://github.com/khawkins98/NewSheep/issues/3256).

[Final qualification](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7093576318)
records exact-head independent re-review, task-observer 13/13, plain JIT 1,456/1,456, portable
machine CI 170/170, offline e2e 3,545 passed / 27 skipped and tool aggregate 2,553 tests / 16 skipped.
The final gate receipt has equal measured source endpoints, and its binary file observations match
both diagnostic launches' build IDs. Evidence is retained under
`/Users/Shared/macemu/dumps/i3275-landing-20261123/`; the original packet remains under
`/Users/Shared/macemu/dumps/i3256-wp4-context.hknyIeN7/`.

### WP4 native return-context qualification, 2026-11-23

[PR #3283](https://github.com/khawkins98/NewSheep/pull/3283), source `1c61cea731`, merged as
`106514f1ac`, extends the context witness to the ten pinned native scalar accesses. It observes
the actual serving pointer, effective address and value after the original native access,
with code-cache allocation, flush-generation and fault-retry custody. It does not manufacture an
architectural PC for a native block. The real Mach recovered-store fixture and a killed
fault-notification mutant check retry refusal; split accesses, MMIO and EDP variants remain
unexecuted fixture cases.

**VERIFIED on the normal-JIT arm:** installed universal Mac OS 9.2.2 / exact v02.28 /
Coherent Memory / guest VM off / fresh private productivity-disk clones. No forced interpreter
range or guest-data-MMU override was used. All four runs used one frozen binary, typed native
NVRAM, sustained EXT and arena polls. A omitted the context observer; B added only
`NS_WP4_EXT_CONTEXT=1`. Each run passed its lifecycle with authenticated CUDA powerdown, emulator
exit 0 and clean DSErr.

| Run | Changed-destination samples | Late-replacement matches | Unmeasured context receipts |
|---|---|---|---|
| A1 | 121 | Observer off | Observer off |
| B1 | 55 | 9 | 46 |
| A2 | 117 | Observer off | Observer off |
| B2 | 57 | 6 | 51 |

All 15 matches have `native_steps=3ff`, `interp_steps=000`, `native_seen=3ff`, with no native
refusal. Actual PC/SP loads and both ContextBlock publications join the immediate committed
RFI at `00f24524`; independent raw-log review checked the changed initial destination as well.
These are repeated observations of the late-replacement shape, not 15 distinct tasks or proof
of every restored register. Neither armed run reached the 128-receipt cap. All 97 unmeasured
receipts stopped at step 0 with no native steps seen or refused: their transition shape is
**unclassified**, not evidence of a direct full-switch. No complete mismatch was observed.

The binary SHA256 is `cb07900995b160aad39cd31842c0cb12d592300bea4bac9974078038389f7b8b`;
its loaded-image build ID is
`macho-loaded-v1:0c886e33b06d067e9d48f9fded9553ebe5d085ae7a9a7eacc9fd3489a30a80a8`.
The source disk SHA256 is `d8ee850c922ad576835ed04a66d40b5d10f8f05b1818d61981eb4a70dd2dab75`.
The merged main and measured candidate have identical `SheepShaver/src` trees. Exact-head
qualification includes task-observer 14/14, plain JIT 1,456/1,456, offline e2e 3,545 passed /
27 skipped, tool aggregate 2,601 executed / 16 skipped, green executed PR checks and independent
source and raw-live review. Skipped checks remain unmeasured. Functional outcomes were retained
with host-load records; this is not a timing or observer-overhead comparison.

The [registered result](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7096307546)
and raw leases, logs, scorer and independent review are retained under
`/Users/Shared/macemu/dumps/i3256-native-context-20261123.db8HddOc/native-live/`;
source gate receipts are under the same packet's `implementation/final-gates/`.
Direct full-switch restoration, MSR provenance, execution after the immediate commit, DEC
return integrity and complete poll-site coverage remain **UNMEASURED**. Sustained EXT and arena
polls remain opt-in; this result does not establish the default-promotion acceptance criteria.

### WP4 AppleWorks context reachability, 2026-11-23

**VERIFIED, separate n=1 application result:** installed universal Mac OS 9.2.2 / exact v02.28 /
Coherent Memory / guest VM off / a fresh private productivity-disk clone / normal JIT. The
[registered journey](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7097548308)
used the same frozen `1c61cea731` binary and source master identified above, with maintained
harness `4c037a972f` and authenticated typed native NVRAM. Sustained EXT, arena poll and context
observation were enabled. The maintained harness also requested `NS_M18_NK_WINDOW_SPLIT=1`
(resolved off by the Coherent Memory architecture receipt) and `NS_ADB_KEY_TRACE=1`; no
`NS_GUEST_DATA_MMU`, forced interpreter range or follow observer was used.

The application lifecycle passed independently of context reachability: 40,960 replacements,
1,889,989 saved-document bytes read back from the stopped disk, all 1,290 ADB keys delivered,
zero overflow, clean DSErr, authentic guest Shut Down and emulator exit 0. Native OWNER and
stopped-store witnesses passed. Exact owned-process stop had a conservative monotonic upper
bound of 234.640 seconds within the registered 360-second limit. Canonical load records contain
one pre, 40 during and one post sample; the INVADED result remains functional context, with no
speed or broader reliability claim.

Independent raw review confirmed six complete native late-replacement matches through immediate
RFI `00f24524`: native/seen masks `3ff`, interpreter/refusal masks zero, with actual PC/SP and
TCB/ContextBlock joins. The other 83 receipts have step zero and no native steps seen or refused;
they remain **unclassified**. There were zero direct matches, zero complete mismatches and no
cap. This one workload does not establish direct-path unreachability, MSR or DEC integrity,
post-commit execution, complete poll-site coverage or default-promotion readiness.

The [reviewed result](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7097746311),
raw leases, original logs, source/binary identities, app readback, native store and deadline/load
records are indexed under
`/Users/Shared/macemu/dumps/i3256-aw-context-20261123T105048/RESULT-INDEX.json`.
`independent-raw-review.json` records the separate review; the unchanged preparation seal and
separate 106-file result seal preserve the single attempt without retry or extension.

### WP4 native path-census candidate qualification, 2026-11-23

**VERIFIED lifecycle and partial SP-serving evidence, n=1; overall observer UNMEASURED.**
The [registered r3 trial](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7102867966)
measured the then-unmerged [PR #3293](https://github.com/khawkins98/NewSheep/pull/3293) candidate,
source `31bd4ae0edb142fa392b39aab2248be1372601d9`, binary SHA256
`3c78e7e48a85d2b7906c200766befb6535fb01363d0fd6fc85c9bc727108be91`.
This is candidate evidence, not a shipped-census qualification. The arm was normal JIT /
installed universal Mac OS 9.2.2 / exact v02.28 / Coherent Memory / guest VM off / fresh private
productivity clone from the `d8ee850c...` source master identified above. Sustained EXT, arena
polls, `NS_WP4_EXT_CONTEXT=1` and `NS_WP4_EXT_PATH_CENSUS=1` were enabled, without a forced range,
MMU or follow override.

Finder READY, authentic CUDA Shut Down, exit 0, clean DSErr, typed native-NVRAM OWNER and valid
stopped-store witnesses passed. Exact owned emulator/wrapper terminal absence and joined creator,
child and relay custody passed. The observed monotonic stop upper bound was **94.773125 seconds**
within the registered 300-second operational bound, with no extension or retry. Canonical shared
functional load was INVADED: 17 during samples, 15 inside the observed guest lifetime. This
qualifies the bounded lifecycle, with timing unqualified.

Independent raw review counted **576 sampled physical EXT entries and 128 retained PATH receipts**:
six original native late-replacement matches (`3ff`, interpreter/refusal masks zero) and 122
unknowns. Every PATH row has `seen=4`, `scope=1`, `refused=0`, `saturated=0`: only the common SP
load was captured. Its actual serving EA `0fdfe004` equals liveKDP+4, and the loaded value equals
the context-close committed `resume_sp`; that address is not itself SP. This aggregate supplier
join relies on the frozen native access/owner/depth/cache/fault custody and actual committed
PC/SP wiring, with retained mutation controls. It is not an independent external RFI-SP trace
or mapped-code attestation.

No complete three-load fast join was captured. The context cap of 128 and 28 retained
context-cap-unmeasured sequences leave **overall observer and every phase-zero qualification
UNMEASURED**. The six late matches remain bounded positive observations. Missing PC loads and
step-zero unknowns do not establish nonexecution or direct/fast-path unreachability; task identity,
return-MSR provenance, later execution, complete poll-site coverage and default promotion remain
unmeasured. No parser repair was made; unchanged scorer replay matched the retained result.

The earlier registered v2 attempt remains a separate consumed prelaunch failure: its APFS guard
queried a directory unsupported by this host's `diskutil`, before any media clone or guest launch.
The r3 correction queried the real `/System/Volumes/Data` mount after source/destination/mount
device equality; actual host query and tiny owned-file `cp -c` controls passed before the fresh
registration. Those controls do not attest physical block sharing or add a guest result.

The [reviewed result](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7103279469)
links the permanent evidence root
`/Users/Shared/macemu/dumps/i3256-native-context-20261123.db8HddOc/direct-reachability-next/`:
[ended summary](/Users/Shared/macemu/dumps/i3256-native-context-20261123.db8HddOc/direct-reachability-next/live-census-r3-ended-summary.json),
[ended proof](/Users/Shared/macemu/dumps/i3256-native-context-20261123.db8HddOc/direct-reachability-next/live-census-r3-ended-proof.json)
and [independent raw audit](/Users/Shared/macemu/dumps/i3256-native-context-20261123.db8HddOc/direct-reachability-next/r3-independent-native-audit/REPORT.md).
Raw leases/logs, native store, frozen scorer and load/stop records are in
`live-census-31bd-20261123T133759-r3/` there. The audit verified all 43 unchanged input hashes and
91 ended-result hashes; the ended index SHA256 is
`79a8f665b1df9808c8f4d0d7acd5aaaa69b531ea0ab5d1389ab266135506cad5`.
WP4 defaults remain unchanged.

### WP4 live program-exception comparisons & application-workload census, 2026-11-27..28 ([#3256](https://github.com/khawkins98/NewSheep/issues/3256))

- **Criterion #3 (`NS_WP4_PROGRAM_EXC=illegal,privileged`):** Both `illegal` (Mac OS error type 3,
  [native v4](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7140031889) and
  [QEMU `mac99` schema-3 `stop=continued`](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7132778595),
  archived at `/Users/Shared/macemu/dumps/i3256-schema3-live-20261124/`) and `privileged` (Mac OS
  error type 7,
  [native v2](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7155335641) and
  [QEMU `mac99` schema-3 `stop=continued`](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7224436300),
  archived at `/Users/Shared/macemu/dumps/i3256-privileged-qemu-20261127/`) now have audited live
  native + live QEMU `stop=continued` structural-entry comparisons (`wp4_program_compare.py`
  verdict `STRUCTURAL-ENTRY-COMPARED-BACKING-UNMEASURED`, `resolved_handler_pc=00f14700`,
  `modal_error_comparison=matched-type-3` for `illegal` and `matched-type-7` for `privileged`,
  cross-cause refusals `rc=2`). Comparator non-claims remain explicit and unmeasured:
  `target_backing`, `physical_700`, `prefix_retirement`, `handler_completion`, `return_msr_policy`,
  `guest_health`, `qemu_guest_vm_policy`, and `same_run_custody=external-required`.
- **Post-`#3394` application-workload arena-poll + DEC-frame census (2026-11-28):** On clean
  `origin/main` `0f97cc3037c6bb81f906338a213d37627f21ef90` (binary SHA-256
  `9bcea6e41a3b4cf8894a4d8860d4bc73d69a85884409293ae2416699470128d5`, `v02.28`, Coherent Memory,
  256 MiB, VM-off, `slot1`, private APFS clones), a
  [pre-registered](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7242601087)
  census ran `NS_WP4_EXT_TRIAL=sustained NS_WP4_ARENA_POLL=1 NS_WP4_DEC_FRAME=<nonce>` across
  two full Mac OS 9.2.2 application workloads:
  - **AppleWorks 6.2** (`nonce=a1b2c3d4e5f60708`, `shared`): PASS (`EXIT=0`, `40,960`
    replacements, `1,889,987 B` readback, `AF0=0000`, `CUDA POWERDOWN`, `ss-fastpath.py` LIVE,
    PNG verified); `191,252` arena EXT (`0` guard_failed, `0` unrouted) + `2,596` arena DEC
    across **8/13** listed sites; `293 same-context`, `103 different-destination`, `0`
    state-mismatch; `59` DEC-frame ends (`58 same-context-immediate-commit-observed`,
    `1 unmeasured: changed-or-unreadable-context`) across **8** sites.
  - **Photoshop 7.0.1** (`nonce=1020304050607080`, `exclusive`): PASS (`EXIT=0`, `18.69s,
    flushes=0`, `AF0=0000`, `CUDA POWERDOWN`, `ss-fastpath.py` LIVE, PNG verified); `236,089`
    arena EXT (`0` guard_failed, `0` unrouted) + `2,408` arena DEC across **8/13** listed sites;
    `298 same-context`, `84 different-destination`, `0` state-mismatch; `59` DEC-frame ends
    (`59 same-context-immediate-commit-observed`, `0` unmeasured) across **8** sites.
  - **Convergence & DEC raw differences:** Idle Finder (`#3394`), AppleWorks 6.2, and Photoshop
    7.0.1 all exercised the exact same **8/13** listed sites (`6806c4f4`, `6806e1a0`, `68067f40`,
    `68067640`, `680a73a8`, `68068740`, `68060c60`, `68066080`), while the same **5/13** sites
    (`680b37c0`, `68084158`, `680a9a28`, `68063d70`, `680b02f0`) compiled with zero EXT and zero
    DEC deliveries. Across all 118 DEC-frame `event=raw-differences` rows, `gpr_mask`, `lr_xor`,
    `ctr_xor`, and `msr_xor` were zero in **118/118** rows; only `cr_xor=00800000` (CR2 hint) and
    `xer_xor=00000100` (NanoKernel return-tail XER bit, `#3251`) varied.
  - **Disposition:** Raw DEC-frame differences carry no DEC register-preservation policy without
    an independent DEC oracle (`register_policy=unmeasured`), and 5/13 listed arena sites remain
    unhit at runtime; **WP4 stays opt-in**
    ([results on #3256](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7242719808),
    archive `/Users/Shared/macemu/dumps/i3256-wp4-app-census-20261128/`, zero `.dsk`/`.bin`).

### WP4 follow-observer qualification, 2026-11-23

**VERIFIED, n=1:** installed universal Mac OS 9.2.2 / exact v02.28 / Coherent Memory /
guest VM off / fresh private productivity-disk clone / normal JIT. The
[registered follow4 lifecycle](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7098659903)
used source `60e46be828c380ee9965b46d85d787d775206b5a`, landed in
[PR #3284](https://github.com/khawkins98/NewSheep/pull/3284) as `9e326434f599` with an identical
`SheepShaver/src` tree. The binary file SHA256 was
`92ef4f9171982d023af6c1464ff64f752645d4c242fbbfdefed76a71b2c5bdb4`.
Sustained EXT, arena polls and `NS_WP4_EXT_FOLLOW=4` were enabled, with no context observer,
forced range or engine override. Finder READY, authentic guest Shut Down, exit 0, clean DSErr,
typed native-NVRAM OWNER and stopped-store qualification passed; the source master identified above
was unchanged.
Shared admission and canonical load records make this functional, timing-unqualified evidence.
The 14 during samples reported INVADED; that does not void this registered functional result.

Independent raw review confirmed **553 sampled physical EXT entries, 440 ordered completed
follow chains, 1,696 boundary rows and zero incomplete follows**. Each completed chain joins the
observed handler, committed RFI and its `same-context` disposition to follow begin, ordered
boundaries and end.
The endings were 418 `limit` with signals `000`, three `exception-entry` with `101`, and 19
`exception-entry` with `001`, ordered as SRR0 change / SRR1 change / EE drop. Thus simultaneous
SRR0 change and EE drop were retained. No live SRR1 change was observed; other combinations
remain fixture coverage.

These ending labels and register signals do not identify an exception vector or cause. Native
follow reports C-dispatch boundaries, misses directly chained blocks and can miss identical SRR
rewrites with EE already clear. Its zero opcode placeholder authenticates no instruction word;
these samples do not establish whole-handler instruction histories or wider handler coverage.
File/launch identities are not independent loaded-memory attestation. WP4 defaults remain unchanged.

The [reviewed result](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7099168063),
raw leases/logs, unchanged sealed scorer, native store and load records are retained under
`/Users/Shared/macemu/dumps/i3256-native-context-20261123.db8HddOc/follow-nits/final-live/`;
`../final-live-independent-review.json` records the independent review. The owned guest and wrapper
were absent at terminal readback. No retry, extension or parser repair occurred.

### WP4 DEC raw-frame qualification, 2026-11-23

**VERIFIED lifecycle and complete raw records, n=1; DEC integrity UNMEASURED.** The
[registered capture](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7103781626)
used normal JIT / installed universal Mac OS 9.2.2 / exact v02.28 / Coherent Memory / guest VM off /
a private APFS productivity clone from the source master identified above. Frozen source was
`d742132231f931bc6c9bbac6c5a4d85f761b8f93`; binary SHA256 was
`9509687dd93ffc481a8b65baf84175755537beb225b72ebe2e3c252507fd03c0`.
Sustained EXT, arena polls and a fresh `NS_WP4_DEC_FRAME` nonce were the only WP4 overlays;
no forced range or entry-policy override was used. This observes existing published DEC delivery.

Finder READY, authentic CUDA POWERDOWN, exit 0, clean DSErr, typed native-NVRAM OWNER and
independently decoded valid stopped Store passed. Exact live/completed lease and original/copied
log custody passed; owned wrapper 37148 and emulator 37416 were absent. The completed lease
interval was 76 seconds, within the registered 300-second guest bound plus 15-second dump grace,
without extension or retry. Canonical load was QUIET with 13 samples and maximum internal gap
6 seconds: functional evidence, timing unqualified. Native authority is the maintained typed
admission/transport, not a separately serialized creator-PID lifetime chain.

Independent raw-bank review reproduced **44 complete records across eight identified delivery
sites: 42 same-context and two readable changed-context records** (sequences 27 and 36).
Both changed records switched TCB/ContextBlock and returned from interrupted `68066080` to
committed `500d3ea8`; their restoration provenance remains UNMEASURED. All 44 actual RFI records
used the fast path at `00f24524` (`4c000064`); the observed current-SPRG3+`0x24` supplier selected
handler `00f13200`. Five sites reached their per-site quota of eight. Raw integer-bank/XOR
differences remain uninterpreted; no EXT preservation rule is imported to score DEC.

Complete raw records are not integrity passes. Actual-cause QEMU DEC policy, preservation/integrity,
changed-context restoration, live slow-RFI coverage, whole-handler or later execution, and all
13-site arrival/eligibility denominators remain **UNMEASURED**. Unseen sites are not measured
zero arrivals. Defaults remain unchanged. Historical exact-d742 task-observer 14/14 and CI GREEN
are source-specific; this result does not qualify the later `ba5b4f1d` current-main integration.

The [reviewed result](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7103935405)
and [independent audit](/Users/Shared/macemu/dumps/i3256-native-context-20261123.db8HddOc/dec-live-preparation/capture-v2-ended-independent-native-audit/REPORT.md)
retain the limits alongside the earlier [EXT path-census result](#wp4-native-path-census-candidate-qualification-2026-11-23).
Raw leases, logs, frozen scorer, native store and load receipts are under
`/Users/Shared/macemu/dumps/i3256-native-context-20261123.db8HddOc/dec-live-preparation/capture-v2/`.
All 46 inputs remained unchanged; the sibling
[87-file ended index](/Users/Shared/macemu/dumps/i3256-native-context-20261123.db8HddOc/dec-live-preparation/capture-v2-ended-artifact-sha256.json)
has SHA256 `f23048449f3a8c40332eba23a6b05b1753d065aefc6692be959c203ee63c34a2`.
Unchanged scorer replay matched. The audit corrected its own constant-serial assumption to the
actual nonzero-serial contract, retaining that failed assertion; no production or parser repair occurred.

### WP4 integrated DEC raw-frame qualification, 2026-11-23

**VERIFIED integrated-candidate lifecycle and raw records, n=1; DEC integrity UNMEASURED.**
The [separately registered capture](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7105454122)
used normal JIT / installed universal Mac OS 9.2.2 / exact v02.28 / Coherent Memory / guest VM off /
a private productivity clone. Candidate `ba5b4f1dcb7d74aca52ab934e482487e42e0a80b` integrated
current-main EXT census and the DEC recorder; [#3295](https://github.com/khawkins98/NewSheep/issues/3295) landed it as `17becf85`. Its binary SHA256 was
`13506a56de65a6a028e8bab1b353ebb8a4ec71853efa4a5c2e2ece3ca7ffd75c`.
Exact-candidate task-observer passed 14/14, including plain JIT 1,456/1,456, score 100;
canonical exact-head CI was GREEN before merge. All 18 changed files match the merged source.
These are candidate-build observations, not a separate merged-main build or lifecycle.

The completed lease interval was 76 seconds within the registered bound, without extension or
retry. Authentic POWERDOWN, exit 0, clean DSErr and typed native-NVRAM OWNER/valid stopped Store
passed; wrapper 97442 and emulator 97687 were absent. Canonical load was QUIET: 13 samples,
maximum internal gap 6 seconds. Timing remains unqualified.

Independent raw review reproduced **47 complete same-context records across seven delivery
sites**, all using actual fast RFI at `00f24524` (`4c000064`). The current-SPRG3+`0x24` supplier
selected handler `00f13200`. All 32 GPRs, LR, CTR and MSR had zero entry/return XOR in these records;
CR XOR was `00800000` in 30 records and zero in 17, while XER XOR was `00000100` in 28 and zero
in 19. These are uninterpreted differences, not preservation-policy scores. The historical
44-record capture above remains separate evidence; its two changed-context records are not
observations of this integrated binary.

The [reviewed result](https://github.com/khawkins98/NewSheep/issues/3256#issuecomment-7105787507)
and independent audit are retained under
`/Users/Shared/macemu/dumps/i3256-native-context-20261123.db8HddOc/dec-live-preparation/`:
`capture-v3/`, `capture-v3-independent-oracle-audit/REPORT.md` and the sibling
`capture-v3-ended-artifact-sha256.json`. All 22 inputs and 55 ended artifacts remained unchanged;
the ended index SHA256 is `c746e6d3251073c87e685d95bf411e1fd53494bd9f827b9284f61f55e270f6f6`.
Unchanged scorer replay matched. File identity is not loaded-memory attestation.

Actual-cause QEMU DEC policy, DEC integrity, physical-vector `0x900` delivery, changed-context
restoration, live slow RFI, whole-handler/post-commit execution, all 13-site arrival/eligibility
coverage and performance remain **UNMEASURED**. Quotas limit retained detail; unseen sites do
not establish zero arrivals. Defaults remain unchanged and [#3256](https://github.com/khawkins98/NewSheep/issues/3256) stays open.

### WP4 remaining-vector dispositions, 2026-11-23

**Decision: defer physical-vector trials for the classes below; preserve their current
routes.** This is the per-class disposition allowed by
[#3256](https://github.com/khawkins98/NewSheep/issues/3256), inspected against main `66bc19d8d`.
It does not promote sustained EXT or qualify the separate live program-exception experiment.
The supported arm is installed universal Mac OS 9.2.2 / exact v02.28 / Coherent Memory /
guest VM off / private productivity disk.

Resolving a handler and reproducing its entry stub on the host is different from executing
that stub at its physical PowerPC vector. The existing WP4 delivery-time physical-vector
observation covers EXT `0x500`; it cannot qualify another class. Decoding the static v02.28
ROM templates establishes the SPRG3 slot offsets below, but does not observe the live RAM
vector at delivery.

| Class | Current behavior, verified from source | Deferred trial and required evidence |
|---|---|---|
| DSI, `0x300` | The canonical data-fault route authenticates the current table, handler prefix and realm, then stages DAR/DSISR and the resolved handler (`guest_dsi_live`, `ppc-execute`). `NS_GUEST_DATA_MMU=0` does not disable production canonical arming. | Obtain a genuine guest translation/protection fault; authenticate the actual vector and SPRG3+`0x0c` supplier, then compare cause, DAR/DSISR, SRR state, stub, handler and retry with QEMU. |
| ISI, `0x400` | The authenticated instruction-fetch fault stages the recipe's resolved handler (`guest_isi_live`, `ppc-cpu`), under its instruction-MMU/shadow/packed or narrower XLATE authority. | Observe a genuine IR-on fetch fault, its vector and SPRG3+`0x10` supplier, then the same-arm QEMU entry/return. An IR-off absence cannot qualify ISI. |
| Alignment, `0x600` | Shared `ExcClass` has no alignment member; the multiple-load/store alignment check is commented out. This does not characterize every access form. | Establish an exactly trapping instruction and cause on QEMU, implement/authenticate its real producer in both engines, and observe the vector and SPRG3+`0x18` slot. Unaligned access alone is insufficient. |
| FP unavailable, `0x800` | The working default-on lazy FP gate authenticates SPRG3+`0x20`, reproduces the stub's r1/LR effects and applies its handler directly (`vec_unavailable_nk`, `execute_vec_gated`). | Preserve lazy FP. Observe the physical RAM stub at a real FP-disabled instruction, then compare stub/handler/RFI/retry and restored context with QEMU. Historical low-page collision comments do not prove current Coherent Memory unusability. |
| SC, `0xc00` | The supervisor syscall route resolves live KDP+`0x390`, invokes its shim and applies the resolved entry with SPR saves (`execute_syscall`, `ExcInjectSyscall`). | First authenticate current SPRG3+`0x30` and compare its target with KDP+`0x390`; do not assume the System table in every context. Then join an ordinary guest syscall through the actual stub, handler and return against QEMU. |
| Trace, `0xd00` | Shared `ExcClass` has no trace member. No architectural trace producer was identified in the inspected dispatch paths; whole-tree absence is not established. | Obtain an authentic guest-controlled tracing stimulus, QEMU entry/next-PC semantics and delivery-time vector/SPRG3+`0x34` identity. Diagnostic PC tracing is not architectural trace delivery. |

Existing traffic is positive, rather than an absence argument: the retained [#3275](https://github.com/khawkins98/NewSheep/issues/3275) armed
lifecycle reports FP `delivered_fp=46328`, `nested=103`, and SC `delivered_sc=228179`.
Those counters do not establish physical-vector execution or complete returns.

**Depth and source ownership stay deferred.** `ExcDeliveryDecision` and the physical trial
guard restrict asynchronous delivery to outermost execute depth one. FP's synchronous
nested counter does not qualify nested physical async delivery. Before widening depth,
join authentic nested entry/return ownership. Before changing source assertions, join the
guest device source, host receipt/PIC level, vector, IACK/EOI and deassertion; the `with_pic`
latch mirror is not independent common-source identity. Do not manufacture either witness
by writing host/guest pending state.

**Static return remains parked within the measured scope.** The same-image stock/treatment
SimpleText lifecycles on this product arm recorded zero committed static RFI and patched-riser
mtmsr visits through READY, shutdown and exit. Relocated RFI advanced in every interval
(stock cumulative 2,863,232 / 5,357,005 / 5,418,756; treatment 2,882,085 / 5,336,808 / 5,399,200).
The witness counts after MSR commit for mtmsr and after MSR/PC commit for RFI, not JIT block entry. This does not prove
permanent product unreachability, and guest VM-on (the [#3459](https://github.com/khawkins98/NewSheep/issues/3459) default) was not measured. The
opt-in native-return plan [#3236](https://github.com/khawkins98/NewSheep/pull/3236) was closed
unlanded on 2026-11-28; its branch `khawkins98/i3117-native-return-plan` (`02970d1fb`) keeps the
offline plan and fixtures. Revisit only when authentic static ingress and a joined nesting-store,
RFI/state and pending-edge witness exist; retain the shipping ROM policy. The tail coordinate
is registered in [`addresses.tsv`](../newworld-boot/addresses.tsv) (`[0x503244d4,0x50324528)`).

Source owners: [exception classes and depth](../../SheepShaver/src/include/exc_core.h),
[DSI](../../SheepShaver/src/kpx_cpu/guest_dsi_live.cpp),
[ISI](../../SheepShaver/src/kpx_cpu/guest_isi_live.cpp),
[FP entry](../../SheepShaver/src/include/vec_unavailable_nk.h),
[opcode execution](../../SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp).
Evidence: `i3275-landing-20261123/jit-B/runner/boot.log` (FP and SC exit counters),
`i3117-return-commits.D59rjB/simpletext-auth-{A,B}/emulator.log` and
`return-commit-witness.patch` under `/Users/Shared/macemu/dumps/`.
The static decoded ROM is `i2403-loaded-owner-20261015/rom/v0228.decoded.rom`, SHA256
`7d40a03654aadaec731e98ae797b219f613284cb54ac7722b6c03aaa3f9f6fb7`.
No new guest trial accompanies these deferrals.

## M1 result: the guest's page map

**Answer (VERIFIED, n=1 dump):** the guest's own page map sends the KDP and EDP logical pages to the
live pages, and does not map the IRP logical page at all.

| Logical page | Guest page-map entry | Physical, by the guest's map | Verdict |
|---|---|---|---|
| `0x68ffe000` KDP | page 9 of a 10-page range from `0x68ff5000` | `0x0fdfe000` | live page |
| `0x68fff000` EDP | single-page entry | `0x0fdff000` | live page |
| `0x68ff4000` IRP | none (falls in the segment's "available" entry) | unmapped | neither |

- **The dump, and why it is not main.** It is an exit RAM image (`NS_EXIT_RAMDUMP`, file offset =
  guest physical address) from a Coherent Memory, guest VM off, v02.28 boot of profile
  `newworld-native-product-v0228` on an installed 9.2.2 disk, built from branch
  `khawkins98/classic-bprime-e4` at `437e9a406` (2026-11-06, before Coherent Memory landed on
  main). It reached READY, passed the installed-target check and ended with a guest power-down.
  `/Users/Shared/macemu/dumps/classic-bluebox-research-20261105/spikes/E1-bprime/e4/R3-exit-ram.bin`.
  A second exit RAM image from main's own arm (main `8849701e2`, `newworld-native-product-v0228`,
  Coherent Memory, guest VM off, installed disk, after a clean guest Shut Down;
  `lead-20261113-main-lifecycle/installed-ramdump/run1/exit-ram.bin` under the Epicycle evidence
  root) gives the same page-map entries and verdicts byte for byte.
- **READY repeat (2026-11-25, VERIFIED, n=1).** A one-shot diagnostic on main `c8b848d2c`
  reused the physical RAM writer from the CPU thread's Finder READY boundary. This was universal
  Mac OS 9.2.2, v02.28, Coherent Memory, guest VM off, 256 MiB, normal JIT, native NVRAM off,
  and a private clone of the installed productivity disk. The complete 256 MiB image reproduced
  the exit-time entries in all four SegMaps. The installed-target runner authenticated the slot
  and recorded clean DSErr and authentic guest Shut Down. The two hash groups for each target EA
  held no matching PTE for KDP, EDP or the forge IRP. The same decoder found the expected
  ConfigInfo hardware PTE at `0x68fef000` → `0x00003000` as a positive control. Local evidence:
  `/Users/Shared/macemu/dumps/i3116-edp-ready.zipeP1/` (patch, lease receipt, image, decoded map,
  hash-table check and installed lifecycle).
- **How it was decoded.** Segment 6 resolves through the NanoKernel's PageMap (`KDP+0x920`, via the
  SegMaps at `KDP+0x80`), not the 68040-format VM page array, which covers only the low logical
  pages. The decode is self-consistent: SDR1, the page-map pointer, ConfigInfo's logical addresses
  for the KDP and EDP, and a known bank table all agree with the dump. Record layout from Elliot
  Nunn's NanoKernel reverse-engineering sources and
  [`KDP-FIELD-MAP.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/sheepshaver-research/KDP-FIELD-MAP.md).
- **The hashed page table** has 9,902 valid entries and none for `0x68ff4000`, `0x68ffe000` or
  `0x68fff000`. So the tripwire's "unmapped" (K1) means "never faulted in" for the KDP and EDP, and
  "not in the map" for the IRP.
- **The IRP.** The guest maps the live IRP `0x0fdf4000` at `0x5fffe000`. The live KDP points at
  `0x5fffef00`; `0x68ff4000` appears only in the forge KDP. The 16 KiB collateral pages
  `0x68ff5000`-`0x68ff7fff` do map to live pages in the guest's map, so for them K2's widened alias
  agrees with the guest.
- **The 10-page KDP entry.** ConfigInfo's template has the KDP entry as one page, but the live copy
  covers 10 pages from `0x68ff5000`. No host writer was found in `src/` by grep. That the
  NanoKernel widened it itself is SUSPECTED.

**The four differing EDP cells, and the `0x2000` offset (VERIFIED, cause explained).** The tripwire
saw four EDP cells that differ between forge and live (r4): `+0x720` and `+0x7b4` (forge non-zero,
live zero) and `+0x804`/`+0x808` (forge `6806d780`, live `5036f780`). The M1 dump's live page holds
the same live values as r4, on a second arm.

- The 68k emulator's own init code builds the handler table at `[EDP+0x7fc, +0xa58)` as
  `0x68060000 | offset`, from an offset table in ROM, and writes `+0x720` and `+0x7b4` itself
  (VERIFIED by reading the v02.28 emulator code).
- Host startup seeds the same table earlier, in the `[NW-TRAMP] ECB pre-populated` step of G, from
  base `ROMBase + 0x36e000`. That base is not 64 KiB-aligned, so OR-ing each offset into it sets
  bit `0x2000` in every entry. All 151 live entries match that formula (VERIFIED).
- Order (VERIFIED from log lines): the host seed runs, then the republish step (K3) copies the forge
  page over the live page, and later the emulator rewrites the forge's table. That the emulator's
  init runs after the copy is SUSPECTED, inferred from the values.
- So the forge values are the guest-authored ones, and the live table holds the host's seed.

**Open lead, not a defect.** The live pointer `0x5036f780` lands in a padding region of ROM and is
not mapped in the guest's segment 5. Whether anything branches through the live copy is **not
established**: the known consumer (at arena `0x6806d770`) reads through `r31`, the forge page.

Status of the lead after main's own exit image (2026-11-13): nothing was found that branches through
the live copy of the `+0x804` pointer. The value `5036f780` occurs only inside the live table, in no
save area, vector or kernel-data slot, and the one known consumer reads the forge page. That nothing
does is SUSPECTED, not shown: a register could hold it briefly and leave no trace at exit, and the
NanoKernel's real-mode accesses to the live page were not traced.

**Open measurements.**

1. **M2: a QEMU read of the four EDP cells. DONE 2026-11-14 (QEMU n=2, main n=1): the
   prediction holds.** QEMU holds `6806d780` at `+0x804`/`+0x808`, `0x400` at `+0x7b4` and an
   emulator-written `+0x720` (0, then a value written through FE05); main's forge page holds
   `6806d780`, `0x400` and a non-zero `+0x720` (`000ad49c`, against QEMU's `0042771c`;
   medium-dependent, SUSPECTED), and main's live page holds the host seed (`5036f780` at
   `+0x804`/`+0x808`, 0 at `+0x7b4` and `+0x720`). The stage 6 seed rule
   "forge wins in [+0x700, +0xa58)" stands and the EmulOp bridge hook PC needs no re-derivation.
   The main-arm M1 page map was repeated at exit on `a6c0865ea` and is unchanged (n=1, exit only). As originally
   stated: one QEMU run with a memory-reading plugin. The ROM
   analysis predicts `6806d780` at `+0x804`/`+0x808`, `0x400` at `+0x7b4` and an emulator-written
   `+0x720`. The ladder plugin reads no guest memory, and the earlier [#1620](https://github.com/khawkins98/NewSheep/issues/1620) memory-reading output
   is no longer on disk. If QEMU holds live-like values instead, the EmulOp bridge's hook PC (whose
   raise stub is in `[0x6806d700, 0x6806d800)`) has to be re-derived before any unification.
2. **A RAM dump from main's own arm.** Done at exit on 2026-11-13 (see above). Still open: a
   dump at READY, which needs a boot that stops at READY with `NS_EXIT_RAMDUMP=<path>` set.
3. **Who widened the KDP map entry to 10 pages.** Offline reading of the v02.28 NanoKernel's
   special-entry setup, or one `NS_PROBE_PC` boot.
4. **Who still follows the forge pointers to `0x68ff4000`.** Offline grep of the forge-KDP pointer
   seeds in G. This decides the IRP redesign.

## Stages

One switch for the package: `NS_WP3=<comma list of stage names>`, read once, default empty,
catalogued once in `instruments.yaml`, with a boot receipt naming the resolved set. Each stage is
one PR. **Every stage lands default off behind that one switch until proven.** The 2026-11-13
default-ON rule is for JIT performance features; WP3 is a CPU-contract change with no performance
value, so promotion to default follows the existing
[default-promotion paragraph](../dev/HOW-WE-WORK.md#accepting-performance-work). The old path is
deleted only by a later PR, after the prediction is met. Predictions are in work counts,
compared within a boot mode against sibling runs ([reporting rule](../dev/HOW-WE-WORK.md#accepting-performance-work)).
Every boot reports the top-level verdict, the Shut Down verdict and the DSErr line.

**What QEMU can adjudicate.** The ladder tools ([#2933](https://github.com/khawkins98/NewSheep/issues/2933), [#2934](https://github.com/khawkins98/NewSheep/issues/2934), [#2935](https://github.com/khawkins98/NewSheep/issues/2935)) give the landmark order, an
exception census by class and source PC, and the save-record depth. QEMU's instruction counts vary
by tens of percent between runs, its clock is host time in an instrumented guest, and it has no
forge pages, so it cannot adjudicate counts, delivery timing or anything about a copy.

### Stage 1: stop the DEC-seam level copy (`NS_WP3=no-dec-ipl-copy`)

**Candidate bounds (2026-11-15):** startup resolves the package once and prints `[WP3]` with
the resolved stage set, including `none` when off. Only this stage is supported; unknown,
empty-list or duplicate stages refuse startup. An effectively armed `NS_M18_EDP_REDIRECT`
combination also refuses: its unchanged census records actual copy sites, so suppressing a
write would make that receipt misleading. `NS_M18_EDP_REDIRECT=0` remains off. The DEC comparison,
direction decision and actual-read history remain; neither RFI transport nor delivery changes.
`test_wp3_stage1` compiles the actual DEC and RFI source seams against synthetic cells. Those
fixtures establish bounded write authority, not redundancy in a guest. No speed benefit is claimed.

The old DEC comment attributed a reverse write to `OP_IRQ_NW`; current NewWorld IRQ code
explicitly leaves the cell alone. Classic `OP_IRQ` can clear it, but NewWorld normally suppresses
the classic VIA patches. That does not exclude application-side reverse producers. Historical
zero-difference rows predate completed C4 and exclude applications and guest Shut Down. Fresh
matched controls require a phase-live observation seam before claiming app/shutdown coverage;
READY/exit alone are insufficient. Tripwire comparisons force native sysregs through bridges,
so separate uninstrumented lifecycle checks are still required.

**Revised trial windows ([#3116](https://github.com/khawkins98/NewSheep/issues/3116)).** Require live DEC comparisons and a distinct, stable RFI
view pair from READY to app-begin, app-begin to app-active, app-active to app-saved and to
app-end, app-end to shutdown request, shutdown request to qualified Return dispatch, and
Return dispatch to authentic guest POWERDOWN. The active-to-saved window uses two nonce-bound
SimpleText foreground snapshots. At dispatch, require a single Return aimed at the expected sole
modal, with matching window and control identities and the exact Pascal control title
`Shut Down`. Require Notification Manager coverage through POWERDOWN and verify the owned clean
exit separately. The post-unwind snapshot reads the final counters without intervening guest
execution.

Actual dialog dismissal to POWERDOWN remains **UNMEASURED**. The Return-to-POWERDOWN window can
include time before the guest consumes Return. A same-name control invalidated the earlier
`CurApName` check, and querying Process Manager identity would allocate scratch space and make
nested guest calls on the shutdown path, which could perturb the DEC and RFI observations.

- **Change.** K5's two writes are skipped; the comparison stays, so the tripwire row still counts.
  Glue only, about 10 lines. The later deletion PR removes about 35 lines, and DEC delivery stops
  writing this guest cell.
- **Why first.** It is the only mirror with a measured zero in both directions on every boot taken
  (0 of about 8,000 visits to READY across four boots, 0 of 111,908 to exit across three), and K6
  covers the same cell at the seam where the NanoKernel publishes it.
- **Offline fixture.** A source test that fails if any write to forge or live `EDP+0x70` remains
  reachable in `deliver_pending_dec_exception` with the stage on. A unit test of the copy decision
  as a pure function: (live, forge, last_live, last_forge) to {none, live-to-forge, forge-to-live}.
- **Prediction.** `forge.copy.ipl_dec differ=0` at READY, at exit, after one application launch and
  through a guest Shut Down. `forge.copy.ipl_rfi` changed-count within the sibling range
  (9,750-10,380 to READY). `irq.delivered_*` and `[EXC] delivered_dec/ext` within sibling range.
  Blocks to READY unchanged within mode. A single `differ > 0` falsifies the stage: the skipped copy
  would have fired.
- **Oracle.** QEMU cannot adjudicate (no forge). The save-record depth witness from [#2935](https://github.com/khawkins98/NewSheep/issues/2935) is the
  regression tripwire. Stage 1 used "depth above 2 in a boot that reaches READY is a stop". **That
  absolute rule was retired on 2026-11-20** ([decision](https://github.com/khawkins98/NewSheep/issues/3116#issuecomment-7041210241)):
  main reaches sampled depth 3 with no WP3 code, the QEMU maximum of 2 came from an installer boot
  rather than the installed-disk lifecycle, and the sampler reads before the delivered exception takes
  its own record. For Stage 2 and later stages:
  - **Hard stops:** sampled depth 4 or more; a slot-15 program trap (`srr0=6806e8fc`, pool
    exhaustion, [#2285](https://github.com/khawkins98/NewSheep/issues/2285)); any DSErr transition; any failed READY, application step or guest Shut Down.
  - **Recorded, not gating:** depth-3 incidence, with the first class and time.
  - **Comparative:** at least 4+4 interleaved matched runs, main against the stage, with identical
    product settings and the fast path confirmed live. The stage's depth-2 fraction and total
    delivery counts fall inside main's observed range.
- **Rollback.** Unset the switch. No state survives a boot.
- **Not established by passing.** That K5 is redundant with guest VM on, on v02.27, or under Routed
  Memory. Its forge-to-live leg has no known producer on this arm (the level-1 EmulOp path that
  zeroes the forge cell appears not to run: `deasserts=0`); SUSPECTED, not shown.

#### Installed-disk save-record follow-up

On 2026-11-25, QEMU 11.0.2 mac99 TCG (one 7400, 256 MiB, ROM supplied by the
disk) reached Finder on the Mac OS 9.2.2 productivity disk with guest VM on.
The allocator trace showed 14,915 allocations, all released, and a maximum
depth of two. After the guest saved VM Off and shut down a private clone, a
separate cold boot of that clone reached Finder with guest VM off. Its trace
showed 10,088 allocations, all released, a maximum depth of two, and zero
slot-15 hits. The intervening warm restart stalled in firmware before any
post-reset allocator activity. A read-only media check found the same
blessed v02.28 ROM data fork on the original image and the VM-off clone.
The QEMU trace does not independently identify the full loaded image.

A follow-up on the same VM-off clone reached Finder and completed a
guest-initiated Shut Down. The QEMU trace replayed 16,769 allocations
and 16,769 releases, reached depth two, and ended with an empty bitmap.
QEMU recorded no slot-15 hit or dropped allocator rows. VM-off status
and advancing Ticks were witnessed at Finder and before shutdown.
The comparable endpoints leave guest work and timing unmatched.

A separate QEMU run on that VM-off clone used a bounded arena return
probe. It joined 1,013 release instruction entries and matching frame
offsets to the next block executed after the arena's indirect branch.
The probe canceled 11 joins on intervening discontinuities and stopped
at 1,024 attempts. This gives a reference for the covered arena
continuation. The allocating delivery, physical write commit and
whole-frame lifetime remain unmeasured by this probe.

An instrumented NewSheep `c8b848d2c` control on the same v02.28,
guest-VM-off installed arm reached Finder and shut down cleanly.
The exact-word observer counted 255,756 entries at `0x6806c3ec`.
The bridge observer recorded 255,756 unconditional branches at
`0x6806c40c` with architectural target `0x6806c410`. The follower
counted 334,364 entries there. The excess makes the follower
insufficient to identify a release or return for a particular record.
The default jump-cache route remains unmeasured by this control.

A linked `NS_SAVEREC_RETURN=1` control on the same v02.28, guest-VM-off
installed arm with the default indirect jump cache armed (`bcctr_hits=18,989,052`)
reached Finder and shut down cleanly (`5,150,585` depth samples, maximum
sampled depth two). The observer read the physical bitmap before and after
the `0x6806e474` store (`0x80000000` to `0x00000000`), verified the `+0x318`
restored stack offset (`0x07d2f9e8` to `0x07d2fd00`), and joined the `0x6806c40c`
branch to native entry at `0x6806c410`. Because no depth-three warning
occurred in that run, the post-warning phase and older-record ownership remain
open.

NewSheep `c8b848d2c` (v02.28 ROM, Coherent Memory, guest VM off, default WP3,
private clone of the same installed productivity disk) reached Finder and
shut down cleanly. Its 4,801,283 pre-delivery samples reached a maximum
sampled depth of two. That maximum is a lower bound, and the QEMU startup
traces cover less guest work than the NewSheep installed lifecycle.

The [archived native trace](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-19-wp3-stage2-baseline.md#offline-local-operands-and-descriptor-handoff)
shows three distinct record allocations before a program-exception sample.
The archived observer stops collecting at its first depth-three trigger,
so its terminal dump cannot show a later unwind. Six of seven first
warnings in the retained 2026-11-20 installed lifecycle logs preceded
Finder READY. The seventh followed READY and preceded the shutdown
request. The older record owners and their returns remain unmeasured.
The archived work-paced and relay diagnostics also saw depth
three at load5 below 7.3. Those observations do not isolate the effect of
host load. The nesting cause remains open in
[#3226](https://github.com/khawkins98/NewSheep/issues/3226).

Maintainer-local run evidence is in
`/Users/Shared/macemu/dumps/i3226-installed-qemu.kyI8Jn/RESULT.md`,
`/Users/Shared/macemu/dumps/i3226-qemu-exit.D3MIi0/RESULT.md`,
`/Users/Shared/macemu/dumps/i3226-return.MjiJof/RESULT.md`,
`/Users/Shared/macemu/dumps/i3226-native-return.HOttUI/RESULT.md` and
`/Users/Shared/macemu/dumps/i3226-linked-return.r7S9Ym/RESULT.md`.

### Stage 2: one predicate, one re-presentation point (`NS_WP3=line`)

- **Change.** `ExcAsyncPending()` replaces the ten P8 expressions (textual; no switch needed for
  that half). With the switch on, the six T4 kicks are replaced by the two tests in
  `set_msr_architectural()` and at the depth decrement. Count-only rows are added:
  `irq.kick.msr_commit`, `irq.kick.depth_return`, `irq.kick.source`, and `irq.backstop_delivered`
  (a 60 Hz retry poll that ended in a delivery).
- **Offline fixture.** `test_exc_chain` gains the law I3 and two mutants that must die (drop the
  EE-rise test; drop the depth-return test). A new opcode-harness case: with a DEC latch set and EE
  clear, `mtmsr` raising EE must lead to a delivery whose SRR0 is the next instruction; the same
  through `rfi`; both with the JIT and with `NS_USE_JIT=0`. A companion fixture pinning each
  interrupt bit of [#2952](https://github.com/khawkins98/NewSheep/issues/2952)'s exit test should land first.
- **Prediction.** With the switch off, the new rows are measured first (one boot). With it on:
  `irq.kick.msr_commit` equals the off arm's `mtmsr` plus `rfi` kicks within sibling range, and a
  new row `irq.kick.msr_commit.other_caller` is 0. Non-zero there means a third MSR writer raises
  EE and today gets no kick; that is a finding, and the stage is then not behaviour-neutral.
  `delivered_dec`, `delivered_ext` and `deferred_ee` within sibling range; `sc`/`rfi`/`tw` reported
  as context only ([they may rise with emulator speed](../dev/HOW-WE-WORK.md#accepting-performance-work)).
  Static: 10 predicate sites to 1, 6 kick sites to 2. No added instruction in emitted code or on
  the dispatch fast edge.
- **Oracle.** QEMU's exception census gives the class mix and that the first DEC arrives from the
  arena; it cannot adjudicate kick timing. Save-record depth as above.
- **Rollback.** Unset the switch; the old kick sites remain until the flip PR.

### Stage 3: one applier (`NS_WP3=apply`)

- **Change.** `ExcApplyEntry` is introduced and D1-D7 call it when the switch is on. The DEC seam's
  guest-memory side effects (K9, K10) move to one named pre-delivery function, so the applier writes
  registers only. The dead-on-the-arm paths D9 and P7 go to the maintainer as a separate retire
  decision; this stage does not delete them.
- **Offline fixture.** A golden table test: for each class, given (pc, msr, r1, lr, vector table),
  the exact set and order of register writes, PC last. `test_exc_core`, `test_exc_inject` and
  `test_exc_chain` pass unchanged. A mutant that moves the PC write ahead of MSR must die (the
  comment at `guest_isi_apply_plan` says why order matters).
- **Prediction.** With `NS_EXC_CENSUS=1`, per-class delivery counts within sibling range.
  Bridged-instruction counts by class unchanged. Blocks to READY unchanged within mode. Host
  instructions retired to READY within the sibling population (expected movement under 0.01%,
  ESTIMATED: about 4.0M counted entries to exit, a few instructions each, against roughly 480G to
  READY). Static: 11 live writers of the transition to 1.
- **Oracle.** QEMU's census by class and source PC checks the class mix up to Happy Mac. It cannot
  say anything about the host-resolved target; that is WP4's.
- **Rollback.** Unset the switch.

### Stage 4: measure, then retire, the host edge latch on NewWorld (`NS_WP3=no-host-latch`)

- **Change, part one (count only, no switch).** A row `irq.src.host_only`: deliveries whose only
  pending source was P3.
- **Change, part two.** If part one shows at most the one boot-time edge, and that delivery is also
  presented by the PIC input the same event raises, drop the latch from `ExcAsyncPending()` on
  NewWorld and review P4's byte and record staging for deletion.
- **Offline fixture.** A `test_exc_inject` case: a `SetInterruptFlag` with the PIC joined produces
  a PIC-level delivery without the latch.
- **Prediction.** `irq.src.host_only` at most 1 to READY and unchanged to exit. With the switch on,
  `delivered_ext` within sibling range and OpenPIC acknowledge counts unchanged.
- **Oracle.** None: the host latch has no hardware counterpart.
- **Rollback.** Unset the switch.
- **Unknown.** Whether the one early edge is what gets the first EXT through before the
  NanoKernel's vector is live (the deadlock described in the DEC delivery function). Part one
  exists to find out.

**Vector publication order, 2026-11-26.** A bounded native post-store observer on
`b63b4caea` followed normal-JIT Mac OS 9.2.2 v02.28, Coherent Memory, 256 MiB, guest VM off,
native NVRAM and private installed media in one control/PIC-only pair. The real reserved source `0x3f` was pending before
SPRG3 became readable with EE clear. The original native stores at `0x00f115b0` and
`0x00f115c0` then installed the System and Alternate external vectors at physical
`0x0fdfe374` and `0x0fdfe434`, still with EE clear. The first eligible NanoKernel lookup at
`0x6806e904` had MSR `0x0000d032`, depth 1, and PIC asserted. It resolved the already-written
System vector `0x00f14880`. The same host receipt generation committed once before IACK.
The PIC recorded one raise, IACK and EOI for source `0x3f`, with no pending edge at exit.
Both arms reached Finder and shut down cleanly. The original four-arm repeat also
passed all lifecycles and reserved-edge joins. Both PIC-only IACK totals fell outside
the registered aggregate control range with no established latch attribution.

The sampled startup ordering gives a concrete reason ordinary boot did not exercise an
eligible lookup before publication. Keep the host edge latch. Reopen eligibility removal
with a real eligible unresolved lookup and a joined retirement sequence, or a proof that
every supported publication path keeps delivery disabled until it has a vector. Physical
latch retirement also needs an independent check of producer pacing because the PIC-only
trial retained the producer receipt. [Trial results on #3269](https://github.com/khawkins98/NewSheep/issues/3269#issuecomment-7203113583)

**Restart and producer pacing, 2026-11-26.** The default v02.28 CHRP entry sets MSR
`0x00002030` (EE clear) on process startup. The in-process diagnostic Restart clears the pending
host/PIC state, rebinds OpenPIC and enters the ROM through the same initialization. On installed
media (control and PIC-only) and universal optical media (PIC-only), each cold boot and
in-process Restart published both vectors with EE clear. Their first eligible lookup resolved
the System vector and committed the same receipt through reserved source `0x3f` IACK and EOI.
The receipt generation advanced from 1 to 2 across each same-process Restart.
The installed PIC-only CLI arm repeated the ordering across exit 75 and a new emulator
process, then shut down cleanly from Finder.

The producer uses a successful latch assertion to authorize both raising the reserved OpenPIC
source and kicking the CPU. Every measured boot generation raised, acknowledged and completed
one reserved edge. The latch suppressed 108 to 136 repeat attempts per generation.
Keep the latch. Physical retirement needs a replacement that suppresses duplicate requests and
preserves a newer request across receipt consumption, flag clearing and reset. The eligible
unpublished-vector case remains unmeasured outside the sampled ordering.
[Restart and producer results on #3269](https://github.com/khawkins98/NewSheep/issues/3269#issuecomment-7203370188)

**OpenPIC-owned pacing fixture.** The standalone `test_exc_inject` fixture uses the real OpenPIC
model to test a candidate for the joined route. Coalesce while source `0x3f` has an unacknowledged
edge, using its pending bit under the PIC region lock. Another source's IACK can lower the shared
output and leave the host source pending. The host source's own IACK frees its pending slot, so a
new post can queue while the source is still in service, coalesce repeats and become visible at
EOI. The fixture places a distinct new host flag before the old flag's clear and verifies two
reserved IACK/EOI pairs. The reset case discards an unacknowledged old edge and services the first
new post. Using the shared output to coalesce adds a duplicate raise in this fixture. Waiting for
EOI to rearm drops the new post.

Keep the CPU latch in production. The candidate moves rearm from CPU exception commit to
the reserved IACK. A runtime trial needs to join the actual flag publication and service, the
reserved IACK/EOI, and Restart under that new ordering. It also needs to preserve the vector-byte
and IRP writes before notification. Host-only configurations still have no PIC pending slot.

**Live trial, 2026-11-26.** The opt-in candidate moved producer pacing for the joined route to
the reserved source's pending bit. It staged the vector byte and any ready IRP writes before
raising under the PIC region lock. A normal-JIT 9.2.2 v02.28 Coherent Memory installed-disk
control/candidate pair each reached Finder, restarted in the same process and shut down cleanly,
with guest VM off. Each cold and restarted generation delivered one reserved IACK of vector 1
and one EOI. No producer post occurred between those events. The matching productivity-disk Sound
control-panel checks emitted native audio and made no host AUDIO flag post.
Both universal optical installer arms also reached Finder after Restart and performed
guest POWERDOWN. The optical wrapper separately missed its boot-volume expectation.

The vector-gated 60 Hz sensitivity failed in both modes on the interrupt-acknowledge load at
PC `0x00f26068`, effective address `0xf40100a0`. Starting that existing timer producer only
after authenticated Finder reproduced the same stop in both modes. Those arms leave
producer rearm and guest service unmeasured.

Keep the latch. These trials qualify the sampled lifecycle up to the one observed startup edge.
New host work queued while the reserved source is in service and its exact service remain
unmeasured. Reopen this path when an unmodified supported workload produces that joined witness
or when the older host producer route is deliberately brought back into scope.
[Live evidence on #3269](https://github.com/khawkins98/NewSheep/issues/3269#issuecomment-7204293532)

**Workload search.** The stock v02.28 SimpleText save and AppleWorks replace-all journeys
passed in both producer modes. The traces counted only the startup VIA flag and one reserved
IACK/EOI per run, with zero host Time Manager arms, expiries or callbacks. The independent
68k TimerProbe used guest Time Manager calls and wrote its own callback counts.
Two latch-control runs and the candidate replay each logged 40 callbacks for each of two
tasks, with zero activity in the host Time Manager. The candidate's first launch reported a
guest Type 2 application error. The error's cause remains unmeasured.
The rearm interval remains unmeasured. [Workload results on #3269](https://github.com/khawkins98/NewSheep/issues/3269#issuecomment-7204804233)

### Stage 5: count what the kernel-data copies carry (tripwire only)

- **Change.** No product path. Rows for K3, K4, K7, K9 and K10 (visits and changed-count). When the
  tripwire is armed, arena blocks compile data accesses in `[0x68ff0000, +64K)` through a counting
  thunk, closing the "native JIT accesses not counted" blind spot for this window. Report (M2 is done, 2026-11-14) the
  main-arm M1 repeat in the same PR's evidence.
- **Offline fixture.** The `test_contract_tripwire.py` pattern: a positive control that must make
  each new row non-zero.
- **Prediction (registered before the boot).** K3, K4 and K7 fire once each. K9 changes its target
  at most a handful of times. Arena native accesses to the EDP page are in the millions to READY
  (ESTIMATED from the [#1883](https://github.com/khawkins98/NewSheep/issues/1883) review's 16.5M legacy-arena redirects on another arm); if so, a
  per-access guard is too expensive and the host-mapping or translation route is the only
  candidate.
- **Rollback.** The tripwire is default off.

### Stage 6: one EDP page under Coherent Memory (`NS_WP3=edp-one-page`)

M2 and the main-arm M1 repeat agree with the M1 result above. The main-arm PageMap now has
exit and READY evidence. In a separate tripwire-on boot of the same diagnostic binary and
product configuration, the shadow-base READY census observed 75,200,376 read and 53,912,617
write attempts overlapping the EDP, with both direction witnesses live and zero refused sites.
The canonical-direct direction witnesses were unmeasured. Both boots passed the installed
lifecycle. Before scoring the Stage 6 comparison, the candidate needs a live witness that the
activated mapping serves the canonical page.

The software PageMap establishes the guest's intended frame. XLATE's data fill uses the BATs
and hardware hash table. The baseline EDP PTE is absent at READY, so testing a narrowed aperture
must distinguish a guest-installed PTE from a host redirect to the same frame. Record the first
translated EDP read and write that demonstrate service, the frame each uses, and any fault before
or after republish. Prove the control under the same instrument set. The existing arena census
reports effective-address attempts and supplies direction liveness for that census. Score served
backing separately.

#### Opt-in candidate

Select `NS_WP3=no-dec-ipl-copy,line,apply,trap-latch,edp-one-page` on exact v02.28 with
Coherent Memory, guest VM off and 256 MiB. The initial implementation uses the page-scoped
aperture redirect. It seeds once at republish, invalidates the generated data-route cache,
and lets a translated JIT miss cache the admitted physical frame in the existing cache.
The guest's architectural page-table and instruction-fetch routes retain their existing
semantics. The host, interpreter and real-mode JIT fallback use the existing redirect seams.
Real-mode and other fallback JIT accesses still carry the redirect check when this stage is
armed. Once active, the experiment stops before a known-width access crosses either edge.
String and multiple-word instructions check the whole transfer before the first word or byte.
Sized host copy helpers check both operands before their first chunk. The host IPL mirror stays active before publication and sees equal backing afterwards.

The `[WP3-EDP]` activation line names the live frame and the number of changed words in
the emulator-owned seed range. The first `JIT-DATA-FILL` in each direction names the selected
EA and physical target for a real attempt. The exit redirect report records route choices,
equal mirror reads and bypassed copier calls. Those calls include sites whose stock path
would already have skipped the write. These are mechanism counters. They do not prove every
operation completed or establish a speedup.

#### Implementation and qualification

1. **Establish who serves the page.** Keep the forge view until the existing EDP republish
   seam has both pointers and the supported configuration is known. Trial the guest translation
   after republish. If a controlled run cannot get a guest-installed PTE that serves the live
   frame, qualify a page-scoped redirect at the existing translation or aperture seam instead.
   Keep instruction fetch, the rest of the forge window and neighboring pages on their
   existing routes. Reject operands that cross either active EDP edge before access. Qualify the generated load/store, interpreter, host pointer and
   canonical slow paths. On any mapping publication, invalidate all affected cached routes,
   including cached keep-route answers, before guest execution resumes. Preserve the existing
   instruction count of the generated hit path.
2. **Make publication one transition.** Validate the source and destination, then seed the
   live frame at republish and publish the new route on the CPU thread. The guest's startup
   context keeps its existing authority outside `[+0x700, +0xa58)`; inside that range use
   the forge values, including zero, as specified by M2. Keep the existing two-page path as
   the startup and rollback route. An unsupported arm or conflicting EDP option must refuse
   before guest launch. A candidate that fails to activate scores as unmeasured even if Finder
   appears. Extend the seed, straddle and XLATE fixtures to cover cold, active and refusal
   cases. Add a control proving that omitting cache invalidation would leave a stale route.
3. **Prove state and delivery before skipping copies.** Trace the existing republish and
   return writers, including the launch context, interrupt level and software-interrupt
   mailbox. Remove a copier from the opt-in path only once its producer and consumer reach the
   same byte. Count each skip separately. Check the M2 conflict values, a live external
   interrupt and its delivery count, matched work to Finder, clean DSErr and authentic guest
   Shut Down. Start with offline fixtures and proceed to the supported installed lifecycle.
4. **Score the opt-in trial.** Register one frozen binary, the cloned installed medium,
   the latches, expected route and phase-bound witnesses before launch. Use two interleaved
   control/treatment pairs under identical instrumentation policy. Disable `rfi-latch` in
   both members of the main mapping comparison because the current latch copies between
   distinct pages. Run the stock default stack separately as the shipping reference.
   Keep the tripwire pair separate from the ordinary JIT pairs. A tripwire comparison must
   report positive in-phase liveness before a zero difference counts. Require the slot lease
   to match the run, the intended backing for both directions, no unexplained seed conflict,
   no unexpected EDP fault, live external delivery within the registered sibling range, and
   an authentic clean installed lifecycle. A non-reproducing control voids the comparison.
5. **Measure value and decide promotion separately.** After the lifecycle passes, compare
   the packaged install copy on matched private-clone inputs. Record host instructions and
   cycles per sector alongside guest work, traps, returns and interrupt counts. Separately
   qualify application use, Restart and Shut Down, and evaluate the interaction with the
   default RFI path before proposing a default. Roll back the trial by dropping
   `edp-one-page` from the explicit stage list. Leave the established paths available for
   the other ROM and memory configurations.

Use QEMU for the bounded M2 guest-layout and seed-value comparison. Report separately whether
the NewSheep access entered the actual guest page walk or the redirected route, whether an
access completed, and whether the external interrupt and return path stayed live. The early
retirement of the legacy WP3 interrupt switch ([#3269](https://github.com/khawkins98/NewSheep/issues/3269)) and WP4 default promotion ([#3256](https://github.com/khawkins98/NewSheep/issues/3256)) have
their own acceptance criteria. Advancing either is independent of the Stage 6 trial.

#### VM-off decision vs. shipping two-page + `rfi-latch`, 2026-11-27 ([#3401](https://github.com/khawkins98/NewSheep/issues/3401))

**DECISION: Keep Stage 6 (`edp-one-page`) opt-in for guest VM-off Coherent Memory; retain it
default-on for Coherent guest VM-on (`#3381`), and keep the shipping two-page + `rfi-latch`
path (`NS_WP3` unset) as the VM-off default.**

A [pre-registered](https://github.com/khawkins98/NewSheep/issues/3401#issuecomment-7228237545)
matched comparison on clean `origin/main` `0dfaa1b46b18d098467fffbec7918c82b044e9de` (frozen
binary `sha256=93d2c3fa131aec7e21591f4edad8217fe70a83822933b99de08a705e7d4e44c4`,
`macho-loaded-v1:9994895e074669260fc7cc9adc49b330fb7203fee1aefbe1379e1c46647ceab8`) ran
interleaved Control (`NS_WP3` unset: two-page EDP + `rfi-latch` ON) vs. Treatment
(`NS_WP3=no-dec-ipl-copy,line,apply,trap-latch,edp-one-page`) on Mac OS 9.2.2, exact `v02.28`,
Coherent Memory, 256 MiB, guest VM off, normal JIT (`ss-fastpath.py` LIVE, `off_checks=0`),
`NS_UI_AUTH=1`, `NS_READY_CPU=1`, `slot2`, `ns-boot-lock.sh shared`, and private APFS clones.
`NS_WP3=no-dec-ipl-copy,line,apply,trap-latch,rfi-latch,edp-one-page` refused startup as
designed (`[WP3] REFUSED: edp-one-page with legacy redirect or rfi-latch`, `ns_wp3.h:91-94`),
and PR `#3343` separately parked a shared-page RFI latch on AppleWorks feasibility grounds.

All 12 emulator processes (6 control, 6 treatment) passed with `rom=v02.28 vm=off`, clean
`$AF0` (`AF0-LIVE`), live external interrupt delivery, and authentic CUDA RESET/POWERDOWN
(`EXIT=75`/`0`). All 6 control processes sealed `[WP3-RFI-LATCH] SEALED #1 ... invalidations=0`;
all 6 treatment processes activated `[WP3-EDP] ACTIVE live=0fdff000 forge_owned_changes=151`,
filled both translated JIT read (`ea=68fffb00 pa=0fdffb00`) and write
(`ea=68ffffac pa=0fdfffac`) routes into the live frame, and reported `natmem_words_changed=0`
and `emu_words_changed=0` in the old forge views:

| Workload (VM-off Coherent, 256 MiB, `v02.28`) | Pairs | Functional / Backing | Host `ri_instructions` delta (`C -> T`) |
|---|---|---|---|
| Installed cold boot + shutdown (`j2i` `8850..8859`) | `n=2` | 4/4 PASS | `+1.58%` (`198.28B -> 201.42B`), `+3.14%` (`192.80B -> 198.85B`); ranges separated |
| Exit-75 fresh-process Restart (`macos922-import-source.dsk`) | `n=1` | 2/2 PASS (`gen1 EXIT=75 -> gen2 EXIT=0`) | Descriptive functional lifecycle (SiliconSheep GUI bundle not built) |
| AppleWorks 6.2 (`j2i=8765`, `40,960` replacements, `1,889,987 B` readback) | `n=1` | 2/2 PASS | `+1.40%` READY (`182.00B -> 184.55B`); `+0.88%` Change All (`68.73B -> 69.33B`, cycles `+2.61%`) |
| Universal 9.2.2 optical boot (`j2i=5106`, `15,803` ATAPI blocks DMA) | `n=1` | 2/2 PASS | `+0.30%` READY (`137.09B -> 137.50B`, cycles `+3.87%`) |

Because `edp-one-page` regresses retired host instructions beyond the pre-registered `+0.7%`
non-regression bar on both installed cold boot and AppleWorks against the shipping two-page +
`rfi-latch` baseline (and shows no benefit on optical boot), VM-off default promotion is
declined. [Recorded decision on #3401](https://github.com/khawkins98/NewSheep/issues/3401#issuecomment-7228839236);
evidence archived under `/Users/Shared/macemu/dumps/i3401-stage6-vmoff-20261127/` (190 files,
5.78 MB, zero `.dsk`).

#### Post-`#3398` VM-off re-evaluation (`edp-one-page,rfi-latch` composed), 2026-11-28 ([#3401](https://github.com/khawkins98/NewSheep/issues/3401))

**DECISION: Confirm keeping Stage 6 (`edp-one-page`) opt-in for VM-off Coherent Memory (and
default-on for Coherent VM-on per `#3381`).**

After `#3398` enabled `edp-one-page` + `rfi-latch` composition (one-page RFI seal skipping
K6/K8 two-page copiers), a [pre-registered](https://github.com/khawkins98/NewSheep/issues/3401#issuecomment-7242313904)
matched comparison on clean `origin/main` `fcf0a07e3e103b691ba0cf122ecc72615e6d1d81` (binary
SHA-256 `9bcea6e41a3b4cf8894a4d8860d4bc73d69a85884409293ae2416699470128d5`, `v02.28`, Coherent
Memory, 256 MiB, VM-off, `slot1`, `ns-boot-lock.sh shared`, private APFS clones) compared
shipping default (`NS_WP3` unset: two-page EDP + `rfi-latch`) against
`NS_WP3=no-dec-ipl-copy,line,apply,trap-latch,rfi-latch,edp-one-page`. All 8 runs passed
(`EXIT=0`, `AF0=0000`, `CUDA POWERDOWN`, `ss-fastpath.py` LIVE with `0` off-checks; every
treatment run sealed `[WP3-RFI-LATCH] ... mode=one-page` with `ipl_copies=0`, `swi_slow=0`,
and `0/0` post-activation forge word changes):

| Workload (VM-off Coherent, 256 MiB, `v02.28`, `slot1`) | Pairs | Functional / `rfi-latch` | Host work (`C -> T`) |
|---|---|---|---|
| Installed cold boot + shutdown (`j2i` `8777..8779`) | `n=2` | 4/4 PASS (`ipl_copies` `235,837/235,825 -> 0/0`, `swi_slow` `7,887/6,964 -> 0/0`) | `C1=173.57B`, `T1=178.88B`, `C2=189.80B` (Finder idle spin `jARN=45.14M`), `T2=182.56B`; mean `-0.53%`, vs non-spike `C1` `+3.06%/+5.18%` |
| AppleWorks 6.2 (`40,960` replacements, `1,889,987 B` readback, PNGs verified) | `n=1` | 2/2 PASS (`ipl_copies` `410,991 -> 0`, `swi_slow` `33,354 -> 0`) | Change All **`+0.585%`** insn (`71.28B -> 71.70B`, inside `+0.7%` bar) / **`-0.377%`** cycles (`16.38B -> 16.32B`); `READY-INSN` `+3.27%` (`159.48B -> 164.70B`) |
| Same-PID Restart (`NS_NEWWORLD_RESTART=1`) | `n=1` | 2/2 PASS (`sealed=2 invalidations=1`, `ipl_copies` `469,658 -> 0`, `swi_slow` `9,443 -> 0`) | Clean `live=0fdff000` re-activation across Gen 1 -> Gen 2, `0/0` forge words changed |

Composing `edp-one-page,rfi-latch` cleanly resolves the earlier AppleWorks Change All
regression (`+0.88% -> +0.585%` instructions, `+2.61% -> -0.377%` cycles) and removes all
K6/K8 copies under VM-off, but boot-to-READY `READY-INSN` remains noisy / above `+0.7%`
against non-spike controls on shared `slot1`, so VM-off default promotion stays declined.
Evidence archived under `/Users/Shared/macemu/dumps/i3401-stage6-rfi-latch-vmoff-20261128/`
(zero `.dsk`/`.bin`).

### Stage 7: the IRP page (needs redesign)

The draft gave the IRP page the same redirect entry as stage 6, replacing K2's host alias and its
collateral. [M1](#m1-result-the-guests-page-map) found no guest mapping for `0x68ff4000`. The
[cold v02.28 audit](https://github.com/khawkins98/NewSheep/issues/3116#wp3-k-stage-8-cold-reader-audit-2026-11-26)
confirmed that the reset-time Hnfo check starts with the bootstrap pointer and reaches the live
signature through K2. IRP redesign is part of Stage 8's consumer audit.

### Stage 8: public InfoRecord and KDP consumers

**VERIFIED, 2026-11-26.** Two SystemInfo reads through the guest's public InfoRecord reach
the live IRP. One follows ordinary 4 KiB guest translation, and the other completes in the
NanoKernel's MemRetry handler. The operand scout, targeted repeat, and prefix follow-up used
main `73fc22b4ff15` with read-only probes, installed Mac OS 9.2.2, ROM v02.28, guest VM off,
256 MiB Coherent Memory, native NVRAM, and private clones of the same installed disk. K2 and K9
were active. All three launches reached Finder and shut down cleanly with DSErr clear. The
prefix follow-up enabled the stock reach observer, which holds the jump cache off.

| Observation | Native or host result |
|---|---|
| Before the host copies the three SystemInfo size words | Live source `0x0fdf4dc0` held `0x0fffc000/0x0fa23000/0x0fa23000`. The flat PPC and arena views of public `0x5fffedc0` both held three zero words. |
| ROM CFM setup at 68k `0x50049c40` | Native PPC `0x68065e98` read pointer slot EA `0x68ffeff0` through host `0x440068ffeff0` and returned public SystemInfo pointer `0x5fffedc0`. |
| ROM CFM physical-size read at 68k `0x50049c46` | PPC `0x68093098` took a DSI with DAR `0x5fffedc0` and SRR0 `0x68093098`. In that exception, native MemRetry `0x00f15d34` read the same EA through host `0x40000fdf4dc0`, live PA `0x0fdf4dc0`, and loaded `0x0fffc000`. The NanoKernel resumed at `0x6809309c`, and the later bank-table entry showed that value in D3. |
| ROM bank-table scan at 68k `0x50049c60` | Native PPC `0x680a5488` read EA `0x5fffedf4` (SystemInfo `+0x34`, a bank-size word). It loaded `0x00bfc000` via host `0x40000fdf4df4`, the live IRP frame at PA `0x0fdf4df4`. The repeated read had MSR `0x0000d032` (DR on), and its SDR1 `0x0fe0001f` and SPRG0 `0x0fdfe000` agree with the publisher's SDR1 and live KDP. A read-only TLB peek matched the actual native load address. |

The native receipts capture the EA and selected host address of the original AArch64 load, with an
unchanged JIT generation and fault ordinal across each access. This agrees with the public page
mapping in [M1](#m1-result-the-guests-page-map). The bank-size read is outside the copied 12-byte
prefix. The MemRetry receipt covers the physical-size word in the CFM path. Raw logs, exact slot
leases, build IDs, and observer diffs are in `i3116-sysinfo-witness.mAlWsD`.

**Publication follow-up, 2026-11-26.** The expanded ROM/NanoKernel survey reproduced the native
physical-size and bank-size reads. It covered firmware native `lwz` and `lwzx` and ordinary
interpreted scalar reads. The usable and logical size words had no positive guest read in those
lanes. Other native instruction forms and non-firmware JIT readers remain open. The same-process
Restart follow-up below qualifies the two observed firmware reads. The explicit host `ReadMacInt32` checks during initial publication read all three
words through flat NATMEM at `0x40005fffedc0` through `0x40005fffedc8`. The analogous first-idle
checks at the same guest addresses resolved to the live IRP at `0x40000fdf4dc0` through
`0x40000fdf4dc8`. The existing `SYSINFO-PUB shared=1` receipt indicates equality after the first
host writes. The access receipts identify the backing. At first idle the host check read the
live frame and left the state of the flat PPC copy unverified. Raw pointer and other host accessors remain outside the
host read survey.

**Matched arena write trial.** A private installed v02.28 control/treatment pair on the same
build, with the same cold boot configuration, preserved the PPC-side writes, all validation,
K2, K9 and the trap-latch admission rule. The treatment skipped the 12-byte arena `memcpy` only
when all three arena words already matched the validated live prefix. Both initial publication
and first idle met that condition, so each copy ran once in the control and was omitted in the
treatment. Both arms sealed the trap latch, reached Finder, displayed 256 MB of built-in memory
with guest VM off in About This Computer, and shut down cleanly. The visual treatment was repeated
after Folder Actions temporarily owned the menu. This qualifies the matched case on the tested
arm. The differing-value fallback was kept and had no live witness. The local
packet with the paired logs and screen receipts is `i3116-size-readers.VyUn9z`.

**Design consequence.** Use the existing guest translation for the measured public consumers.
Initial publication and first idle share the validated prefix operation. They retain the PPC
writes and both postchecks, with a 12-byte arena repair when any arena word differs. The
`arena-copy` field in both publication receipts distinguishes repair (`1`) from a matched arena
(`0`). Removing the initial flat PPC writes needs an explicit replacement for the publication
admission rule used by the trap latch and evidence from the remaining readers.
The public and live addresses have different offsets in their 16 KiB host granules, so a
widened host remap cannot preserve the measured 4 KiB mapping.
[Stage 8 cold Hnfo and ATA evidence](https://github.com/khawkins98/NewSheep/issues/3116#wp3-k-stage-8-cold-reader-audit-2026-11-26)

#### Same-process Restart and consumer ownership

**VERIFIED, 2026-11-26.** Two read-only diagnostic builds based on `cff91a217b279` ran
private clones of the same installed universal Mac OS 9.2.2 disk, ROM v02.28, Coherent Memory,
256 MiB, guest VM off, stock WP3 and normal JIT. Same-process Restart was explicitly enabled.
Each run reached Finder twice in one PID, acknowledged authentic guest CUDA RESET and
rebind, and then exited with code 0 after Finder's Shut Down produced CUDA POWERDOWN.
DSErr stayed clean. The native arena jump cache recorded hits. The supported supervisor
relaunch has its own [lifecycle coverage](../newworld-boot/I3347-SAME-PID-RESTART.md).

| Consumer or producer | Cold and warm result on this arm |
|---|---|
| SystemInfo publication and first idle | Both boots published physical, usable and logical sizes `0x0fffc000/0x0fa23000/0x0fa23000` at live PA `0x0fdf4dc0`. The reset receipt cleared the publication, idle and legacy-rebase state between them. Both confirmations had `arena-copy=0`. |
| Public SystemInfo bank size and physical size | Native `0x680a5488` loaded `0x00bfc000` from public EA `0x5fffedf4` through host `0x40000fdf4df4`; an unchanged-context TLB peek agreed. Native MemRetry `0x00f15d34` loaded `0x0fffc000` from public EA `0x5fffedc0` through host `0x40000fdf4dc0` in the second run. Both host addresses select the live frame. |
| Finder About This Computer | The first run captured the active guest window in both boots. Each showed 256 MB built-in memory and virtual memory off. |
| Bootstrap Hnfo | The reset signature check read the slot at `0x68ffefd0`, obtained `0x68ff4f00`, then loaded `Hnfo` at EA `0x68ff4f70` through host `0x440068ff4f70`. The cold K2 installation receipt maps this arena range to live IRP. Restart restores only the low-memory alias and reuses the host sub-KDP mapping. Warm native reads use the retained arena address and the newly published IRP has the same PA. |
| Machine detection and HardwareInit | At 68k progress PCs `0x5000ac20` and `0x5000e728`, native PPC read `0x64049bb4` at Hnfo `+0x08` and `0x68feff80` at `+0x10` through the arena address. A cold OF client-interface load at `0x500444be` also read the bootstrap slot. |

The original loads kept the same before/after JIT generation and fault ordinal within each
boot. The first run's visual and translation evidence is in `i3116-stage8-warm.8qio1p`.
The second run's MemRetry and Hnfo evidence is in `i3116-stage8-owners.YXpA8o`.
[Issue #3116 runtime report](https://github.com/khawkins98/NewSheep/issues/3116#issuecomment-7201884486) ·
[Plain-build Restart acceptance](https://github.com/khawkins98/NewSheep/pull/3358)

#### K9 table writes and K2 collateral

**VERIFIED on the installed disk and optical installer, one control/treatment pair each.**
All four launches used the same diagnostic binary and private clones of the prepared disk
or the universal Mac OS 9.2.2 installer ISO. ROM v02.28, Coherent Memory, guest VM off,
256 MiB, stock WP3 and normal JIT were common to both media. The treatment withheld only K9's
two writes to forge Hnfo `+0x10` and `+0x14`. At the same pre-68k seam the control changed
both forge words from zero to `0x68feff80/0x68feff40`. The treatment read back two zero
forge words while its live table pointers matched the control. Both arms still republished
the live PIC base and changed the synthetic EOI gate from `0x0040` to `0x0001` before delivery.
In both treatment generations, the actual HardwareInit load at 68k progress PC `0x5000e728`
still returned `0x68feff80` through `0x440068ff4f10`. Both arms sealed the trap latch and
completed the same Finder, Restart and Shut Down lifecycle with clean DSErr. Both optical
guests exited 0. Their wrapper reported exit 3 because this profile expected an ATAPI
acceptance marker that v02.28 does not emit. Evidence is in `i3116-k9-split.ZLHdZu`.
The live PIC staging receipt covers the writes at that seam. A full synthetic PIC
IACK-to-EOI sequence remains unmeasured.

A second installed pair with the same K9 treatment captured three more original native
loads in both generations:

| ROM instruction | Guest EA and result through the K2-backed arena |
|---|---|
| OF root DeviceTreeBase at `0x500444d4` | PPC `0x68090560` read `0x6400000c` from Hnfo `+0x04` through `0x440068ff4f04`. |
| Interrupt-mask pointer at `0x5000ec92` | PPC `0x68090350` read `0x68feff40` from Hnfo `+0x14` through `0x440068ff4f14`, including when treatment withheld both forge writes. |
| 68k PendingInts at `0x5000ec8e` | PPC `0x68090150` loaded PendingInts through `0x440068ff4f28`, including `0x10000000` in each generation. Individual reads were not joined to an ATA IACK. |

The original AArch64 instruction and stable before/after JIT generation and fault ordinal
were checked in each positive receipt. The mask class reached its capture limit. The
distinct mask instruction at `0x5000ed4a` remains unmeasured. At the end of both launches,
the post-Restart OpenPIC counters show one raise, one IACK and one EOI for source
`0x3f`, vector `0x01`, with no pending edge. The model resets these counters across Restart.
This covers warm aggregate accounting. The order of individual guest events remains unmeasured in both generations.
[Native reader evidence](https://github.com/khawkins98/NewSheep/issues/3116#issuecomment-7202161065)

An installed cold pair explicitly disabled K2 while retaining the live table fields and
PIC staging. HardwareInit read `0x68feff80` through the forge with the writes retained and
zero through that same arena address with them withheld. Neither drill reached Finder.
The matched read establishes the dependency on the forge lookup write when K2 is off.
A runtime remap refusal remains a separate case.
[K2-off comparison](https://github.com/khawkins98/NewSheep/issues/3116#issuecomment-7202087759)

**K9 admission trials.** Three successive private treatments tested whether the live
mapping can own both table reads while retaining the original live PIC setup. They used
installed 9.2.2 on v02.28, Coherent Memory, 256 MiB, guest VM off, stock WP3 and normal JIT.
Each trial included its own same-binary control and used fresh private disk clones.

| Treatment | Result |
|---|---|
| Wait for the launch continuation before advancing K2 | The cold K9 call ran first and copied both words. The warm call reused the proven alias and skipped both writes. The control and treatment completed cold and warm Finder and clean shutdown. |
| Advance the complete forge mirror and K2 | The cold continuation was zero. A complete 384 KiB top-up allowed K2 to admit the live IRP before K9, and both boots skipped both writes. The low-memory alias and native display bridge stayed at their original seam. Both lifecycles passed. A successful top-up does not exercise a partial Mach remap or failed reinstall. |
| Advance K2 alone | Only `[0x68ff4000,0x68ff8000)` moved earlier. The later top-up mirrored the two disjoint remaining ranges. The cold and warm K9 calls skipped both writes after verifying the arena fields. Lookup and mask loads reached the expected pointers in both generations. Both generations reached Finder and sealed the trap latch. Both launches ended with clean guest shutdown. A separate arm forced real planner refusal of the 4 KiB request on a 16 KiB host. It preserved the full late top-up and both forge writes, and HardwareInit read the expected pointer from the forge. The refusal qualifies the fallback load only. |

The granule-only treatment preserves the existing boot order for the rest of the mirror, the
low-memory alias, and the native display bridge. Control and treatment also have post-Restart
source-`0x3f` OpenPIC counts of one raise, one IACK, and one EOI.
Evidence packets are `i3116-k9-admission.6w2GlG`, `i3116-k9-early-irp.LPmiT6`, and
`i3116-k9-granule.FuEtB0`.

**Defer production retirement.** K9 remains a two-word forge fallback plus an early live
PIC setup. Advancing the full mirror can partially overwrite mappings without a complete
top-up, and can invalidate an existing low-memory alias before its reinstall. The narrower
successful trial requires tracking K2's host remap across generations and splitting the later
mirror around it. That added coordination avoids two one-time guest writes per boot on the
sampled arm. Keep the current ordering and fallback until a broader IRP change can simplify
the ownership boundary. The cold and warm ROM still reach Hnfo through the bootstrap slot.
The current 16 KiB K2 mapping physically includes `0x68ff5000..0x68ff7fff`. The retained
guest PageMap assigns those neighboring addresses to the live pages. The forge layout
reserves Hnfo scratch there. The legacy ROM shim also reserves the Mixed Mode save pool
and the `0x68ff6080` table[0] discriminator. The measured profile's
`[S2B-FORGE-BYPASS]` receipt confirms that PatchROM skipped that shim because the real
Trampoline and NanoKernel are enabled. The missing scalar receipt at the shim's
`0x50429d0c` is therefore expected on this profile. The collateral reroute counter
covers interpreter and instruction-JIT only. The second installed pair recorded zero
qualifying `lwz` and `lwzx` arena reads across all three collateral pages, with each
page's capture below the limit in both generations. Other native access forms, stores,
and the legacy JIT remain unmeasured.

Reopen removal with these witnesses and treatments:

- For K9, preserve the lookup and mask receipts after successful alias admission and the
  HardwareInit forge receipt after planner refusal. Repeat on installed and optical media,
  including a cold shutdown and the supported supervisor relaunch. Verify source-`0x3f`
  IACK and EOI and exercise remap or reinstall failure before promoting a replacement.
  Require current mapping identity before omitting writes and a truthful latch after failure.
- For a KDP pointer switch or K2 separation, preserve the observed signature,
  DeviceTreeBase, UniversalInfoTableBase and PendingInts reads. Cover the remaining
  native access forms, stores and legacy JIT on the neighboring pages. Qualify the table
  discriminator separately if changing a profile that enables the legacy ROM shim.
  Compare candidate routing across cold boot, same-process Restart and supported
  supervisor relaunch.
- **Keep the initial flat SystemInfo copies.** A read-only host replay sampled the actual
  `ReadMacInt32` backing before and after the prefix writes. All three initial postchecks
  read flat PPC NATMEM (`0x40005fffedc0..c8`) in both generations, and the cold values were
  zero before the copies. The warm flat view retained the prior prefix before republish.
  The first-idle host reads in both generations instead already matched the source through
  live IRP (`0x40000fdf4dc0..c8`) before the idle writes. The captured host reads cover
  the publication check and its matched diagnostic reads. Other accessor widths and raw
  pointer readers remain open. Evidence is in `i3116-sysinfo-host-backing.2lCqrk`.
  Keep the first-idle writes pending a matched omission and arena-repair check. Reopen
  initial copy removal with an explicit live-backed replacement
  for the initial trap-latch admission rule, usable/logical reader coverage and a matched
  omission trial through cold Finder and both Restart paths.

#### Stage 8 opt-in `irp-one-page` qualification and K9 disposition, 2026-11-27 ([#3401](https://github.com/khawkins98/NewSheep/issues/3401))

**DISPOSITION: `NS_WP3=...,irp-one-page` ([#3391](https://github.com/khawkins98/NewSheep/issues/3391)) is qualified as an opt-in Coherent Memory
route across the intended `v02.28` profiles; keep `irp-one-page` opt-in, keep KDP
`[0x68ffefd0]` unchanged, keep K2 intact, and keep K9 intact.**

A [pre-registered](https://github.com/khawkins98/NewSheep/issues/3401#issuecomment-7228890068)
qualification matrix on clean `0dfaa1b46b18d098467fffbec7918c82b044e9de` (`SheepShaver/src/`
identical to `275647459`, same frozen binary `macho-loaded-v1:9994895e...`, `slot2`,
`ns-boot-lock.sh shared`, private APFS clones) ran 14 live boots (16 emulator processes, 18
boot generations) plus the offline `test_irp_redirect` unit suite (`-Wall -Wextra -Werror`,
PASS). Every live boot verified `rom=v02.28`, clean `$AF0` (`AF0-LIVE`), `ss-fastpath.py` LIVE
(`off_checks=0`), live external interrupt delivery, and authentic CUDA RESET/POWERDOWN
(`EXIT=75`/`0`):

| Journey (`v02.28`, `slot2`) | Arm / Result | IRP / K9 / Work Receipt |
|---|---|---|
| Installed VM-off 256 MiB (`n=2` pairs `C1/T1/C2/T2`, `j2i` `8851..8858`) | 4/4 PASS (`rfi-latch` SEALED) | `T1/T2`: `XLATE-APERTURE 68ff4000 -> 0fdf4000` (`mach_vm_remap skipped, collateral=0`, `sig=486e666f`, PASS); zero K2 `SAFE`. `READY-INSN`: `-2.00%` (`206.59B -> 202.46B`) and `+0.12%` (`200.11B -> 200.35B`) |
| Exit-75 fresh-process Restart (`n=1` pair `C1/T1`, 256 MiB VM-off) | 2/2 PASS (`EXIT=75 -> 0`) | Both `T1` generations armed `XLATE-APERTURE 0fdf4000` (`collateral=0`, PASS) |
| Same-PID Restart (`NS_NEWWORLD_RESTART=1`, `n=1` pair `C1/T1`, 256 MiB VM-off) | 2/2 PASS (2x `[READY]`, `EXIT=0`) | `T1` logged 2x `XLATE-APERTURE 0fdf4000` (`collateral=0`, lines `306, 1623`) proving reset and re-arm across Reset |
| Universal 9.2.2 optical cold boot (`n=1` pair `C1/T1`, `j2i=5106`) | 2/2 PASS | Identical ATAPI DMA (`76,127` reads / `2,124` packets), `XLATE-APERTURE 0fdf4000` (`collateral=0`, PASS), `READY-INSN` `-1.87%` (`133.14B -> 130.64B`) |
| Coherent VM-on RAM matrix (`128 / 256 / 512 MiB`, `edp-one-page,irp-one-page`) | 3/3 PASS | `architecture=coherent ... vm=on`, `FILE-MAPPING-GESTALT vm_present=1 file_mapping_on=1 integrity=PASS`, `[WP3-EDP] ACTIVE live=07eff000/0fdff000/1fbff000`, `XLATE-APERTURE 68ff4000 -> 07ef4000/0fdf4000/1fbf4000` (`collateral=0`, PASS) |
| Non-Coherent fallback (`NS_ARCHITECTURE=routed` + `irp-one-page`, 256 MiB VM-off) | 1/1 PASS | `architecture=routed`, zero `XLATE-APERTURE`, clean K2 fallback (`SAFE context map 68ff4000 <- 0fdf4000 PASS`) |

- **Direct native reader-to-backing witness (`[WP3-IRP]`, `#3401` Acceptance Item 2):**
  `ns_xlate_jit_miss()`, `ppc_data_shadow_address()`, and `vm_do_get_real_address_width()` now
  emit per-generation `[WP3-IRP]` `JIT-DATA-FILL` (joining PPC block `pc`, 68k `r24`, `ea`,
  served `pa`, `width`, and direction), `INTERP-DATA`, `HOST-DATA`, `RESET`, and `SUMMARY`
  receipts (silent when `irp-one-page` is off). Verified 4/4 on `v02.28` (256 MiB, `slot1`,
  `EXIT=0`, `AF0=0000`, `CUDA POWERDOWN`):
  - Coherent VM-off (`irp-one-page`): `JIT-DATA-FILL gen=1` read (`pc=68065f28 r24=5000afbe
    ea=68ff4f70 pa=0fdf4f70 width=4`) & write (`pc=68066280 r24=5000051a ea=68ff4f8d
    pa=0fdf4f8d width=1`), `HOST-DATA` (`ea=68ff4f70 pa=0fdf4f70`), `SUMMARY gens=1
    jit_fill_r=852 jit_fill_w=798 jit_straddle=0 interp_hits=0 interp_straddle=0 host_hits=2
    host_straddle=0`.
  - Same-PID Restart (`NS_NEWWORLD_RESTART=1`): both `gen=1` and `gen=2` emit fresh
    `JIT-DATA-FILL` (read & write) and `HOST-DATA` receipts separated by `[WP3-IRP] RESET gen=1
    prev_live_irp=0fdf4000`, with `SUMMARY gens=2 jit_fill_r=1413 jit_fill_w=1338
    jit_straddle=0 interp_hits=0 interp_straddle=0 host_hits=4 host_straddle=0`.
  - Coherent VM-on (`NS_M18_GUEST_VM_OFF=0`, `edp-one-page,irp-one-page`): `JIT-DATA-FILL gen=1`
    read & write + `HOST-DATA`, `SUMMARY gens=1 jit_fill_r=1868 jit_fill_w=1617 jit_straddle=0
    interp_hits=0 interp_straddle=0 host_hits=2 host_straddle=0` alongside `[WP3-EDP] ACTIVE`
    and `[KDP-INFOREC-ALIAS] armed`.
  - Default-OFF control (`NS_WP3` unset): zero `[WP3-IRP]` lines emitted.
  Evidence archived under `/Users/Shared/macemu/dumps/i3401-stage8-reader-witness-20261128/`.
- **Why Stage 8 stays opt-in and K2 stays intact:** `[WP3-IRP]` now directly witnesses native
  JIT, interpreter, and host C++ reader-to-backing fills and zero straddles across publication
  and same-PID Restart, while non-scalar and neighboring-page (`0x68ff3000`,
  `[0x68ff5000, 0x68ff8000)`) runtime access forms remain outside live tracing beyond
  `test_irp_redirect` and the `#3116` scalar survey; and K2 stays required for Routed Memory,
  non-`v02.28` ROMs, and refusal fallback (Phase C Routed retirement remains held under `#2871`
  and `#3386`).
- **Why K9 stays intact:** Across all 18 measured boot generations (installed VM-off, exit-75
  Restart, same-PID Restart, optical, Coherent VM-on 128/256/512 MiB, and Routed fallback),
  `ns_m18_hwinfo_publish()` ran at `pre-68k launch` strictly before `ns_m18_irp_alias()`,
  staged the live synthetic host-PIC (`PIC base f3040000->f3040000 EOI gate 0040->0001`), and
  preserved the pre-alias / refusal / Routed forge fallback for HardwareInit lookup and mask
  pointers. Consistent with `#3363`, runtime remap failure, event-level synthetic PIC ordering,
  and remaining native collateral forms remain unmeasured.

[Recorded qualification and dispositions on #3401](https://github.com/khawkins98/NewSheep/issues/3401#issuecomment-7229071315);
evidence archived under `/Users/Shared/macemu/dumps/i3401-stage8-irp-k9-20261127/` (173 files,
5.55 MB, zero `.dsk`).

## Value and risk

**What is removed.** All figures are ESTIMATED from the line spans read, not from a diff.

| | Mirrors or copies removed | Code lines (not comments) | Special cases removed |
|---|---|---|---|
| Stage 1 | 1 of 3 writers of the level cell | about 35 | DEC delivery stops writing one guest cell |
| Stage 2 | 9 restatements of the predicate; 4 of 6 kick sites | about 60 | "which sources exist" is in one place |
| Stage 3 | 10 of 11 writers of the entry transition | about 100-150 | one PC-last rule instead of five comments restating it |
| Retire D9 and P7 (maintainer's call) | 4 paths unreachable on the arm | about 200 | the native-defer budget |
| Stage 4 | 1 source and its 4 side copies | about 60 | - |
| Stages 6-7 | K3-K9 for the EDP; the IRP part needs redesign | **none until Routed Memory and the other ROM arms are retired**; before that it adds a mode | the PC-keyed view of one granule |

**No performance value.** Stages 1-4 add no instruction to emitted code or to the dispatch fast
edge. Stage 6 removes two C calls from `rfi` (about 1.04M and 0.54M visits to READY): tens of
millions of host instructions out of roughly 480G, about 0.01% (ESTIMATED). If stage 6 needs a guard
in the arena address former it could cost more than that by a wide margin; stage 5 sizes it. K6 and
K8 are two of the reasons `rfi` (4.2M to READY) stays bridged; removing them is necessary, not
sufficient, for a native `rfi`, and I4 depends on `rfi` staying in C anyway.

**Reliability classes it would close.**

- *Stale copy.* Each of these was a boot wall caused by a cell on the wrong page, as recorded in
  code comments and the codex: the ATA interrupt never dispatched ([#314](https://github.com/khawkins98/NewSheep/issues/314)), the timing-dependent
  acknowledge ([#974](https://github.com/khawkins98/NewSheep/issues/974)), the software-interrupt replay ([#336](https://github.com/khawkins98/NewSheep/issues/336)), the tick split ([#284](https://github.com/khawkins98/NewSheep/issues/284)), the AltiVec save
  area on the unread page with 3 of 3 VM-off hangs ([#1286](https://github.com/khawkins98/NewSheep/issues/1286), [#1858](https://github.com/khawkins98/NewSheep/issues/1858)), and the 16 KiB collateral
  ([#2041](https://github.com/khawkins98/NewSheep/issues/2041)). WP3-K closes the class for the EDP under Coherent Memory; for the IRP only once stage 7
  is redesigned.
- *Lost or stormed re-presentation.* Recorded at the sites: a held edge that spun the dispatcher
  1.12e9 times (comment in the `mtmsr` handler), a DEC latch that slept through 97 deferrals, a
  parked clock at `dec_expiries=744/pending=1` ([#436](https://github.com/khawkins98/NewSheep/issues/436)), an EXT that gave up while DEC retried ([#284](https://github.com/khawkins98/NewSheep/issues/284)).
  Stage 2 does not remove the possibility by construction; it makes the rule a tested law with one
  implementation.
- *Twin disagreement.* [#2336](https://github.com/khawkins98/NewSheep/issues/2336) (the interpreter and the JIT disagreeing about the depth-1 EmulOp
  bridge, ending in a SysError spin) has the same shape as D1-D7 and N2. Stage 3 removes the shape
  for exception entry. It does not touch N2.

#### What it does not close

- The seven-deep nested SysError cascade [#2285](https://github.com/khawkins98/NewSheep/issues/2285) and the Time Manager handler nested seven deep in the
  Epicycle v2 stall. Both are about how fast interrupts arrive relative to guest work, or about a
  memory route ([#2285](https://github.com/khawkins98/NewSheep/issues/2285) was suppressed by the [#2250](https://github.com/khawkins98/NewSheep/issues/2250) route). WP3 does not change when a source asserts;
  the save-record depth witness makes a recurrence visible, nothing more.
- [#2959](https://github.com/khawkins98/NewSheep/issues/2959) (the Cuda/ADB first-packet race), a device-model defect addressed by [#2960](https://github.com/khawkins98/NewSheep/issues/2960) (merged
  2026-11-13; [#2959](https://github.com/khawkins98/NewSheep/issues/2959) itself is still open). It matters to WP3 only as a confound: a change that
  makes the guest reach its first autopoll sooner was suspected of raising its rate, so WP3
  acceptance boots should run on a main that includes [#2960](https://github.com/khawkins98/NewSheep/issues/2960).

**Risks.**

- Stage 1: K5's reverse leg may have a producer on a path the tripwire boots never ran (an
  application, the installer, Shut Down). Mitigated by keeping the comparison live.
- Stage 2: a third MSR writer that raises EE would now get a kick it did not get before. The
  `other_caller` row catches it, but the change is then a behaviour change in delivery timing, the
  area with the longest history of walls.
- Stage 3: write order. The comments insist on PC last for ISI and FP/AltiVec; the async paths
  today call `set_msr_architectural` before PC and after SRR. One applier must keep every class's
  order or justify the change per class.
- Stage 6: two recorded experiments point opposite ways. A whole-page host alias of the EDP page
  took `delivered_ext` to 0 with a SIGTRAP (REPORTED in a G comment as measured on 2026-07-16); the
  software redirect K12 worked on the v02.27 VM-on recipe (REPORTED). Neither was on this arm. The
  seed-rule error found by M1 would have broken the emulator's handler table had it shipped.
- Shared files. Stages 2 and 3 edit `ppc-cpu.cpp` and `ppc-execute.cpp`, which the dispatch-thinning
  PRs also edit; such changes land one at a time.

**Not determined from source.** How many arena JIT accesses touch the forge window natively
(stage 5); whether the single host-latch edge per boot is load-bearing (stage 4); how often the
60 Hz retry is the poll that delivers (stage 2 counts it); whether D9's EXT branch is reachable in
any race (read as dead, not proved); whether the EXT function ever defers on depth (it does not
count that outcome); whether the classic level-1 ROM patches are installed on this ROM (no receipt
either way; `deasserts=0` only suggests their EmulOp never ran); anything on v02.27, OldWorld, guest
VM on or Routed Memory.

## The case against, and the decided sequencing

**The case against doing WP3 now.** Dispatch thinning has a measured, count-denominated payoff:
31M-37M dispatches and 28G-35G host instructions from C4 stage 1 alone, with stages 2-3 aimed at a
larger pool. WP3's performance payoff is zero to within noise. Its reliability payoff is real but
for failure classes that are quiet on the supported arm today: four boots show no depth deferral,
no riser hold, no native deferral and a clean DSErr line, and the mirrors that fire (K6, K8) fire
correctly. Each mirror was tuned against a specific wall, and re-opening them risks a wall whose
reproduction costs boots on a host where gates are already the bottleneck. WP3-K cannot delete a
line until Routed Memory and the other ROM arms are retired, so until then it adds a third regime.
Its evidence base is one arm, boots that end at an idle Finder, a tripwire that cannot see native
JIT accesses, and one page-map dump from another branch. Stages 2-3 also want the same two files as
the JIT work.

**Decided.** C4 stage 2, then C4 stage 3, first. WP3 stages 1-3 after them. Stage 4 on its own
measurement, stage 6 after the stage 5 census and the READY-time M1 repeat, and stage 7 after its
redesign. Later evidence and qualification status are recorded under each stage.

## Corrections after measurement

The M1 decode (2026-11-13, offline, one dump from branch `khawkins98/classic-bprime-e4`, not main)
corrected the draft in these places:

1. **The page-map premise.** The draft said, citing the `edp_redirect.h` header and a ledger entry,
   that the guest's map joins all three logical pages to the NanoKernel's pages. Corrected: true for
   the KDP and EDP pages, false for the IRP page, which the guest maps only at `0x5fffe000`. The
   ledger entry cited (`1620-OPTION-A-FOUR-PAGE-SHARE-IS-FAITHFUL`) is a refutation of a four-page
   host share and no longer cited as support.
2. **The IRP stage (stage 7) and its mechanism** rested on that premise and are marked "needs
   redesign". K2 is no longer described as something that "becomes an ordinary translation".
3. **The seeding rule.** "Live non-zero wins" is wrong for EDP `+0x700` to `+0xa58`, where the forge
   holds the emulator's own writes. Stage 6 now seeds with forge winning in that range.
4. **The preferred end state for the EDP and KDP** changed from "a redirect entry, with translation
   if M1 allows" to "translation, with a redirect entry as fallback".
5. **The `0x2000` offset** in the live page's code pointers is explained: host startup seeds the
   table from a base that is not 64 KiB-aligned, and the republish step copies it to the live page
   before the emulator rewrites the forge's copy. Whether anything branches through the live copy
   is recorded as an open lead, not a defect.
6. **"Unmapped" in the tripwire** means "never faulted in" for the KDP and EDP pages and "not in the
   map" for the IRP page.

Also changed from the draft, not by M1: `sc`/`rfi`/`tw` are context counts in stage 2's prediction;
[#2960](https://github.com/khawkins98/NewSheep/issues/2960) (for [#2959](https://github.com/khawkins98/NewSheep/issues/2959)) has merged; line-number references were replaced by function names.

## C4 RAM jump-cache live qualification matrix, 2026-11-28 ([#3221](https://github.com/khawkins98/NewSheep/issues/3221) / [#3187](https://github.com/khawkins98/NewSheep/issues/3187))

A [pre-registered](https://github.com/khawkins98/NewSheep/issues/3221#issuecomment-7243193655)
five-arm live matrix on clean `origin/main` `cb6598e1718cad71189b888aa0c0094fe1d684d0` (binary
SHA-256 `80d27d7510b88af83af06c8d46dd12465db0496f2447e9d28ffeb90f2c903762`, `slot1`,
`ns-boot-lock.sh shared`, private APFS clones deleted immediately) qualified the remaining
`#3187` RAM jump-cache arms tracked in `#3221`:

| Arm | Configuration | Result | `[JIT-ILOOKUP]` (`phase=exit`) |
|---|---|---|---|
| **RAM512** | `v02.28` Coherent VM-off, 512 MiB (`--ramsize 536870912`), `NS_TERM_DUMP=1`, 30s | PASS (`EXIT=0`, `[READY]` 19.1s, `AF0-LIVE ffff->0000`, `ss-fastpath.py` LIVE) | `sites_bclr=22018 sites_bcctr=12064 refused_xlate_ram_src=0 hits=82506521 ram_src_hits=37276791 ram_src_lift=1` |
| **Coherent VM-on** | `v02.28` Coherent VM-on (`NS_M18_GUEST_VM_OFF=0`, `vm=on [WP3-K Stage 6]`, `macos922-import-source.dsk` with guest Memory Control Panel VM off), 256 MiB, `NS_TERM_DUMP=1`, 30s | PASS (`EXIT=0`, `[READY]` 19.5s, `AF0-LIVE ffff->0000`, `ss-fastpath.py` LIVE) | `sites_bclr=18747 sites_bcctr=9630 refused_xlate_ram_src=0 hits=87766304 ram_src_hits=36948411 ram_src_lift=1` |
| **`NS_JIT_VERIFY=1` (NewWorld)** | `v02.28` Coherent VM-off, 256 MiB, `NS_JIT_VERIFY=1` | REFUSED (expected): `[MMIO] FATAL: NS_JIT_VERIFY is incompatible with the MMIO bus (side-effecting device reads must not be replayed)` | N/A (refused before CPU start) |
| **`NS_JIT_VERIFY=1` (OldWorld `v1.1`)** | OldWorld `machine paravirtual`, ROM `v1.1`, `macos86_fresh.dsk`, 128 MiB, `NS_JIT_VERIFY=1`, 30s | MASKING VERIFIED (`EXIT=0`): `NS_DOBS_JIT_VERIFY` suppressed all inline hits (`hits=0`, `miss_mask=7338985`); `NS_JIT_NO_CHAIN=1` was omitted so chained-block `[VERIFY] DIVERGENCE` fired as expected | `sites_bclr=9745 sites_bcctr=4934 hits=0 ram_src_hits=0 ram_src_lift=1 miss_mask=7338985` |
| **OldWorld (`v1.1`)** | OldWorld `machine paravirtual`, ROM `v1.1`, `macos86_fresh.dsk`, 128 MiB, 45s | PASS (`EXIT=0`, `ss-fastpath.py` LIVE) | `sites_bclr=9825 sites_bcctr=4959 hits=17779423 ram_src_hits=0 ram_src_lift=1` (`ram_src_hits=0` expected, XLATE unarmed) |
| **NewClassic** | `newclassic-product-v0228`, 256 MiB, `--stop-after-ready` | PASS (`EXIT=0`, `SHUTDOWN=clean`, `[READY]` 12.8s, `$AF0=0000`, `CUDA POWERDOWN`, `ss-fastpath.py` `UNMEASURED`: `probe_hits=0 off_checks=0`) | `sites_bclr=0 sites_bcctr=0 hits=0 ram_src_hits=0 ram_src_lift=1` (host PseudoKernel owns dispatch) |

[Recorded results on #3221](https://github.com/khawkins98/NewSheep/issues/3221#issuecomment-7243384007);
evidence archived under `/Users/Shared/macemu/dumps/i3221-ram-jump-cache-matrix-20261128/`
(`72/72` `SHA256SUMS.txt` OK, zero `.dsk`/`.bin`/`.tif`; earlier load-confounded
`--stop-after-ready` timeout attempts for RAM512/VM-on are retained transparently in the archive).
