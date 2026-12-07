# OF-CI fidelity — status + how to audit

> **Note (2026-08-04):** 3 commit hashes cited below name pre-rewrite commits and no longer resolve. History was rewritten to strip AI-attribution trailers ([#491](https://github.com/khawkins98/NewSheep/issues/491)); content is byte-identical but every SHA changed. The hashes are kept as historical labels — prefer the `#NNN` issue and PR references. See [`docs/README.md`](../README.md).

**What this is:** the human-readable status of our **custom Open Firmware Client Interface**
(`SheepShaver/src/machine/openfirmware_ci.cpp`) — the shim that answers the NewWorld Mac OS ROM's
Open Firmware queries during early boot — plus how to re-measure it. The **live source of truth** is
`make of-audit` (this doc is the snapshot + run guide). Historical OF-CI fidelity fixes retain their
provenance in **issues [#212](https://github.com/khawkins98/NewSheep/issues/212)/[#235](https://github.com/khawkins98/NewSheep/issues/235)**. New code or documentation chores use a bounded issue for the
specific observable rather than a recurring backlog. The harness design is in
`docs/archive/2026-07/planning/newsheep/2026-07-09-of-diff-harness-spec.md`.

> Applies to the **NewWorld** boot only (OldWorld/8.6 boots don't use `of_ci_create_core99`). Our OF-CI
> is a *shim*, not real Apple Open Firmware — a wrong/missing value silently poisons early-boot state,
> which is why we measure it.

## NewWorld NVRAM implementation boundary ([#2681](https://github.com/khawkins98/NewSheep/issues/2681))

**Status update (2026-10-31):** a native NVRAM device now exists behind
`NS_NVRAM_NATIVE_WIRE=1`. SiliconSheep enables it by default for eligible new 9.2.2 Macs
([#2759](https://github.com/khawkins98/NewSheep/issues/2759)); see the [native NVRAM entry doc](NVRAM.md). The rest of this section describes the
**wire-off** path: direct launches, Macs with Remember PRAM settings off, and ineligible Macs.

The [original end-to-end NVRAM design](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NEW-WORLD-NVRAM-DESIGN.md) records the
route choice, storage/lifecycle invariants and staged acceptance as design
rationale. Retained QEMU follow-up establishes invalid-bank
startup, not authentic persistence; see the
[retained-evidence boundary](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NEW-WORLD-NVRAM-DESIGN.md#retained-case-evidence-not-a-persistence-oracle).

On v02.28 x the product hybrid VM policy x the universal 9.2.2 installer ISO,
`_ReadXPRam` can return zero because the native NVRAM service is unavailable.
The measured late highlight-colour read loads `ExpandMem+0x2fc`, finds a null
service pointer, and takes the ROM accessor's explicit zero-return branch; it
never calls the read callback at service+`0x0c`. A black `HiliteRGB` therefore
cannot distinguish an intentional user colour from an unavailable service.
The [#2681 producer evidence](https://github.com/khawkins98/NewSheep/issues/2681#issuecomment-6465489469)
contains the fresh ROM disassembly, six live return/frame observations and
same-ISO QEMU comparison. QEMU has a linked service and lavender in that
comparison, but its firmware and device path differ.

The existing `/chosen` NVRAM ihandle is not a persistent backing implementation.
`of_ci_dispatch()` serves boot-disk reads, while NVRAM `read`/`write`/`seek`
are placeholders and its `size` method is unresolved. Saving the legacy host
XPRAM array does not establish that a native NewWorld guest reached that array.
The [earlier NVRAM specification](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-09-03-newworld-nvram-spec.md)
is a proposal, not evidence that wiring four OF methods completes the native
runtime route. Establish both the guest service installation and its actual
backing transactions before making a persistence claim.

The ROM has separate CUDA direct-memory and Core99 flash NVRAM plugins. The
CUDA plugin uses `AAPL,address` and byte accesses with a 16-byte stride;
CUDA packet counters do not observe that memory traffic. Publishing a driver
or an address alone does not prove that its service was installed or exercised.
Do not seed a colour at the consumer or treat zero as uninitialised: an
intentional black colour must survive. Acceptance needs guest-authored factory
defaults, Appearance changes surviving Restart and process stop/start, valid
existing settings, and the applicable lifecycle gates. [#2681](https://github.com/khawkins98/NewSheep/issues/2681) owns the remaining
implementation and acceptance work; this note makes no persistence claim.

## ★ 2026-07-13 — the highest-stakes proof that this doc's premise is right ([#281](https://github.com/khawkins98/NewSheep/issues/281), PR [#282](https://github.com/khawkins98/NewSheep/issues/282))

The `0x500047ae` `dsChkErr` park turned out to be **an OF-CI fidelity bug**, and it is the sharpest
example yet of "a missing value silently poisons early-boot state."

The Trampoline's machine-description builder derives the `ProductInfo` feature words **by probing our
device tree** — each capability bit is set only if the corresponding node/property is FOUND
(`HandleSpecialNode` @`0x0020751c`; full address map in ADDRESS-CODEX §5b). It is a **faithful emitter
that we were starving.** Two concrete outcomes:

- **`ExtValid1` bit 58 = USB-PRESENT** (case 19 = a node `{name='usb', device_type='usb'}`). We
  published no USB node *and modelled no USB controller*, so the ROM installed no
  `ExpandMem+0x294` callback and then called it anyway → `CallUniversalProc(0)` → park. Fixed by
  **modelling an OHCI** (`NS_M18_DEV_USB`), not by publishing a node for absent hardware.
- **ExtValid0** was completed to `0xc301bf06` — byte-identical to the known-good record — simply by
  **publishing the ADB bus we already emulated but had never described** (`NS_M18_OFCI_ADB`).

**Three method lessons worth keeping:**
1. **The demand log was blind.** It traced `getprop` results but not `getproplen` results — and the
   builder probes several properties with `getproplen` *only*. Fixing the instrument (one line) is what
   exposed the starvation surface. *Measure what the ROM asks for AND what we answered.*
2. **An OF node without the hardware behind it is a forge.** The node and its device model now share one
   gate (`NS_M18_DEV_USB`) so they cannot drift apart.
3. **Absent is sometimes the faithful answer.** Case 20 (`keyboard`) is gated on
   `AAPL,has-embedded-fn-keys` — a *PowerBook* trait. Our desktop keyboard lacks it, and so does QEMU.
   Publishing it to "fill a gap" would have been a lie. Not every NOT-FOUND is a bug.

---

## How to run the audit

```bash
cd SheepShaver
make of-audit          # offline: compares committed HEAVY samples vs the reference corpus
```

`make of-audit` runs `tools/of-diff.py` against **four** reference tiers, highest-fidelity first:
0. **`tools/oracle-corpus/of-devicetree-powermac31-ofctl.json`** (added 2026-07-11, TIER-0) — a genuine
   **raw `ofctl -p` Open Firmware dump** of our EXACT machine (**PowerMac3,1** "Sawtooth", G4/BootROM
   4.2.8f1/OF3), **89 nodes / 709 properties** — the literal boot-time OF property cache. This is the
   single most authoritative reference and OUTRANKS every tier below. Source: NetBSD port-macppc list
   (Donald Lee, 2010-11-29); factual device-tree data, reference-only, no code-port. See its `_meta`
   for the two unit-specific caveats (a FirmTek Tempo IDE card is present; mac-io is enumerated behind
   a P2P bridge — a structural path divergence documented there).
1. **`tools/oracle-corpus/of-devicetree-powermac31-sysinfo.json`** (added [#213](https://github.com/khawkins98/NewSheep/issues/213), 2026-07-11) — a genuine
   **PowerMac3,1** but via a Mac OS X 10.2.5 Magnicomp SysInfo/IOKit-derived report (one step removed
   from raw OF). Kept as a corroborating tier under tier-0.
2. **`tools/oracle-corpus/of-devicetree-realmac.json`** — an **authentic Apple PowerBook5,6 OF3 dump** —
   a MacRISC3 *sibling* of our PowerMac3,1 (one platform generation newer); structurally authoritative,
   values machine-specific.
3. **`of-devicetree-901.json`** (QEMU/OpenBIOS) — shape-only fallback, OF-infidel for Apple bindings.

Higher tiers win on a (node, prop) collision (`realmac <- pm31 <- ofctl`). **Demand + our supply
(HEAVY):** committed sample captures `oracle-corpus/heavy-of-{dt,demand}-901.sample.txt`.

**To refresh the HEAVY captures from a live boot** (after changing the OF-CI): boot HEAVY 8-gate with
`NS_OFCI_DT_DUMP=1` (our device-tree walk, `[OFCI-DT]` lines) and `NS_OFCI_TRACE=1` (the ROM's actual
getprop/finddevice calls + `NOT-FOUND` results), then pass the logs via
`make of-audit HEAVY_DT=<dt.log> DEMAND=<trace.log>`. Commit the refreshed `*.sample.txt` so the
offline gate reflects the new state.

**Reading the report:** two sections —
- **COMPLETENESS** — every property the ROM *actually queried* that we returned `NOT-FOUND`. (Primary
  metric: measured from the ROM's own demand, so a gap here is a thing the boot really feels.)
- **FAITHFULNESS** — every value we *serve* whose bytes differ from the reference, annotated with the
  IEEE-1275/Apple binding. `[OPENBIOS?]`-flagged rows may be *OpenBIOS* being OF-infidel, not us —
  defer to the real-Apple dump.

---

## TIER-0 raw-OF audit against a genuine PowerMac3,1 (2026-07-11, `ofctl -p`)

A complete **raw `ofctl -p`** Open Firmware dump of a real PowerMac3,1 (89 nodes / 709 properties;
NetBSD port-macppc list, Donald Lee, 2010-11-29) was parsed into
`oracle-corpus/of-devicetree-powermac31-ofctl.json` and wired as the **highest-fidelity tier** (see
"How to run"). It exposes the mac-io / PCI / chosen / rom / nvram / interrupt-controller subtree against
genuine hardware for the first time (the prior best exact-machine tier was IOKit-derived, ~4 nodes).

**Audit delta (before → after this tier):** FAITHFULNESS `0 → 2` real value-mismatches to REVIEW;
plus **3 machine-identity strings now confirmed EXACT against RAW OF** (previously only IOKit-corroborated):
root `model="PowerMac3,1"`, root `compatible` 4-token list, mac-io `compatible="Keylargo"`. Completeness
unchanged (demand-driven, 52 gaps / 0 HIGH). Every value cited below is MEASURED (dump byte vs our
served byte); [#201](https://github.com/khawkins98/NewSheep/issues/201)-relevance is marked INFERRED where it is a reasoning step, not a measurement.

### The three flagged research findings — verdicts

- **(a) `/rom` `device_type` — REVERTED ✅ ([#235](https://github.com/khawkins98/NewSheep/issues/235) Track-2, 2026-07-11).** The real `/rom@ff800000`
  node carries **NO `device_type`** — only `#address-cells=1`, `name="rom"`, `ranges`, `reg` (dump).
  We had added `device_type="rom"` (openfirmware_ci.cpp) on 2026-07-11 as "internal-convention
  alignment" to silence an of-audit NOT-FOUND. Genuine hardware shows that NOT-FOUND was the **faithful**
  answer — the "gap" was a phantom. **The added property is now REMOVED.** The real `/rom`
  `#address-cells`/`ranges`/`reg` were deliberately NOT copied: they encode the real machine's ROM
  aperture at `0xff800000`, but our HEAVY tree places the ROM image at `0x50000000` (REG_ROM/AAPL,ROM) —
  serving the real addresses here would be a real-HW value inconsistent with our own layout (same class
  as the deliberate `/memory@0` reg-base divergence), and the ROM never getprops them (demand = 0). We
  correctly leave `/rom/macos` **without** a `device_type` (real `macos` node has only `name`); the
  of-audit MED that was flagging `/rom/macos device_type` NOT-FOUND is now reclassified as a
  cited non-gap (see "[#235](https://github.com/khawkins98/NewSheep/issues/235) Track-2 landed" below). Boot-impact LOW (`finddevice(/rom/macos)` succeeds
  regardless); HEAVY park byte-identical, e2e PASS.
- **(b) root `device_type="bootrom"` — KEEP (confirmed faithful, MEASURED).** Real root serves
  `device_type` hex `626f6f74726f6d00` = `"bootrom"`; we already serve exactly that (heavy-of-dt sample +
  openfirmware_ci.cpp ~L636). MATCH, no action. (Note `/openprom` separately carries `device_type="BootROM"`
  capital-B — a *different* node; do not conflate.)
- **(c) mac-io `compatible="Keylargo"` — KEEP (confirmed EXACT against RAW OF, MEASURED).** Real mac-io
  `compatible` hex `4b65796c6172676f00` = `"Keylargo"` (capital K). We serve `"Keylargo"` ([#212](https://github.com/khawkins98/NewSheep/issues/212)/[#213](https://github.com/khawkins98/NewSheep/issues/213) fix).
  The [#213](https://github.com/khawkins98/NewSheep/issues/213) open question ("pending confirmation the SysInfo capitalization reflects the true OF string
  case, the tool may be title-casing") is now **RESOLVED**: the *raw* OF property cache confirms capital-K
  is the genuine string. The derived `keylargo-ata` / `keylargo-timer` compatibles are lowercase-k on real
  HW (the capital-K is specific to the bus-bridge node's own `compatible`).

### Former [#201](https://github.com/khawkins98/NewSheep/issues/201) candidate — superseded; fidelity carrier graduated in [#258](https://github.com/khawkins98/NewSheep/issues/258)

> **Correction (2026-07-12):** [#201](https://github.com/khawkins98/NewSheep/issues/201) closed via PR [#251](https://github.com/khawkins98/NewSheep/issues/251)/[#252](https://github.com/khawkins98/NewSheep/issues/252) on a root cause
> unrelated to this section — our own default-ON `#80 NS_M18_HEAP_INIT`
> patch, not a starved Parcelfile prepare-parcel attach. The reasoning chain
> below (uni-north compat → prepare parcel → font/heap starvation →
> `0x50035fd0` park) was a plausible, correct-*sounding* mechanism that never
> got measured against the actual root. The hardware-description finding remained
> valid and PR [#258](https://github.com/khawkins98/NewSheep/issues/258) graduated `NS_M18_OFCI_COMPAT` to the NewWorld default on
> 2026-07-12. It is not live [#201](https://github.com/khawkins98/NewSheep/issues/201) debt or an open default flip.

**`/pci@f2000000` `compatible="uni-north"` is served ONLY behind `NS_M18_OFCI_COMPAT`, which is
NewWorld-default-ON through `MachineFrontierGate` (explicit `=0` is the recovery/differential arm).**
The raw dump MEASURES that real
`/pci@f2000000` (and `/pci@f0000000`, `/pci@f4000000`) carry `device_type="pci"` + `compatible="uni-north"`.
The ROM prop-parcel matcher attaches a `pef,prepare` parcel to a node **iff `device_type==b AND compatible
contains a`** (Parcelfile L150: `a=uni-north b=pci` → `UniNorth_PCICyclesLib`). Before [#258](https://github.com/khawkins98/NewSheep/issues/258), the off arm
omitted that property and the prepare parcel did not attach. The proposed downstream [#201](https://github.com/khawkins98/NewSheep/issues/201) starvation
chain was later **REFUTED** by [#201](https://github.com/khawkins98/NewSheep/issues/201)'s actual root; it is historical experiment context, not a current
diagnosis. The tier-0 dump's durable contribution is narrower and verified: `compatible="uni-north"`
is a genuine hardware-description input, so shipping it by default is faithful, not a poke. The
driver-family sub-carriers remain separately controlled by default-off
`NS_M18_OFCI_COMPAT_DRIVERS`; do not conflate that sub-gate with the graduated carrier.

### Other divergences (ranked, all MEASURED)

| # | node / prop | ours | real (dump) | verdict | [#201](https://github.com/khawkins98/NewSheep/issues/201) |
|---|---|---|---|---|---|
| 1 | `/pci@f2000000` `compatible` | `uni-north` (NewWorld default; `=0` opt-out) | `uni-north` | **MATCH; graduated in [#258](https://github.com/khawkins98/NewSheep/issues/258)** | none |
| 2 | `/pci@f2000000/…/via-cuda` `compatible` | `cuda` (NewWorld default; `=0` opt-out) | `pmu` (this oracle unit is a PMU variant) | desktop-Cuda machine variant; value is Parcelfile-matched and cross-checked separately | none |
| 3 | `…/mac-io@c/nvram` `compatible` | *(none)* | `nvram,flash` | cheap faithful add; nvram is matched by **parent-name** not compatible, so likely benign | LOW |
| 4 | `/pci@f2000000` `#address-cells` | `2` | `3` (IEEE-1275 PCI) | REVIEW — our tree encodes child `reg` as 2 cells; changing needs a re-encode | LOW (matcher is path/cell-independent) |
| 5 | `…/interrupt-controller@40000` `#interrupt-cells` | `1` | `2` (open-pic 2-cell) | REVIEW — our `interrupt-map` assumes 1-cell | LOW |
| 6 | `/cpus` `#size-cells`, `/rom` `#address-cells`/`ranges`/`reg`, `/openprom` `device_type`/`model`, mac-io `#interrupt-cells`/`model` | *(absent)* | present | LOW completeness (none queried in demand) | none |

**Structural note (MEASURED, not a hard target):** on this genuine Sawtooth the raw OF tree places mac-io
**behind a P2P bridge** — `/pci@f2000000/pci-bridge@d/mac-io@7` — and nvram at the root
(`/nvram@fff04000`, aliased). Our OF-CI (and the SysInfo/IOKit tier) flatten to `/pci@f2000000/mac-io@c`
with nvram under mac-io. The **two real PowerMac3,1 sources disagree** on the mac-io path (raw-OF vs IOKit),
so the exact unit-address is a board-revision/IOKit-renumbering artifact, **not** a fidelity target — and
the prop-parcel matcher keys on `device_type`+`compatible`, **not** the path, so this divergence is **not**
a [#201](https://github.com/khawkins98/NewSheep/issues/201) gate. (The corpus keys mac-io subtree nodes at our served paths so the audit can still compare
`device_type`/`compatible`/cells; the real raw-OF path is in each node's note.)

---

## [#235](https://github.com/khawkins98/NewSheep/issues/235) Track-2 landed — OF-CI device-tree fidelity fixes vs the real-HW oracles (2026-07-11)

The two new real-hardware oracles (tier-0 raw `ofctl -p` PowerMac3,1 dump + the OpenBIOS memory-map
capture, `oracle-corpus/openbios-memmap-901.json`) surfaced genuine fidelity debt now measurable against
ground truth. These are **OFF the [#201](https://github.com/khawkins98/NewSheep/issues/201) critical path** (the accl park is a faithful MemMgr coalesce-gap,
not an OF-CI value — HANDOFF 2026-07-11) but real debt. Each fix below is truth-protocol-cited against
the raw dump and gated `make of-audit` + `make test-jit`=100 + `make e2e`. Verified: **HEAVY 8-gate park
byte-identical** (program_max=8, dr68k=1, dec_expiries=60, irq_fired=2, comp frozen at the [#201](https://github.com/khawkins98/NewSheep/issues/201) park —
no movement), **e2e PASS** (8.6 → Finder → clean shutdown), **test-jit=100**.

| # | fix | disposition | cited value |
|---|---|---|---|
| 1 | **`/rom device_type="rom"` REVERT** | **LANDED** (default path) | raw dump: real `/rom@ff800000` serves `#address-cells`+`name`+`ranges`+`reg`, **no** `device_type` |
| — | `/rom/macos device_type` NOT-FOUND | **RECLASSIFIED** in `of-diff.py` as cited non-gap | raw dump: real `/rom/macos` carries **only** `name` — NOT-FOUND is faithful |
| 5 | `size` call-method probe logging | **LANDED** (diagnostic, `NS_OFCI_TRACE`-gated, no behavior change) | logs unbacked method + ihandle + node so a live boot can confirm the disk-instance probe ([#212](https://github.com/khawkins98/NewSheep/issues/212)) |
| 2 | **`claim` top-down direction** | **GATED default-OFF** (`NS_M18_OFCI_CLAIM_TOPDOWN`) | oracle §3: OpenBIOS answers anywhere-claims top-down (`find_area` reverse); ours is bottom-up bump |
| 3 | path primitives (canon/package-to-path/instance-to-path) | **LEFT GATED** (`NS_M18_OFCI_PATHS`, default-OFF) — decision below | already implemented; "necessary-but-insufficient" for [#201](https://github.com/khawkins98/NewSheep/issues/201), off-path now |
| 4 | `/memory available` | **DEFERRED — not faithfully servable** | exact-machine raw-OF dump has **no** `available`; only OpenBIOS has one (base-0, infidel, inconsistent with our `/memory` reg base 0x10000000); ROM 0-hits it |

**Fix #1 (LANDED).** `/rom device_type` removed — the raw dump proves the NOT-FOUND was faithful. of-audit
completeness dropped 52→51 (the `/rom/macos device_type` MED reclassified to a cited LOW non-gap → **0 MED,
0 HIGH** completeness gaps). Faithfulness unchanged (of-audit's FAITHFULNESS only compares props the
reference *has*, so our extra `device_type` never appeared there — but the raw dump makes removal the
cited-correct call).

**Fix #2 (GATED default-OFF).** Top-down claim placement is **behavior-changing** — it moves the
guest-physical addresses `claim` hands the Trampoline (which relocates/jumps into claimed regions) — and is
**not measured by of-audit** (of-audit tests device-tree properties, not the runtime claim allocator). It
ships default-OFF pending the A/B the `2026-07-11-openbios-prepare-oracle.md` §6 follow-up #2 calls for
(flip and measure the [#201](https://github.com/khawkins98/NewSheep/issues/201) park byte-for-byte). Gate-OFF is byte-identical to the historical bottom-up
bump. POKE-LEDGER: **FAITHFUL-when-on** (matches the OpenBIOS direction), default-OFF for safety per the
task's "do NOT destabilize the boot for an off-path fidelity fix."

**Fix #3 decision — LEAVE GATED.** The path primitives are already implemented and gated
`NS_M18_OFCI_PATHS` (default-OFF). Flipping them default-ON is behavior-changing: their out-buffers feed
`finddevice`/`open`, so enabling real path strings changes downstream guest state on a path that the
[#201](https://github.com/khawkins98/NewSheep/issues/201)-consumption-side finding shows was "necessary-but-insufficient" and is now off the critical path.
Per "do NOT destabilize for an off-[#201](https://github.com/khawkins98/NewSheep/issues/201)-path fidelity fix," left default-OFF — implemented, faithful-when-on,
available for the [#212](https://github.com/khawkins98/NewSheep/issues/212) track.

**Fix #4 deferred — no faithful value exists.** The tier-0 raw-OF PowerMac3,1 dump `/memory` node carries
**only** `device_type` + `reg` — **no `available`**. The only `available` reference is OpenBIOS's
(`openbios-memmap-901.json`), which is (a) OpenBIOS-specific/OF-infidel and (b) based at physical 0, whereas
our `/memory` reg is the deliberate `0x10000000` HEAVY base. Serving the OpenBIOS ranges would be a forge
inconsistent with our own layout, and the ROM 0-hits `available` (of-audit demand = 0). Truth-protocol:
there is no exact-machine value to cite, so this stays NOT-FOUND (the faithful answer).

**Fix #5 (LANDED, diagnostic).** The unbacked `size` call-method (from the arbiter run) is a genuine [#212](https://github.com/khawkins98/NewSheep/issues/212)
gap. Rather than forge a `size` return without knowing the real value, the UNRESOLVED call-method branch now
logs the method name + ihandle + node under `NS_OFCI_TRACE` so a live boot can confirm it is the
disk-instance probe. Zero behavior change (return path still `OF_CI_FAIL`).

**Still open (out of [#235](https://github.com/khawkins98/NewSheep/issues/235) Track-2 scope, per the doc's own REVIEW verdicts):** the two faithfulness
`REVIEW` rows — `/pci@f2000000 #address-cells` (2 vs real 3) and `interrupt-controller@40000
#interrupt-cells` (1 vs real 2). Both require a matching child `reg`/`interrupt-map` re-encode (LOW
[#201](https://github.com/khawkins98/NewSheep/issues/201)-relevance, matcher keys on device_type/compatible not cells) and are deliberately deferred.

---

## Update 2026-07-12 ([#212](https://github.com/khawkins98/NewSheep/issues/212) fidelity audit — l2 line-size/sets + pci/mac-io `model`)

Three more TIER-0-cited fixes landed (`fix/212-ofci-fidelity`; audit:
`docs/archive/2026-07/planning/newsheep/2026-07-12-212-ofci-fidelity-audit.md`): l2-cache
`d/i-cache-line-size=0x40` + `d/i-cache-sets=0x2000` (resolves the two remaining l2 COMPLETENESS
gaps — the earlier "no citation found" note predated the TIER-0 `ofctl -p` dump), and
`/pci@f2000000 model=AAPL,UniNorth` + `/pci@.../mac-io@c model=AAPL,Keylargo` (now CONFORM). Also
**refreshed the stale `heavy-of-{dt,demand}-901.sample.txt`** (they predated the base's
l2-restructure + [#235](https://github.com/khawkins98/NewSheep/issues/235) `/rom` revert, so the offline gate was measuring a stale supply snapshot).
**of-audit now: 46 completeness gaps (was 52/51), 0 HIGH; 2 faithfulness REVIEW items** — `pci
#address-cells` 2→3 and `interrupt-controller #interrupt-cells` 1→2, both cascade reg/interrupt-map
re-encodes, LOW [#201](https://github.com/khawkins98/NewSheep/issues/201)-relevance, left for [#212](https://github.com/khawkins98/NewSheep/issues/212). Note: `/rom device_type` re-appears as a MED
completeness row purely because the refreshed sample now faithfully omits it (per [#235](https://github.com/khawkins98/NewSheep/issues/235)) and of-diff
lacks the "correctly-absent" annotation it already has for `/rom/macos` — a harness annotation gap,
not a code regression (fold into `fix/212-device-type-gaps`).

## Snapshot: 2026-07-11 state (post `/cpus` + mac-io fixes + audit false-positive fix +
`/rom`/mac-io-case triage + l2-cache fidelity) — superseded by "Update 2026-07-12" above

At this snapshot, `make of-audit` reported **0 real value mismatches to review, 0
string-convention divergences** (the 5 flagged faithfulness deltas were all correctly
machine-specific — per-machine clocks, PVR, and the deliberate `/memory` base divergence, see
below) and **52 `NOT-FOUND` completeness gaps, 0 HIGH-impact, 0 MED-impact** (down from 78
before three same-day passes: an audit fix reclassified 15 as known non-gaps, `/rom`
device_type + the mac-io `compatible` case were triaged and fixed, then l2-cache sizes was
sourced and fixed — see "Audit false-positives, fixed" and the gap table below).

**Re-measured 2026-09-05 against a live `make of-audit` run: 46 completeness gaps (0 HIGH, 1
MED — `/rom device_type`, the harness-annotation artifact described under "Update
2026-07-12"), 2 faithfulness mismatches to REVIEW** (`/pci@f2000000 #address-cells` and
`.../interrupt-controller@40000 #interrupt-cells`, both already tracked in the TIER-0 tables
above). The "0 mismatches to review" claim below predates those two same-day TIER-0 findings
and is stale; treat the TIER-0 section and "Update 2026-07-12" as current.

### What works (verified faithful)
- **`/cpus/PowerPC,G4@0`** — 15 CPU/cache/TLB properties (`cpu-version`, `clock`/`bus`/`timebase-frequency`,
  i/d cache geometry, TLB, reservation granule). Byte-correct vs the real Apple dump. `cpu-version` is
  pinned to the emulator's actual PVR. Gate `NS_M18_OFCI_CPU_PROPS` (default-on).
- **`/pci@f2000000/mac-io@c` `#address-cells` / `#size-cells`** = 1/1 — lets the ROM's DT walker parse
  mac-io child `reg` tuples (SCC/VIA/etc.); the walker now descends the 28-node mac-io subtree. Gate
  `NS_M18_OFCI_MACIO_CELLS` (default-on).
- **`/chosen` ihandles `nvram` + `interrupt-controller`** — instance handles to the mac-io `nvram` and
  the PIC packages; the ROM getprops both. Gate `NS_M18_OFCI_CHOSEN_IHANDLES` (default-on). (`rtc` is
  deliberately absent — the ROM never getprops it; see below.)
- **`/memory@0`, `/chosen` core props, the device-tree structure** — served, consumed, and structurally
  sound (the [#137](https://github.com/khawkins98/NewSheep/issues/137) structural audit + this value audit).
- **Root `model`/`compatible` machine-identity (Sawtooth `PowerMac3,1`)** — gate `NS_M18_OFCI_MACHINE_ID`
  (**default-ON** since 2026-07-09; opt-out `=0`). On real Apple hardware `model` is the machine-id string
  and `compatible` a NUL-list `<machine-id>\0<family>\0Power Macintosh`; we serve `model="PowerMac3,1"`
  + `compatible="PowerMac3,1\0MacRISC2\0MacRISC\0Power Macintosh"` — **CONFIRMED EXACT** against a real
  PowerMac3,1 as of 2026-07-11 ([#213](https://github.com/khawkins98/NewSheep/issues/213); was a 3-token list missing `MacRISC2` until then, see below). This
  is behavior-affecting machine identity (the OS copies it into the Name Registry), so it was first
  shipped default-OFF for an A/B measurement: **HEAVY park is byte-identical gate-on vs gate-off** (no
  regression, no [#201](https://github.com/khawkins98/NewSheep/issues/201) movement) — a fidelity fix, not a boot fix — and was then flipped default-ON.
  `make of-audit`'s STRING-CONVENTION check now does an EXACT token-list match against the exact-machine
  tier (not just format-convention) — see "Real PowerMac3,1 reference added, [#213](https://github.com/khawkins98/NewSheep/issues/213)" below.

### What doesn't (all resolved as of 2026-07-11 — [#212](https://github.com/khawkins98/NewSheep/issues/212) CLOSED)
| Gap | Impact | Note |
|---|---|---|
| `/chosen rtc` ihandle | — | **Correctly absent** — the ROM never getprops it (of-audit demand = 0 hits); serving it would be forged scaffold |
| `/rtas rtas-size` | LOW | **Validated 2026-07-11** — Mac OS 9 does not consume RTAS |
| ~~l2-cache node sizes~~ | — | **RESOLVED, fixed (2026-07-11).** Two findings, both cited (not guessed): **(1) structure** — a Linux kernel source comment (`drivers/of/base.c`, `of_find_next_cache_node()`) documents that real PowerMac OF represents the L2 cache as a SINGLE `cache`-typed child of the `cpu` node, not the doubly-nested `l2-cache`/`l2-cache` pair we previously emitted (never confirmed against any source) — flattened. **(2) size** — a stock PowerMac3,3 (same "Graphite" G4-desktop generation) dmesg reports `1MB backside cache`, and Apple's own tech specs list 1 MiB across every PowerMac3,1 speed grade (350–500MHz) — unlike clock speed, L2 size didn't vary by SKU on this model line, so our non-matching emulated clock speed doesn't make this an arbitrary pick. A genuine PowerMac3,1 dmesg was also found but discarded (third-party CPU upgrade card, non-stock cache). `d-cache-size`/`i-cache-size` = `0x100000` (1 MiB); line-size/sets left absent (no citation found for those). |
| ~~`/pci@f2000000/mac-io@c compatible` case~~ | — | **RESOLVED, fixed (2026-07-11).** Triaged: every OTHER `Compatible:` value in the real PowerMac3,1 capture is lowercase (`uni-north` x4, `gmac`, `nvram,flash`, `keywest-i2c`, `chrp,es*`) — `Keylargo` (capitalized) is the ONLY exception in the whole ~6257-line file, strong evidence it's a genuine hardware quirk, not the tool's own formatting. Not protected by the [#201](https://github.com/khawkins98/NewSheep/issues/201) Parcelfile matcher (only the literal `keylargo-ata`, a *different* node's compatible, is a matcher target) — fixed to `Keylargo`. |
| ~~`/rom` + `/rom/macos device_type`~~ | — | **RESOLVED — [#212](https://github.com/khawkins98/NewSheep/issues/212) addition REVERTED by [#235](https://github.com/khawkins98/NewSheep/issues/235) (2026-07-11).** The [#212](https://github.com/khawkins98/NewSheep/issues/212) triage had ADDED `device_type="rom"` to `/rom`. The TIER-0 raw `ofctl -p` dump then MEASURED that real `/rom@ff800000` carries **no** `device_type` (only `#address-cells`/`name`/`ranges`/`reg`) — so the addition was a faithfulness regression, now **removed** (see "[#235](https://github.com/khawkins98/NewSheep/issues/235) Track-2 landed" above). `/rom/macos` is correctly left without a `device_type` (real `macos` has only `name`); the of-audit MED that flagged it is reclassified as a cited non-gap in `of-diff.py`. |
| root `AAPL,writable-ROM-aperture` / `AAPL,debug` / `AAPL,cpu-id` | **CORRECTLY ABSENT** | Not a gap. `AAPL,debug` is a **debug bitfield** (verbose prints, NK debugger, writable-ROM aperture, halt-after-FCode — full table below); `AAPL,writable-ROM-aperture` is only meaningful when that debug bit is set and can trigger a documented boot failure. **Absent = the faithful production-mode value** — a real non-debug Mac boots with these unset. `AAPL,cpu-id` absent → ROM falls back to PVR (served by `/cpus`). Serving them would *enable* debug behavior; leaving absent is correct, not a forge. Verified 2026-07-09 by dumping MacOS.elf's own help strings. |
| ~47 `model`/`compatible` on scaffolding nodes | harmless | the ROM iterates all nodes; benign |

### Audit false-positives, fixed (2026-07-11, `of-diff.py`)

A re-run of `make of-audit` surfaced 11 `device_type` `NOT-FOUND` rows the tool had never classified
before (it globally ranks every `device_type` miss MED regardless of node). Investigated each:

- **5 IEEE-1275 "special"/container nodes — `/aliases`, `/chosen`, `/openprom`, `/options`, `/cpus`
  (the parent, not its CPU children)**: per IEEE 1275 §3.2 these are non-device container/meta nodes;
  real Apple firmware never serves `device_type` on them (only child *device* nodes do, e.g.
  `/cpus/PowerPC,G4@0` correctly has `device_type="cpu"`, already served). NOT-FOUND here is the
  faithful answer, same reasoning as the already-documented `AAPL,*` deferrals above — **not a gap.**
- **3 `/scratch*` nodes**: our own `finddevice` unit-address-sensitivity test scaffolding
  (`openfirmware_ci.cpp`, the "ADV-1" comment) — no real-hardware counterpart exists to compare
  against; the ROM's generic tree-walker visits it only because it's in the tree we publish.
- **1 unresolved-phandle row (`ph=4294967295(unknown)`)**: traced in the demand log —
  `finddevice("")` fails (`NOT-FOUND(-1)`) immediately followed by `getprop(ph=4294967295,
  'device_type')` — the ROM's own generic walker chaining the failed finddevice's `-1` return
  straight into the next call as if it were a valid phandle. Not a real node; there is nothing to
  serve for a phandle that was never valid.

`of-diff.py` now classifies and reports all three buckets separately (LOW/harmless, with the reason
printed) instead of silently mixing them into the countable MED completeness gate — visible, not
dropped. Completeness dropped from 78→61 `NOT-FOUND` rows as a result (0 HIGH-impact throughout;
the fix reclassifies, it doesn't hide anything). The two remaining `/rom`/`/rom/macos` rows are new,
real, and left open (see table above).

### `/rtas rtas-size` — validated (2026-07-11)

The code comment near `/cpus` (`openfirmware_ci.cpp`) has long asserted "Mac OS 9 does not consume
RTAS" without a cited check. Validated two ways:
1. **Control-flow evidence** (`heavy-of-demand-901.sample.txt`): immediately after
   `getprop(ph=5,'rtas-size') NOT-FOUND`, the boot proceeds straight to `claim` then
   `finddevice(/chosen)` for the `mmu` ihandle setup — no retry, no error branch, no stall.
2. **Architectural fact**: RTAS (Run-Time Abstraction Services) is a PReP/CHRP hardware-abstraction
   convention (real-mode calls for reset/power/NVRAM) consumed by CHRP-generic OSes like AIX/Linux-PPC.
   Apple's own Mac OS Toolbox/NanoKernel never used RTAS — Apple ships its own native services
   (`RTCServicesLib`, `NVRAMServicesLib`, the Cuda/PMU drivers — visible in the ROM's own Parcelfile)
   instead. NewWorld Mac ROMs carry `/rtas` purely for CHRP-spec-compliance as an inert placeholder.

This is reasonably strong (not 100%-certain-short-of-disassembling-every-caller) confirmation of the
existing claim — treat `/rtas rtas-size` as a validated non-issue, not merely an assumption.

### Machine-specific expected-differs (NOT bugs)
- **`/memory@0 reg` base = `0x10000000`** vs a real Mac's base `0`. Deliberate — HEAVY's RAM layout;
  the `FIX_MEMTOP` ROM patch compensates. **Not** an OF bug.
- **Per-machine scalars** — CPU clock, `cpu-version`, timebase differ by exact machine model (our
  emulated CPU vs the PowerBook5,6 gold dump). The audit annotates these as expected-differs.

### Real PowerMac3,1 reference added + `compatible` fixed (2026-07-11, [#213](https://github.com/khawkins98/NewSheep/issues/213))

Searched extensively for a raw pre-boot OF `dump-device-tree` transcript from a real PowerMac3,1 —
none found online (checked NetBSD/OpenBSD dmesg archives, GitHub/gist searches, forum threads; see
issue [#213](https://github.com/khawkins98/NewSheep/issues/213) comments for the full trail). Found and adopted the next-best thing: a genuine PowerMac3,1
(Mac OS X 10.2.5, Magnicomp SysInfo's IOKit/`ioreg`-derived example report) — committed as
`oracle-corpus/of-devicetree-powermac31-sysinfo.json`, a new exact-machine reference tier `of-diff.py`
now prefers over the PowerBook5,6-sibling gold dump.

**What it fixed:** the real root `compatible` is **4 tokens** — `PowerMac3,1, MacRISC2, MacRISC,
Power Macintosh` — not the 3 we served (missing `MacRISC2`). `openfirmware_ci.cpp` now serves the
correct list.

**Provenance note — important, and the reason this is trustworthy:** the previous 3-token value
traced back to a QEMU/OpenBIOS-decoded packed-device-tree capture
(`docs/newworld-boot/PACKED-DEVICE-TREE-FORMAT.md`), and QEMU's OpenBIOS is a documented-unreliable
source for exactly this class of Apple-specific string (see the `[OPENBIOS?]` caveat throughout this
doc). The fix here is sourced from **real Apple hardware**, not QEMU/OpenBIOS — it corrects a
QEMU-derived value with a genuine-hardware one, it does not realign us with QEMU's answer (they in
fact disagree on the token order: QEMU-derived had `MacRISC` before `MacRISC2`; real hardware has
`MacRISC2` first, confirmed and fixed in both `openfirmware_ci.cpp` and the doc's worked example).

**What it corroborated (no code change needed):** mac-io `#address-cells`/`#size-cells`=1/1 (matches
the existing [#212](https://github.com/khawkins98/NewSheep/issues/212) fix independently), `compatible="uni-north"` on the memory controller, and no
`l2-cache` node/sizes visible (consistent with the existing "correctly absent, no faithful source"
call on that gap).

**What it flagged but left open:** mac-io `compatible` case (`Keylargo` vs our `keylargo`) — see the
gap table above.

`of-diff.py` gained an exact-token-match check for exact-machine-tier references (previously all
string props only got a format-convention check, which can't catch a wrong middle token). Refreshed
`oracle-corpus/heavy-of-{dt,demand}-901.sample.txt` from a live HEAVY 8-gate boot; re-measured
`make test-jit`=100 and an unchanged boot-park signature (`program_max=8`, `dr68k=1`, no new crash) —
a fidelity fix, not a [#201](https://github.com/khawkins98/NewSheep/issues/201) mover.

---

## Cross-machine corroboration — PowerBook6,4 (2026-07-12, issue [#234](https://github.com/khawkins98/NewSheep/issues/234))

**Correction (2026-07-12, same day):** [#201](https://github.com/khawkins98/NewSheep/issues/201) CLOSED (PR [#251](https://github.com/khawkins98/NewSheep/issues/251)/[#252](https://github.com/khawkins98/NewSheep/issues/252)) on a root
cause unrelated to OF-CI — the accl-orphaning zone re-init was our own
default-ON `#80 NS_M18_HEAP_INIT` patch, not an OF-CI/Parcelfile-matcher
starvation. `NS_M18_OFCI_COMPAT` was never actually load-bearing for [#201](https://github.com/khawkins98/NewSheep/issues/201);
that framing (below and in the linked corpus file) is **historical context, not
a live [#201](https://github.com/khawkins98/NewSheep/issues/201) lever**. Its independently verified fidelity result shipped
NewWorld-default-on in [#258](https://github.com/khawkins98/NewSheep/issues/258).

A second, unrelated real Apple machine (my own PowerBook6,4, 12" PowerBook
G4 aluminum — a different model/OF-build from the PowerMac3,1 sources above)
was captured via both hand-typed OF `.properties` and a full `ioreg -lw0 -p
IODeviceTree` dump. It is **not** wired into `of-diff.py` as a tier (wrong
target machine per [#255](https://github.com/khawkins98/NewSheep/issues/255) — it's a laptop, PMU not Cuda), but it independently
**confirms** several values this doc previously sourced from a single
PowerMac3,1 dump: `mac-io compatible="Keylargo"` (capital K), `compatible=
"uni-north"` on the PCI host bridges (the `NS_M18_OFCI_COMPAT` finding below,
formerly framed as [#201](https://github.com/khawkins98/NewSheep/issues/201)-relevant — see correction above — now a 2-for-2
cross-machine measurement and a shipped [#258](https://github.com/khawkins98/NewSheep/issues/258) fidelity input, not a [#201](https://github.com/khawkins98/NewSheep/issues/201)
unblock), `nvram compatible="amd-0137","nvram,flash"`, and
the `#address-cells=3`/`#interrupt-cells=2` REVIEW rows. Full row-by-row
citation: `SheepShaver/tools/oracle-corpus/of-devicetree-powerbook6-4-12in.txt`
("Cross-machine corroboration" section) + the raw dumps
`of-devicetree-powerbook6-4-{12in,ioreg}.txt` in the same directory.

---

## Known limitation of the gold reference

The authentic Apple dump (`of-devicetree-realmac.json`, PowerBook5,6) is **partial** — it covers only
`/`, `/cpus/PowerPC,G4@0`, and `/memory@0` (no mac-io / device subtree), and is a *sibling* machine
(MacRISC3), not our exact PowerMac3,1. The new exact-machine tier (`of-devicetree-powermac31-sysinfo.json`,
[#213](https://github.com/khawkins98/NewSheep/issues/213)) partially closes this — it covers root identity, CPU identity, and mac-io/uni-n chip identity for
our EXACT machine — but is IOKit-derived (not raw OF) and still doesn't cover `/aliases`, `/chosen`,
`/openprom`, `/options`, l2-cache sizes, or exact mac-io child `reg`/interrupt encodings. For nodes
outside BOTH real-Apple sources, faithfulness still falls back to OpenBIOS + the IEEE-1275/Apple spec.
**Follow-up worth doing:** a raw OF `dump-device-tree` transcript (typed at the `ok` prompt on real
hardware, or via NetBSD/OpenBSD/Linux `/proc/device-tree`) would be more authoritative still — searched
extensively for one as of 2026-07-11 and found none online (see issue [#213](https://github.com/khawkins98/NewSheep/issues/213)).

---

## `AAPL,debug` bit table (authoritative — from MacOS.elf)

The NewWorld ROM (`MacOS.elf`, the Trampoline) getprops `AAPL,debug` at the device-tree
root during early boot and, if present, parses it as an OR-able **debug bitfield**. These
descriptions were extracted verbatim from MacOS.elf's own help strings (`strings MacOS.elf`,
9.0.1, 2026-07-09) — the authoritative source, since real Apple OF, not the Mac OS ROM,
supplies the value. Bit order is the string order; each is one bit, OR them together:

```
AAPL,debug bit settings (-OR- bits together):
  Print general informative messages.
  Print formatted Mac OS tables (except config/universal info).
  Print formatted config info table.
  Dump Mac OS tables (except config/universal info).
  Print node names while copying the device tree.
  Print property info while copying the device tree.
  Print interrupt-related info.
  Print interrupt tree traversal info.
  Print address resolution info.
  Print NV-RAM info.
  Print Mac OS "universal" info.
  Print "special" node info.
  Load EtherPrintf utility via parcel for post FCode debugging.
  Print BOOTP/DHCP/BSDP information.
  Allocate writable ROM aperture.          <- gates AAPL,writable-ROM-aperture
  Mark Toolbox image as non-cacheable.
  Print parcel info while copying the device tree.
  Print information on device tree data checksums.
  Enable the Nanokernel debugger.
  Display the Nanokernel log during boot.
  Dont attempt to unhibernate system.
  Halt after end of FCode (useful if outputting to screen).
```

**Why we serve none of it:** every bit is a debug/verbose toggle. A production Mac boots with
`AAPL,debug` absent. The "Allocate writable ROM aperture" bit makes MacOS.elf try to build
extra page-table mappings and can fail the boot ("Cannot create new page table mapping ... for
debugging aperture"). So **absent is the faithful value** — serving a nonzero `AAPL,debug` (or
the paired `AAPL,writable-ROM-aperture`) would enable debug paths we don't want. If we ever
*deliberately* want a debug behavior (e.g. the NK debugger or NK boot log), this table is the
map for which bit to set — a considered opt-in, never a default. Served in code at
`of_ci_create_core99` (root node), issue [#212](https://github.com/khawkins98/NewSheep/issues/212).

> **Machine identity note (resolved 2026-07-09):** our target is **PowerMac3,1 = "Sawtooth" =
> Power Mac G4 (AGP Graphics)** — a G4 + KeyLargo/UniNorth machine, which is what our OF-CI
> builds (`compatible MacRISC`, `mac-io compatible keylargo`, G4 `/cpus`). It is **NOT** the
> Blue-and-White G3 (that is **PowerMac1,1 = "Yosemite"**). A research note had flagged this as
> unverified; it is now confirmed and our device tree already targets the correct machine.

> **⚠ Device-tree incoherence to fix in the [#281](https://github.com/khawkins98/NewSheep/issues/281) all-NewWorld cleanup — the power-mgt node is
> cuda-class, not PMU (found 2026-07-18, s378):** our OF-CI publishes a **`via-cuda`** power-mgt
> node (`openfirmware_ci.cpp` ~L1546 `device_type="via-cuda"` / ~L1553 `compatible="cuda"`), but a
> genuine **PowerMac3,1** (our declared root identity) is a **PMU** machine — it would present a
> **`via-pmu`** node. The ROM's `'prcl'` parcel band carries **three** PowerMgrPlugin variants keyed
> purely by *which power device node is present* — `cuda` (Parcelfile L95), `via-pmu-2000` (L164),
> `via-pmu-99` (L170) — **not** by gestalt/model. So a fully coherent PowerMac3,1 would attach the
> **`via-pmu-99`** plugin via a `via-pmu` node; we attach the **`cuda`** plugin via our cuda-class
> node. This is a real identity incoherence (cuda is 9500-class), **but it does NOT block the current
> `_PowerDispatch`/PowerMgrPlugin wall** — the parcel match is device-tree-only (`{device_type,
> compatible}`, no machine-model key, MEASURED s378 from the ROM's own decompiled Parcelfile), and our
> cuda node already satisfies the `flags=0xc` predicate. **Decision deferred to [#281](https://github.com/khawkins98/NewSheep/issues/281):** either keep the
> cuda node (simplest; the cuda PowerMgrPlugin is a real ROM parcel and works) or commit to a genuine
> PMU machine (`via-pmu` node → `via-pmu-99` plugin) for true PowerMac3,1 coherence. Independent of the
> UniversalInfo/Gestalt plane-B fake-9500 (`0x3020`/gestalt-`0x3d`), which is a separate [#281](https://github.com/khawkins98/NewSheep/issues/281) axis.
> **Tracked as issue [#309](https://github.com/khawkins98/NewSheep/issues/309)** (backlog; the device-tree half of the [#281](https://github.com/khawkins98/NewSheep/issues/281) all-NewWorld coherence cleanup,
> with a full functionality/performance wins assessment). cuda-sufficiency is MEASURED: s376 (2026-07-18)
> cleared the dsCoreErr=12 wall by authoring the real *cuda* PowerMgrPlugin property onto our via-cuda
> node, so PMU brings no critical-path win. Full recon: agent-memory `s377`/`s378`/`s376`.

---

## Provenance

- Design + method: `docs/archive/2026-07/planning/newsheep/2026-07-09-of-diff-harness-spec.md`.
- Tracker: issue **[#212](https://github.com/khawkins98/NewSheep/issues/212)**. Landed on PR **[#211](https://github.com/khawkins98/NewSheep/issues/211)** (`/cpus` `85f429ae0`, harness `ae2026908`, mac-io `44e0a5cc5`).
- The value audit that started this: agent-memory `ofci_value_fidelity_audit*`; structural precursor: [#137](https://github.com/khawkins98/NewSheep/issues/137).
