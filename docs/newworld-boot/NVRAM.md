# Native NVRAM: overview and entry point

Native NVRAM gives each emulated Mac OS 9.2.2 Mac its own persistent settings chip (PRAM), so
settings such as the highlight colour survive Restart and quit, like a real Mac. Before it, the
guest had no NVRAM service and every PRAM read returned zero. SheepStation turns it on for every
eligible 9.2.2 Mac whose user did not choose Off ("Remember PRAM settings"): a new one when it is
created, an older one at its next cold start. The emulator switch is
`NS_NVRAM_NATIVE_WIRE=1`, plus a launch handoff that the app or `sheep` supplies.
To test it, run `NVRAM_SYSTEM=<installed 9.2.2 disk> tools/gates.sh nvram` (`make e2e-nvram`).
See [TESTING](../TESTING.md#native-nvram-regression). Users should read the
[handbook section](../../SheepShaver/docs/USER-HANDBOOK.md#pram-and-nvram-settings) instead.

**Status:** current entry doc for [#2681](https://github.com/khawkins98/NewSheep/issues/2681), reconciled 2026-10-31. This page explains the layer and
links to the deeper docs. When a deeper doc disagrees with this page about *status*, this page
wins. The deeper docs stay authoritative for byte formats, offsets and invariants.

### Terms used here

- **Wire:** the emulator-side composition that `NS_NVRAM_NATIVE_WIRE=1` turns on.
- **Handoff:** the `--nvram-*` arguments, plus an inherited lock file descriptor, that the
  launcher passes to the emulator.
- **Admission:** the emulator checking that handoff, the ROM and the store before it boots.
  "Refused" means it stopped before the guest ran.
- **Store:** the per-Mac files in `nvram-state/`. Each save is a new **generation**.
- **Genesis:** the first, empty-but-formatted image written for a new device. The guest fills in
  its own defaults.
- **Arm:** the exact ROM x VM policy x boot disk a result was measured on.
- **VERIFIED / UNMEASURED:** a claim backed by a named run, or one with no such run yet.

## What it is

A real NewWorld Power Mac keeps its settings memory (PRAM/NVRAM) in a small flash chip. Mac OS
9.2.2 reaches it through the ROM's own **Core99 NVRAM plugin**, which reads two 8 KiB flash
banks into a RAM shadow and writes changes back with flash erase/program commands. Before [#2681](https://github.com/khawkins98/NewSheep/issues/2681),
NewSheep supplied no such device. On v02.28 the guest's NVRAM service pointer
(`ExpandMem+0x2fc`) stayed null and every `_ReadXPRam` returned zero. That is why a fresh 9.2.2
guest showed a black highlight colour and kept no PRAM settings
([OF-CI-FIDELITY](OF-CI-FIDELITY.md#newworld-nvram-implementation-boundary-2681)). The legacy
host XPRAM file is not read on this path: the v02.28 ROM has no NVRAM HLE sites
(ledger `2681-LEGACY-NVRAM-HLE-LIVE-UNDER-WIRE`, [FALSIFICATION-LEDGER](../dev/FALSIFICATION-LEDGER.md)).

Native NVRAM gives each Mac one persistent virtual flash device. The ROM's plugin drives it, and
so does the Trampoline's Open Firmware `nvram` path before Mac OS starts. The emulator never
writes PRAM values itself: genesis supplies only empty partition structure, and the guest
writes its own factory defaults.

## Layer diagram

```text
 Guest                                   Emulator (one process)                         Host disk
 -----                                   ----------------------                         ---------
 Trampoline (pre-NanoKernel)
   /chosen nvram ihandle --OF CI--> legacy OF nvram adapter -------+
   size/seek/read/write            (exact instance, bounded spans; |
   quiesce(0,0) = last OF call      NVRAM-LEGACY-OF)               |
                                     | firmware bank transactions  |
                                     v (NVRAM-FIRMWARE-TRANSACTIONS)
 Mac OS 9.2.2                     DurableFlash owner  <------------+
   NVRAMServicesLib                 Micron MT28F008B3 x8 model       --- Store v1 --->  nvram-state/
   + ROM Core99 NVRAM plugin        (NVRAM-MICRON-FLASH,                (atomic file     state.v1
     (matched to /nvram,             NVRAM-DURABLE-FLASH)               transaction;     previous.v1
      compatible nvram,flash)          ^                                NVRAM-STORE-V1)  owner.lock
   RAM shadow of 2 banks               |                                                 creation-committed.json
     |  byte erase/program/read  bank-checkpoint device                ^
     +--MMIO [ff004000,ff008000)-->  (one protected WAVE1 page,        | whole 16 KiB image,
                                     worker thread; NVRAM-BANK-        | background worker,
                                     CHECKPOINT) ----------------------+ drained at Quit/Restart

 Launch side (before the guest runs)
   SiliconSheep (Remember PRAM settings, #2759), sheep CLI callers (#2763) or a test parent
     holds <bundle>/.storage.lock (TransitionLease) and the app-owned records
     (identity.json, creation.json, creation.intent.v1; NVRAM-PRODUCT-OWNERSHIP)
       -> sheep boot ... (forwards the lock FD with pass_fds)
         -> SheepShaver with NS_NVRAM_NATIVE_WIRE=1 and --nvram-* arguments
           -> LaunchOwner admits exact v02.28, checks records, opens/creates the Store
              (NVRAM-LAUNCH-INTENT), then the composition above is built (NVRAM-NATIVE-WIRE)
```

Device-tree side, wire on only: the root carrier is `/nvram@fff04000`
(`compatible=nvram,flash`, `reg=<fff04000 4000>`), taken from a raw PowerMac3,1 transcript. It is
a matcher input, not a device at that address. An `rtc` child sits under `/pci/mac-io/via-cuda`
so that the ROM's own Cuda RTC plugin attaches. Without it, RTCServicesLib init failed and the
guest crashed before Finder (S3-22..27). With the wire off, the old mac-io `nvram` child stays
and has no backing. Details:
[NVRAM-NATIVE-WIRE](NVRAM-NATIVE-WIRE.md).

**With the wire off the guest has no real-time clock service either** (VERIFIED 2027-01-02 on
v02.28 x private clones of `disk-bench-clean`). The ROM starts NVRAMServicesLib first and
RTCServicesLib after it. NVRAMServicesLib finds no usable NVRAM and fails, and RTCServicesLib is
then never entered, so `ExpandMem+0x300` stays null as `+0x2fc` does. Publishing the `rtc` child
alone does not help. In use this is hidden, because the host writes the right time to low memory
(`$20C`) once a second. While Mac OS **sleeps** it reads the clock chip itself about once a second,
gets no answer and stores 0, so the menu clock that is still on the screen shows 12:00 AM. It is
right again after the wake. With the wire on, Cuda answers the reads and the clock stays right.
All of this is the desktop machine type. The laptop type is UNMEASURED: there this disk refuses
Sleep ("some system software is missing").

## Components

| Component | Role on the accepted route | Source | Owning doc |
|---|---|---|---|
| Composition | One switch; builds the owner, OF adapter and checkpoint; quiet by default | `SheepShaver/src/Unix/nvram_native_wire.cpp` | [NVRAM-NATIVE-WIRE](NVRAM-NATIVE-WIRE.md) |
| Launch owner | Parses `--nvram-*`, admits exact v02.28, consumes the inherited lock FD, census, genesis, receipt | `SheepShaver/src/Unix/nvram_launch_owner.cpp` | [NVRAM-LAUNCH-INTENT](NVRAM-LAUNCH-INTENT.md) |
| Genesis formatter | Formatted genesis: bank A header + `common` + `free` partitions, bank B erased | `SheepShaver/src/machine/nvram_firmware_format.cpp` | [NVRAM-FIRMWARE-FORMAT](NVRAM-FIRMWARE-FORMAT.md) |
| Legacy OF adapter | Bounded `size/seek/read/write` on the exact nvram instance; failures quarantine nvram only | `openfirmware_ci.cpp`, `include/nvram_ofci_bridge.h` | [NVRAM-LEGACY-OF](NVRAM-LEGACY-OF.md) |
| Firmware transactions | OF writes update the inactive bank and its checksums before the native handoff | `SheepShaver/src/machine/nvram_firmware_transaction.cpp` | [NVRAM-FIRMWARE-TRANSACTIONS](NVRAM-FIRMWARE-TRANSACTIONS.md) |
| Flash chip model | Selected virtual Micron MT28F008B3 bottom-boot x8 command/status semantics | `SheepShaver/src/machine/nvram_micron_flash.cpp` | [NVRAM-MICRON-FLASH](NVRAM-MICRON-FLASH.md) |
| DurableFlash | Owns the chip model, the Store, the context digest and layout-2 payload | `SheepShaver/src/Unix/nvram_durable_flash.cpp` | [NVRAM-DURABLE-FLASH](NVRAM-DURABLE-FLASH.md) |
| Bank checkpoint | Protects the bank page, routes byte MMIO, persists whole images on a worker, drains at exit | `SheepShaver/src/Unix/nvram_bank_checkpoint.cpp` | [NVRAM-BANK-CHECKPOINT](NVRAM-BANK-CHECKPOINT.md) |
| Store v1 | Versioned envelope; `state.v1`/`previous.v1` atomic publication under `owner.lock` | `nvram_image.cpp`, `Unix/nvram_store_unix.cpp` | [NVRAM-STORE-V1](NVRAM-STORE-V1.md) |
| App ownership | Device identity, creation records, `TransitionLease`, FD inheritance | `SheepStation/core/src/nvram_ownership.rs` | [NVRAM-PRODUCT-OWNERSHIP](NVRAM-PRODUCT-OWNERSHIP.md) |
| Library publication | Manifest CAS, policy migration, recovery barriers | `manifest_store.rs`, `profile_policy.rs` | [NVRAM-MANIFEST-CAS](NVRAM-MANIFEST-CAS.md) |
| Cold recovery | Host-only inspection and keep-current archive/resume; **not a reset** | `SheepShaver/src/Unix/nvram_recovery_owner.cpp` | [NVRAM-COLD-RECOVERY](NVRAM-COLD-RECOVERY.md) |
| Full-state archive/restore | Private bundle archive/restore owner ([#2725](https://github.com/khawkins98/NewSheep/issues/2725)) | `Unix/nvram_full_state_owner.cpp`, `full_state.rs` | *no dedicated doc yet*; source comments |
| Exact-ROM client contract | What the v02.28 Core99 plugin and Trampoline require | (offline fixture) | [CORE99-NVRAM-CONTRACT](CORE99-NVRAM-CONTRACT.md), [CORE99-ROM-ALGORITHM](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/CORE99-ROM-ALGORITHM.md) |

## Lifecycle

| Stage | What happens | Evidence on the named arm |
|---|---|---|
| **Create** | The app reserves `nvram-state/` under the bundle lease. It writes `creation.json`, `creation.intent.v1` and `identity.json`, and no Store. | VERIFIED ([#2759](https://github.com/khawkins98/NewSheep/issues/2759); golden ON) |
| **First boot (genesis)** | `--nvram-create-transaction` is sent only until `creation-committed.json` exists. The owner formats genesis, commits Store generation 1 and publishes the receipt. `NS_NVRAM_NATIVE_WIRE_GENESIS=erased` is the all-FF diagnostic alternative and is not qualified for users. | Formatted: VERIFIED (S3-28; [#2759](https://github.com/khawkins98/NewSheep/issues/2759) n=1). Erased: no healthy first-writer boot |
| **Boot** | The Trampoline reads and writes the nvram partition through OF. A successful `quiesce(0,0)` seals the firmware phase, starts the checkpoint worker and binds the bank page. The guest then imports the ROM plugin and publishes the service itself. | VERIFIED healthy ON, n=1 (S3-28): service `000f00a8`, guest-authored lavender |
| **Persist** | A dirty return to flash array mode requests a checkpoint. The worker stores a whole 16 KiB image with at least one valid bank; the previous image is retained. | Bank B selected with Green at APL payload+0x82 (S4b) |
| **Shut Down / Quit** | CPU unwind, then drain, then teardown. A failed drain suppresses clean exit (exit 70). | VERIFIED in S3-S5 and through the app ([#2759](https://github.com/khawkins98/NewSheep/issues/2759) launches 2-3) |
| **Restart** | Same-PID in-process reset (`ns_newworld_reset_machine()`, [#3360](https://github.com/khawkins98/NewSheep/issues/3360)/[#3411](https://github.com/khawkins98/NewSheep/issues/3411)): CPU unwind, checkpoint drain, runtime reopen, and same-Store boot in the same PID (exits 70 if drain/reopen fails, [#3512](https://github.com/khawkins98/NewSheep/issues/3512)). The older exit-75 supervisor relaunch and `NS_NEWWORLD_RESTART` are retired ([#3507](https://github.com/khawkins98/NewSheep/issues/3507)). | VERIFIED native NVRAM across 3-generation same-PID runs ([#3411](https://github.com/khawkins98/NewSheep/issues/3411); [I3347 Item 3](I3347-SAME-PID-RESTART.md#stage-1-qualification-receipts-3360)), alongside 9/9 Coherent VM-on generations ([#3360](https://github.com/khawkins98/NewSheep/issues/3360) Item 1) and app launches ([#3485](https://github.com/khawkins98/NewSheep/issues/3485)); earlier [#2759](https://github.com/khawkins98/NewSheep/issues/2759) Restart used the pre-[#3507](https://github.com/khawkins98/NewSheep/issues/3507) exit-75 relaunch |
| **Crash / SIGKILL** | Changes after the last completed checkpoint can be lost. The previous persisted image stays valid. | VERIFIED once (S5: SIGKILL before flush left the Store unchanged; next boot healthy) |
| **One bank damaged** | The guest plugin picks the other valid bank. | VERIFIED once (S5) |
| **Store damaged or missing** | Typed refusal before OF/READY. Bytes are preserved; ordinary launch never formats, falls back to `previous.v1` or resets. Explicit Reset PRAM is separate. | VERIFIED (S5: both banks invalid, current missing, both missing with receipt, outer payload changed) |
| **Explicit Reset PRAM** | Stopped owner archives existing bytes and selects a new typed device. Only the engine formats genesis; no defaults or bank bytes are written by the app. | Offline owner crash/fault controls; live acceptance belongs to the maintained reset stage. |
| **Existing wire-off Mac** | There is no import from the legacy XPRAM file. A new native device starts from guest factory defaults. | VERIFIED once (S5). The switch-on at a cold start: VERIFIED once, 2027-01-02, for a Mac that the rc.5 app had made without a device; its clock stayed right during sleep |
| **Resume / restore a snapshot** | The engine refuses a state whose NVRAM section does not match the wire, in both directions (`native_wire_restore_active_bank`). The app reads the section list first and opens a state without the section with the wire off, so a session from before the device keeps working. | VERIFIED 2027-01-02 through the app's launch path, v02.28 x a private clone of `disk-bench-clean`, desktop type: a state saved without the device restored on a Mac that has one, and so did the states saved in that session and in the next one (one run each). Without the check the same state was refused (1 of 1). A state saved with the device restored with it |

Packets: `/Users/Shared/macemu/dumps/nvram-s3-20261030/`, `nvram-s5-20261031/`,
`nvram-black-s4c-20261031/`, `nvram-wire-quiet-20261031/`, `nvram-optin-live-20261031/`. Hashes
and exact source/binary identities are recorded in
[NVRAM-NATIVE-WIRE](NVRAM-NATIVE-WIRE.md#retained-s3-s5-acceptance-2026-10-31) and in [#2759](https://github.com/khawkins98/NewSheep/issues/2759).

### Product states (SiliconSheep)

Merged in [#2759](https://github.com/khawkins98/NewSheep/issues/2759) (`6fe519ba`); every eligible Mac since 9.4. The contract, including the manifest fields `native_nvram_device`
and `native_nvram_disabled`, is owned by
[NVRAM-NATIVE-WIRE: SiliconSheep](NVRAM-NATIVE-WIRE.md#siliconsheep-remember-pram-settings).
The user-facing wording is in the
[handbook](../../SheepShaver/docs/USER-HANDBOOK.md#pram-and-nvram-settings).

| State or action | Behaviour |
|---|---|
| **Eligibility** | New World, Mac OS 9.2.2, its own system disk, and the v02.28 ROM discovered from its own installer or disk (no ROM override). Ineligible Macs show the setting disabled with a reason. |
| **New eligible Mac** | **Remember PRAM settings** defaults **On**. Creation binds a new device (Create row above). An opt-out in the assistant is recorded as the user's Off. |
| **Existing Mac without a device and without an Off** | Gets a device at its next cold start, under the start's own bundle lease and through the same code as the switch. The app says so once. Setting up OS 9.3 on it gives it the device in that step instead. A failure of the app, including less than 16 MB of free space, leaves the Mac as it was: it starts on the legacy path, the app says why, and the next cold start tries again. Never while the Mac runs, is suspended or has an unfinished transition; no disk is touched. |
| **Off, with or without a device** | Stays Off at every start and in every copy. |
| **Switch** | Mac Settings → PRAM (**Remember PRAM settings**), **On (recommended)** / **Off**, only while shut down. Each change is confirmed. |
| **Off on a bound Mac** | The launch omits the wire and handoff (legacy path). The `nvram-state/` store is kept byte-for-byte, and the binding is retained. States and snapshots saved with the device are refused until it is On again. |
| **State or snapshot saved without the device** | Opens without the wire, whatever the Mac has now, and so do the states saved in that session. The store is untouched; the next cold start uses it again. An unreadable or unknown `state.bin` is not interpreted: the launch is unchanged and the engine gives its own refusal. |
| **On again** | Reuses the kept store. On a never-on Mac it creates a fresh device; nothing is imported from the legacy XPRAM file. |
| **Refused start** | Missing, damaged or foreign store: launch refuses; **Off** preserves the current store, while **Reset PRAM** archives it and binds a fresh device. Saved bytes are kept. Whether the app prominently surfaces an in-emulator refusal that happens after start is **UNMEASURED**. |
| **Duplicate** | The PRAM is not copied. A copy of an On Mac is On with a **fresh device**; a copy of an Off Mac is Off, also when that Mac never had a device. |
| **Disk-only Restore** | Allowed, on or off; it replaces only the disk and leaves `nvram-state` untouched. Full-state restore has no app command. **Policy migration still refuses native Macs.** |
| **Reset PRAM** | Mac Settings → PRAM (**Reset PRAM…**), stopped Mac only, explicit confirmation. Archives the exact old namespace and replaces only the native device binding. Engine creates genesis on next native launch; disk preferences may reapply appearance. Interrupted reset resumes the same nonce or preserves a typed refusal; [reset owner contract](NVRAM-COLD-RECOVERY.md#explicit-stopped-mac-reset-owner). |

Product validation (as reported in the merged PRs; receipts there, not re-run here):

- **[#2759](https://github.com/khawkins98/NewSheep/issues/2759).** The golden journey passed with the setting ON (1268 s) and OFF (1238 s). The ON run
  covers create, installer boot, installed boot, an authentic Restart and backup/restore. That
  historical [#2759](https://github.com/khawkins98/NewSheep/issues/2759) app Restart (pre-[#3507](https://github.com/khawkins98/NewSheep/issues/3507) exit-75 relaunch; superseded by same-PID Restart in
  [#3411](https://github.com/khawkins98/NewSheep/issues/3411)/[#3485](https://github.com/khawkins98/NewSheep/issues/3485)/[#3507](https://github.com/khawkins98/NewSheep/issues/3507)) on a native Mac kept Green. Switching OFF -> ON -> OFF booted healthy each
  time, and both OFF boots read a black highlight on that disk (the legacy path).
- **[#2763](https://github.com/khawkins98/NewSheep/issues/2763)/[#2764](https://github.com/khawkins98/NewSheep/issues/2764).** `make e2e-nvram` passes all 10 stages on the CLI backend; see
  [TESTING: Native NVRAM regression](../TESTING.md#native-nvram-regression).
- **[#2765](https://github.com/khawkins98/NewSheep/issues/2765).** Adds the app backend (`make e2e-nvram --backend app`, all 10 stages PASS) and
  golden console-lifecycle On/Off witnesses (native service live/zero across an authentic
  Restart).

## Files on disk

In a SiliconSheep bundle:

- `<bundle>/.storage.lock` is the stable bundle lease (`TransitionLease`, flock). Release is
  close-only.
- `<bundle>/nvram-state/` is the device namespace:
  - App-owned: `identity.json`, `creation.json`, `creation.intent.v1`.
  - Engine-owned: `state.v1`, `previous.v1`, `owner.lock`, `creation-committed.json`.
- `<bundle>/.nvram-unused.<32 hex>/` is a creation that no Mac was ever bound to, moved aside by the
  app ([rule](NVRAM-PRODUCT-OWNERSHIP.md#identity-and-creation)). It holds no PRAM.

The legacy HOME `.sheepshaver_nvram` XPRAM file is still written as before. The v02.28 guest
does not read it, and the native device does not import it.

## Switches and launch arguments

| Name | Values | Meaning |
|---|---|---|
| `NS_NVRAM_NATIVE_WIRE` | unset/`0`/`1` | `1` enables the composition. It requires the complete `--nvram-*` set; `--nvram-*` without it refuses. Other values refuse. |
| `NS_NVRAM_NATIVE_WIRE_DIAG` | unset/`0`/`1` | `1` (wire required) arms the CI trace, all-band probes, the default DR probe, OF-snapshot, HANDOFF, access and DEVICE reports. When it is off, those reports are UNPRINTED, not zero. |
| `NS_NVRAM_NATIVE_WIRE_GENESIS` | unset or `erased` | `erased` creates an all-FF device (diagnostic only). The two modes cannot reopen each other's Store. |
| `NS_NEWWORLD_RESTART` | *(retired)* | Retired by `#3507`; NewWorld Restart now always resets in-process in the same PID preserving native NVRAM (`#3411`, `#3448`, `#3507`). |
| `--nvram-id`, `--nvram-context-sha256`, `--nvram-store-dir`, `--nvram-transition-fd` | required | Must match the intent record and an inherited, locked `.storage.lock` descriptor (FD >= 64). |
| `--nvram-create-transaction` | only while pending | Allowed only for the matching pending creation. A present receipt never authorizes formatting. |

Quiet mode prints `[NVRAM-NATIVE-WIRE] config diagnostics=0` and `OWNER admitted generation=N`.
Refusals and drain errors always print. Owning catalogue for every `NS_*` variable:
[DIAGNOSTIC-INDEX](../../SheepShaver/docs/DIAGNOSTIC-INDEX.md). Test runners:
`make e2e-hilite-persistence` ([e2e README](../../SheepShaver/e2e/README.md)) and the installed-target
check ([#2756](https://github.com/khawkins98/NewSheep/issues/2756)) forward the handoff. `make e2e`, `make e2e-newworld` on `*-v0228` profiles and
`make e2e-installed-target`, `e2e-audio-922`, `e2e-sound-panel-922`, `e2e-simpletext-922`,
`e2e-net-fetch-922`, `e2e-ati-video` and `e2e-newworld-native-install` boot with a fresh
private device by default
([TESTING](../TESTING.md#native-nvram-on-the-ordinary-922-lanes)).

## What is measured, and what is not

**Arm for every claim above:** universal Mac OS 9.2.2 x its v02.28 ROM x product hybrid VM policy
(guest VM activation declined) x private clones of one installed golden 9.2.2 disk. Each is a
finite run (mostly n=1), not a rate. The product validation list is the exception: its runs use
the same ROM and VM policy, the golden journey also installs from the 9.2.2 ISO, and each PR
names its own media.

Not established:

- Whether the app prominently shows a refusal that happens after the emulator has started.
- Policy migration of a native Mac (it still refuses), and the saved-VNC-port recheck ([#2766](https://github.com/khawkins98/NewSheep/issues/2766)).
- A user-facing reset ("zap PRAM") remedy. None exists; the scoping estimate is
  `nvram-user-path-scope-20261031/REPORT.md`.
- A healthy boot from literal all-FF erased genesis.
- Physical Core99 board mapping, Apple device-tree fidelity, general BAT/page behaviour,
  guest-authored VM-on, v02.27, OldWorld and other media.
- **Attribution of persisted settings.** Mac OS also stores the highlight colour in the disk
  file `Mac OS Preferences` (resource `coln` 20394). The wire-OFF control read Black despite a
  Green disk preference, and that ordering/gating gap is unexplained. A UI readback alone
  therefore cannot prove that NVRAM was the source; the bank bytes are the separate storage
  witness.

## Document map and status

| Doc | Owns | Status |
|---|---|---|
| **NVRAM.md** (this page) | Layer overview, lifecycle, switches, doc status | **Current entry** |
| [NVRAM-NATIVE-WIRE](NVRAM-NATIVE-WIRE.md) | Composition contract, device-tree carrier/`rtc`, quiesce handoff, diagnostics, erased genesis, retained S3-S5 and quiet acceptance, source pins | Current |
| [NVRAM-LAUNCH-INTENT](NVRAM-LAUNCH-INTENT.md) | `creation.intent.v1` bytes, `--nvram-*` contract, receipt publication | Current |
| [NVRAM-PRODUCT-OWNERSHIP](NVRAM-PRODUCT-OWNERSHIP.md) | App identity/creation records, `TransitionLease`, FD inheritance | Current (product callsite landed in [#2759](https://github.com/khawkins98/NewSheep/issues/2759)) |
| [NVRAM-LEGACY-OF](NVRAM-LEGACY-OF.md) | S1 bounded OF nvram methods and quarantine | Current |
| [NVRAM-BANK-CHECKPOINT](NVRAM-BANK-CHECKPOINT.md) | S2 bank page, MMIO widths, checkpoint worker, drain | Current |
| [NVRAM-FIRMWARE-FORMAT](NVRAM-FIRMWARE-FORMAT.md) | Formatted genesis bytes and partition policy | Current |
| [NVRAM-FIRMWARE-TRANSACTIONS](NVRAM-FIRMWARE-TRANSACTIONS.md) | Pre-native bank-update policy | Current |
| [NVRAM-DURABLE-FLASH](NVRAM-DURABLE-FLASH.md) | Layout-2 payload, context digest, owner | Current |
| [NVRAM-MICRON-FLASH](NVRAM-MICRON-FLASH.md) | Chip model | Current |
| [NVRAM-STORE-V1](NVRAM-STORE-V1.md) | Envelope and file transaction | Current |
| [NVRAM-MANIFEST-CAS](NVRAM-MANIFEST-CAS.md) | App library publication and policy migration | Current (app substrate) |
| [NVRAM-COLD-RECOVERY](NVRAM-COLD-RECOVERY.md) | Host-only recovery inspection/archive/resume | Current library; no product UI; not a reset |
| [CORE99-NVRAM-CONTRACT](CORE99-NVRAM-CONTRACT.md) | Exact-ROM client contract; G1-G6 gaps as of 2026-10-28 | Reference; its gap status predates the wire |
| [CORE99-ROM-ALGORITHM](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/CORE99-ROM-ALGORITHM.md) | Offline client-algorithm fixture | Reference |
| [NEW-WORLD-NVRAM-DESIGN](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NEW-WORLD-NVRAM-DESIGN.md) | Original design, route choice (Core99 flash), invariants, P1-P5 plan, acceptance matrix | **Historical design rationale**; its "proposed/not implemented" status is superseded |
| [NVRAM-NATIVE-BRIDGE](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NVRAM-NATIVE-BRIDGE.md) | Per-operation persistence worker (`NativeFlashBridge`) | **Superseded on this route** by the bank checkpoint (decision 2026-10-30); code retained, unused by the wire |
| [NVRAM-STRICT-OF](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NVRAM-STRICT-OF.md), [NVRAM-TYPED-OF](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NVRAM-TYPED-OF.md), [NVRAM-TYPED-ATTACHMENT](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NVRAM-TYPED-ATTACHMENT.md), [CORE99-CPU-MEMORY](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/CORE99-CPU-MEMORY.md) | Strict/attachment OF policies and CPU memory authority | **Frozen route** (broad native composition); not used by the wire |
| [CORE99-NATIVE-ROUTE](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/CORE99-NATIVE-ROUTE.md) | Physical-only native aperture and CPU guard | **Inactive alternative**; the wire uses the bank-checkpoint page and refuses if the aperture is active |
| [2026-09-03 NVRAM spec](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-09-03-newworld-nvram-spec.md) | September OF-over-XPRAM proposal | **Historical** |

**Why the superseded docs were not moved to `docs/archive/`.** The archive convention
([docs/README](../README.md#private-development-archive)) archives a doc once its owning issue closes and nothing
active links to it. [#2681](https://github.com/khawkins98/NewSheep/issues/2681) closed on 2026-10-31, but source comments, `addresses.tsv` rows and their
compiled embedding still cite these files, and the frozen code is still in the tree. Each one
carries a status line pointing here. Move them when the frozen code is removed.

**Superseded routes, briefly.** The CUDA direct-memory plugin prototype was not promoted
([DESIGN §3](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/NEW-WORLD-NVRAM-DESIGN.md#3-route-decision-and-the-smallest-remaining-contract)).
Four OF methods over host XPRAM is the September spec. The broad native composition (strict OF,
typed attachment, physical aperture, CPU memory authority) stays frozen behind the gray DBDMA wall.
The CI-local cold memory provider ([#2740](https://github.com/khawkins98/NewSheep/issues/2740)) is parked. Per-operation durable acknowledgment ([#2704](https://github.com/khawkins98/NewSheep/issues/2704))
was replaced on this route by bank checkpoints (2026-10-30).
