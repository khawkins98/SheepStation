# Nested guest calls from EmulOps ([#3752](https://github.com/khawkins98/NewSheep/issues/3752))

A guest call made inside an EmulOp can freeze Mac OS if it waits for an interrupt
that the emulator holds until the call returns. This note preserves the source
classification and workload coverage for [#3752](https://github.com/khawkins98/NewSheep/issues/3752).
The issue remains open for the outstanding measurements.

## Source snapshot and interrupt rule

[Phase 1](https://github.com/khawkins98/NewSheep/issues/3752#issuecomment-7410090603)
audited `4657064edc8ee383dbbdefd617efa17da7d588e8` (after [#3748](https://github.com/khawkins98/NewSheep/issues/3748)).
`git grep -nE 'Execute68k(Trap)?\(' 4657064ed -- SheepShaver/src shared SheepStation`
reproduces 217 matching lines in 35 files. The audit classified 175 executable
call sites, two wrapper forwards, four unsupported PPC-host stubs, five test
mocks, and 31 non-call lines. Classic boot driver installs and host branches
compiled out on arm64 are outside the NewWorld post-boot scope. Restart-rearmed
installs are in scope.

`Execute68k`, `ExecuteNative` (through a Mixed Mode descriptor), and `CallMacOS*`
all re-enter guest execution. NewWorld's exception decision normally holds
decrementer (DEC) and external (EXT) interrupt delivery at depth 2 and deeper.
The narrow depth-2 exception admits pending IRQs for validated live ATI Display
Manager Set and qualified deferred End calls. A direct `CallMacOS*` under
`MODE_EMUL_OP` preserves that mode and can reach a separate level-1 IRQ injection
when `NS_NW_IRQ_CONSUME` is off and the guest interrupt level permits it.
See [CPU glue](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp),
[exception policy](../../SheepShaver/src/machine/exc_core.cpp) and
[thunks](../../SheepShaver/src/thunks.cpp).

At `e2ff26f0ca4aec63303dd4dd476f927c02b663ec`, the direct-call grep matches
the audit snapshot after dropping line numbers. The clipboard, ExtFS, Display
Manager, and audio call sites and NewWorld depth rule were unchanged in the
source comparison. Runtime media gained host file-handle release/reopen and a
busy outcome on failed reopen. Networking gained a New Classic level-1
Ethernet path and SheepSSL transport lifecycle changes. The original probes
certify their measured snapshot. See [storage #3770](https://github.com/khawkins98/NewSheep/pull/3770),
[New Classic Ethernet #3767](https://github.com/khawkins98/NewSheep/pull/3767)
and [SheepSSL #3725](https://github.com/khawkins98/NewSheep/pull/3725).

## Runtime mount continuation prototype (2026-12-07)

The exact v02.28 runtime mount path now stages `PBMountVol` into a separate
[guest stub](../../SheepShaver/src/include/volume_mount_stub_bytes.hpp) after a
depth-1 idle EmulOp returns. Guest allocation and disposal also run there; host
callbacks only fill the drive field, record the trap result, and restore the
saved continuation. Request and boot-generation ownership protect the mailbox
across host timeout and Restart. Other volume verbs and driver installation
retain their nested calls and the classifications below.

Offline byte-model, lifecycle and ROM-plan checks cover this prototype. Live
VM-on/off mount, file access and Restart/shutdown acceptance remains
**UNMEASURED**. The measured async `_Read` wait does not identify its completion
producer or establish an IRQ root cause.

## Source classifications

“Resident” describes calls expected to return without allocation or a wait in the
stated context. “At risk” flags allocation, paging, I/O, or callbacks that could
depend on an interrupt. “Needs measurement” marks conditional or workload-dependent
exposure. These classifications describe source behavior at the audit snapshot.

| Surface | Nested calls and classification |
|---|---|
| [Clipboard](../../SheepShaver/src/MacOSX/clip_macosx64.mm) | **At risk, depth 2.** Guest-to-host `OP_PUT_SCRAP` calls `GetMacScriptManagerVariable` for script and region. Each lookup allocates via `NewPtrSysClear`, calls `ScriptUtil`, then frees with `DisposePtr` (six nested calls per plain export when both allocations succeed). Styled font IDs 0 and 1 can add lookups. Host-to-guest `OP_GET_SCRAP` uses guest-side replay at trap depth after [#3748](https://github.com/khawkins98/NewSheep/issues/3748). |
| [ExtFS](../../SheepShaver/src/extfs.cpp) | **At risk.** `ExtfsVmHoldGuard` calls `HoldMemory`/`UnholdMemory` at depth 2 on unmapped VM buffers at IPL 0. Mount through `InstallExtFS` → `PBVolumeMount` re-enters ExtFS, where VCB allocation and the mount event reach depth 3. **Needs measurement:** the post-install inventory covers 22 FSM calls and one event post, including FCB/WDCB allocation/free under table or paging pressure. System Heap and FSM setup recur on Restart. The installation Gestalt queries are resident reads. |
| [Display Manager](../../SheepShaver/src/video.cpp) | **At risk, depth 2.** Begin, Default Display Set, immediate End and System Heap allocation/free stay under IRQ deferral. Qualified ATI Set and deferred End have the narrow exception above. **Needs measurement:** `NativeDisplayStatus` driver callbacks and opt-in ATI resolution chaining. The cached presence Gestalt is a resident read. Opt-in `NS_DM_FORCE_CFM` can load code or enter Mixed Mode under deferral. |
| [Sound](../../SheepShaver/src/audio.cpp) and [SDL3](../../SheepShaver/src/SDL/audio_sdl3.cpp) | **At risk, depth 2.** HLE Component Open/Close and GetInfo allocate/free, mixer calls delegate into sound components, and a live mixer can run source-refill callbacks from the IRQ. `NS_M18_AUDIO_CALLBACK_PROBE` can also re-enter guest PPC. **Needs measurement:** Sound Input status handle allocation and sustained playback/refill on each relevant arm. The product AWACS path has its own coverage below. |
| [Runtime media and Unit-62](../../SheepShaver/src/rom_patches.cpp) | **At risk.** Unit-62 can run again on Restart. `Open(".Disk")` can nest `DiskOpen` → `AddDrive` at depth 3. The idle volume service calls `PBHGetVInfo`, `PBUnmountVol` and `PBMountVol` and can enter synchronous File Manager and block I/O. **Needs measurement:** drive registration, icon allocation and legacy CD/floppy Open. Disk/CD/floppy insertion `PostEvent` calls use the resident event queue. See [disk](../../SheepShaver/src/disk.cpp), [CD-ROM](../../SheepShaver/src/cdrom.cpp) and [floppy](../../SheepShaver/src/sony.cpp). |
| Interrupt-time callbacks | **At risk, depth 3.** `OP_IRQ`/`OP_IRQ_NW` → `ExecuteNative(NATIVE_ETHER_IRQ)` → `CallMacOS*` runs Open Transport and packet dispatch. **Needs measurement:** expired Time Manager callbacks and HLE ADB callbacks. Hardware ADB normally routes through CUDA/VIA on NewWorld. Native VideoVBL blits on the host while the nesting holds interrupts. See [Ethernet](../../SheepShaver/src/ether.cpp), [timer](../../SheepShaver/src/timer.cpp) and [ADB](../../SheepShaver/src/adb.cpp). |
| [Idle and IRQ services](../../SheepShaver/src/emul_op.cpp) | **Resident, depth 2:** AltiVec Gestalt queries, opt-in file-mapping Gestalt reads and the CopyBits trap-table lookup. **Needs measurement:** OldWorld `'ppcf'` injection and opt-in Name Registry creation allocate guest heap. **At risk:** opt-in IRQ memory pruning purges and compacts heap zones, and opt-in media probes can drive File Manager I/O at depth 2 or 3. |
| Diagnostic UI and library calls | **Needs measurement, depth 2:** opt-in dialog and process census allocate guest buffers and call Dialog/Process Manager. **At risk:** `FindLibSymbol` from `MODE_EMUL_OP` can allocate, page or load libraries through CFM. This includes legacy boot and opt-in display routes. See [dialog text](../../SheepShaver/src/ui_dialog_text_guest.h), [census](../../SheepShaver/src/process_census_guest.h), [full census](../../SheepShaver/src/process_census_guest_full.h) and [CFM helpers](../../SheepShaver/src/macos_util.cpp). |

## Confirmed earlier failures

- Clipboard **import** on universal Mac OS 9.2.2, `v02.28`, cloned `disk-apps-922`:
  the styled Font Manager lookup hung with VM on. The large nested `PutScrap`
  hung with VM on and with VM off. The changes removed the guest font lookup
  and moved replay out of the EmulOp. The exact upstream wait was unmeasured.
  [#3741](https://github.com/khawkins98/NewSheep/issues/3741),
  [#3746](https://github.com/khawkins98/NewSheep/pull/3746),
  [#3748](https://github.com/khawkins98/NewSheep/pull/3748).
- During the Pinball failure investigation, a host stack sample placed the
  wedged guest under ExtFS `fsDetermineVol`. The nesting detector was proposed
  in that investigation. Guest corruption was already present in the failure
  chain. [#1858 sample](https://github.com/khawkins98/NewSheep/issues/1858#issuecomment-5842637602).
- The older NewWorld audio failure reached `adatOpenMixer` before Finder on
  `v02.27`, forced VM-off, on the 9.2.2 import-source disk. The NewWorld
  workaround bypasses that mixer open by default.
  [#2328](https://github.com/khawkins98/NewSheep/issues/2328).
- The classic driver install and CFM lookup hung during early NewWorld boot.
  NewWorld skips those legacy boot paths in the audited source. A separate
  idle `.Disk` Open on `v02.27` with VM on and the Photoshop benchmark disk
  crashed or hung in both runs that reached it. See [#42](https://github.com/khawkins98/NewSheep/issues/42)
  and the [driver install and Unit-62 history](../../SheepShaver/src/rom_patches.cpp).

## Phase 2 measurements

[Phase 2](https://github.com/khawkins98/NewSheep/issues/3752#issuecomment-7410979626)
used the Phase 1 commit (binary SHA-256
`c83e6ff5f754f132e647afdd3050a7e6277ae0fedf40fba974a7e8d1d41593f7`),
universal Mac OS 9.2.2 `v02.28`, private clones of the installed
`disk-apps-922` medium, native NVRAM and `NS_NESTED_STUCK_MS=2000`.
The completed VM-on runs used Coherent Memory with guest VM started. VM-off
pinned `NS_M18_GUEST_VM_OFF=1`. The profile was `newworld-e2e-v0228`, with
`newworld-native-product-v0228` for live ATI. Both profiles supplied
`NS_NW_IRQ_CONSUME=1` in the archived launches.

Each cell gives run-wide nested entries / deferred-depth polls / maximum ms
at a pending poll. These are detector liveness and timing readings for the whole
run. Every listed run returned `fired=0`, had no `[CUDA-STALL]` and had clean
`DSErrCode` across 65–71 samples. The
[detector](../../SheepShaver/src/include/ns_nested_stuck.h) needs a deferred-depth
poll with a pending interrupt to report a stall.

| Exercised workload | VM on | VM off |
|---|---:|---:|
| 12 SimpleText exports per arm, private pasteboard. Short 16 B and 29,000 B Roman plain text, 200- and 700-run styled exports (largest 22,815 B text / 31,475 B RTF) | 633 / 73 / 4 | 765 / 134 / 1 |
| ExtFS Finder Duplicate of an 8 MiB file and an 11-file nested tree | 1463 / 78 / 3 | 2471 / 461 / 1 |
| Same-PID Restart, second ExtFS mount and 8 MiB Duplicate (`reset_count=1`, `extfs_mount_count=2`) | 690 / 68 / 14 | Unmeasured |
| Default Display `VModes`, six observed switches per arm through the resize and display-size RPCs | 446 / 4385 / 327 | 464 / 3688 / 131 |
| Live ATI Rage 128, six requests per arm. VM-on showed six switches. VM-off showed five, with the final 640×480 request queued and its geometry change unobserved before shutdown | 992 / 143191 / 158 | 783 / 98973 / 123 |
| Default native AWACS, three Sound control panel clicks and shutdown alert (four non-silent bursts per arm) | 409 / 7 / 0 | 385 / 4 / 0 |
| `NS_HLE_AUDIO_MIXER=1` alone, same sounds still produced by native AWACS (`hle_nonsilent=0`) | 373 / 31 / 2 | Unmeasured |

The ExtFS receipts record the staged 8 MiB input's SHA-256 and the appearance of
the Finder duplicate. A post-copy digest comparison is unrecorded.

**Opt-in audio boot freeze.** Two runs on the same `v02.28` ROM and installed
medium armed `NS_M18_AUDIO_FULL_HLE_BRIDGE=1` and `NS_M18_AUDIO_CALLBACK_PROBE=1`.
The archived launch environment shows `NS_HLE_AUDIO_MIXER=1` in one run and
omits it in the other. The top-level `hle_mixer` receipt field reads `false`
in both. Both reached guest VM startup (`[XLATE] VM-SHADOW DECLINED`), then
froze before Finder with `[NESTED-STUCK]` at depth 2 (2003 and 2001 ms,
respectively), pending DEC and EXT, the same nested caller, and `DSErrCode=000a`
(`dsLineFErr`). The early freezes preceded the in-band OS-version receipt.

Source inspection identifies a candidate route from `NATIVE_AUDIO_DISPATCH`
through Component Open to `ResrvMem` outside `MODE_EMUL_OP` when component
global data is unallocated. The retained stall logs contain no selector or
trap trace.
See [native dispatch](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp) and
[Component Open](../../SheepShaver/src/audio.cpp).

## Remaining [#3752](https://github.com/khawkins98/NewSheep/issues/3752) measurements

- Clipboard export at the proposed 256 KiB size, under heap fragmentation or
  memory pressure, and with non-Roman scripts.
- ExtFS on unmapped guest buffers under paging pressure. The VM-on copy and
  Restart runs both reported `holds=0`. Deep directory trees, open/close churn
  and the VM-off Restart arm also remain unmeasured. Earlier bounded functional
  coverage exercised unfaulted multi-page buffers under VM on in [#3385](https://github.com/khawkins98/NewSheep/pull/3385).
- Rapid resize bursts, deferred-End ownership edge cases, long audio playback,
  Sound Input and mixer/refill callbacks. The opt-in full audio bridge with VM
  off is unmeasured.
- Runtime media attach, detach, and host write windows with paired nesting
  measurements, Unit-62-specific Restart coverage, heavy Ethernet receive,
  optical I/O/audio and third-party Time Manager workloads. The separate
  [media qualification](https://github.com/khawkins98/NewSheep/pull/3770)
  exercised VM-on coexistence and live media changes under its own witnesses.

Phase 1 proposed a debug or env-gated guard for depth 3 and known blocking trap
families under interrupt deferral. It remains a proposal in [#3752](https://github.com/khawkins98/NewSheep/issues/3752).
