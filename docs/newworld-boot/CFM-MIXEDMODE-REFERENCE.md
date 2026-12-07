# CFM / MixedMode / RoutineDescriptor / NameRegistry — documented-contract reference

> **Status (2026-07-11):** durable spec reference — still current. Orientation only: the **[#101](https://github.com/khawkins98/NewSheep/issues/101)**
> `$ABE9`/NameRegistry park this note grew up alongside is **CLOSED** (it was a JIT `vperm` bug, fixed
> PR [#200](https://github.com/khawkins98/NewSheep/issues/200)). The live CFM work is now the **[#201](https://github.com/khawkins98/NewSheep/issues/201)** boot-ladder **rung-3 CFM bootstrap** — the ROM's 68k
> connect client building its pre-mount **root closure** (see [`CFM-BOOT-CLOSURE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/CFM-BOOT-CLOSURE.md)).
> The PEF/CFM/RoutineDescriptor/NameRegistry contracts below are unchanged and apply to both.

**Purpose.** The [#101](https://github.com/khawkins98/NewSheep/issues/101) CFM-continuation work has been hand-disassembling CFM, PEF,
RoutineDescriptor, MixedMode, and NameRegistry internals as if they were undocumented. Most
of this machinery is **publicly specified** — only the NanoKernel is dark-RE. This note
grounds the recurring structures in their documented contracts so we stop re-deriving them
from raw bytes. Per the project's *reference-first* rule: ground in the spec, then verify the
specifics against the oracle / the bytes you already captured.

> **Confidence + caveat.** Field *meanings* and the dispatch *model* below are from the
> documented sources and are reliable. Exact byte offsets/sizes are reconstructed from the
> spec and **must be verified against the RD/PEF bytes you already captured** (e.g. the real
> NRLib RD at guest `0x000c677c`, header `0xAAFE 07 00 …`) before encoding them in a build.
> This doc is a map, not a substitute for the measured bytes.

## Sources (public)
- **Apple, *Mac OS Runtime Architectures* (1997)** — the authoritative spec for **PEF**, **CFM**
  (Code Fragment Manager), **Mixed Mode Manager**, and **RoutineDescriptor**. (Headers:
  `CodeFragments.h`, `MixedMode.h`, `PEFBinaryFormat.h`.)
- **Apple, *Designing PCI Cards and Drivers for Power Macintosh Computers*** — the **Name
  Registry** API and the device-tree model.
- Inside Macintosh: PowerPC System Software — overview of the runtime.

(These document the *contract*. They do NOT document our specific NanoKernel addresses — that
remains live-RE against `elliotnunn/powermac-rom` + the oracle.)

---

## 1. RoutineDescriptor (MixedMode) — what `[0x1da4]` actually is

A **RoutineDescriptor (RD)** is the MixedMode bridge structure. When 68k code "calls" a routine
that may be PowerPC, it calls *through an RD*; the RD's first word is the MixedMode A-trap, which
traps to the Mixed Mode Manager, which reads the RD and bridges 68k↔PPC.

Header (from `MixedMode.h`; **verify offsets against `0x000c677c`**):
- `+0x00  UInt16 goMixedModeTrap` = **`0xAAFE`** (`_MixedModeMagic` — an A-line trap). This is
  the "magic" the GO gate checks. It is *meant* to be executed/trapped, not a bug.
- `+0x02  SInt8  version` = **7** (`kRoutineDescriptorVersion`).
- `+0x03  UInt8  routineDescriptorFlags`.
- then reserved + `selectorInfo` + `UInt16 routineCount` (selector tables carry a positive
  record count; a non-selector descriptor may encode zero and still carries one mandatory record),
- then the record storage. The structure has one mandatory `routineRecords[1]`; dispatched
  descriptors extend that table to the positive `routineCount` they advertise.

Each **RoutineRecord** (the per-selector entries the agent synthesized) carries:
- `procInfo` (`ProcInfoType`, UInt32) — the calling convention (param/return encoding),
- `ISA` — `kM68kISA=0` / `kPowerPCISA=1`,
- `routineFlags` (UInt16) — incl. `kSelectorsAreNotIndexable`, absolute-vs-offset proc, etc.,
- `procDescriptor` (ProcPtr) — the actual code pointer; **for a PPC routine this is the
  fragment's TVector** `{ code_ptr, toc_ptr }`, not a bare code address,
- `selector` (UInt32) — for dispatched (selector-based) routines.

**What this explains in our work:**
- Why `[0x1da4]` on the real boot is an `0xAAFE` RD (`0x000c677c`): it is the MixedMode RD for
  the `$ABE9` dispatcher, routing the 68k `$ABE9` trap into the **PPC** NRLib code.
- Why **NS_M18_NR_TRAP (`[0x1da4]=0x5008d220`) is the wrong *type*:** a bare 68k address is not
  an RD; MixedMode has no header to read, so it can't bridge to PPC / dispatch by selector.
- Why "the 68k PC landed on `0x10300200` and executed `0xAAFE`" is **the intended path**, not a
  crash per se — `0xAAFE` is *supposed* to trap to MixedMode. A real boot survives a jump to its
  RD because the trap dispatcher handles `0xAAFE`. (Confirmed against the oracle 2026-06-30.)
- The synthesized-RD forge needs the **PPC procDescriptor to be a real TVector** `{code,toc}`
  with a valid TOC; a stub `li r3,0; blr` has no TOC and cannot run NRLib's real selectors.

---

## 2. CFM — the PrepareLibrary → ConnectLibrary → init contract

A code fragment is a **PEF** container: magic `Joy!` `peff`, then an architecture tag
(e.g. `pwpc` for PowerPC), then sections (code, data/`pidata` pattern-initialized data, loader).

CFM brings a fragment up in stages (this is the op-code gap we measured — `PrepareLibrary`
op `0x1e` vs `ConnectLibrary` op `0x26`):
1. **Prepare** (`PrepareClosure` / the prepare op): map/decompress the PEF, process the **loader
   section** — apply **relocations** and **resolve imports** against already-connected
   fragments. After prepare, the fragment's TVectors are valid *iff* its imports resolved.
2. **Connect** (`GetSharedLibrary` / `ConnectLibrary`): establish a connection (connID), then
   **run the fragment's init routine** (its `mainAddr` / init block).
3. **Init runs PPC code** — this is where NRLib's init does
   `CallUniversalProc(_SetToolTrapAddress, $ABE9, <NRLib RD>)` to install `[0x1da4]`.

`GetSharedLibrary(name, archType, loadFlags, &connID, &mainAddr, &errName)` is the by-name entry;
on NewWorld the system libraries are pulled in as **closure dependencies**, not always by name.

**What this explains:**
- **Why prepare-without-connect leaves `[0x1da4]` unset:** the install is in the *connect/init*
  step (op `0x26`), which never runs for NRLib on HEAVY.
- **Why import-resolution is load-bearing:** if `PrepareLibrary` can't resolve NRLib's imports
  (e.g. InterfaceLib/StdCLib not yet connected), prepare doesn't complete → connect can't run →
  no init → no `[0x1da4]`. (This is the measured HEAVY state.)
- **Why leaf-injection kept failing:** injecting connect/init for NRLib presupposes prepare
  completed (imports resolved), which presupposes the *dependency fragments* are connected —
  the whole **closure** is the unit, which is why the faithful fix is "drive the pass that
  prepares+connects the closure," not one library.

---

## 3. Mixed Mode dispatch — `0xAAFE`, `CallUniversalProc`, selectors

- `0xAAFE` (`_MixedModeMagic`) is an unimplemented-instruction A-trap. The Mixed Mode Manager's
  trap handler reads the RD at the faulting address, picks the RoutineRecord by ISA (and by
  **selector** for dispatched RDs), and bridges the call (sets up the PPC switch frame / 68k
  glue, marshals params per `procInfo`).
- **`CallUniversalProc(rd, procInfo, selector, args…)`** is how callers invoke a dispatched RD
  with a selector. A NameRegistry call (`$ABE9` selector N) ultimately routes here.
- **Dispatched RD** (`selectorInfo` set, `kSelectorsAreNotIndexable` etc.): one RD with many
  RoutineRecords, one per selector — exactly the "36 sel-based entries" shape measured for the
  `$ABE9` RD.

**What this explains:** the `$ABE9` handler is *not* a single function — it's a selector-dispatched
RD. The 36 selectors map to NameRegistry operations (iterate, get/set property, create, …).

---

## 4. NameRegistry — the `$ABE9` selector model

`$ABE9` (`_NameRegistryDispatch`) is the trap for the Name Registry — the in-memory device tree
(entries, properties) that NewWorld uses for device discovery. Documented in *Designing PCI Cards
and Drivers…*. Selector-dispatched (the RD above). Relevant selectors seen in our traces:
- entry iteration (`RegistryEntryIterate` — the loop our forge stub short-circuited with
  `nrNotFound`),
- property get/set/create,
- entry create.

**What this explains / cautions:**
- The registry is **populated** on a real boot (the author runs). "Empty NR" is *not* the
  correct steady state — a stub that returns `nrNotFound` for iterate forges an empty registry
  (the real boot's connect/author path populates it; do not bank "empty NR is correct").
- `$ABE9` reads/writes the live NR root; the *create/author* path is what fills it. Installing
  `[0x1da4]` (the dispatch) and *populating* the NR (the author) are two distinct things — both
  needed for a real boot.

---

## 5. How to use this with the oracle (reference-first, then measure)

1. **Decode captured structures against the spec, don't re-derive.** You have the real RD bytes
   at `0x000c677c` — lay §1's field map over them once, confirm offsets, and reuse that decode.
2. **A magic-classifier instrument** (`0xAAFE`=RD, `Joy!`=PEF, `pwpc`=PPC frag, else code/data)
   turns "what is this memory?" into one read — see the tooling note on [#101](https://github.com/khawkins98/NewSheep/issues/101)/[#159](https://github.com/khawkins98/NewSheep/issues/159).
3. **Trajectory, not point reads.** Whether `[0x1da4]`/`[0x1a8]` are set once vs bootstrap-then-
   replaced is a *time-series* question — watch them across the whole boot (qemu-memwatch
   trajectory mode), not at one stage.
4. **Verify every spec offset against the bytes before encoding it in a build.** This doc is the
   map; the captured RD/PEF bytes are the territory.
