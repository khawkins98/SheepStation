# Default-off native NVRAM composition

**The engine switch on this page, `NS_NVRAM_NATIVE_WIRE`, is off by default. SiliconSheep turns it
on for each Mac with Remember PRAM settings on, which is the default for eligible new 9.2.2 Macs.**

> **Doc status (2026-10-31): CURRENT.** This page owns the composition contract and the retained S3-S5 and quiet-mode acceptance. For the layer overview, lifecycle and doc map, start at the [native NVRAM entry doc](NVRAM.md). The app contract is in the [SiliconSheep section](#siliconsheep-remember-pram-settings) below ([#2759](https://github.com/khawkins98/NewSheep/issues/2759)).

`NS_NVRAM_NATIVE_WIRE=1` composes the existing launch owner, nvram-only legacy
OF adapter and bank-checkpoint device for the exact universal v02.28 ROM.
The functional route is quiet by default; `NS_NVRAM_NATIVE_WIRE_DIAG=1` opts
into its diagnostic probes and reports. The emulator switch itself stays default off:
unset/0 never composes it. SiliconSheep turns it on per Mac (see below). The retained S3-S5
results used the former diagnostic wire; the quiet-mode acceptance below qualifies the same
functional route on its named arm.
Unset/0 retains the existing constructor and shim binding. Complete existing
`--nvram-*` launch options are required when enabled; explicit options without the
switch refuse. The directory and inherited `.storage.lock` descriptor retain the
[launch-owner contract](NVRAM-LAUNCH-INTENT.md). A refused admission prints
`[NVRAM-NATIVE-WIRE] REFUSED launch owner admission check=<name> error=<code>`, where `<name>`
is the one `LaunchOwner::open()` check that failed ([#81](https://github.com/khawkins98/SheepStation/issues/81)).
For example, `transition-fd-not-open` means a launcher relay closed the inherited descriptor,
and `transition-fd-not-storage-lock` means the descriptor names another file. There is no second Store or XPRAM
import. On NewWorld profiles, authentic Restart resets in-process in the same PID
preserving native NVRAM (`#3411`, `#3448`); `NS_NEWWORLD_RESTART` and the exit-75
supervisor relaunch are retired (`#3507`).

## SiliconSheep: Remember PRAM settings

SheepStation calls this "Remember PRAM settings". It is on by default for every eligible
Mac: Mac OS 9.2.2, native-separate storage, and the media's own v02.28 ROM (no
override). An ineligible Mac gets no device, and the wizard says why. The manifest holds
`native_nvram_device` (the bound device id) and `native_nvram_disabled` (the user's Off, with
or without a device). Neither field set means that nobody chose: the next cold start binds one.

- **Create / Settings On (no device yet):** `begin_new_device` writes only the typed
  intent, and one manifest save binds it. No Store bytes are written and nothing is
  imported from the legacy PRAM file; the guest authors its defaults.
- **First cold start of a Mac that nobody chose for** (`vm/native_nvram_start.rs`, called by the
  supervisor under the start's own lease, after that start has found the v02.28 ROM): the same
  bind as Settings On. A failure leaves the profile unchanged and the Mac starts on the legacy path.
  Disposable Macs and New Classic Macs are left alone.
- **OS 9.3 setup on such a Mac** (`begin_os93_setup`): the same bind, in the one manifest save that
  records the setup. A failure leaves both out. The setup's own launch still requires the device.
- **Free space:** Settings On, the bind at a cold start and the one in OS 9.3 setup refuse below
  16 MB free on the volume of the bundle; creating, duplicating and making a Spare Mac do not
  check. With about 300 KB the intent still fits but the engine's next store write does not: it stops, leaves a
  `.pending-*` file, and its census then refuses every later start (review of #442, one guest run).
  The check does not reserve the space, so a volume that fills up during the run can still do that.
- **Launch (On):** `admit_launch` requires the bound device's canonical journal. It
  appends `NS_NVRAM_NATIVE_WIRE=1` (quiet), the `--nvram-*` scalars and an inherited lock
  FD. `--nvram-create-transaction` is sent only until the engine's receipt exists.
  A missing, damaged or foreign namespace refuses with the remedy "turn off Remember PRAM
  settings"; it is never recreated.
- **Off:** records `native_nvram_disabled`. Launch skips the handoff and uses the legacy
  PRAM file. The namespace is retained untouched (Off must work on a damaged store,
  because Off is the remedy). On again reuses the same device.
- **Restore launch:** the engine requires section 8 of `state.bin` exactly when the wire is on
  (`native_wire_restore_active_bank`). `snapshot_state.rs` reads the section list with the
  checks of `vm_snapshot.cpp`; a state without the section launches as Off does. Anything it cannot
  read with certainty changes nothing, and the engine refuses it itself.
- **Unbound namespace** (a store with no binding): still refuses launch, On and Duplicate. The
  exception is a creation that no engine ever opened; it is renamed aside
  ([rule](NVRAM-PRODUCT-OWNERSHIP.md#identity-and-creation)).
- **Duplicate:** never copies `nvram-state`. A copy of an On Mac gets a fresh device; a
  copy of an Off Mac gets none and is Off too.
- **Disk-only restore:** allowed for a Mac with a device (on or off). It replaces only the
  disk and leaves `nvram-state` and the NVRAM fields untouched, as on a real Mac (maintainer
  decision, 2026-10-31). The UI says "Restoring the disk doesn't change this Mac's PRAM
  settings." Full-state restore has no app command, and `native_nvram_device` is not a
  restore field. Policy migration still refuses native Macs.
- There is no reset.

The real `init_emul_ppc` creator admits the exact ROM before opening the owner.
It borrows the actual contiguous main RAM allocation for pre-NanoKernel nvram
calls, and the successful WAVE1 allocation is passed from its acquisition site.
Under this switch the existing NVRAM node uses the raw PowerMac3,1 location
`/nvram@fff04000` at root, with exactly `name=nvram`, `device_type=nvram`,
`compatible=nvram,flash`, `#bytes=0x2000`, `reg=<fff04000 4000>`.
Source: Donald Lee's raw [ofctl transcript](https://mail-index.netbsd.org/port-macppc/2010/11/30/msg001285.html),
SHA256 `8cd5396cf9efc84018c14e61847d9840cb45ae8145daa572ffa433cd371ed1dd`.
This is a parcel-record-19 matcher hypothesis, not measured installation.
The authentic hardware physical `reg` does not move the sparse device from
`ff004000/ff006000` or establish the plugin's CPU translation. No device is
registered at `fff04000`. No driver/AAPL property, PEF, registry entry, patched
matcher or host-scheduled guest callback is supplied. The same-ISO retained
QEMU tree is HMP topology, not a complete OF property oracle.

Only the raw wire tree also describes `/pci/mac-io/via-cuda/rtc`, with
`name=rtc`, `device_type=rtc`, `compatible=rtc`, and no `reg`. The retained
[OpenBIOS reference](../../SheepShaver/tools/oracle-corpus/of-devicetree-901.json) lists this child.
The exact v02.28 ROM's parcel 25 (`prcl+0x24e0e0`, flags `0xa`) matches
`device_type=rtc` and parent `name=via-cuda`; it supplies the Cuda RTC plugin as
`driver,AAPL,MacOS,PowerPC`. The host supplies neither that property nor a
dispatch table. S3-27 ON observed RTCServicesLib's missing-node branch assigning
`-2539`; OFF reached Finder with zero covered RTC entries and identical RTC code
at the registered addresses. The full ControlsLib dependency unwind remains
partly inferred. Source and paired evidence are retained under
`/Users/Shared/macemu/dumps/nvram-s3-20261030/s3-27-comparison/` and
`s3-rtc-followup/`. This is an OpenBIOS-like input for the default-off diagnostic
wire, not a claim that the Apple hardware tree is reproduced. S3-28 subsequently
qualified the healthy ON case below; the earlier S3-27 counts remain lane-limited.

## Firmware to native boundary

The existing `OfNvramBridge` executes Store work on a joined safe thread, then
the bounded marshaller publishes and acknowledges the guest result. Only a
successful exact `quiesce(0,0)` call attempts the one-way handoff. It checks both
`of_ci_nvram_can_seal` and the durable owner's `seal_firmware`, starts the existing
checkpoint worker and binds the actual WAVE1 bank page. Repeat/failure refuses
and requests fatal CPU unwind; it cannot authorize clean exit or Restart.

This boundary has an independent offline ROM pin. The retained universal v02.28
`MacOS.elf` SHA256 is
`7bae09213870951f44c11b77d915888248e3c5d0247de5c2ca41824cb560c524`.
Its retained `nvram-g1-g5-review-20261028/elf-200000.txt` decode SHA256 is
`634c30878bcb74440525bd5b234a8952afe63e48181d36934603a01a69f4eedd`.
At `0x205cdc`, r30 becomes r2+0x4b0; the established r2=0x1001e8 makes
r30=0x100698. At `0x205cec`, r3=r30+0x26b5=0x102d4d, the NUL-terminated
`quiesce` string. `0x205cf0/4` set input/output counts to zero; `0x205cf8`
calls the CI wrapper at `0x20dbec`. That wrapper stores those service/count
cells at `0x20dc1c/24/30` and dispatches at `0x20dc64`. After return,
`0x205d00..0x205d0c` loads the kernel handoff arguments and calls `0x20f0a4`.
The adjacent ROM diagnostic explicitly describes quiesce as the last OF call.
These pins establish the source ordering, not runtime arrival or kernel success.
No proprietary bytes are stored in this repository.

The native bank addresses `ff004000/ff006000` are the selected virtual device
aperture. [The checkpoint contract](NVRAM-BANK-CHECKPOINT.md) owns its physical
page protection, MMIO width policy, durable worker and frozen drain semantics.
This composition proves no historical board decode or general BAT/page mapping.
The real-hardware OF `fff04000/fff06000` snapshot is still a different context.
CPU unwind precedes drain and worker join. Teardown restores the bank page,
detaches the shim, destroys the OF context and closes the launch owner last.

## Passive evidence and limits

Only `NS_NVRAM_NATIVE_WIRE_DIAG=1` arms existing CI chronology and the bounded DR probe
`NS_PROBE_68K=0x50007792:8@a0,a4` only when that variable is unset. An explicit
caller value (including an empty value) is preserved for the existing probe parser;
the wire logs `source=caller` or `source=default` and the value. `NS_PROBE_68K_ALLBANDS=1` and
`NS_M18_OFCI_TRACE=1` are required only in diagnostic mode; conflicting values
for either refuse in that mode. Quiet mode leaves caller instruments untouched. A caller
target replaces the default publication witness and inherits the probe's coverage
limits; acceptance does not establish that the target was reached. The authenticated ROM sequence loads ExpandMem from low 0x2b6 and its
service pointer at +0x2fc before `MOVE.L A4,D0` at 0x50007790 (DR r24=PC+2);
A4 is the executed guest
register, not a host-invented pointer. A nonzero value alone does not establish
that every service completes.

Backend-A UIDUMP snapshots under the same switch include `nvramService`:
a typed read of ExpandMem at `$02b6`, then its long at `+$02fc`. A readable null
service is zero; null ExpandMem, overflow or a refused read is `unavailable`.
This request-time sample avoids the early DR probe cap. It proves neither
callback success nor lifetime; default snapshots omit the field.

In diagnostic mode, at quiesce a read-only selected-bank CHRP walk reports any A0/`APL,MacOS75`
payload offset. This is labelled `OF-snapshot`; it does **not** certify the
Trampoline's scan, boot-info+0x3c, or the classic consumer's selected offset.
The CI trace and separately approved run must establish those decisions.
Callbacks latch first accesses without I/O; only diagnostic mode polls/prints first
receipts and coalesced cumulative progress at 4096-access thresholds. Native-wire
SIGTERM uses sigwait -> CPU unwind -> Quit counters; atexit also samples, while
SIGKILL/abort or a busy counter lock remains unavailable, never measured zero.
Diagnostic-mode stopped `DEVICE` counters report actual per-bank scalar reads and byte writes.
They count accesses, not a completed 8192-byte copy, successful guest flush,
persistence round trip, historical hardware map or Finder health. Quiet mode prints `[NVRAM-NATIVE-WIRE] config diagnostics=0` and the
`OWNER admitted` receipt, without OF-snapshot/HANDOFF/access/DEVICE reports.
Admission is not proof of a bank access, guest health or durable flush. Refusal,
admission failure and checkpoint-drain errors remain unconditional in both modes.
Missing HANDOFF/DEVICE reports in quiet mode are UNPRINTED, not zero.
`NS_NVRAM_NATIVE_WIRE_DIAG` accepts only unset/0/1; 1 without the wire refuses.

`test_nvram_native_wire` composes the actual launch owner, OF marshallers,
firmware persistence, chip/checkpoint worker and MMIO registry with synthetic
owned RAM and a real temporary bundle lease. Its only runtime substitutes are
callback binding and host-quit delivery. It checks default-off behavior, exact
ROM refusal before Store creation, authentic root carrier, OF write/read,
quiesce seal, both banks and widths, teardown/reopen, repeated handoff refusal
and incompatible Restart refusal. It executes no ROM or guest and proves no
live CPU-provider or GUI outcome. The separately reviewed S3-S5 packets below
provide finite live acceptance, independently of this fixture.

## Chosen-handle trace regression

The first v02.28 x planned hybrid/VM-declined x private installed9.2.2 S3 boot
on source7fab1bcd stopped before quiesce: host strlen faulted on a low address
while the guest was at the CI shim. The last completed call read /chosen nvram.
Exact retained ELF then calls instance-to-path at0x201230 using that handle.
The legacy nvram classifier correctly delegates this tree query; its ordinary
marshaller keeps argument0 scalar and translates argument1 as an output buffer.
The trace had incorrectly formatted argument0 as a path string. It now prints
the numeric ihandle. Dispatch, output cells and guest semantics are unchanged.

The composite fixture explicitly enables chosen ihandles, obtains nvram via
getprop, asserts handle4 belongs to the same backend node, then performs the
source-derived instance-to-path -> open -> size/read/write sequence with trace
on. The added case dies with SIGSEGV on the old trace and passes after the
trace-only correction. This is synthetic-RAM offline evidence. The later S3-28
packet below establishes a native service and healthy Finder on its named arm;
it does not establish the historical hardware CPU map.


## Registry capacity at native handoff

The next retained v02.28 x planned hybrid/VM-declined x private installed9.2.2
S3 run reached `quiesce` on source
`7ddc2bfed739f94bcb22397a619ae725ce5c1b61`, with emulator file SHA256
`8a2fcb8c2e957c14c3608844a1d71f9febec0d41093a43147fb974a560a68501`.
It reported selected `APL,MacOS75` payload `0c40`, then refused the grouped
checkpoint/backing bind. The stopped bus dump contained 16 regions and three
sparse regions. The original `MMIO_MAX_REGIONS=16` made the new checkpoint
registration impossible: `MMIOBusRegister` rejects a seventeenth region before
publication. Four sparse slots were available, so sparse capacity was sufficient.
The inert `configure_backing` attestation does not register an MMIO aperture.

The immutable packet is retained at
`/Users/Shared/macemu/dumps/nvram-s3-20261030/native-map-s3-three/`.
Its `slot-copy/boot.log` SHA256 is
`1f04699bf884805b36ef6c61e817a4b35e0d95e5d850d97eb465d15669fd09d8`;
`REPORT.md` SHA256 is
`3323f080693b3409de14871d376ee2dd6c02b6d8c501a6bcb1b1f0cff4c791bd`.
No retained guest or Store state is changed by this repair.

The bounded region table now has 32 slots. Exhaustion still refuses and prints
its capacity and device name. Native wiring distinguishes checkpoint start
from backing bind refusal. These lifecycle diagnostics do not alter guest
results or bypass geometry, ownership, overlap or protection checks.

The offline composite fixture adds a process-isolated case using the actual
platform `vm_acquire_fixed` at WAVE1 host `0x4000ff000000`, with the production
replacement-history notification and `configure_backing` order. Inert handlers
occupy the exact 16 retained ranges, including their three sparse registrations.
Actual OF persistence then seals the owner, starts the checkpoint, binds its
seventeenth region, reads both banks, drains and tears down. This exercises the
real allocator and lifecycle; main RAM, lease and device handlers are fixture
inputs, and no ROM or CPU executes. It does not establish a historical board
map, native guest access, persistence round trip through a guest or Finder
health. The earlier grouped live refusal alone cannot distinguish a concurrent
host thread/allocation failure; the offline counterfactual isolates the
reproducible registry-capacity defect.


In the discriminating offline control, restoring only the 16-slot limit makes
case 6 print `region capacity=16 device=nvram-bank-checkpoint` followed by
`REFUSED checkpoint backing bind`; the preceding checkpoint start succeeded.
Restoring 32 slots passes all seven native-wire cases. The MMIO unit also fills
all 32 slots, verifies the next registration refuses with a diagnostic, and
checks that the rejected address acquired no owner.


## Erased-genesis diagnostic

With the wire enabled, `NS_NVRAM_NATIVE_WIRE_GENESIS=erased` creates a new
device with both banks exactly FF, without a signature, generation or partitions.
Unset retains formatted genesis. Other values, or use without the wire, refuse.
The creation receipt binds the exact genesis bytes; neither mode can reopen the
other mode's store. This is diagnostic configuration, not a repair of loaded
invalid state or a shipping default.

The OF snapshot exposes bank A only when both banks are exactly erased, matching
the Core99 both-invalid choice without inventing bytes. Size/seek/read can proceed;
an OF write requiring an unformatted-bank transaction still refuses. Quiesce may
bind the erased native chip. Guest erase/program commands remain actual chip
operations; an invalid candidate remains volatile and does not poison a later
valid checkpoint. Valid selection still gates every durable save. A final invalid
candidate makes checkpoint drain return false; the stopped
`NVRAM-CHECKPOINT erased-diagnostic` receipt distinguishes settled work from
durable work and reports the volatile gap. Guest health is not durable acceptance.

No guest first factory writer or erased-device boot is established by the offline
tests. The Core99 plugin copies invalid bank A; it does not automatically format
partitions. QEMU's retained cache was mostly zero with35 nonzero bytes after guest
defaults, and its native reads were rejected: it is not proof of an all-FF
physical flash image. Any subsequent live comparison must name this difference.


## Retained S3-S5 acceptance (2026-10-31)

All live results here name universal Mac OS 9.2.2 v02.28 x product hybrid
(guest VM activation declined) x a private installed golden 9.2.2 clone.
The golden disk SHA256 is
`82ee8c0486a6575820bd9c3722cbfb230f8292e9323d7712b4d84054dd5dcd8b`.
These are retained measurements, not new boots of this documentation branch.
S3-28, S4b and S5 used source `89e241672eade18caf90ca94c55b706dd3d7896c`
and emulator file SHA256
`a9b5d5699c7199ad958ee40c701caf8fc2d547d1cf56d4a2298421014e7a942b`.

**S3-28: VERIFIED healthy ON, n=1.** The guest reached READY, DSErrCode stayed
zero, and HiliteRGB was guest-authored lavender `ccccccccffff`. The typed
ExpandMem+0x2fc service was `0x000f00a8`. The guest RTC service at `0x000f23c0`
led through globals `0x000f2318` to dispatch table `0x000f24c8`. GET/SET TVectors
led to `0x00079c64`/`0x00079cd4`; 384 plugin code bytes at `0x00079c00` matched
v02.28 parcel 25 (window SHA256
`5260c0a5d6bddd9dd1eae221ec80e05ffed92ca522793461e3c0d705e0177810`).
Cuda get_time fired once, set_time zero. The covered RTC initializer entry fired
once and the missing-node branch zero times; the mid-block probe zeros do not
establish universal absence. Authentic shutdown and the health judge passed.
No host seed, driver property or dispatch table was injected.
Packet: `/Users/Shared/macemu/dumps/nvram-s3-20261030/native-map-s3-28-on/REPORT.md`
SHA256 `84c363e909f7643803f423c5f350dc8f57e3ab3838d7cb99fc976e161570175e`;
independent `s3-28-acceptance/REPORT.md` SHA256
`27d6bfff089a91301b1ca0beebfce452342f60371d364921ba5b8caab4178a22`.

**S4b: VERIFIED finite Green round trip and OFF control.** Authentic Appearance
UI changed lavender to Azul (`9999ccccffff`), then Green (`ccccffff6666`).
Restart and fresh launch retained Green with wire ON. OFF accepted the same UI
changes but read black after both launches. ON exited cleanly; OFF's runner
passed its negative control, but its parent exited 1 on a monitor turnover
AssertionError. The three boot logs and UIDUMPs support the readback comparison,
not uninterrupted OFF monitor coverage. The ON Store selected bank B, host
generation 5 / guest generation 4, with Green at APL payload+0x82 (bank+0xcc2).
Packet: `nvram-s3-20261030/s4b-comparison/REPORT.md` SHA256
`45a7c3ed714900afae0dbb3e99876162e544f63a606a0e53ae0e133cae6f6128`
under `/Users/Shared/macemu/dumps/`.

**S4c: VERIFIED finite literal Black round trip, n=1 ON.** The same golden
started lavender; authentic Other/HSV UI confirmed Value=0 and accepted Black.
Restart and fresh launch read Black, DSErrCode zero and native service nonnull.
Each bound new boot log contained `[NVRAM-ACCESS] FIRST bank=0 op=read`.
Runner, parent, monitor and authentic shutdown all passed. The valid Store
selected B, host generation 5 / guest generation 4, APL payload+0x82..+0x87 all
zero. The disk preference field was also Black. Source was local frozen
`3e7ffeb2f8304dcfce051bac5034b009249c2e9a` (the installed-transport change),
emulator SHA256 `fc1ad00fbcc06d3204769fb149549761af80650c553a8dc5ed8a76f23c3f10b9`.
Packet: `/Users/Shared/macemu/dumps/nvram-black-s4c-20261031/black-on/REPORT.md`
SHA256 `f8547d14b2d271e648d9ed91e5b9355ca07ac6350b5c2990de4a1bf2f7fb5918`.
There is no OFF Black discriminator because OFF already defaults to Black.

**Disk preference attribution remains open.** Read-only HFS+ extraction found
`/System Folder/Preferences/Mac OS Preferences`, resource `coln` 20394,
`tboxAppearance`, 436-byte payload. HiliteRGB occupies payload+156..+161
(resource-fork+508). S4b ON, OFF and S5-A had identical Green payloads, SHA256
`ee5d258411b276eda8079128eed5ba9a3f61e14a5de32e9c26a3af0012dbd497`.
Their 8 KiB HOME XPRAM files were also identical, SHA256
`5dcb5937dea97dcd78523c6071707f50d6de89f42c86547a6c06a9e6a043f5f1`,
without literal Green. OFF still read Black despite that disk preference.
Thus the winning startup consumer, ordering or gate is unresolved; UI readback
alone cannot identify NVRAM as the unique persistence source. The native-bank
field is a separate storage witness. S4c's Black disk payload SHA256 is
`ff1d292c4dcf811d73324fd7e10423f9582d0886357d3d0f743fc568ee4e6bb2`.
Attribution: `/Users/Shared/macemu/dumps/nvram-s5-20261031/attribution/ATTRIBUTION.md`
SHA256 `414262354a86c9c4fe311c60da2506ed763662876dac51cbff2d475ff56ceba4`.
These resource offsets are file coordinates, not CPU addresses.

**S5: VERIFIED finite recovery/refusal cases.** Exact-PID SIGKILL before flush
left the Store unchanged (host generation 3, A3/B2, no literal Green); the next
boot was healthy Green. This establishes the tested old-or-new health scope,
not a Green checkpoint. Corrupting only B's guest checksum while repairing the
outer checksum preserved valid A and booted healthy lavender. Both guest banks
invalid with a valid envelope, a missing current artifact with previous present,
both missing with an existing receipt, and an unrepaired outer payload change
all refused before OF/READY, without formatting or falling back to previous.
A clean authentic OFF shutdown followed by a new ON owner on the same disk/HOME
booted healthy lavender and preserved legacy XPRAM bytes; this proves no import,
not semantic migration. All healthy cases exited cleanly; owned processes ended.
Packet: `/Users/Shared/macemu/dumps/nvram-s5-20261031/REPORT.md` SHA256
`9544899e41e6562c8d9c0e03b287ebb7a90e32a054581412df6d255b3ac05356`.

**No user reset remedy is implemented.** ColdRecoveryOwner inspection and
retention of recognized artifacts do not implement reset or restore-previous.
A diagnostic known-good copy is not a product remedy. A future reset must not
delete disk preferences, and resetting NVRAM alone cannot promise lavender if
the OS reapplies a disk preference. Formatted virtual genesis is qualified on
this arm; a healthy literal all-FF first factory writer is not established.
Physical Core99 board mapping, Apple tree fidelity, general BAT/page behavior,
guest-authored VM-on and other ROM/media remain outside this acceptance.

## Source pins for the resolved S3 blocker

The following coordinates describe retained v02.28 runs and static decodes.
Heap addresses are movable observations, not ABI constants. No proprietary
bytes are committed. Primary offline pins are retained at
`/Users/Shared/macemu/dumps/nvram-codex-learnings-20261031/source-pins.json`
(SHA256 `4967dfe2c9ebdf33198836d4c81f46d2ff1d9ec6cc29f3075ab1c597c29131ed`).
The reference decompressed ROM SHA256 is
`76d2b20e6c3e077c2c24d7d82c0b477bf855592450dde73e1527b7c132ec4933`.
The healthy S3-fourteen OFF RAM SHA256 is
`35f042de932b43bd74e7823354a10be6d51ef549b85b36d1a42408a7bb5d6040`.

- System `gpch` 779 resource+0x2d8 is the fallback handler: load ExpandMem from
  `$2b6`, test its long at +0x13c, branch on nonzero, otherwise jump to the saved
  target. S3-23 loaded it at `0x00a58cde`; its JMP reached `0x00a6a9e8`, then a
  failed saved PC inside unrelated reused code. Equivalent handlers occur at
  other addresses in S3-22 and healthy OFF. The handler's original trap identity
  is UNMEASURED; the current AA56 binding does not establish it. Source identity:
  `nvram-s3-20261030/s3-23-offline/REPORT.md` and `controls-pef.json`.
- Healthy OFF ControlsLib container `0x00a33a10` has code `0x00a35650` and
  data/TOC `0x00ab4750`. Its init TVector at data+0x59c targets code+0x62e4
  (`0x00a3b934`). At code+0x62f8 it calls +0x6438, installing trap `0xaafb`
  with RD data+0x718 and old target saved at data+0x2f8. The trap name is
  UNVERIFIED. Only afterwards does code+0x6334 call
  `GetSharedLibrary("ControlDefinitions")`. The nonzero OSErr branch at
  +0x6350 goes to +0x63d0 and returns without removing that patch. This is a
  static initializer path, not a live observation of each call. PEF SHA256:
  `29be418afa054db0e186cad13e216bffbef0de10e20579d043ded39cfa6b878c`.
  Import labels and the dependency chain were relayed in
  `nvram-s3-20261030/coordinator-offline-notes/NOTES.md`; the complete causal
  ControlsLib -> ControlDefinitions -> UTCUtils -> RTC chain remains partly
  inferred. ControlDefinitions imports UTCUtils strongly; UTCUtils' RTC import
  is weak (0x40), and the healthy OFF slots are null.
- CFM cleanup entry `0x500e22f4` has four direct linked branch sites in the
  retained ROM: `0x500dd938`, `0x500dd964`, `0x500dda74`, `0x500e26b0`.
  Return `0x500e26b4` is common cleanup, reached by several error stages,
  including init traversal. It does not identify section preparation failure.
  The immutable `s3-25-callers/REPORT.md` stage attribution is superseded by
  `s3-rtc-followup/CFM-CORRECTION.md` SHA256
  `a66af75622b438ec0aa90d358130aee95e9bb115f8cb879636ed403b6e1be2ad`.
- Memory Manager `__DisposePtr` at `0x00387074` passes r4 to internal
  `0x0038a4b0`. It derives raw block=pointer-0x10, calls free at `0x0038a600`
  (return `0x0038a604`) and clears the header byte at `0x0038a60c`.
  Allocator return `0x0038a3c0` follows its call to `0x00390334`; r3 is the raw
  block, before the user pointer+0x10 adjustment. S3-25 live pointer gates
  matched once each for user `0x00a2e950` / block `0x00a2e940` (covered totals
  4735 / 6104). Source: `s3-25-source/entry-derivation.json` SHA256
  `64e51f15cffac755d132cede684540f6bb5f727d093532d20eee2395080647d3`;
  Memory Manager PEF SHA256
  `817d459a4deee2ee9131ce5f57f1c6b75c09b7643339ad0609390a5bf8223349`.
  `0x500e6d58` is the CFM pattern-data interpreter's `bctr` boundary. A watch
  there observes a change at a detection boundary, not necessarily its writer.
  The same caution applies to the ATA glue boundary at `0x000c54c4`.
- RTCServicesLib code `0x0006f8b0` comes from container `0x0006f830`;
  initializer `0x0006fd30` is code+0x480. Its PEF SHA256 is
  `092777da7965f26dffaad7e10037b523989ce7d22b1c5e8c231cfe5ffbfa41be`.
  Parcel 25 matches `device_type=rtc` AND parent `name=via-cuda`;
  parcel 27 (`prcl+0x24e77c`, flags 0xa) instead requires parent `via-pmu`.
  Their PEF SHA256 values are
  `a009be5d27d6f0f5dd5a51373bf037ac22f12a2816daa718f1beda4dce2e5c0b`
  and `9204d53bbc32b8a4983929f3ce7d1a1b43b4f7b66df93b57e6506c9522104173`.
  Cuda RTC calls use Egret packets (GET 1/3, SET 1/9); PMU uses PMUIO
  (GET 0x38, SET 0x30). This does not define a direct RTC MMIO map.
- In the four retained OFF/seven/22/23 RAM snapshots, ExpandMem is `0x000628a0`,
  so its +0x13c slot is `0x000629dc`. Values differ by run: `0x00976ac0`,
  `0x00304180`, `0x00304180`, `0x00996f90`. The slot is not the native NVRAM
  service (+0x2fc). Independent low-memory/zone reads in `layout-pins.json`
  beside the source pins confirm disjoint physical SysZone/ApplZone bounds in
  all four snapshots. They do not establish all virtual mappings or lifetimes.


## Quiet-mode acceptance (2026-10-31)

`NS_NVRAM_NATIVE_WIRE=1` now selects the functional route alone. The diagnostic
policy is separate; it does not gate ownership, OF marshalling, cutover, native
bank effects or durable drain. The composite fixture runs actual owner/OF/MMIO/
drain/reopen sequences both quiet and diagnostic, checks FIRST/4096 PROGRESS/
DEVICE output only in diagnostic mode, preserves explicit caller controls in
quiet mode, and checks diagnostic conflicts and quiet refusals. Its RAM and
callback adapters are synthetic; it executes no ROM or guest.

**VERIFIED, finite live outcome:** universal Mac OS 9.2.2 v02.28 x product hybrid
(guest VM activation declined) x separate private installed-golden clones.
An unchanged installed-target health check passed, starting with guest-authored
lavender and native service `000f00a8`. A separate authentic guest UI sequence
selected Azul then Green `ccccffff6666`; Restart and a fresh process both read
Green with clean DSErrCode and native service. The selected valid native bank
also contains Green at APL payload+0x82 (host generation 5, selected B / guest
generation 4). The bank field is a separate witness; disk-preference coexistence
and the winning startup consumer/order remain unresolved.

All four bound boot logs positively report `config diagnostics=0` and
`OWNER admitted`, with the wire's default DR probe, OFCI trace and routine
access/DEVICE reports UNPRINTED. These are not zero-access counts. Both parents
returned 0 with no monitor faults, authenticated RESET/shutdowns, and no remaining
owned emulator/wrapper processes or open clone handles. The two finite runs
support health/persistence without the wire's forced observers, not general
Heisenbug immunity or timing/ordering equivalence. No app-supervisor, installer
or packaged opt-in journey was added by these runs.

Measured source: `fc3794b8c61b7d64e300c56dfeb7cdae9ed6ce4f`, emulator SHA256
`7db86099e6750a297320dc03c3c850e148db32dbe79ebe0ad1b6670b2cd8846a`.
Later address-recipe/generated-label and documentation edits do not change the
functional wire implementation. Retained packet:
`/Users/Shared/macemu/dumps/nvram-wire-quiet-20261031/`, including `PREREG.md`,
`health-quiet/`, `green-quiet/`, source-pinned parents and `independent-audit.json`
(SHA256 `ff85a8c1c0f624abd20a87a396b71beec70db4dcdf6caeabccf90f0ae1945b57`).
One host-only preflight refused the adapter's unexpected `NS_BOOT_ADMITTED`
marker before any guest launch; that packet is preserved as `health-on/`.
The adapter then allowed only that legitimate boot-lock marker, retaining its
refusal of ambient instruments, and used a fresh namespace. No guest retry or
host-authored bank/PRAM state was used.
