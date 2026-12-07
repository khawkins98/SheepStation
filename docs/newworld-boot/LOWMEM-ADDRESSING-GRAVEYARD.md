# Guest low memory `[0, 0x4000)` — the addressing graveyard

**Status:** BINDING reference. Read this **before** proposing any change to how guest low memory is
mapped. Four passes have been made at this problem; three shipped and two were later classified as
the cause of a boot wall. One approach is **physically impossible on this host** and has been
measured as such.

Owner of the live question: [#1277](https://github.com/khawkins98/NewSheep/issues/1277).
Binding refutations: [`../dev/FALSIFICATION-LEDGER.md`](../dev/FALSIFICATION-LEDGER.md).

---

## 1. Why this page is contested

Guest physical `[0, 0x4000)` has **three** tenants, not two, and they interleave:

| range | tenant | notes |
|---|---|---|
| `0x000`–`0x0FF` | **68k exception vectors** (VBR=0) | 64 vectors × 4 B |
| `0x100`–`0x2FFF` | **PPC exception vectors** | ISI `0x400`, external `0x500`, alignment `0x600`, perf-mon `0xF00`, **AltiVec-unavailable `0xF20`** |
| `0x478`, `0x520`, `0x654`, `0xB78`, `0xCF0`, `0xE00`–`0x15FF` … | **Mac OS 68k low memory** | CFM/VM globals, MemMgr globals, and the **Toolbox trap dispatch table** |
| `0x2800`–`0x28C4` | **SheepShaver's own `XLM_*` handshake block** | `XLM_SIGNATURE`, `XLM_KERNEL_DATA`, `XLM_EXEC_RETURN_OPCODE` — see `src/include/xlowmem.h` |

**The collisions are not adjacent, they are interleaved:**
- `[0x478]` sits **inside** the PPC ISI vector slot (`0x400`–`0x4FF`).
- `[0x520]` inside external, `[0x654]` inside alignment.
- Toolbox trap entry `0x48` lands at `0xE00 + 4*0x48 = **0x0F20**` — exactly the AltiVec-unavailable
  vector. This is the [#1277](https://github.com/khawkins98/NewSheep/issues/1277) root cause.

**Real hardware separates them with the MMU.** Measured on the QEMU oracle
(`docs/archive/2026-09/planning/newsheep/2026-08-19-681-oracle-verdict-one-namespace.md`):

```
x/4wx 0    (virtual)  = ffc10000 ffc10000 ffc049b0 ffc049b2   <- 68k low-mem vectors
xp/4wx 0   (physical) = 7c3143a6 7c3342a6 802100bc 7c2803a6   <- PowerPC exception vectors
```

Different physical frames, and Mac OS is fine with it. That verdict's conclusion is the frame for
everything below: **"the guest has two namespaces and we have one, so no selector operating inside
a single namespace can ever be right."**

---

## 2. The oscillation — two poles, 48 hours apart, both shipped as FAITHFUL

| | **separate** `[0,0x4000)` (PR [#9](https://github.com/khawkins98/NewSheep/issues/9), 2026-06-19) | **shared** `[0,0x4000)` (PR [#33](https://github.com/khawkins98/NewSheep/issues/33), 2026-06-22) |
|---|---|---|
| fixes | illegal-instruction storm; PPC vectors intact | `[0x478]` visible to PPC; `_SysError` gone |
| breaks | `[0x478]` invisible → `_SysError` at `0x500047b0` | 68k trap table destroys the `0xF20` stub ([#1277](https://github.com/khawkins98/NewSheep/issues/1277)) |
| status | reverted after 48 h | **current default** (`NS_M18_LOWMEM_COHERENT`) |

Each pole's failure mode is the other pole's reason for existing. **Nothing in between has ever
been achievable** — see G1 below for why that is not a matter of effort.

⚠ If you find yourself proposing one of these two poles, you are not solving the problem; you are
taking your turn in the cycle. The only exits are a **third namespace** (§4) or removing a writer
(§5).

---

## 3. THE GRAVEYARD — do not re-propose

| # | Approach | Verdict | Citation | Still holds? |
|---|---|---|---|---|
| **G1** | **ANY address-range split inside `[0,0x4000)`** — narrowing `LOW_WIN`, a private sub-page overlay, "just separate the vector page from the globals" | ⛔ **BUILT, MEASURED, PHYSICALLY IMPOSSIBLE.** macOS arm64 page = **16384 = 0x4000 = `LOW_WIN`**; mach VM is page-granular, so privatizing a sub-range rounds to the whole page. **`[0x478]` and `[0x2900]` are the same 16 KB page.** Controls: narrow-ON → `below-SHARED=0`, boot dead; narrow-OFF → baseline intact | issue **#42** (`NS_M18_COHERENT_NARROW`) | ✅ **YES, unconditionally.** Host page size has not changed. **This is the entry that ends the cycle — read it before anything else.** |
| **G2** | Narrow to `[0..0x100)` specifically | ⛔ Fails via VM object-splitting: `globals-SHARED=0`, base not published, arena crashes at `0x20000000` | memory `newsheep_lowmem_coherence_split_478` | ✅ yes |
| **G3** | **b1 — `MSR[DR]`-keyed base select**, *as motivated in 2026-06* | ⛔ Refuted then: install + reader + 68k globals **all DR=1**; JIT did not model DR for addressing | `docs/archive/2026-07/superpowers/plans/2026-06-22-s3-vector-reloc-task0.md` §Q3 R1 | ⚠ **SCOPE LAPSED — see §4. Its stated premise stopped holding 2026-09-08.** |
| **G4** | `NS_M18_LOWMEM_COHERENT=0` as the A/B control for a `0xF20` experiment | ⛔ **Trap.** Re-opens the S3 `[0x478]` wall; that arm dies at sub-check-4 **without ever reaching `0x500f50f4`**. An arm that never reaches the site is not a negative result about the site | [#1277](https://github.com/khawkins98/NewSheep/issues/1277) | ✅ yes |
| **G5** | Relocate the NK PPC vectors off phys-0 to fix the `0x2902` SysError | ⛔ Motivation was a **SIGPROF/`ITIMER_PROF` measurement artifact**; the wild-branch was *"inferred, never observed"* (WATCH_R24 silent). Never built | #42 | ✅ yes **as motivated by `0x2902`**. ⚠ The **108 latent self-pointer cells are real** and are the same family as `0xF20` |
| **G6** | `RAM_BASE = 0` as the fix for the `+0x4000` shear | ⛔ *"the +0x4000 shear SURVIVES the rebase"*; *"necessary but NOT sufficient"* | `2026-08-19-681-oracle-verdict-one-namespace.md`, memory `i681_rambase0_fix` | ✅ yes |
| **G7** | Relax the vector custody rule ([#1269](https://github.com/khawkins98/NewSheep/issues/1269)) / move the injection site ([#1273](https://github.com/khawkins98/NewSheep/issues/1273)) | ⛔ Closed. *"shipping a weakened custody invariant to paper over a memory-aliasing bug"* | [#1269](https://github.com/khawkins98/NewSheep/issues/1269), [#1273](https://github.com/khawkins98/NewSheep/issues/1273), [#1248](https://github.com/khawkins98/NewSheep/issues/1248) | ✅ yes |
| **G8** | Route `0xF20` delivery through the KDP vector table instead of the guest stub | ⛔ **Unfaithful, and the argument for it was retracted.** The guest's own `0xF20` stub *is* the KDP front door (`mtspr SPRG1,r1 / li r1,0xf20 / b <dispatcher>`), so raw delivery to `0xF20` is what real hardware does. `src/include/vector_unavailable.h`: *"No DSI syndrome or KDP shortcut belongs to this exception."* [#1248](https://github.com/khawkins98/NewSheep/issues/1248)'s comment arguing we "substitute a synthetic exception" was overturned two comments later — `ExcEnter` really does set `pc = 0x00000f20` and the guest really does fetch there. **Delivery is already faithful; the stub is what is broken**<br><br>⚠ **AMENDED 2026-09-25 (maintainer-approved; the text above is kept as the historical verdict).** While [#1277](https://github.com/khawkins98/NewSheep/issues/1277) keeps physical `0xF20` unservable (68k-aliased low memory), **stub-equivalent delivery is ALLOWED**, for measured ROM handlers only: apply exactly the stub's register effects, then enter the dispatcher target named in the NK's own vector table. For `0xF20` that is `mtspr SPRG1,r1 / li r1,0xf20`, then the `0x180` dispatcher's contract (SPRG2 = interrupted LR, LR = handler) into `[SPRG3+0x3c]`; for `0x800` FP Unavailable it is the `0x800` stub's own contract (ROM template `0x50300808`: SPRG1 = r1, SPRG2 = LR, handler from `[SPRG3+0x20]`). Stub and dispatcher words re-read from the pinned ROM 9.0.1 image by capstone (VERIFIED, 0 boots). Delivery through the real stub remains the long-term goal once [#1277](https://github.com/khawkins98/NewSheep/issues/1277) is resolved. **Why the objection above no longer blocks it:** the stub and dispatcher are fixed ROM words whose only outputs are that register contract, now reproduced exactly (including `r1=0xf20`, which the shared F00/F20 entry `0x50314240` branches on and which the old framing never considered). **Why now:** the missing exceptions corrupt VM-on heap data today. [#2051](https://github.com/khawkins98/NewSheep/issues/2051) (the NK lazy VR save leaves `v0` = the `mfvscr` image and ROM BlockMove's AltiVec loop splats heap rows; reproduced deterministically in a boot-free harness, interpreter and JIT) and [#2053](https://github.com/khawkins98/NewSheep/issues/2053) (the FP twin: lazy FPR save, `stfd` of a foreign double; harness-reproduced, runtime attribution SUSPECTED). Draft PR [#2052](https://github.com/khawkins98/NewSheep/pull/2052) adds default-off `NS_VEC_GATE`/`NS_FP_GATE` and regression tests showing each gate fixes its harness repro (no boot; VM-on effect UNMEASURED). Matching amendment: [#1286](https://github.com/khawkins98/NewSheep/issues/1286) acceptance item 2; design and option comparison: [#1286 design comment](https://github.com/khawkins98/NewSheep/issues/1286#issuecomment-5836563697). **Not licensed by this amendment:** delivery to an unmeasured handler (anything outside the admitted, prefix-checked ROM entries runs permissively as before), or treating a KDP-table route as satisfying the [#1277](https://github.com/khawkins98/NewSheep/issues/1277) two-namespace work. | [#1248](https://github.com/khawkins98/NewSheep/issues/1248), `vector_unavailable.h`; amended by [#1286](https://github.com/khawkins98/NewSheep/issues/1286) item 2, [#2051](https://github.com/khawkins98/NewSheep/issues/2051), [#2053](https://github.com/khawkins98/NewSheep/issues/2053), PR [#2052](https://github.com/khawkins98/NewSheep/issues/2052) | ⚠ **AMENDED 2026-09-25** — raw delivery to `0xF20` stays with [#1277](https://github.com/khawkins98/NewSheep/issues/1277); stub-equivalent delivery is allowed meanwhile |

---

## 4. The one genuinely unmeasured option — and why its refutation lapsed

**A base selected by TRANSLATION REGIME (real-mode vs translated) for `[0, 0x4000)`.** Never
implemented, never booted, never A/B'd.

It was designed in 2026-06 as variant **b1** and refuted (G3). The refutation's own text carries
its scope condition:

> *"An MSR[DR] discriminator cannot be the separator (both sides are DR=1)… **no DR=0 install to
> discriminate.**"*

and the design doc named the exact escape hatch:

> *"b1's DR discriminator is only needed if a real DR=0 install to these offsets ever appears —
> none does here."*

**One appeared on 2026-09-08.** `ExcVectorUnavailablePC(msr)` (commit `33c8acc70`) delivers
AltiVec-unavailable to raw physical `0xF20` in **real mode** — the first DR=0 access to
`[0, 0x4000)` in the engine's life, **11 weeks after the premise was banked.**

**The 2026-06 cost objection is also retired by machinery built since.** It priced b1 as *"the JIT
low-mem fast path must consult MSR[DR]; NK blocks may flip DR at rfi mid-stream ⇒ per-block base is
unsound if a block spans an rfi. Higher cost."* `emit_shadow_base()`
(`src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp`) now tests `PPCR_MSR` **per access**, not per block,
and is emitted around **every** guest load/store (8 emitters, ~70 call sites, zero bare-`RMEMBASE`
holes remain). The rfi-spanning objection is stale by construction.

**What is de-risked, and what is not.** `src/machine/test_emu_lowmem_alias.cpp` attests the **mach
primitive** (a `copy=FALSE` mirror plus a named-entry overlay, diverging below a window while
staying coherent above it) — its assertions T1–T4. It attests a **per-block, PC-selected** second
base, which is what shipped in `emit_load_mem_base`. It does **not** de-risk an MSR-selected base.
A per-context precedent does ship separately: `ns_m18_lowmem_alias` ([#290](https://github.com/khawkins98/NewSheep/issues/290),
`sheepshaver_glue.cpp`), whose own comment calls it *"the per-context translation the real PPC MMU
supplies."*

### Task-0 Q1 answered (2026-09-10): **DUAL-SEEDABLE WITH CONDITIONS**, gated on one measurement

All 30 `XLM_*` cells (`0x2800`–`0x28D8`, `src/include/xlowmem.h`) fall inside the split window. A
per-cell census classified every writer and reader:

- **Mirrorable (host writes, guest reads).** `XLM_KERNEL_DATA`, `XLM_PVR`, `XLM_BUS_CLOCK`,
  `XLM_ZERO_PAGE`, `XLM_SIGNATURE`, the `XLM_RES_LIB_TOC`/`GET_RESOURCE` family, `XLM_VIDEO_DOIO`.
  The write-site list is small and static (`main.cpp:252-257,267-278,308-309`;
  `sheepshaver_glue.cpp:4900,6243,9209,17448`; `rsrc_patches.cpp:1365+`).
- **Needs nothing (host-only both directions).** `XLM_RUN_MODE`, `XLM_68K_R25` — their only guest
  writers are the `ppc_excp_tbl`/`m68k_excp_tbl` patches, which **SKIP** on 9.0.1+ parcels
  (corroborated by an independent measured record, not just the source annotation). ⚠ Confirm with
  `grep '[ROMPATCH] SKIP.*excp_tbl'` on a real boot log for the ROM asset actually in use.
- **Dead under `EMULATED_PPC`.** `XLM_SHEEP_OBJ`, `XLM_R13`, the `XLM_*_PROC` family,
  `XLM_EMUL_RETURN_STACK`, `XLM_ETHER_*`, `XLM_TOC`.
- **Tightest mirror, still safe.** `XLM_EXEC_RETURN_OPCODE` (`0x284c`) is re-seeded on **every**
  `Execute68k` (`sheepshaver_glue.cpp:6243`) and consumed **from both views in one transaction** —
  a guest halfword fetch by the arena 68LC040 emulator, then a host `ReadMacInt16` at the same
  address in `try_fline_emulop_bridge`. Single writer, always the host ⇒ mirrorable, but it must
  mirror per-call, not at init.

⚠ **THE ONE CELL THAT CAN KILL THE DESIGN IS `XLM_IRQ_NEST` (`0x2818`), NOT
`XLM_EXEC_RETURN_OPCODE`.** (An earlier version of this section named the wrong cell.) It is
**genuinely bidirectional**: the guest does a read-modify-write in the patched `trap_return` EE
riser — `lwz r10,XLM_IRQ_NEST / subi r10,r10,1 / stw r10,XLM_IRQ_NEST`
(`src/rom_patches.cpp:3444-3446`), live on NewWorld by default — while the host does its own RMW in
`DisableInterrupt`/`EnableInterrupt` (`main_unix.cpp:19953,19967`) and reads it at
`main_unix.cpp:19480` and `sheepshaver_glue.cpp:18104`. The loop is closed and load-bearing today:
the host observes `0xFFFFFFFF` parked by the NK, a value **nothing host-side ever writes**.

**GATING MEASUREMENT: does that guest RMW execute with `MSR[DR]==0`?**
- **DR=1** → the guest's RMW stays on NATMEM, coherent with the host's. No mirror needed. Design
  viable.
- **DR=0** → the guest decrements the real-mode page while the host increments and reads NATMEM.
  **Unfixable by seeding** — mirroring a *host* write cannot repair a *guest* write the host must
  observe. **Design dies here and this reopen closes.**

Do not assume: `i1151_identity_ok_was_real_mode` measured ~105.4 M of ~229.6 M guest accesses at
DR=0 on a comparable boot. Real mode is about half this boot's traffic, not a corner case. The
address is printed by `[ROMPATCH] trap_return EE riser ARMED …`; one boot with an MSR-reading probe
at that PC settles it.

⚠ Separately still unmeasured: whether the `sr_init` site (`XLM_KERNEL_DATA` reader, patched under
`// Skip SR/BAT/SDR init`) runs in real mode. That one is **mirrorable either way**, so it shapes
the work but cannot kill the design.

### Task-0 Q3 answered (2026-09-10): R2 is retired — but **the cost estimate that justified the reopen was WRONG**

The reopen argued b1 is now cheap because `emit_shadow_base()` already performs a per-access
`MSR[DR]` test that b1 could ride. **Both halves of that are false.**

**1. R2 is retired, but not for the stated reason.** No JIT block can span an MSR change because
the JIT *cannot compile* `rfi`, `mtmsr`, `mtsr`, `mtsrin` or `sc` at all — each `return false`s and
terminates the block (`ppc-jit.cpp:5186-5189`, `:7049-7051`, `:7390`, and the explicit note *"Branches,
rfi and isync are intentionally absent."*). The per-access test is **not** what saves it. The
conclusion held; the reasoning behind it did not.

**2. `emit_shadow_base()`'s MSR test never fires for the addresses this issue is about.** The emitted
sequence gates on three conditions in series: `ns_m18_vm_shadow_active_flag != 0`, then `MSR[DR]`,
then an **EA-interval test against the selector-56 EA/PA union** (`ppc-jit.cpp:3060-3070`). That
geometry is a main-RAM window; **low memory never intersects it**, so every access below `0x4000`
falls through to the `MOV X10,X19` fallback today. There is no existing per-access low-memory check
to ride.

### The hazards Q3 found, ranked — these are the real scope of b1

1. **⚠ Fetch and data at `[0,0x3000)` already resolve through DIFFERENT paths.** `jit_fetch_ptr()`
   (`ppc-jit.cpp:775-795`) and the interpreter's `vm_read_memory_4(pc())` are **regime-blind and
   address-blind** → NATMEM; the data path `ppc_data_shadow_address()` → NATMEM_EMU
   (`ppc-execute.cpp:1701`). Today `LOWMEM_COHERENT` makes those the same bytes so nothing diverges.
   **Split them and they stop agreeing: a private vector page written through the DATA path would not
   be the page the guest EXECUTES after vectoring to `0xF20`.** b1 as conceived does not obviously
   fix [#1277](https://github.com/khawkins98/NewSheep/issues/1277) — the fetch path does not participate in base selection at all.
2. **The low-memory address test PRECEDES the regime test in the shared classifier.**
   `machine/vm_data_realm.cpp:70-75` routes `NsVmEmuLowmemContains(ea)` to `VM_DATA_EMU_DIRECT`
   *before* it ever consults `!(msr & 0x10)`. So a DR=0 access to `0xF20` is routed to the 68k page
   **today** — the opposite of b1's intent. **b1 is not additive; it must INVERT an existing
   precedence across `vm_data_realm.cpp`, `ppc-execute.cpp` and `ppc-jit.cpp` simultaneously.**
3. **There are TWO independent base selectors in the JIT**, not one: `emit_shadow_base()` and
   `emit_canonical_scalar_terminator()` (`ppc-jit.cpp:11835`), the latter armed for non-arena PCs
   exactly on the post-publish VM-on path. Editing one will pass `test-jit` and diverge at boot.
4. **The per-block PC-selected base survives and is chain-inherited.** `emit_load_mem_base()` is
   emitted at `ppc-jit.cpp:10971`, *above* `chain_entry_start` at `:10996`, so a chained block
   inherits its predecessor's `RMEMBASE`. The "cross-base chaining is structurally avoided"
   invariant is a **comment, not an enforcement** — putting a regime-selected base here reintroduces
   R2 verbatim.
5. **The MSR test is dead pre-publish.** The flag is set only by the selector-56 EMUL_OP
   (`sheepshaver_glue.cpp:2046`). Whether the `0xF20` overwrite happens before or after
   `[NW-VM-SHADOW] INSTALLED` is **unmeasured**.
6. **`ns_m18_guest_host_addr()` breaks for all 51 callers** under a third view — it is
   address-keyed (`ea < 0x3000`) with no regime input (`ppc-cpu.cpp:1763-1768`). ⚠ **Self-referential
   trap: the instruments used to VALIDATE a b1 boot (`NS_M18_REACH` `[0xADDR]`, the probe memory
   fields) are on that list**, so a b1 boot's low-memory receipts are untrustworthy until
   `ns_m18_guest_host_addr` is made regime-aware first. Three of the 51 are *writers* (the NR
   trap-vector installer).
7. **Interpreter-delegated instructions honour no JIT-side base** — `lswx`/`stswx`, `mtmsr`,
   `mtsr`, `rfi`, `sc`, `mfmsr`, `mtspr SDR1/BAT`, and everything under `NS_USE_JIT=0`.
8. **Host/diagnostic `vm_*` is a third path**, deliberately exempted (`ppc-execute.cpp:1639-1641`).
9. **`[0x3000, 0x4000)` is governed by nothing** — every existing predicate stops at `0x3000`,
   while b1's stated range is `[0, 0x4000)`. This is the same unreconciled pair as §6.4.
10. **Mid-block MSR change via exception delivery — SUSPECTED, unresolved statically.**

**Good news worth recording:** the 8 guest-access emitters really do cover everything, including
AltiVec `lvx`/`stvx` (decomposed into 4 word accesses precisely so a `LDR Q` cannot bypass the
machinery, `ppc-jit.cpp:3655-3660`), `lmw`/`stmw`, `lswi`/`stswi`, `lwarx`/`stwcx.`, FP, `dcbz` and
the MMIO backpatch thunk. And `PPCR_MSR` **is** reliable — single-sourced through
`set_msr_architectural()` and pinned by `static_assert`. The 2026-06 claim *"the JIT does not model
MSR[DR] for addressing"* is genuinely obsolete.

**Never-run instrument that would settle hazards 1/5 cheaply:** `NS_M18_SHADOW_JIT_PROBE=1`
(`ppc-jit.cpp:3010-3040`) prints `[SHADOW-JIT-PROBE] never fired` or `FIRED sample_ea=…`. Q3 found
**no evidence in the tree that it has ever been run.**

**Reopening b1 requires the FALSIFICATION-LEDGER REOPEN block.** It has been filed — see the ledger
row `1248-LOWMEM-SHARING-IS-DELIVERY-SAFE`.

---

## 4b. CONSIDERED AND NOT ADOPTED (2026-09-10): split the FETCH view, not the memory map

> ### ⛔ DEMOTED the same day it was proposed. Do not build this without reading the objection below.
>
> It was briefly the lead candidate because it dissolves b1's blockers. It was demoted on an
> independent review whose argument I could not answer:
>
> **Its selector is `ns_m18_instruction_arena_pc(issuing PC)` — the world-keyed arena-vs-not
> selector of PR [#9](https://github.com/khawkins98/NewSheep/issues/9), applied to fetch instead of data.** That is precisely *"a selector operating
> inside a single namespace"*, which the [#681](https://github.com/khawkins98/NewSheep/issues/681) oracle verdict says **can never be right**. It is
> therefore the **fifth pass of the §2 oscillation**, wearing a Harvard hat rather than a
> memory-map one.
>
> It would work for this one wall — real-mode fetch below `0x3000` is only exception entry — and
> then **fail later and less legibly**, because the guest does not know it is on a Harvard machine:
> any NK **real-mode data read of its own vector page** would see the shredded copy while fetch saw
> the mirror. A software I/D split is not what the hardware does; hardware separates by
> **translation**. That was listed as this idea's "second objection" when proposed. It is not a
> footnote — it is the whole thing.
>
> Two further defects: the private image's contents depend on the writer-key being right, and
> §4d/**G14** already concedes that the address-keyed variant of the same idea is **G1 in new
> plumbing**.
>
> **Status: not adopted, not a graveyard entry.** It is a coherent idea whose cost is paid in the
> wrong currency. If the fetch/data incoherence documented in §4 hazard 1 ever needs fixing on its
> own merits, revisit it *then*, with that as the stated goal — not as a route around the namespace
> problem. Retained below in full so the reasoning is not lost.



**Mechanism.** Leave the guest memory map, `LOW_WIN`, `NATMEM_EMU` and **every data path
byte-identical to today**. Give only **real-mode instruction fetch from `[0,0x3000)`** a private
backing image.

**Why this dissolves b1's blocker.** `XLM_KERNEL_DATA` `0x2804`, `[0x478]`, `[0x520]`, `[0x654]`,
`[0xCF0]`, `XLM_IRQ_NEST` and the whole Toolbox trap table are **data**. **None of them is ever
fetched.** The dual-seeding question, the `XLM_IRQ_NEST` bidirectional-RMW gate, and the inverted
`NsVmEmuLowmemContains` precedence all become non-questions. So does hazard 1 in §4 — b1's problem
was that fetch does not participate in base selection; here fetch is the *only* thing that does.

**The chokepoints already exist and are already isolated:**
- `powerpc_cpu::ns_m18_vector_fetch()` (`ppc-cpu.cpp`) — **asserts `IR==0`**, resolves the PA via
  `guest_data_mmu_live_capture_readable_memory_span()`. Once `ns_vector_route` latches, every
  subsequent fetch comes through here.
- `execute_real_mode_bootstrap()` (`guest_isi_live.cpp`), entered on `(msr & 0x20)==0`.
- `paged_mmu_walk_instruction()` already implements `if ((msr & 0x20)==0) { pa = ea; RESOLVED_REAL; }`.

`guest_data_mmu_live_platform.h`'s own header says *"Private instruction-fetch backing
capabilities"*. The facade was built for this.

**Why it is NOT graveyard G1.** G1 killed *mach-VM sub-page privatisation* — a second **mapping**
rounds to the 16 KB page. A private fetch image is a plain host buffer selected by a software
predicate at one call site. Page granularity does not apply. It is also not either §2 pole (the
guest's data view is unchanged), not G7, and not G8 (`ExcEnter` still sets `pc=0xF20`; the guest
still fetches its own bytes at its own address). ⚠ *2026-09-25:* G8 is now amended to allow stub-equivalent
delivery while [#1277](https://github.com/khawkins98/NewSheep/issues/1277) is open (see its row). This option remains the route to real-stub delivery,
which is still the long-term goal.

⚠ **STRONGEST OBJECTION — the private image's CONTENTS.** There is **no host-side image of the PPC
vector page anywhere in the tree**: `grep 7c3143a6 / 38200f20 / 4bfff258` over `SheepShaver/src`
hits **comments only**. The page is installed by the **guest**, via a translated (`MSR=0xd032`)
`0x3000`-byte copy. So a fetch-private image starts **empty**, and the NK's install lands in the
shared page where the image cannot see it.

**Non-forging repair:** a **writer-keyed mirror** — mirror stores into `[0,0x3000)` into the private
image *unless* the issuing PC is in the sealed 68k arena. The predicate already exists and is
already on the hot path: `ns_m18_instruction_arena_pc(v) { return v >= 0x68000000u && v <
0x68100000u; }` (`ppc-cpu.cpp`), and the **measured** writer `0x68061474` is inside it (measured is
correct — `[INTERP-F20-TABLE]` at `I1151-VECTOR-OBSERVER-AUTHENTIC-20260908.md:1000`; ⚠ the ledger
row tagged the same PC SUSPECTED three commits earlier, and both statements co-existed in one
worktree — the banking-without-checking failure this campaign keeps repeating). Nothing is
synthesized; every byte in the image was written by the guest's own PPC-world code.

⚠ **Second honest objection:** this is a software **Harvard** split, and real hardware separates by
*translation*, not by fetch-vs-data. The claim that they are equivalent **for this engine** is the
thing to measure, not assume.

**Historical census proposal — insufficient to approve a mirror.** A low-address fetch
census bucketed by `MSR[IR]` could identify counterexamples within its observed lanes.
A zero `IR==1` bucket does not establish all-lane coverage, instruction/data equivalence,
allocation ownership, or safe mirror contents/lifetime. Likewise, classifying stores by
issuing arena PC does not authenticate the meaning of every write. The earlier claims
that these zeros made the design safe or validated the mirror rule are withdrawn.

The [retained TABLE observation](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-VECTOR-OBSERVER-AUTHENTIC-20260908.md#interpreted-table-pre-access-live-context-matches-the-static-candidate)
is explicitly PRE_ACCESS: it captures `90910000`, EA `F20` and source `5002d808`,
not a completed store or its backing. The [QEMU TABLE comparison](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-QEMU-EXPLORATORY-20260908.md#distinct-loaded-table-operation--corresponding-initializer-context-qualified)
identifies its own corresponding initializer and PA `4F20`; that address is not a
required Sheep mapping. Before implementing a mirror or regime split, establish the
producer → selected backing → physical fetch obligation, including the current
accessor and allocation contract. Source at `7adb2a156` keeps these distinct:
`ppc-execute.cpp:3910–3928` emits before access, its scalar store helper at
`2091–2097` selects the actual data path, while `ppc-cpu.cpp:29938–29960` consumes
registered physical backing for the routed IR=0 fetch. This is a design-review
prerequisite; it does not establish a need for another diagnostic boot.

## 4c. Historical lane-off control — early abort removed, later park unidentified

G4 still applies: `NS_M18_LOWMEM_COHERENT=0` dies at the earlier S3 `[0x478]`
wall and is not a site-level control. The former “do this first” proposal to force
`MSR[VEC]` or bypass the pinned synthesis is historical. The actual later control
used `NS_M18_VECTOR_LANE=0`; it did not establish architectural vector enable or
repair the two namespaces. [#1286](https://github.com/khawkins98/NewSheep/issues/1286) owns that wider guest-handshake requirement.

**Retained outcome (2026-09-10):** the lane-off VM-on arm ran the full 150 seconds,
with zero `[VECTOR-UNAVAILABLE]` records, zero reported SysError/FATAL/bomb markers,
`dec_expiries=11565` and `hwm` 26,952 → 35,778. These marker counts are not visual
proof of no bomb. A single raw `r24=5000bbd2` sample did not identify its park.
The assertion that this was the pre-existing VM-on frontier was explicitly
[withdrawn](https://github.com/khawkins98/NewSheep/issues/1277#issuecomment-5619593567).
The early abort was removed; the later park and its cause were not established
by this control. It does not prove that a namespace repair advances today's VM arm.

The predicted later TLB-miss-vector failures remain withdrawn: the engine's
`ExcClass` has no such class, and the 7400 hardware-walks its page tables. Preserve
this refutation rather than reviving a seven-deliverable-vector crisis. Neither
this control nor a sampled zero supplies the mirror/translation contract above.

## 4d. Additional graveyard entries (2026-09-10)

| # | Approach | Verdict |
|---|---|---|
| **G9** | **Relocate the 68k Toolbox trap table** off `0xE00` | ⛔ **Not a lever we hold.** The base is a **hardcoded immediate in two separate ROM instructions** — `lea $e00(d0.w*4),a1` in `_GetTrapAddress` and `move.l $1e00(d2.w*4)` in the A-line dispatcher. Zero hits for a relocatable base anywhere in `src` or `docs`. Only entry *values* move |
| **G10** | **Change `PVR` off 7400** so the ROM does not take the AltiVec path | ⛔ Not cheap and not isolated. `'ppcf'` derives its class byte from the PVR high halfword and returns full features only for `{0x0c,0x10,0x11}`. That bit gates the 68k producer writing the MixedMode save-pool base into `EmulatorData+0xE0`; the measured negative control (POKE #26 gate-off → pool `0`) **regresses to the `0x680b07f0` park**. `main_unix.cpp` also overwrites PVR unconditionally — no pref, no env |
| **G11** | **Restore the stub at delivery time** | ⛔ The stub is `mtspr SPRG1,r1 / li r1,0xf20 / b -0xDA8` → branches to `0x178`, and the routed trace then ran **957 instructions** before dying at `PC 0x1E10`. Patching 12 bytes leaves the rest of real-mode dispatch reading shredded memory; restoring them destroys Toolbox entry `0x48`. Also G7 in new clothes |
| **G12** | **`MSR[IP]` prefix relocation** to `0xFFF00F20` | ⛔ `ExcVectorUnavailablePC()` already honours it, but there is no guest stub at `0xFFF00F20` and the guard explicitly stops with `UnsupportedBacking` when IP is set. Two prefixes exist architecturally and neither is ours to choose |
| **G13** | **Write-protect the arena out of the PPC cells** | ⛔ The table entries must land for the 68k `$AA48`-family traps to dispatch. Denying the write breaks the 68k tenant instead of the PPC one — §2 pole-flipping with extra steps |
| **G14** | **Re-register a private extent at `pa 0..0x3000` in the geometry registry** | ⛔ **The trap version of §4b.** `guest_data_mmu_live_*` is shared with data consumers, so an address-keyed registry change **is** a G1 re-run with new plumbing. §4b must select the private backing **at the fetch call site**, never by changing published geometry |

⚠ **Correction to §4's emitter reading (2026-09-10):** `emit_shadow_base()` emits `TBZ W11,#4,fallback`
— bit 4 is `0x10` = **`MSR[DR]`**, branching to the plain `RMEMBASE` when DR is **zero**. The shipped
selector therefore takes its second base only in **TRANSLATED** mode, which is the **opposite** of
what a real-mode split needs, and **`MSR[IR]` (`0x20`) is not tested there at all.**

## 5. Shelved on an expired precondition — needs re-derivation, not re-adoption

**route-(b)/b2 — skip the guest NK vector copy at `0x0159c3b8`.** Keeps `[0x478]` coherent, needs
no JIT change. Parked in 2026-06 behind *"re-measure ONLY after IRQ delivery advances the boot"* —
a precondition satisfied by PR [#47](https://github.com/khawkins98/NewSheep/issues/47) and never revisited.

⚠ Its faithfulness argument rests on *"the phys-0 image is vestigial"* — **the same premise the
ledger has now falsified**. Re-derive it before adopting it.

⚠ Note `0x0159c3b8` is itself **disputed**: it disagrees with Trampoline ELF va `0x0020f248` by
exactly `0x3000` under ADDRESS-CODEX's own relocation delta. **Do not cite it until re-derived.**

---

## 6. Stale premises still in the tree (corrected 2026-09-10, listed so they are not re-introduced)

1. `src/Unix/main_unix.cpp` W3 seed — *"The EMU page is never touched by the PPC vector copy… so
   this seed is stable"*. **False under `LOWMEM_COHERENT`**: the EMU page **is** `NATMEM|0`. PR
   [#1267](https://github.com/khawkins98/NewSheep/issues/1267) measured the consequence — `[HEAVY-68K] 68k reset vectors re-seeded … [0]
   7c3143a6→00100000`, overwriting a word holding the stub prologue. **We clobber the vector page
   from the host too, not only via the guest's trap table.**
2. `src/kpx_cpu/sheepshaver_glue.cpp` `[0]/[4]` re-seed — *"once step-4 lands this re-seed becomes a
   no-op and should be removed"*. **Step-4 landed (PR [#9](https://github.com/khawkins98/NewSheep/issues/9)) and was then un-landed (PR [#33](https://github.com/khawkins98/NewSheep/issues/33)).** The
   stopgap has been load-bearing for four months. It is the oscillation, written into a comment.
3. POKE-LEDGER row 8 names an opt-out **`NS_M18_NO_LOWMEM_COHERENT` that does not exist** anywhere
   in the source. The gate is a `MachineFrontierGate`; the opt-out is `NS_M18_LOWMEM_COHERENT=0`
   (which is graveyard entry G4 — not a valid control).
4. `LOW_WIN = 0x4000` (`main_unix.cpp`) vs `ea < 0x3000` (`ppc-cpu.cpp:1765`,
   `ns_m18_guest_host_addr`) have disagreed since day one and are still unreconciled.

---

## 7. Before you propose anything

0. Are you routing around the **one-namespace defect** with a selector that lives inside one
   namespace (world-keyed, PC-keyed, fetch-vs-data)? → It will work for one wall and fail at the
   next. See §4b's demotion and the [#681](https://github.com/khawkins98/NewSheep/issues/681) verdict. The only real exits are two namespaces ([#1286](https://github.com/khawkins98/NewSheep/issues/1286)) or
   removing a writer.
1. Is it an **address-range split**? → **G1. Stop.** It is physically impossible on this host.
   ⚠ Note a **regime-keyed** base is *not* G1: G1 forbids splitting by ADDRESS inside `[0,0x4000)`,
   where 16 KB page granularity makes it impossible. Selecting a base by `MSR` splits by *access
   path*, so the page-granularity argument does not reach it. Do not cite G1 against b1.
2. Is it one of the **two poles** in §2? → You are in the cycle. Say which pole's known breakage
   you are accepting, and why it is better than the other's.
3. Is it in the **graveyard** (§3)? → Re-propose only with a ledger REOPEN block.
4. Does it assume the **phys-0 vector page is vestigial for delivery**? → That premise is
   **FALSIFIED**.
5. Does your A/B use **`NS_M18_LOWMEM_COHERENT=0`** as the control? → **G4.** That arm never
   reaches the site.
