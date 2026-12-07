# The Machine Layer — NewWorld fidelity contract

> **Status:** 📖 Implemented platform contract · **Created:** 2026-06-10 · **Updated:** 2026-10-14
> **Why this doc exists:** Define the boundaries shared by the implemented NewWorld machine
> profile. Live boot work belongs in `docs/dev/HANDOFF.md`; device specifics belong in code and focused
> references. Completed M0–M17 plans remain in Git history.
> **Retire when:** code-level contracts and `docs/ARCHITECTURE.md` fully supersede these boundaries.

## 1. Goal and governing decisions

The product target is **Mac OS 9.2.2 on Apple Silicon**, with thin, fast emulation, substantial
guest execution optimizations and ATI graphics. Other Classic Mac OS releases are
[softly deprecated and best effort](../newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy).
Retained paravirtual support and pinned research fixtures are compatibility tools, not parallel
product targets. The supported v02.28 setup uses Coherent Memory with guest Virtual Memory
following the guest's own setting ([#3451](https://github.com/khawkins98/NewSheep/issues/3451)); guest VM-on outside that scope remains research.

The machine layer provides a coherent PowerMac3,1-class platform for the guest ROM: addressable
devices, time, interrupts, DMA-facing state, input cadence, and a deliberate boundary between
faithful low-level boot behavior and established SheepShaver runtime HLE.

- One immutable `MachineConfig`, resolved before machine construction, owns the profile and
  guest-visible selectors. Diagnostic observers do not own runtime behavior.
- The device tree, MMIO map, interrupt routing, and runtime model must agree.
- QEMU/DingusPPC are behavioral or structural references, never address or code-copy authorities.
- No host-written value may stand in for a guest producer merely because it satisfies a consumer.

## 2. Architecture

### Configuration boundary

`MachineConfigInit()` resolves preferences and environment exactly once. The resulting typed value
owns profile, MMIO, graduated-gate, HEAVY/LLE, and coherent ATI identity/topology policy; existing
named accessors are compatibility views of that value. Production semantic code must not read those
selectors directly. Standalone fixtures may use the pure resolver or their explicitly test-only
dynamic adapter. Read-only observer controls remain outside `MachineConfig` so enabling capture
cannot become a prerequisite for guest-visible behavior.

### Composition boundary

