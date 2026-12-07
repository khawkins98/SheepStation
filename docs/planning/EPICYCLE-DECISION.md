# Epicycle: history and decision

**Status: closed 2026-11-12** by the maintainer, after the WP0 measurement in
[#2927](https://github.com/khawkins98/NewSheep/issues/2927). This is a permanent record of why we
tried a hypervisor-backed CPU, what happened, and what we kept. It is not current guidance for
CPU work: [#2927](https://github.com/khawkins98/NewSheep/issues/2927) owns the live programme and
[ARCHITECTURE](../ARCHITECTURE.md#design-principle-as-thin-as-necessary) owns the design
principle. **Retire** only by superseding it: if the work is reopened under
[When to reconsider](#when-to-reconsider), the new tracker links here and this file stays as the
history. The evidence reports behind it are in
[`archive/2026-11/epicycle/`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/README.md).

Evidence labels below: **VERIFIED** (measured or decoded), **SUSPECTED** (leading explanation,
not tested), **ESTIMATED** (arithmetic on measurements), **REPORTED** (taken from an earlier
document without re-deriving it).

## In short

Twice in ten days we tried to run NewSheep's guest code on Epicycle, a PowerPC CPU whose
translated code runs inside a Hypervisor.framework virtual machine. The first attempt (v1) swapped
only the CPU inside the working SheepShaver and reached the Mac OS 9 Welcome screen, then stopped
on a QuickTime address error and five host kernel panics. The second (v2) grew into its own
machine with its own firmware and devices, ran in an interpreter, and stalled at a gray screen.
A two-boot measurement of main then showed that RAM-region JIT code, the part a hardware MMU
could speed up, is 15.7% of the CPU thread against a 30% kill line, and the C-side software
translation bucket is about 5.8%. The boot also executes 54.4M system-class instructions, each an
exit if delegated to main's interpreter (13.4M if SPRG/SRR moves stay in the VM; 8.7M with
optimistic batching). The work was closed as not worth continuing on this workload. It was not
judged wrong; it left a QEMU 9.2.2 oracle, an explanation of the "trap 15"
stop, four harvested fixes and a measured plan for thinning main's own CPU.

## At a glance

Summary of the sections below; each cell is labelled there.

| | Main (NewSheep) | Epicycle (Ptolemy's core) | v1: CPU swap inside SheepShaver | v2: own machine |
|---|---|---|---|---|
| Guest code runs as | PPC→ARM64 JIT in an ordinary host process | PPC→ARM64 JIT (or `interp.c`); translated code runs inside a Hypervisor.framework VM | Epicycle's stock `jit_run` | Donor C interpreter, outside the VM after the loader |
| PowerPC address translation | Software TLB (Coherent Memory, `NS_M18_XLATE`) | The VM's own page tables: a guest load is a host load plus a byte swap | As Epicycle | As Epicycle |
| System-class instructions, EmulOps, traps | An in-process call | Each leaves the VM; per-exit cost never measured | As Epicycle | As Epicycle |
| Firmware, drivers, 68k services | SheepShaver's patched ROM, EmulOps, HLE drivers, Execute68k | Not provided by the CPU core | Kept SheepShaver's | Own Core99 firmware model, raw ROM, no HLE |
| Furthest point | Product path (alpha) | Classic Mac OS startup is a known limitation upstream | Welcome to Mac OS, then QuickTime address error; five host kernel panics | Gray screen, "trap 15" |
| Status | Live | Unchanged upstream | Closed 2026-11-12 | Closed 2026-11-12 |

## What Epicycle is

| Aspect | Detail |
|---|---|
| Donor | Epicycle, the CPU core of [dadanobel/ptolemy](https://github.com/dadanobel/ptolemy/tree/0ee08b845ffa359fc4be0a4f546d43dbc4e4ad29), a third-party PowerPC Mac emulator for Apple Silicon. Its README lists Classic Mac OS startup as a known limitation ([PPC-HVF decision](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/PPC-HVF-ARCHITECTURE-DECISION.md#sources-and-retirement)). |
| Pin | `0ee08b845ffa359fc4be0a4f546d43dbc4e4ad29`; upstream had no newer commit when rechecked on 2026-11-12 (v2 vendor README). |
| Licence | Root `LICENSE` is the GNU GPL v2 text; `altivec.c` and `vmx_neon.h` carry `GPL-2.0-or-later`; other files have no per-file notice. v2 vendored it under `SheepShaver/src/kpx_cpu/vendor/ptolemy/` with `PROVENANCE.tsv` and `LOCAL-ADAPTATIONS.tsv`, as a [Tier 3 port](../../CONTRIBUTING.md#sources-and-donor-policy). Nothing from it is on main. |
| What the hypervisor does | Hypervisor.framework on Apple Silicon virtualizes ARM64 only. Epicycle still translates PowerPC to ARM64 with its own JIT (or interprets with `interp.c`); the translated code runs inside the VM, and the VM's own page tables implement the PowerPC MMU, so a guest load is one host load plus a byte swap. Block linking, an inline jump cache and pinned registers are ordinary JIT techniques that do not need the hypervisor. |
| What it does not do | It does not make firmware or devices cheaper, and every instruction that needs host C++ (`sc`, `rfi`, `mtmsr`, traps, SPR and timebase access, EmulOps) leaves the VM. Each exit is a round trip whose cost was never measured on this host. |

Related but separate: the 2026-11 HVF research stands of
[#2808](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/PPC-HVF-ARCHITECTURE-DECISION.md) (`tools/experimental/ppc-hvf-*`) and the AppleWorks
value study [#2827](https://github.com/khawkins98/NewSheep/issues/2827)/[#2828](https://github.com/khawkins98/NewSheep/issues/2828), which was parked under [#2927](https://github.com/khawkins98/NewSheep/issues/2927) on 2026-11-12 with its timing INCONCLUSIVE.

## Why we tried it

Mac OS 9.2.2 on its own ROM needs real address translation, which is why Coherent Memory (a
software TLB, `NS_M18_XLATE`) became the default. A hardware-backed MMU is the usual modern answer,
and the [#2808](https://github.com/khawkins98/NewSheep/issues/2808) stands showed HVF could mirror PowerPC BATs and page tables. The 2026-11-03 PRD
called Epicycle "production-grade" and cited a 6,269 MIPS chained loop and 0.012 µs per EmulOp
trap. Both were synthetic. The restart review later said the PRD overstated the starting point,
and the 2026-11-12 strategic review noted that 12 ns cannot be a VM exit, so that trap stayed
inside the VM and says nothing about exit cost.

## v1, 2026-11-03 to 2026-11-07: a CPU swap inside SheepShaver

**Shape (VERIFIED, archivist brief).** Epicycle's stock `jit_run` replaced the CPU inside
`emul_ppc()`. Everything else was the working SheepShaver: the patched ROM, EmulOps, HLE drivers,
Execute68k, NewSheep's NanoKernel exception shims, the MMIO bus, clock and IRQ, and Routed Memory
(Coherent Memory was not yet default). Branch: 307 commits, 226 files, +32,459/-645 over its
merge base. Draft PR [#2843](https://github.com/khawkins98/NewSheep/issues/2843); offline tracker [#2830](https://github.com/khawkins98/NewSheep/issues/2830).

**How far (REPORTED, functional, timing-unqualified):** Happy Mac at 27 s on 2026-11-05; Welcome
to Mac OS by 27 s once identical BAT republications stopped flushing the code cache (85 s
without); then a "QuickTime / address error" alert (`$AF0` = `0002`) by 85 s.

**What stopped it:**

- **The QuickTime address error.** A Memory Manager free-list walk crossed a physical, split-view
  "blue", physical chain and faulted. Offline reconstruction found a corrupt resource-block header
  at `00e07570` (size `00ff7c20`, next `00000300`). **Its producer was never observed.** A heap
  chain crossing alias views is the class Coherent Memory was built to remove; v1 was never run on
  Coherent Memory, so that remains a guess.
- **Host kernel panics.** Three on 2026-11-03 (SPTM `VIOLATION_ILLEGAL_MAPPING_TYPE`, page type
  `XNU_USER_EXEC`, at the 68k arena exec alias `0x00f80000`); one on 2026-11-04 (`XNU_USER_DEBUG`
  at stage-2 `0x500d8000`, ROM); one on 2026-11-05 (`XNU_USER_DEBUG` at `0x500ac000`, inside
  `hv_vcpu_run` called from `jit_run`). The only explanation is source-level: in public xnu-12377,
  making a mapping executable can set the debug page type without a debugger, and our host ROM
  RW-to-RX transition fits that pattern; the shipping kernel's path is unconfirmed. A candidate
  that maps PPC data non-executable and the host ROM read-only (`7c1ebcca1`) survived a 30 s and a
  90 s checkpoint: bounded observations, not host safety. A host security alert reported during the
  same period also stopped live probes; its trigger was never identified.

v1 was parked on 2026-11-07. A [restart review](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-07-restart-review.md)
recommended keeping its branch as the research record and rebuilding a small adapter on main.

## v2, 2026-11-07 to 2026-11-12: from adapter to own machine

The plan ([draft](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-07-successor-issue-draft.md), [#2885](https://github.com/khawkins98/NewSheep/issues/2885)) was a
small adapter: Epicycle as an optional CPU under Coherent Memory, contracts proven in host-only
tests first ([#2886](https://github.com/khawkins98/NewSheep/issues/2886), [#2890](https://github.com/khawkins98/NewSheep/issues/2890), [#2897](https://github.com/khawkins98/NewSheep/issues/2897), [#2898](https://github.com/khawkins98/NewSheep/issues/2898), [#2906](https://github.com/khawkins98/NewSheep/issues/2906)). Three turns on 8-9 November changed the product
(VERIFIED from commits and plan documents, archivist brief section 3):

1. **Own machine (11-08).** Extracting the real Trampoline preparation from the legacy CPU was
   blocked, so v2's startup branched before `vm_init`/`InitAll` and took ownership of the ROM, a
   Core99 firmware model and the Open Firmware calls. Trials reached the pre-NanoKernel stop
   `0x20542c` after 68 firmware calls.
2. **Interpreter only (11-09).** The JIT's cross-block links were removed as unsafe, and the
   post-loader phase ran in the donor's portable C interpreter, outside the hypervisor.
3. **Raw ROM, no HLE (11-09 evening).** No `PatchROM` and no EmulOp/Execute68k service stack,
   contradicting a review the same day that recommended reusing those services. A direction on
   11-11 to "boot first, reuse archived services" did not reverse it.

Each turn was a reasoned local decision. None went to the maintainer as a change of product
shape, and nothing pulled the work back; the
[agent-team rules](../dev/HOW-WE-WORK.md#working-with-agents) now require that.

**Where it stalled.** 305 commits, 239 files, +49,981/-730 over merge base `fe9c2e584`. The last
trial showed a gray stipple and stopped at "trap 15" after 1,227,517,520 attempts; no Happy Mac.

**The explanation** ([trap-15 analysis](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-12-trap15-analysis.md),
[QEMU oracle](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-12-qemu-oracle-report.md)):

- VERIFIED (decode of two trials' RAM dumps): NanoKernel call 15 (`twi 31,r31,15` at `0x6806e8fc`)
  is a fatal debugger stop that waits for a serial-console key. The 68k emulator branches to it
  only when all 7 of its exception save records are in use. All 7 were held by the native Time
  Manager interrupt handler nested inside itself seven levels deep, inside ROM StartInit.
- SUSPECTED (leading hypothesis, never tested on v2, which refused the clock switches): v2 took
  guest time from the host wall clock while interpreting at roughly 0.3-1.4M instructions/s, so a
  16.6 ms tick arrives every ~5k-23k instructions (at 0.3-1.4M instructions/s) and the handler re-enters before it finishes.
- VERIFIED in QEMU: a healthy boot never has more than 2 save records in use. QEMU slowed about 77
  times (`-icount shift=8`) passes ROM `ffc00344` and never reaches its return at `ffc0034a` in
  15.27B instructions, the same frontier as v2. Its logged depth is at least 3: the allocation log
  is capped and covers only the first 3.48B instructions, so depth beyond that is unmeasured;
  slot 15 was never hit over the whole run (uncapped census). So a slow CPU alone reproduces the
  same frontier without trap 15; whether it alone can fill all seven records is not settled.

## The measurement that closed it (WP0, 2026-11-12)

Arm: `origin/main` `fe9c2e584` plus two local default-off diagnostic commits; Coherent Memory,
universal 9.2.2 with its v02.28 ROM, guest VM off; profile `newworld-native-product-v0228`, native
NVRAM on; private clone of an installed 9.2.2 disk under an exclusive measurement lock. Both boots
reached READY at the Finder. ([#2927 WP0 result](https://github.com/khawkins98/NewSheep/issues/2927#issuecomment-6823494886),
[report](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-12-wp0-exit-cost-report.md).)

| Boot | CPU-s to READY | Wall | Blocks dispatched | load5 start/end |
|---|---:|---:|---:|---|
| B1, census + one 35 s `sample` | 28.18 | 49.3 s | 404.0M | 6.51 / 5.37 |
| B2, clean | 26.71 | 36.9 s | 415.2M | 5.01 / 4.31 |

- **Delegated (system-class) instructions to READY, B1: 54.4M.** SPRG reads 25.5M and writes
  3.3M; SRR reads and writes 6.2M each; `rfi` 4.2M; DEC reads 3.0M; `tw`/`twi` 2.8M; `sc` 1.2M;
  `mftb` 0.9M; `mtmsr` and `mtsr` 0.5M each.
- **CPU-thread share, one 35 s sample window (15,063 samples):** dispatcher, lookup and guards
  about 24-27%; idle 17.9%; JIT code in the 68k arena 11.1%; JIT code in RAM 15.7% (NanoKernel
  10.7%, other 5.0%); JIT code in ROM 4.8%; HLE, devices and observers 11.2%; interpreter handlers
  for delegated instructions 6.1%; XLATE (software translation) 5.8%; compile 0.5%.

Against the kill lines registered before the run:

| Kill line for any Epicycle backend | Result |
|---|---|
| Projected exit cost above 25% of CPU-s to READY | With every system instruction delegated (54.6M exits including interrupts), crossed at any per-exit cost above 0.12 µs. v1's logs bound its mean at no more than 1.17 µs (an upper bound that includes guest work). At an assumed 1-3 µs the added cost is 205-614% of main's CPU-s; with SPRG/SRR moves kept in the VM (13.4M exits), 50-151%; with the most optimistic batching (8.7M exits), 33-98%, crossed only above about 0.77 µs per exit, so that case rests on the assumed exit cost. |
| RAM-region JIT code below 30% of the CPU thread | 15.7% including the NanoKernel, 5.0% without it. This is the leg that needs no assumed quantity. |

**Limits.** One boot each. Per-exit cost was assumed, not measured: the HVF microbenchmark was
skipped because no HVF binary could be called host-safe. Exits were counted per instruction, not
per batched exit. The sample missed the last ~12 s before READY and includes sampling overhead;
a later read found some samples mislabelled (see the WP5 design), which only lowers the JIT-code
shares. The NanoKernel address range came from the codex.

**Decision.** On the maintainer's decision, [#2885](https://github.com/khawkins98/NewSheep/issues/2885), [#2886](https://github.com/khawkins98/NewSheep/issues/2886), [#2890](https://github.com/khawkins98/NewSheep/issues/2890), [#2895](https://github.com/khawkins98/NewSheep/issues/2895), [#2897](https://github.com/khawkins98/NewSheep/issues/2897), [#2898](https://github.com/khawkins98/NewSheep/issues/2898), [#2902](https://github.com/khawkins98/NewSheep/issues/2902), [#2904](https://github.com/khawkins98/NewSheep/issues/2904),
[#2906](https://github.com/khawkins98/NewSheep/issues/2906), [#2924](https://github.com/khawkins98/NewSheep/issues/2924) and draft PRs [#2922](https://github.com/khawkins98/NewSheep/issues/2922) and [#2925](https://github.com/khawkins98/NewSheep/issues/2925) were closed as superseded by [#2927](https://github.com/khawkins98/NewSheep/issues/2927); [#2827](https://github.com/khawkins98/NewSheep/issues/2827) and [#2828](https://github.com/khawkins98/NewSheep/issues/2828) were
parked under it. The closing comments say it plainly: a not-worth-continuing decision on measured
value for this workload, not a claim that the work was wrong.

## What we took from it

**A QEMU 9.2.2 oracle.** The first landmark ladder for 9.2.2/v02.28 (OpenBIOS reset, Trampoline,
NanoKernel, 68k emulator cold entry, StartInit call sites `1fe` to `39bc`, ScreenBase and BootDrive
stores, Happy Mac), with a healthy failure baseline from emulator start to Happy Mac in run r2:
687,034 program traps, 7,060 `sc`, 3,278 DSI, 1,696 external, 1,498 FP-unavailable, 552 DEC.
QEMU instruction counts vary by tens of percent between runs, so only order is comparable. Tools:
[#2933](https://github.com/khawkins98/NewSheep/issues/2933) (plugin and driver, merged), [#2934](https://github.com/khawkins98/NewSheep/issues/2934) (landmark manifest, merged), [#2935](https://github.com/khawkins98/NewSheep/issues/2935) (exception census and
save-record depth witness on main, still open on 2026-11-12). The first main-versus-QEMU comparison is
**UNDETERMINED**: a "diverged at `rom-70322`" candidate was
[withdrawn after review](https://github.com/khawkins98/NewSheep/issues/2927#issuecomment-6824830231):
the miss points to a blind spot in the latch, so "no divergence found" is an absence of a finding, not a certified
match.

**Trap 15 and the save-record pool (v02.28, VERIFIED unless marked).** Program-trap table at
`[KDP+0x5f0]`; slot 15 is the fatal serial-console debugger stop. Save-record allocate at
`6806e304`/`e328`, release at `e474`, pool-full branch to `6806e8fc`; pool base `[EDP+0xe0]`,
stride `0x220`, 7 records. StartInit landmarks `ffc00344` (`bsr.l ffc01910`) and its return
`ffc0034a`. Physical addresses come from v2's layout and may not carry over to main. This explains
the 7-deep terminal state of [#2285](https://github.com/khawkins98/NewSheep/issues/2285) on main as a symptom, not a sizing bug. These facts are not yet
in `addresses.tsv`.

**Harvested fixes** (each red-teamed before landing; [harvest inventory](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-12-harvest-inventory.md)):
[#2930](https://github.com/khawkins98/NewSheep/issues/2930) serial allocation before backend open, [#2928](https://github.com/khawkins98/NewSheep/issues/2928) `sheep doctor` stale-configure check,
[#2929](https://github.com/khawkins98/NewSheep/issues/2929) Open Firmware instance-handle bounds and [#2931](https://github.com/khawkins98/NewSheep/issues/2931) serial open unwind (all merged on 2026-11-12); follow-ups filed from the reviews: [#2932](https://github.com/khawkins98/NewSheep/issues/2932) (unbounded Open Firmware names and lengths), [#2937](https://github.com/khawkins98/NewSheep/issues/2937) (etherhelper
`read_packet` length check), [#2938](https://github.com/khawkins98/NewSheep/issues/2938) (CheckLoad XLATE staging order), [#2939](https://github.com/khawkins98/NewSheep/issues/2939) (`sheep boot` falls back to the
9.2.1 rig without `--profile`) and [#2941](https://github.com/khawkins98/NewSheep/issues/2941) (serial worker and pty follow-ups).

**Archived device diagnostics (2026-11-23).** Three fixture-only drafts were closed with their
branches and discussion retained. Their controlled results guide separate device work:

- **Serial completion and lifetime.** A completed host operation can still be pending to `KillIO`
  until guest completion runs. A worker join leaves queued or executing deferred tasks to account
  for, including completion callback reentry. Track the cancellation and storage lifetime
  contract in [#2941](https://github.com/khawkins98/NewSheep/issues/2941). [Fixture and follow-ups](https://github.com/khawkins98/NewSheep/pull/2865)
- **Serial worker waits.** The modeled failed wait fell through to I/O and completion. The
  landed open unwind covers its own error path. Worker wait handling still needs to treat a failed
  wait as no command, with cancellation and pending completion covered in
  [#2941](https://github.com/khawkins98/NewSheep/issues/2941). [Fixture](https://github.com/khawkins98/NewSheep/pull/2873)
- **Prime buffer access.** The storage fixture distinguished unspecified from explicit write
  intent. Any production change needs to establish live reachability and preserve the guest-read
  and guest-write contracts, including zero-length behavior and device-specific error ordering.
  [Fixture](https://github.com/khawkins98/NewSheep/pull/2874)

**JIT techniques weighed** ([way-forward proposal](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-12-way-forward-proposal.md),
[WP5 design](2026-11-12-CPU-DISPATCH-THINNING.md)):

| Technique | Verdict for main | Evidence |
|---|---|---|
| Hardware (HVF) translation | Out on this workload | WP0: RAM-region JIT code 15.7% of the CPU thread against a 30% line; C-side XLATE about 5.8%; 54.4M system-class instructions, exits if delegated ([correction](https://github.com/khawkins98/NewSheep/issues/2927#issuecomment-6825792536)) |
| Native SPRG/SRR/MSR/SR moves | In, narrowed (WP5 C2) | 41.2M of the 54.4M delegated instructions are plain SPRG/SRR moves (41.75M with `mfmsr`/`mfsr`, MEASURED bound). Measured later: SPRG moves stay bridged because the default-on retry-tail reuse keys NanoKernel blocks by exact length, so the native set is SRR plus `mfmsr`/`mfsr`, about 12.4M fewer dispatches (n=1 pair) |
| Hoisting default-off observer tests out of the dispatcher | In (WP5 C1) | About 40% of the C round trip between blocks (ESTIMATED) |
| Inline jump cache for ROM and arena targets | Conditional (WP5 C4) | Only if an exit histogram shows at least 100M such indirect exits |
| Native `bctr`/`bclr` without linking or a jump cache | Out | Two earlier trials (comment at the `bcctr` case in `ppc-jit.cpp`): one 7.3% slower, one unchanged; ceiling about 2% (ESTIMATED) |
| Faster load/store hit path | Deprioritised (WP6) | XLATE 5.8%; JIT code about 32% in total, under the 50% threshold |
| Global register pinning; first-N per-site target caches (PR [#470](https://github.com/khawkins98/NewSheep/issues/470)) | Out | Pinning means rewriting every emitter's scratch convention for a speculative gain; [#470](https://github.com/khawkins98/NewSheep/issues/470) measured 98.2% third-or-later misses at megamorphic sites |
| Native `rfi`, `sc`, `tw`, `mtmsr`, DEC, `mftb` | Out | Each carries a main contract (IPL mirror, delivery, VirtClock) |

**Dispatch findings (ESTIMATED from the WP0 sample).** About 49% of busy main-thread time is the C
round trip between JIT blocks, roughly 29 ns per dispatch paid about 415M times; about 40% of
that (2,435 of about 6,050 samples) is tests for observers that are off by default. Bridges to `jit_interp_one` end 140.0M of
404M dispatches (34.7%, MEASURED).

**A census of main's non-architectural CPU contracts** (source-only), now summarised in
[ARCHITECTURE](../ARCHITECTURE.md#design-principle-as-thin-as-necessary). **The
[agent-team rules](../dev/HOW-WE-WORK.md#working-with-agents)** that this work showed were needed.

## Why the trade favours main on Mac OS 9

This section draws the measurements above into one argument. It is a judgement about Mac OS 9.2.2
boot to READY with guest VM off, not a general verdict on hypervisor-backed CPUs.

- **The workload is system-heavy (VERIFIED for boot, WP0).** Mac OS 9 keeps the NanoKernel, the
  ROM's 68k emulator, interrupts and timebase reads in constant use: 54.4M system-class
  instructions to READY. On main each is an in-process call. Under Epicycle each is a VM exit, or
  8.7M exits with the most optimistic batching.
- **The hypervisor speeds up the small part (VERIFIED, WP0).** Hardware translation helps only
  RAM-region JIT code, 15.7% of the CPU thread against a 30% line. The software translation it
  would remove is about 5.8%.
- **SheepShaver's integration is the asset, and exits tax it (INFERRED).** EmulOps, HLE drivers
  and Execute68k are what let Mac OS 9 run without a full board model, and each is a host call. v1
  kept them and got furthest; v2 dropped them and stalled. A full-machine design already exists in
  QEMU `mac99`, which we keep as the oracle.
- **The gains were separable (VERIFIED, WP5).** Block linking, the inline jump cache and pinned
  registers do not need a hypervisor. The jump cache built on main cut host instructions to READY
  by about 28% against itself off (n=3 per arm, one medium; see the
  [dispatch-thinning design](2026-11-12-CPU-DISPATCH-THINNING.md)).
- **Standing costs (VERIFIED for the panics).** Five host kernel panics with no shipping-kernel
  root cause, an unmeasured exit cost, and a GPLv2 donor core with its own maintenance burden.

**What would weaken it.** Each maps to a condition in [When to reconsider](#when-to-reconsider):
an application whose CPU thread is dominated by RAM-region data access (condition 2; WP0 measured
boot only); guest VM on, where translation gets harder (parked on 2026-11-14, not revisited except
as a Coherent Memory design); and a measured exit cost far below the assumed 1-3 µs (condition 1).

## What remains unknown

- The producer of v1's corrupt QuickTime heap header.
- The root cause of the v1 host panics on the shipping kernel. No Epicycle or other HVF binary
  should be treated as host-safe; the standing rule is
  [AGENT-CONTEXT's](../dev/AGENT-CONTEXT.md#shared-host-safety).
- Whether v2's stall is the clock (untested on v2), and what second defect takes v2 to depth 7
  where a slowed QEMU stops at 3.
- The trigger of the reported host security alert.
- The cost of one VM exit on this host, and any application workload: WP0 measured boot to READY
  only.

## Where everything is preserved

| What | Where |
|---|---|
| v1 branch | `khawkins98/epicycle-cpu-core-handoff` (also `feat/epicycle-cpu-core`) at `74c5dd8a1`; its planning docs, including [panic recovery](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-04-panic-recovery.md) (archived copy on main) and [parked pickup](https://github.com/khawkins98/NewSheep/blob/74c5dd8a18e363e58da3859c2c3bd641b970183b/docs/planning/2026-11-07-EPICYCLE-PARKED-PICKUP.md), are under `docs/planning/2026-11-0*-EPICYCLE-*.md` there |
| v2 branches | `khawkins98/epicycle-os-services` at `882a88070`; `khawkins98/epicycle-v2-invocation-owner` at `56b3efc8e`; component branches `khawkins98/epicycle-*`; plans under `docs/planning/newsheep/EPICYCLE-*.md` on those branches |
| Local, unpushed | `khawkins98/epicycle-thin` (pristine donor at `0ee08b84` plus five small patches, opt-in build switch, gates UNMEASURED); `khawkins98/epicycle-measure` (WP0 diagnostic counters) |
| HVF value study | `khawkins98/issue-2827-hvf-production-value` at `07bfc5e94` |
| Raw evidence (maintainer-local) | `/Users/Shared/macemu/dumps/epicycle-foxface-20261104/` (v1); `/Users/Shared/macemu/dumps/epicycle-v2-2886-20261107-f9dg2ajs/` (v2, and the `lead-20261112-*` QEMU, WP0 and WP1 packets) |
| Reports | [`archive/2026-11/epicycle/`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/README.md) |
| Falsification records | [`FALSIFICATION-LEDGER.md`](../dev/FALSIFICATION-LEDGER.md): `EPICYCLE-HVF-BACKEND-FASTER-ON-922-BOOT`, `NATIVE-BCTR-WITHOUT-LINKING-CUTS-DISPATCH`, `EPICYCLE-V2-RAW-ROM-OWN-MACHINE-ROUTE` |

## When to reconsider

A thinned hypervisor CPU is reconsidered only if all three hold ([#2927](https://github.com/khawkins98/NewSheep/issues/2927)):

1. A measured exit cost under 10% of CPU-s to READY.
2. Data access is still at least 35% of the CPU thread after the load/store work (WP6).
3. The contract-removal packages (WP3, WP4) have landed, so a second CPU has fewer contracts to
   honour.

"Thin" would then mean the stock vendored donor with a patch under 300 lines, one adapter file
under 1,000 lines, main's interpreter authoritative for system instructions, `check_spcflags` the
only delivery path, an interpreter-only stage first, and host safety cleared separately. For an
application workload, the cheap first step is a CPU-thread attribution of that application on
main, using the WP0 method. If the project's scope ever widens to Mac OS X, unpatched ROMs or
several machine models, a full-machine design becomes the right question; prefer contributing to
QEMU or DingusPPC over writing a new emulator.
