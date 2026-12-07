# Host-Guest Interaction Channels Reference

> **Status:** 📖 Reference · **Created:** 2026-06-05 · **Updated:** 2026-08-14
> **Why this doc exists:** Catalogues all host↔guest interaction channels in SheepShaver — what exists, what's achievable, and what's impossible without a guest agent. Reference for SiliconSheep integration work.

---

## 1. Existing Host-to-Guest Channels

| Channel | Mechanism | Code |
|---------|-----------|------|
| **ADB key/mouse injection** | `ADBKeyDown()`/`ADBKeyUp()`/`ADBMouseMoved()`/`ADBMouseDown()` buffer events into `key_buffer`; drained by `ADBInterrupt()` on the 60 Hz VBL tick | `adb.cpp`, `adb.h` |
| **Clipboard push** | `GetScrap()` trap stub — when `noclipboard=false`, host pasteboard change is detected lazily; the `OP_GET_SCRAP` EmulOp only converts it into a host-side staged list, and the GetScrap ROM stub (0x2fd000, `scrap_import_stub_bytes.hpp`) calls `ScriptUtil`, `ZeroScrap`, `NewPtrSysClear`, `PutScrap` and `DisposePtr` itself at the trap's depth before jumping to the ROM `GetScrap`; `noclipboard=true` prevents host pasteboard acquisition. One-line ASCII `TEXT` is VERIFIED on NewWorld 9.2.1. On 9.2.2 (`v02.28`, Coherent Memory, guest VM on, `disk-apps-922` clone) a styled (RTF) host copy froze the guest inside `GetScrap` until [#3741](https://github.com/khawkins98/NewSheep/issues/3741): the `styl` import called the Font Manager (`GetFNum`) from a nested `Execute68k`, where interrupts stay deferred. Fonts are now resolved host-side (`clip_font_map.h`); short, styled and small-image imports VERIFIED on that arm, and `make e2e-clipboard-922` (opt-in) covers a styled paste. A long plain-text copy then hung the same way in the bridge's own nested `PutScrap` (57,674 bytes of `utxt` since [#3743](https://github.com/khawkins98/NewSheep/issues/3743)), on a second large import after an earlier large scrap; a single long import into a fresh guest returned. Since the staged replay ([#3741](https://github.com/khawkins98/NewSheep/issues/3741) trigger 2) no guest call runs inside the EmulOp on the import path, and long, short, styled and 64x48-image imports VERIFIED on that arm (see the [#3741](https://github.com/khawkins98/NewSheep/issues/3741) trigger-2 PR); `make e2e-clipboard-922` covers them all on a private named pasteboard. Test boots default sharing off ([#3741](https://github.com/khawkins98/NewSheep/issues/3741), 2026-12-04: e2e launches pass `ss-slot-boot.sh --test-boot`, which fills an absent key with `noclipboard true`, and the e2e direct-launch templates pin it, because the host pasteboard is shared with the person at the Mac and other lanes, [#561](https://github.com/khawkins98/NewSheep/issues/561)); the clipboard lane is the explicit opt-in, and hands-on `sheep boot` and the SheepStation app keep sharing on by default | `clip_macosx64.mm`, `clip_font_map.h`, `OP_GET_SCRAP`; [proof and policy follow-up (PR #442)](https://github.com/khawkins98/NewSheep/pull/442); [#3741](https://github.com/khawkins98/NewSheep/issues/3741) |
| **Clean shutdown** | SIGUSR1 sets `host_shutdown_requested`; idle-hook state machine injects ADB Power key (0x7F) with dwell, waits for dialog, confirms with Return (0x24) | `main_unix.cpp` (`host_shutdown_requested`/`sigusr1_handler`), `emul_op.cpp` (`e2e_reset_shutdown_state` — cite by symbol, not line; it has moved) |
| **ROM trap patching** | Any 68k A-trap or PPC ROM routine can be overwritten at load time with an EMUL_OP opcode that vectors to host C++ | `rom_patches.cpp`, `rsrc_patches.cpp` |
| **Guest RAM writes** | `WriteMacInt{8,16,32}()` — write any guest address at any time from host context | `cpu_emulation.h` |
| **Execute68kTrap** | Call any A-trap from within an EMUL_OP handler, with full register context | `cpu_emulation.h` (`Execute68kTrap` declaration) |
| **Timer manipulation** | Host replaces InsTime/RmvTime/PrimeTime — controls guest timer queue | `emul_op.cpp`, `timer.cpp` |
| **Drag-and-drop file in** | Not the classic guest-side `CDROMDrop()`/`odoc`-AppleEvent path — that SDL drop handler is a dead no-op on NewWorld (the Sony HLE bank it depends on is retired; see the software-staging spec §3.1) and this does not touch it. Instead, a Tauri-level webview drop (`onDragDropEvent`) on the SiliconSheep window stages the file or folder host-side into a fork-intact HFS data volume (`sheep stage`, `software_stage.py`), wraps it in a driver-free Apple Partition Map, and hot-inserts it through the existing ATAPI media-change path (`AtapiSetMedia()` → `UNIT ATTENTION` → `METHOD_OPTICAL_INSERT`) — the same mechanism the file picker uses, via one shared `stageAndInsert()` call. | `SheepShaver/tools/sheeplib/software_stage.py`, `SheepStation/src/main.ts` (`onDragDropEvent`), `dev_atapi.cpp`; design: `docs/superpowers/specs/2026-08-14-software-staging-design.md` |

## 2. Existing Guest-to-Host Channels

| Channel | Mechanism | Code |
|---------|-----------|------|
| **Clipboard pull** | `PutScrap()` EmulOp — when `noclipboard=false`, guest scrap data is copied to the host pasteboard; when true, the host export is a no-op and the guest's internal scrap remains available. Exact one-line ASCII `TEXT` round-trip is VERIFIED on NewWorld 9.2.1. Since [#3741](https://github.com/khawkins98/NewSheep/issues/3741) the `styl` export names only the fixed classic font families (other guest fonts become the host's user font); a styled SimpleText copy returned its token to the host on 9.2.2 guest VM on, measured once on the base before [#3743](https://github.com/khawkins98/NewSheep/issues/3743) merged. With the staged import, a plain SimpleText Copy reaches the host on that arm and is not re-imported (the import's own `PutScrap` is swallowed only when it matches the staged type and length; `clip_import_queue.h`). The export itself still runs inside `OP_PUT_SCRAP` and calls the Script Manager nested (`MacDefaultTextEncoding`), which [#3741](https://github.com/khawkins98/NewSheep/issues/3741) does not change | `clip_macosx64.mm`, `OP_PUT_SCRAP`; [proof and policy follow-up (PR #442)](https://github.com/khawkins98/NewSheep/pull/442) |
| **ExtFS file system** | Guest HFS calls on the `Unix` volume dispatch directly to host `open()`/`read()`/`write()` on one explicitly selected directory (`extfs` pref). NewWorld 9.2.2 ordinary-data-file read, Finder duplicate/rename, authentic Restart, reopen, Power Down, and exact host bytes are VERIFIED by [#523](https://github.com/khawkins98/NewSheep/issues/523). This is explicit host integration, not emulated storage hardware. Resource forks/Finder metadata remain unclaimed. | `extfs.cpp`, `OP_EXTFS_COMM`/`OP_EXTFS_HFS`; `make e2e-siliconsheep-shared-folder` |
| **Idle notification** | `OP_IDLE_TIME` fires from patched `SynchIdleTime` — host knows when guest event loop is idle | `emul_op.cpp` (`case OP_IDLE_TIME`) |
| **DebugStr** | Guest `DebugStr()` calls are intercepted and forwarded to host `WarningAlert()` | `OP_DEBUG_STR` |
| **NQD draw hooks** | QuickDraw bitblt/fillrect/invrect/sync routed to host-native acceleration (`gfxaccel.cpp`) | `NATIVE_NQD_*` |

## 3. Guest OS Structures Readable from Host

All via `ReadMacInt*()` / `Mac2HostAddr()` at any time (no guest cooperation needed):

| Structure | Address/Walk | What You Get |
|-----------|-------------|--------------|
| **CurApName** | `0x0910` (Str31) | Frontmost application name |
| **WindowList** | `0x09D6` (ptr to WindowRecord chain) | Walk `+0x18` (nextWindow) for Z-order; `+0x08` (titleHandle) for titles; `+0x04` (port.portRect) for bounds; `+0x6C` (windowKind: 2=dialog, 8+=DA) |
| **Ticks** | `0x016A` (uint32) | Guest ticks since boot (60 Hz) |
| **EventQueue head** | `0x014C` (EvQHdr.qHead) | Non-zero = events pending |
| **MenuList** | `0x0A1C` (handle to menu list) | Dereference handle for menu bar contents; each MenuInfo has title (Str255) and items |
| **CurApRefNum** | `0x0900` (int16) | Current app's resource file refnum |
| **TopMapHndl** | `0x0A50` (handle) | Top of resource map chain |
| **SysZone/ApplZone** | `0x02A6`/`0x02AA` | System and application heap zones |
| **BootDrive** | `0x0210` (int16) | Drive number of startup volume |
| **DefVRefNum** | `0x0384` (int16) | Default volume reference |
| **Time** | `0x020C` (uint32) | Seconds since 1904-01-01 (Mac epoch) |
| **MBarHeight** | `0x0BAA` (int16) | Menu bar height (useful for UI state) |
| **DeskHook** | `0x0A6C` (ptr) | Desktop drawing proc (non-zero = customized) |
| **GrayRgn** | `0x09EE` (handle) | Region handle for desktop area |
| **ScrnBase** | `0x0824` (ptr) | Base address of screen buffer |
| **ScreenRow** | `0x0106` (int16) | Screen row bytes |

**Process Manager** (Mac OS 8+): The Process Manager's internal process list is not exposed via a single low-memory global. However, you can call `GetNextProcess`/`GetProcessInformation` via `Execute68kTrap()` from an EMUL_OP context.

## 4. Achievable New Channels (via trap patching / EmulOp)

**New EmulOp selectors** are trivially added (enum in `emul_op.h`, handler in `emul_op.cpp`, patch site in `rom_patches.cpp`). Each is a host-guest call gate.

| Opportunity | How | Complexity |
|-------------|-----|------------|
| **Multi-directory ExtFS** | Add multiple `extfs` pref entries; register each as a separate VCB in `ExtFSComm` | Medium — ExtFS already handles one; the VCB/WDCBRec setup needs duplication |
| **Guest window list API** | Poll `WindowList` (0x9D6) from a host thread on a timer; walk the chain, extract titles + bounds + windowKind. No trap patch needed. | Low — pure read, already proven in `e2e_emit_boot_ready_once()` |
| **Frontmost app change notification** | Poll `CurApName` (0x910) periodically, or patch `_Launch`/`_ExitToShell` A-traps to emit an EmulOp | Low |
| **Sound output passthrough** | Audio dispatch (`OP_AUDIO_DISPATCH`) already routes to host; could expose guest audio state (volume, channels) to Tauri | Low — read guest `SndChannelPtr` structures |
| **Guest screenshot (non-VNC)** | Read `ScrnBase` (0x824) + `ScreenRow` (0x106) + depth from `GDevice` list (0xCC8) — raw framebuffer blit, no VNC server needed | Low |
| **Unicode clipboard** | Handle `utxt`/`UT16` types in `clip_macosx64.mm` (currently skipped) — Mac OS 8.5+ supports these natively | Low-medium |
| **Guest-initiated host command** | New EmulOp selector triggered from a patched trap (e.g., a custom Gestalt selector); guest code writes command to a mailbox address, EmulOp handler reads it | Low — proven pattern |
| **Network status** | Open Transport's `OTInetGetInterfaceInfo` can be called via `Execute68kTrap`; or read the interface config tables directly from guest RAM | Medium |

## 5. Hard Limits (Genuinely Impossible Without Guest Code)

| Limitation | Why |
|------------|-----|
| **Custom display driver / resolution switching** | The video driver is a ROM-level PPC native code module (`NATIVE_VIDEO_DO_DRIVER_IO`). SheepShaver already provides one. Replacing it requires exactly the existing mechanism; adding new modes means modifying `video.cpp`. This works but is host-side code, not a "guest agent" gap. |
| **Arbitrary guest code execution on demand** | `Execute68kTrap()` and `ExecuteNative()` can ONLY be called from within an EMUL_OP handler (i.e., when the guest has already yielded to the host via a patched trap). You cannot interrupt the guest at an arbitrary point and call a Toolbox routine. The guest must reach a patched call site first. |
| **File type/creator metadata on host files** | ExtFS maps Mac type/creator to host xattrs or `.finf` sidecar files. macOS APFS does support xattrs, but the mapping is incomplete and HFS-specific metadata (resource forks, Finder flags) is lossy on modern filesystems. |
| **Concurrent host/guest disk-image access** | A reusable exchange image must have one writer. Host-side staging must occur while the VM is stopped; mounting or modifying the same HFS image on host and guest concurrently risks corruption. Shipped as the stopped-only Managed Exchange Disk workflow ([#525](https://github.com/khawkins98/NewSheep/issues/525), superseded by [#951](https://github.com/khawkins98/NewSheep/issues/951)/[#956](https://github.com/khawkins98/NewSheep/issues/956), parent [#456](https://github.com/khawkins98/NewSheep/issues/456)). |
| **True guest OS API interception (all calls)** | You can only patch traps whose dispatch vector you can locate and overwrite. OS calls that go through direct PPC function pointers (CFM imports, C++ vtables in SharedLibs) are not interceptable without binary-patching every call site. Mixed-mode (68k) trap dispatch IS fully interceptable. |
| **Guest-initiated async callbacks to host** | The guest cannot "call" the host except by hitting a patched trap. There is no interrupt or signal mechanism from guest-to-host. Polling from idle hooks (`OP_IDLE_TIME`) is the only async-like pattern. |
| **Printing integration** | Mac OS printing goes through the Chooser + printer driver (LaserWriter, StyleWriter). These are large native code modules. Intercepting print output would require replacing an entire printer driver with an EmulOp-backed stub — theoretically possible but very high effort. |

## 6. Key Architectural Facts for Launcher Integration

- **One instance at a time.** Shared prefs, disk images, and SDL window preclude concurrent VMs.
- **NATMEM_OFFSET = 0x400000000000.** Guest address `G` maps to host pointer `Mac2HostAddr(G)`. All reads are instant, no syscall.
- **60 Hz tick loop.** `ADBInterrupt()` drains the key buffer once per VBL. Injected keystrokes take effect within 16ms.
- **Idle hook runs at ~60 Hz when guest is idle.** `OP_IDLE_TIME` is the natural heartbeat for any host-guest polling protocol.
- **EmulOp enum has room.** `OP_MAX` is currently ~50; the 16-bit opcode space supports hundreds more selectors.
- **Classic's host-call layer (BAL) stays dormant on retail 9.2.2, and must stay that way.** Retail
  Mac OS 9.2.2 carries consumers of Apple Classic's Blue Abstraction Layer (`$FE22` calls in the ROM
  file's and System's resources, weak imports of `BlueAbstractionLayerLib` in native code), but each
  is gated by Gestalt `'bbox'` bit 0. The retail ROM never defines `'bbox'`: the decoded v02.28 image
  contains no `'bbox'` bytes, while the Classic ROM's 68k MainCode contains 5. So a NewSheep boot that
  leaves `'bbox'` undefined runs none of those calls and needs no BAL provider; host services belong at
  the retail hook sites instead. Defining `'bbox'` would switch retail code onto Classic paths whose
  native call sites do not check for a missing library. ([#2847](https://github.com/khawkins98/NewSheep/issues/2847) S-B; the consumer census and the
  gate pattern come from the private S-B report and were not re-derived here.)