`NewWorldMachine` owns SCC, VIA, Cuda/ADB, OpenPIC, ATA, ATAPI, ATA DBDMA, OHCI, USB HID,
the native display-control device, and all storage backends.
Core and storage topology and host-service callbacks are configured exactly once. Cold construction
and Restart share reset-and-bind implementations that project that stored contract, so Restart has
no second selector bag that can drift from the registered machine. Core binding remains a post-MMIO
phase so scheduler or interrupt callbacks cannot enter an unregistered region; storage is configured
before its regions are exposed and repeats the same binding contract on Restart.
Optical exchange transfers the live backend under the ATA region lock and returns the retired
backend for host close outside the lock. Reporting and the bounded APM probe use read-only machine
operations instead of borrowing mutable backend handles. The owner also holds the core/storage `MMIODevice`
descriptors and registers them in one-shot phases. The split preserves the existing display/ATI
registration points while ATI remains frontend-owned; a partial registration is fatal
rather than retried because the bus has no rollback contract. OHCI reset, DMA/IRQ binding, HID
binding, delayed attachment state, and frame advancement share that owner. Native display reset,
IRQ binding, MMIO registration, VBL advancement, and quiesce do too; the scheduler timer handle
and the USB readiness/frame timer handles now stay with the machine lifecycle, while the scheduler
implementation remains an injected host service. One idempotent stop cancels all three before
quiescing the display line. The complete owned cluster now has one ordered runtime
Restart reset plus shared cold/Restart bind/start and shutdown stop boundary. Injected ATI and PCI seams
preserve their existing positions in that sequence while keeping those device types out of the
machine owner. The Unix frontend still owns scheduler creation, cursor feedback and fallback
policy, diagnostics, ATI, PCI, and process-wide host teardown. Those are remaining S2 slices of
[#925](https://github.com/khawkins98/NewSheep/issues/925), not parallel composition owners.

### 2a. Machine description

`docs/planning/machine/CORE99-MACHINE-DESCRIPTION.md` is the board contract. It owns the Core99
device set, address map, interrupt topology, and profile-visible capabilities. Code must not grow a
second set of constants in ad-hoc ROM patches.

### 2b. MMIO bus

All machine-profile MMIO goes through the central bus with explicit width, endianness, alignment,
and unmapped-access behavior. Hot polling may use validated backpatches, but the patched path must
remain semantically identical to bus dispatch and must be invalidated with the same ownership rules.

### 2c. Virtual clock and scheduler

One monotonic virtual time domain drives DEC/TB, device timers, scheduled events, and diagnostic
time scaling. Scale 1 is the truth baseline. Device cadence is clamped to the modeled device rate;
host loop speed is not guest time.

⚠ **Status 2026-09-23: the "one domain" half is built; "host loop speed is not guest time" is
not.** The domain (`g_virt_clock`) is host `SYSTEM_CLOCK` × `NS_TIME_SCALE`, and the 60 Hz tick,
the HLE Time Manager and the `time(NULL)` RTC seed sit partly outside it. Pacing guest time by
emulated progress is the open epic [#1938](https://github.com/khawkins98/NewSheep/issues/1938).

### 2d. Interrupt and exception architecture

Devices assert modeled sources; the controller owns pending/mask/acknowledge/end-of-interrupt state;
the CPU receives the resulting exception. A host callback may schedule delivery but may not forge a
guest handler result or clear a source whose device remains asserted.

### 2e. Supervisor environment

MMU/BAT/SR behavior and exception entry remain CPU responsibilities. Machine devices expose only
their architected state. Boot-wall work must measure the failing instruction and producer trajectory,
not infer machine behavior from a later park.

### 2f. Deliberate HLE boundary

Use faithful low-level behavior where the ROM discovers or initializes hardware. Established
SheepShaver HLE may remain for stable runtime services when its guest contract is explicit and it
does not bypass the boot producer under investigation.

### 2g. Execution and locking

Device state shared between the emulation thread and host callbacks needs explicit ownership or
atomics. Do not hold device locks across guest callbacks, allocation, logging, or code-cache work.
Scheduled work must tolerate shutdown and profile teardown.

### 2h. Input cadence

ADB input service is decoupled from framebuffer VBL and clamped to the modeled cadence. Faster host
polling may reduce latency only by scheduling authentic device work; it may not inject extra guest
interrupts or time.

## 3. Implemented component set

The platform includes profile resolution, central MMIO dispatch, virtual clock/event scheduling,
interrupt routing, SCC/VIA/Cuda/PIC-facing models, mapped framebuffer support, ATA/DBDMA-facing
machinery, and the supervisor/ROM integration needed by the verified baseline. Exact support and
known profile limitations live in `docs/newworld-boot/SUPPORTED-ROMS.md` and `docs/dev/HANDOFF.md`.

## 4. Sources and provenance

### 4a. Device constants

Every non-obvious device constant or cadence needs a primary manual, measured guest behavior, or a
specific reference-emulator anchor. The Cuda ADB autopoll rate and similar timing values must retain
their provenance at the code site and in the relevant diagnostics/reference document.

## 5. Testing strategy

- `make -C SheepShaver/src/machine test` for portable device/profile contracts.
- Focused topology and OF-CI tests for device-tree agreement.
- `NS_HARNESS_BATCH=1 make test-jit` when CPU/JIT paths are touched.
- Authentic NewWorld and unaffected OldWorld/paravirtual controls in proportion to the change.
- Positive liveness controls for any absence-based diagnostic claim.

## 6. Error handling and risk

Unknown profiles, invalid ranges, conflicting mappings, and incomplete identity must fail loudly.
Default-off research gates are not support. Preserve byte-identical unaffected paths and keep every
temporary intervention classified in the POKE ledger with a retirement condition.

## 7. Roadmap integration

`docs/dev/HANDOFF.md` owns ranked current work; GitHub priority labels own the backlog. New machine work
should be an issue with a bounded acceptance contract; do not append milestone history here.

## 8. Enhanced substrate (parked)

Moved here from epic [#210](https://github.com/khawkins98/NewSheep/issues/210), closed on
2026-09-29 because it was a vision record rather than work that could finish. Nothing here is
scheduled. When a stage is scheduled, file it as a bounded outcome issue that cites this section.

Owning both the machine layer and, through the reverse-engineered ROM source
(`elliotnunn/powermac-rom`, packaged with `elliotnunn/tbxi`), the ROM layer makes it possible
to add behaviour no real Power Mac had. The two layers are **not equally safe to open**:

- **Machine layer only (safest).** Paravirtual devices that exist only in our machine layer, such
  as a host shared-folder block device, a clipboard bridge, or a Metal-backed framebuffer. The
  guest reaches them through ordinary MMIO. No ROM edits.
- **ROM layer (higher ceiling).** Native drivers, new traps and firmware-level hooks. Modifying
  the ROM leaves the sequence-faithful path. It also breaks the QEMU oracle differential, which
  depends on running the **unmodified** ROM, so you can no longer tell your own patch apart from a
  real divergence.

Guardrails for any stage:

1. **Dual profiles.** A `faithful` profile (pristine ROM; used for fidelity and oracle
   debugging) and an `enhanced` profile (host-integration devices and eventual ROM hooks). The
   faithful path must stay byte-identical on unaffected boots. Correctness work lives in faithful.
2. **Never accelerate the timing complex on faithful.** Interrupts, timers, Cuda and ADB stay
   faithful. Enhanced features are opt-in and absent from the faithful baseline ([#124](https://github.com/khawkins98/NewSheep/issues/124) R4).
3. **Build-reproducibility is not a licensing escape.** Rebuilding a ROM with
   `powermac-rom` → `tbxi build` produces derivative Apple IP. That changes the *form* of the
   dependency (source instead of a binary dump), not its legal status. Verify a rebuilt ROM by
   **boot signature, not byte equality**: tbxi notes NewWorld v2+ ROMs do not rebuild
   byte-identically. Donor policy: `powermac-rom` is reference and oracle only; `tbxi` and
   `tbxi-patches` are invoked as tools, not vendored.

Candidate stages from [#210](https://github.com/khawkins98/NewSheep/issues/210):

- **S1:** a faithful/enhanced profile selector. Outcome: a byte-identical boot signature on the
  faithful path.
- **S2:** a first machine-layer paravirtual device.
- **S3:** a ROM and Trampoline built from source. Outcome: the same boot signature as the dump.
- **S4:** a first ROM hook in enhanced, for example a native driver for the S2 device.
