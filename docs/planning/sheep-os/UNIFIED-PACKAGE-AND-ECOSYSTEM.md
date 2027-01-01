# Unified Upgrade Package & Ecosystem Consolidation

> **Status** Proposed architecture (`#330` signed `SheepPkg v2` install and recovery foundation landed on `main`; synced with locked product direction 2026-12-30; post-Beta-2 consolidation into one unified `SheepStation` CD tracked in [#434](https://github.com/khawkins98/SheepStation/issues/434) and hardened after Carbon source review on 2027-01-01). Guest Rust and contained modules have [live evidence](RISKS-AND-RED-TEAM-LEDGER.md#spike-a-modern-languages-and-containment-in-the-guest). Other new guest outcomes are UNMEASURED.
> **Created:** 2026-12-29 · **Updated:** 2027-01-01
> **Parent:** [`README.md`](README.md)

## 1. Current delivery paths

Guest Tools, Upgrade Discs, updates and UnClassic can compete for the ATA slave or single ATAPI drive. Hybrid and WebView are host services. Their guest clients need distribution, but enabling a service does not itself consume a drive. **`UnClassic.dsk`** (writable 32 MiB exchange disk) and **user-supplied private runtime installers** (`System Profile` / `Sheep Workshop`, carrying non-redistributable Apple packages) remain separate by design.

| Current Delivery Track | Format & Location | Current Role | Current Friction |
|---|---|---|---|
| **SheepStation Guest Tools (disc 20 on `main`)** | 4 MiB APM-wrapped HFS CD (`make-guest-tools-disc.py`, `guest-tools.json`) | 17 manifest components, 16 with a wizard mode, including `Hibernate`/`Pointer`/`Webcam` `INIT`s, `SheepStation Dock`, `Settings`, `Agent`, `PDF Printer`, `SheepSSL CA`, `Time Zone`, `Hosted OpenGL` | In-place per-host patching of CA, fingerprints, and time zone (`guest_tools.rs`); action-oriented wizard (`kMaxWizardItems = 16`); no dependency graph, no atomic uninstall/rollback, no host-verified receipts |
| **`SheepStation 9.3` Upgrade Disc / companion** | 4 MiB strictly immutable, release-pinned SHA-256 APM+HFS image (`build-upgrade-disc.py`, `upgrade_disc.rs`, [#409](https://github.com/khawkins98/SheepStation/issues/409), #424) | Carries `Install SheepStation OS 9.3`, boot/desktop assets, and `SheepBatchImage`; mounted read-only alongside the Apple 9.2.2 CD during setup | Ships separately from Guest Tools and `Sheep Updates.dsk`, multiplying insert/eject/detach plumbing and ejected-disc edge cases ([#392](https://github.com/khawkins98/SheepStation/issues/392), [#425](https://github.com/khawkins98/SheepStation/issues/425), #428) |
| **Sheep Updates / SheepPkg / Sheep Depot** | 8 MiB APM+HFS `Sheep Updates.dsk` & read-only `Sheep Depot` (`SOFTWARE-UPDATE.md`, `STATION-DISK.md`) | Receipt-verified install, upgrade, and rollback for Sheep Apps (`SheepMonitor`, `SheepDisk`, `SheepShell`) | Lives in a separate private Apps repo; wrapper checks 4 hardcoded filenames; separate disc swap from Guest Tools |
| **UnClassic** | 32 MiB writable APM+HFS `UnClassic.dsk` (`make-apps-disk.py`) + Debian 13 runtime bundle | `UnclassicApp.bin` + `Software Center` running ARM64 Linux Flatpak apps in Mac windows | Locks device 1 against CDs, Guest Tools, and Exchange disks while active; snapshots disabled; single-VM limit |
| **Hybrid `1.0`/`1.1` & Host WebView** | Host-enabled `0xfe67` lanes (`HOST-SERVICE-ARCHITECTURE.md`) + external `.APPL` packages | Sandboxed Wasm compute (`[SHEEP-HYBRID]`, `'ShHM'`/`SHSG` v1) and `WKWebView` (`[SHEEP-WEBVIEW]`) | No in-guest runtime installer/updater, no in-repo Hybrid SDK, snapshots blocked once active |

## 2. Target Model: One Unified "SheepStation" CD (Tracked in #434)

The target model consolidates SheepStation's read-only discs into one unified, verified **SheepStation** CD (`SheepPkg v2` successor catalog, tracked in [#434](https://github.com/khawkins98/SheepStation/issues/434)) that:

- **Offers version-aware, forward-only OS upgrades (`9.3`, and schema-ready for `9.4`, `9.5`, and `9.6`):** one OS-detecting installer entry point reads the target disk's current OS or SheepStation OS version and presents only supported forward targets from the catalog (allowing explicit target choice only when multiple supported forward targets intentionally coexist, such as a stable release and a newer preview). In-place OS downgrades are **refused**; the installer directs users to Duplicate or backups instead (paired with **"Clone & Upgrade to OS 9.3..."**). OS upgrades require `enhanced`; on `faithful` Macs, the installer explains the requirement and makes no OS writes.
- **Bundles Guest Tools for both `faithful` and `enhanced` Macs:** moves the full Guest Tools catalog onto the same disc and lifts the `kMaxWizardItems = 16` ceiling, so `faithful` 9.2.2 Macs can install Guest Tools and Classic-compatible apps cleanly without OS 9.3+ prompts.
- **Bundles pinned SheepStation Apps (`SheepStation-Apps` ownership preserved):** includes pinned artifacts from `SheepStation-Apps` (`SheepBatchImage`, `SheepMonitor`, `SheepDisk`, `SheepShell`, `SheepEdit`, future `NativePhoto`, plus `Sheep Update` / `SheepPkg`) per [Apps #14](https://github.com/khawkins98/SheepStation-Apps/issues/14), keeping zero emulator build dependency on `SheepStation-Apps` source or Docker.
- **Ships offline Read Me & Release Notes** on the same disc.
- **Keeps Beta 1 and Beta 2 unblocked:** OS 9.3 Beta 1/Beta 2 still ship Guest Tools and `SheepStation 9.3` separately while [#434](https://github.com/khawkins98/SheepStation/issues/434) sequences consolidation after [#409](https://github.com/khawkins98/SheepStation/issues/409).

**Immutability, per-host dynamic data, and host capability queries.** Start with one verified immutable image. **VERIFIED source** in `SheepStation/core/src/guest_tools.rs` (host inputs from line 551, catalog patching from 813) shows why a release signature cannot simply cover a template that is personalized later. Treat run-once actions separately from installable payloads, and enforce these concrete wire contracts (all new guest changes **UNMEASURED** until tested):

- **Per-host SheepSSL CA and fingerprints (`VERIFIED source`):** `install_certificate.c` never reads `SheepStation CA.crt` or `Fingerprints`. Both `install-in-netscape.html` and `install-in-internet-explorer.html` already fetch `http://10.0.2.2:4430/sheepssl-ca.crt` with `Content-Type: application/x-x509-ca-cert` (required to trigger each browser's accept-CA dialog). Removing the patched files requires three coordinated fixes:
  1. Replace `setup_guest_tools.c:452-490` (`sheepssl_ca_ready()`) file probing with the live `[SHEEPSTATION-SETTINGS]status` bit `NS_GS_FLAG_SHEEPSSL_EFFECTIVE` (`d0` bit 1, `guest_settings_bridge.h:42`), avoiding permanent `"Certificate not ready"` warnings and reflecting live SheepSSL state.
  2. Remove the stale local `<A HREF="SheepStation%20CA.crt">` fallback link in `install-in-netscape.html:63` and tell users to turn on SheepSSL in Networking first.
  3. Render live SHA-1 (`TBSCertificate`) and MD5 (DER) fingerprints directly on `http://10.0.2.2:4430/` (`SheepShaver/src/sheepssl/sheepssl_guide.h`, which omits them today) and point `secure-web-certificate/read-me.txt` there.
- **Per-host Time Zone (`VERIFIED source`):** Add register-only, zero-guest-RAM-write `[SHEEPSTATION-SETTINGS]timezone` and `tzname:<0..2>` queries in `guest_settings_bridge.cpp` (calling live `tzset()` / `localtime_r()`, modeled on `read_name_chunk`). Update `SetTimeZone` in `SheepStation-Apps` across `guest-tools-launcher/shared-headers.json` and the unified apps lock, keeping a fallback to sibling `Host Time Zone` when `!gt_host_present()` or unsupported.
- **QuickTime AutoStart hazard (`VERIFIED source`):** Keep HFS boot block `hfs.base + 106..122` **all zeros** on the immutable `SheepStation` CD and drop the duplicate hidden `Start Setup` binary. Baking `\0jph\x0bStart Setup` into the unified CD would auto-launch `Start Setup` over Apple's `Mac OS Install` during two-disc 9.2.2 setup (where QuickTime CD AutoStart is enabled on the Apple CD). Use **HFS MDB `drFndrInfo[2] = 2`** (root CNID 2) so Classic Finder natively auto-opens the CD's root window on mount without executing code or mutating boot blocks.
- **Guest capability detection (`VERIFIED source`):** `MachineCapabilityIsEnhanced()` is not currently exposed to the guest (`'SHST'`/`'Baah'` low memory is identical on `faithful` and `enhanced`). All 16 `d0` flag bits (`0..15`) in `[SHEEPSTATION-SETTINGS]status` are occupied (`guest_settings_bridge.h:40-56`), and `ns_guest_settings_read_status()` bypasses `fallback` whenever the desktop app supplies `RPC_METHOD_SYNC_GUEST_STATUS` (`has_snap == true`, `guest_settings_bridge.cpp:498-512`). Add a **dedicated read-only `[SHEEPSTATION-SETTINGS]capability` query** served directly from engine `MachineConfig` (`MachineCapabilityIsEnhanced()`, zero guest RAM writes, zero low-memory writes on `faithful`).
- **Standalone fallback (optional):** If a standalone non-SheepStation fallback image is retained, verify immutable `template_sha256` before patching declared placeholder extents, keep CA and time-zone provisioning outside signed bytes, and verify `SheepPkg v2` payloads by individual fork digests.

### 2.1 Unified Layout and Entry Point of the "SheepStation" CD

Beta 1/Beta 2 still stage Guest Tools and `SheepStation 9.3` as separate discs; [#434](https://github.com/khawkins98/SheepStation/issues/434) consolidates them into this layout after [#409](https://github.com/khawkins98/SheepStation/issues/409). Rather than three competing installers at the root (`Setup Guest Tools`, `Install SheepStation OS 9.3`, `Sheep Update`/`SheepPkg`), ship **one primary root launcher: `SheepStation Setup`** (lifting `kMaxWizardItems = 16` in `setup_guest_tools.c:60` to dynamic allocation with a scrollable Appearance list box that fits 640x480) alongside five clean top-level items:

```text
SheepStation (APM-wrapped HFS CD, 16 MiB budget, zero boot-block AutoStart)
├── SheepStation Setup               (Single context-aware launcher; 3 modes below)
├── Read Me                          (Offline plain-text notes per release)
├── Applications/                    (Pinned SheepStation-Apps & Control Panels, -16455 icons)
│   ├── SheepBatchImage              (Native Rust batch converter from SheepStation-Apps)
│   ├── SheepStation Software Update / SheepPkg (Catalog selection, updates, rollback)
│   ├── SheepStation Settings
│   ├── SheepStation Dock
│   ├── SheepMonitor / SheepDisk / SheepShell / SheepEdit (and future NativePhoto)
│   └── SheepWeb (Lane B WebView browser shell, opt-in)
├── Guest Tools/                     (Full Guest Tools catalog; faithful 9.2.2 and enhanced)
│   ├── SheepStation Hibernate
│   ├── SheepStation Pointer
│   ├── SheepStation Webcam (VDIG)
│   ├── SheepStation PDF Printer + PPDs
│   ├── SheepSSL Certificate & Classic Web Starter (uses live 0xfe67 + HTTP bridge)
│   ├── Hosted OpenGL (opt-in, reversible backup/restore of Apple OpenGLLibrary)
│   └── SheepStation Agent (opt-in cooperative automation)
├── OS Upgrades/                     (Versioned clean-room OS payloads: 9.3, schema-ready 9.4/9.5/9.6)
│   ├── Install SheepStation OS      (Queries capability + versioned OS receipt)
│   ├── SheepStation Runtime (Core)  (Shared host-presence, Gestalt, version registry)
│   ├── SheepWatchdog Bridge         [9.3/9.4] (Host-assisted liveness + safe-point hook)
│   ├── SheepEnforcer                [Spike 1 deferred behind #329] (SetApplLimit-4096 + shadow guard)
│   ├── Memory Advisor               [read-only, no allocation hooks]
│   └── SheepOS Native & WindowSrv   [9.5+ research, Spike 4 required]
└── Extras & Recovery/               (Opt-in bridge notes + per-package SheepPkg v2 recovery)
    ├── Hybrid Runtime Support & Sample Apps (Lane A Wasm + SHM Surface)
    └── UnClassic Shortcut / Launcher notes (opt-in; writable UnClassic.dsk remains separate)
```

**Three context-aware modes for `SheepStation Setup`** (driven by `(boot_is_locked_cd, host_is_enhanced, detected_os_version)`):

1. **`Faithful` running HD (`enhanced == 0`):** shows **Guest Tools** and Classic-compatible **Applications** only, with zero OS 9.3+ prompts. Opening `:OS Upgrades:Install SheepStation OS` directly reads `[SHEEPSTATION-SETTINGS]capability` (`enhanced == 0`), directs the user to **Clone & Upgrade to OS 9.3...** in SheepStation, and makes zero disk writes.
2. **`Enhanced` two-disc Apple 9.2.2 CD boot (baseline `#432` flow):** keeps the proven two-disc installation as the baseline. Targets the inactive writable `drive == 8` HD for OS install, bundled Apps, wallpaper, and optional **pure file-based Guest Tools** (`Direct Pointer`, `Hibernate`, `Webcam` `INIT`s, `SheepStation Settings`, `Dock`) copied directly into `t.system:Extensions` / `Control Panels`, eliminating a second Restart. Writes a **versioned guest OS receipt** going forward (e.g., `:System Folder:Preferences:SheepStation OS Receipt`). Run-once interactive tools (`Install Certificate`, `Set Time Zone`, `Setup Printer`) state they are available after restarting from the hard disk. Add a shared **`gt_boot_volume_is_writable()`** guard in `guest_tools_common.h` across every individual Guest Tool and `SheepPkg` so opening them during locked Apple CD boot never hits `-44`/`-46` errors or silently drops receipts (`setup_guest_tools.c:1508`, which currently ignores `publish_tools_receipt_atomic` failure).
3. **`Enhanced` running HD (`9.2.2`, `9.3`, `9.4+`):** offers **Guest Tools** and **`SheepPkg` app updates/rollback**, and detects the installed OS from the versioned guest OS receipt going forward (shipped OS 9.3 Beta 1 `v1.0.0-rc.5` lacks the `SS93-v1` marker introduced by `#432`, so legacy Beta 1 migration is intentionally out of scope). **Live hard-disk forward-only OS upgrades without the Apple 9.2.2 CD** are a separate **Stage 3 independent experiment** (not part of the Stage 2 baseline), gated behind interruption, partial-copy, non-destructive `Read Me` / `StartupScreen` preservation (9.4 §2), and stopped-disk receipt adoption testing (even when `os93_setup == None`, fixing the current gap where `adopt_guest_install` only runs under `Os93Setup::Checking`).

### 2.2 Solving ATA Slot-1 Contention Correctly

ATA-3/IDE (`ata-3@20000`) supports only two devices: Master (`@0`) and Slave (`@1`, see `openfirmware_ci.cpp:3012, 4227`). There is no "ATA device 2" on the primary bus. Direct inspection also verified that SheepStation's OHCI USB Mass Storage prototype (`SheepShaver/src/machine/usb_mass_storage.cpp`) currently fails to configure or eject on live Mac OS 9 (`docs/newworld-boot/USB-OHCI.md:62-67`: `configured=0, cbw=0`; stalls `GET_DESCRIPTOR(STRING)` and `CLEAR_FEATURE(ENDPOINT_HALT)`; returns `SENSE_ILLEGAL` on `0x1b` `START STOP UNIT` and `0x1e` `PREVENT/ALLOW MEDIUM REMOVAL`).

**VERIFIED source, current NewWorld path.** Paths below are relative to `SheepShaver/src` unless prefixed with SheepStation.

- `SheepStation/src-tauri/src/supervisor.rs:2712-2752,2801-2835` selects one launch image and polls for additional drives after the first mount. `rom_patches.cpp:8339-8389` needs an open driver, treats a known path as already attached and requests PBMountVol. Check effective read-only state, drive and live VCB independently. An attach acknowledgment alone proves none of those. `disk.cpp:640,709` checks write protection.
- `Unix/sys_unix.cpp:968` treats regular files as fixed. Control(7) posts another disk event on that path (`disk.cpp:788`). Use the host unmount and detach operation (`rom_patches.cpp:8398-8427`), respect busy refusal and confirm VCB and medium removal. Detach retains a reusable queue element (`disk.cpp:1478,1871`). A vector index can change owners.
- Same-PID Restart retains handles but resets guest registration and the StartLib latch (`disk.cpp:1744-1764`, `rom_patches.cpp:7379-7408,7961`). The special StartLib identity belongs to the gated boot-driver lane (`rom_patches.cpp:7528-7651`). Keep ATA as the boot owner. ExtFS can share a refnum. Distinguish its FSID, exclude empty drives and test shared folders both ways through Shutdown. **UNMEASURED** on the proposed two-volume arm.
- Save rejects any named slot beyond zero. Restore preattaches only one launch image, then binds one host volume to one occupied non-ExtFS drive (`Unix/vm_snapshot_runtime.cpp:328-392,1891-1910,2160`, `rom_patches.cpp:7144-7176`, `disk.cpp:1592-1719`). `SheepStation/core/src/snapshots.rs:711-756` separately protects writable role zero and its filename identity. It skips read-only entries in that check. See [format contract](../../dev/PERSISTENT-FORMATS.md) and [offline refusals](RISKS-AND-RED-TEAM-LEDGER.md#6-independent-review-and-offline-receipts).

**Recommendation for Spike 3.** First ship on user-requested optical media. Then test a transient read-only depot through the existing volume RPC, outside the persisted auto-attach list. Wait for Work to settle, refuse path/identity conflicts or an active write window, and block suspend while the depot is attached, even if it occupies slot zero. Detach before planned Restart or save, verify the remaining inventory is restorable, and revalidate on unexpected Restart. Preserve all existing refusals. If this fails, retain optical delivery. A second bus is a separate project.

**Deferred persistent variant.** Version a per-volume binding record with role, immutable content identity, effective protection, geometry, drive and driver identity. Validate the entire bijection before publishing any binding or swapping writable targets. Reject missing, duplicate, reordered-without-identity, stale and same-size substituted images. Preserve legacy one-drive restore.

**Dual-driver policy and Snapshot/Hibernate restore contract (#434, `VERIFIED source`):**

- **ATAPI-first when slot 1 is free (Coherent NewWorld only):** on Coherent NewWorld (`faithful` and `enhanced`), insert the unified `SheepStation` CD via `METHOD_OPTICAL_INSERT`. **New Classic has no ATAPI drive** (it uses boot-time `.Disk` `NS_II_BOOT_DISK_HLE=1` and refuses `enhanced`, `system_architecture.rs:230-270`), so ATAPI-first / `.Disk`-fallback applies only to Coherent NewWorld. Today `prune_session_optical_media` (and `guest_services::Session::Drop`) clears `runtime_optical_media`, causing Resume to fail with `missing runtime disk for snapshot role 'atapi0'` if the user hibernated with the disc still mounted. Re-binding only from the *current* bundled CD also breaks Resume after a SheepStation app update changes the CD's SHA-256: **retain the exact snapshotted CD image by `image_sha256` across SheepStation updates** (content-addressed cache or per-snapshot retained copy, pruned only when no snapshot references it), or cleanly eject/refuse before Hibernate.
- **Transient read-only `.Disk` fallback when ATAPI/slot 1 is occupied** (Apple 9.2.2 CD during setup, user CD, `exchange_disk`, or `UnClassic.dsk` on coherent NewWorld): require Spike 3's Work-mount settle check before attach and `PBUnmountVol` `fBsyErr` (-47) handling on detach. **Explicitly block Snapshot/Suspend whenever any transient `.Disk` companion is attached**, even in `hle_disk_0` (today `CheckClassicDiskForSave` allows saving a read-only `hle_disk_0` when no Work Disk is attached, which `ClassicRestoreTarget::validate` skips on restore via `!disk.read_only`, breaking Resume). Detach before planned Restart unless inside active two-disc setup.
- **Invariants from PR #432 (landed on `main` at `7ac80b92c`):** preserve permanent `ata-disk@0` target placement; generation-fenced detach (`boot_generation >= 2`) plus live `SysMap` (`0xA58`) `PBGetFCBInfoSync` drive-8 proof and idempotent `NS_VOL_ALREADY` on repeat Restart; guest-trampoline `PBEject` for the Apple CD (`kVolumeEjectOffset`); setup-wide fencing of Work Disks, volume RPC, and snapshots; `0400` process-private companion staging; and stopped-disk adoption under `StorageLock`. Final `#432` hardenings also require: confirming the running System before promoting a setup disk (rejecting Apple-only confirmation during two-disc setup and retaining boot evidence through a busy Library write); refusing snapshot, suspend, app MCP, and automatic New Classic snapshot capture whenever an install is unfinished or unverified (including duplicates or Macs switched back to `faithful`, while preserving verification state on disk backups); and clearing stale session discs (`prune_session_optical_media` in `commands/optical.rs`, still clearing `runtime_optical_media` on launch/exit) while leaving user-selected CDs parked through setup and retry. Note that the parked-Guest-Tools-on-Restart bug disappears once Guest Tools and setup share one disc.

### 2.3 Unified Package Format (`SheepPkg` v2) & Host-Verified Trust

Building on [`docs/dev/SOFTWARE-UPDATE.md`](../../dev/SOFTWARE-UPDATE.md), red-team review identified a critical limitation of purely guest-stored SHA-256 receipts: any Classic app can overwrite `Preferences:SheepStation Receipts:`. `SheepPkg` v2 therefore separates **host-side authenticity** from **guest-side staging**:

**OS 9.3 Beta 1 default (release-pinned SHA-256).**
For Beta 1, Upgrade Discs ship pinned by exact catalog, image, and fork SHA-256
digests inside each SheepStation release (`verify_and_pin_pinned_upgrade_disc`,
zero private keys required), matching the lightweight model used for Guest
Tools. The detached ECDSA P-256 signing and persistent trust-store path below
remains available as an **optional** mode if standalone out-of-band Upgrade Discs
are ever published independently of SheepStation releases.

**V2 decision for [#330](https://github.com/khawkins98/SheepStation/issues/330).**
Use ECDSA P-256 with SHA-256 for the detached manifest covering each immutable
disc or update catalog. Define versioned, package-specific signed bytes and a
host-pinned package key set. Verify before staging or insertion. Reject unknown
versions, wrong context and untrusted keys. Keep the signature outside the
image whose digest it covers. Keep CA and time-zone provisioning separate.

**VERIFIED source.** [HybridBroker](../../../SheepShaver/src/hybrid_broker.cpp)
uses [Apple's digest verification algorithm](https://developer.apple.com/documentation/security/seckeyalgorithm/ecdsasignaturedigestx962sha256)
in `verify_shsg_v1_signature`. [HybridApprovalStore](../../../SheepShaver/src/hybrid_approval.cpp)
handles policy. The [host updater](../../../SheepStation/core/src/app_updater.rs)
already has an Ed25519 verifier. Reuse the platform P-256 operation at the
supervisor boundary. Keep package authorization independent of SHSG, Hybrid
approvals and updater keys. Supervisor integration remains **UNMEASURED**.

- **Manifest Metadata:** Stable `package_id`, semantic `version`, `min_os_version` (`9.2.2`), OS release detection and forward-only upgrade catalog fields (`9.2.2`, `9.3`, schema-ready for `9.5` and `9.6`), `requires_profile` (`faithful` or `enhanced`), `requires_host_caps`, dependency list, restart mode (`none` | `batch_single` | `immediate`), and separate data/resource fork SHA-256 digests (`SheepPkg` v2 landed on `main` in `#330` with `package_admission.rs`, `sheeppkg_v2.rs`, and `package_install.rs`).
- **Recoverable installation and forward-only OS policy.** Verify a signed manifest binding the complete image digest, package metadata and both forks. Validate the exact immutable bytes presented to the guest, closing any path replacement window. Enforce forward-only OS release upgrades (`9.2.2` to `9.3`, schema-ready for `9.5` and `9.6`): refuse in-place OS downgrades and point users to Clone/Duplicate (using **"Clone & Upgrade to OS 9.3..."** so existing 9.2.2 Macs stay untouched as a backup) instead. Package approval grants no runtime capabilities.
- **Guest Tools catalog hooks and Beta 1 scope.** Provide clean catalog hooks for Guest Tools installation alongside OS upgrade payloads and native Rust apps while keeping **Guest Tools 17 a separate disc for OS 9.3 Beta 1**, which ships carrying **`SheepBatchImage`**.
- **Recovery boundary.** Start on a stopped, clean private clone with an independently retained original. Stage beside the destination, validate both forks and Finder metadata, journal each rename, then publish. Recover interrupted transitions idempotently. Refuse collisions, ambiguous ownership, stale receipts and modified targets. A guest receipt cannot authorize host writes. A rollback of an individual app package or disk checkpoint discards later changes, so require a separate explicit choice and preserve the newer disk; never support in-place OS downgrades. Never pair an older RAM snapshot with a changed disk. Existing snapshot blockers remain in force.
- **Stock Apple System File Boundary:** Keep `faithful` pristine and never redistribute Apple bytes. On `enhanced`, original Apple system files (`System`, `Finder`, `Mac OS ROM`) are not modified directly on disk by default; side-by-side opt-in replacements (such as `OpenGLLibrary` or `Software Update`) follow the verified side-by-side backup/restore protocol in [`SOFTWARE-UPDATE.md`](../../dev/SOFTWARE-UPDATE.md). The unified CD and `SheepPkg v2` architecture also accommodate proposed clean-room, reversible identity mechanisms for **About This Computer** and **Apple System Profiler** on `enhanced` (under their own spec, legal hygiene, and recovery tests) rather than assuming those views can never be updated.
- **Unified packaging, lockfile, size budget, and out-of-band refresh (#434, `VERIFIED source`):**
  - Replace the three fractured `SheepStation-Apps` pins (`guest-apps.lock.json`, triple-hardcoded `SHEEPBATCHIMAGE_APPS_REV` in `build-upgrade-disc.py`/`package-release.py`/`sheeppkg_v2.rs`, and the 4-filename `Sheep Updates.dsk` witness) with **one declarative `sheepstation-apps-disc.lock.json`** consuming a single versioned artifact bundle from `SheepStation-Apps` ([Apps #14](https://github.com/khawkins98/SheepStation-Apps/issues/14)), audited under one `Contents/Resources/Licenses/sheepstation-disc/` directory (still banning any `shlb` / `OpenGLLibrary` / Apple binary).
  - Raise the disc image budget from hardcoded `4 MiB` (Guest Tools v20 ~2.3 MiB + OS 9.3 ~0.6 MiB + Sheep Apps + 9.4-9.6 assets reaches ~6-12 MiB) to **16 MiB** (`8,192 x 2,048`-byte optical sectors, or tight 2,048-byte-aligned sizing within `MAX_PACKAGE_MEDIA_BYTES = 64 MiB`), retiring `update_cache.rs:14`'s hardcoded `8 MiB + 32 KiB` check.
  - **Stage 4 enhancement:** replace `update_cache.rs:30-32`'s compile-time `option_env!("SHEEPSTATION_BUNDLED_UPDATES_SHA256")` (cannot accept out-of-band disc refreshes without shipping a new `.app`) with **`SheepPkg v2`'s ECDSA P-256 `PackageTrustStore`** (`SSPKG-UNIFIED-DISC-V1` context plus monotonic `disc_version >= bundled.disc_version`) for optional downloadable disc updates, while keeping release-pinned SHA-256 for the bundled disc.
  - **Hidden callers to migrate before retiring `Resources/guest-tools/`:** `SheepShaver/tools/sheeplib/classic_software.py:857-935` (`_extract_launcher_from_template` / `_resolve_launcher`), `SheepStation/tools/mcp_guest.py:36, 276`, and `SheepStation/core/src/printer.rs:2275`.

### 2.4 Classic Finder Presentation & Optional Mosaic Artwork (Stage 4 Polish, `UNMEASURED`)

Classic Mac OS 9 Finder windows have no native background-image property. Presentation polish on the unified `SheepStation` CD is therefore an optional, decoupled Stage 4 enhancement in [#434](https://github.com/khawkins98/SheepStation/issues/434) (verified catalog layout facts from `SheepStation-OS-9.3-Beta-1-Upgrade-Disc.dsk` and `extfs_defs.h:330-390`):

- **Zeroed `hfsutils` fields and coordinate byte order:** `hfsutils` leaves `DInfo`, `DXInfo`, `FInfo.fdLocation`, `kHasBeenInited (0x0100)`, and `MDB.drFndrInfo` all zeroed. QuickDraw `Point` fields (`fdLocation` at `CdrFilRec + 14..18`, `frLocation` at `CdrDirRec + 32..36`, `frScroll` at `CdrDirRec + 38..42`) are big-endian **`(v, h)` = `(y, x)`**, and `Rect` (`frRect` at `CdrDirRec + 22..30`) is **`(top, left, bottom, right)`**.
- **640x480-safe auto-open geometry:** set **`MDB drFndrInfo[2] = 2`** to auto-open the CD root window, with **`frRect = (46, 18, 386, 514)`** (`496 x 340`, leaving `x = 514..640` clear for Desktop drive icons at 640x480), Icon View (`frView` constant verified live on 9.2.2 in Stage 4), and a clean 3x2 grid of 6 top-level items (`SheepStation Setup`, `Read Me`, `Applications`, `Guest Tools`, `OS Upgrades`, `Extras & Recovery`).
- **`kHasBeenInited (0x0100)` double rule:** set `0x0100` on positioned CD items and emit the final post-layout `fd_flags` into the disc catalog (so `verify_guest_companion` agrees). When copying apps or files onto the user's hard disk, **strip `~kHasBeenInited` and zero `fdLocation = (0, 0)`** (matching `classic_software_copy.c:89-100`; fix `install.c` which currently leaves `FSpCreate` defaults) so installed items do not inherit CD coordinates and pile up on existing icons.
- **Custom icons (`-16455`) without `Desktop DB`:** files use `FInfo.fdFlags |= 0x0400` plus `-16455` (`il32`/`l8mk`, `icl8`, `ICN#`, etc.) in their own resource fork; folders use `DInfo.frFlags |= 0x0400` plus invisible `:Icon\r` (`'icon'/'MACS'`, `fdFlags = 0x4000`). Require `-16455` icon resources on every bundled app (Beta 1's `SheepBatchImage` currently has zero icon resources and renders a generic icon).
- **Optional mosaic artwork tradeoff:** Classic Mac OS 9 Icon View always draws a filename label pill under every icon, and HFS caps unique non-breaking-space (`0xCA`) sibling names at 31 bytes (31 tiles max), cluttering List View and scattering on **View -> Clean Up**. Prefer the clean 6-item custom-icon showcase; if an optional 3-to-4-tile top emblem banner is added, make each tile a locked (`filFlags |= 0x01`, `fdFlags = 0x1500`) `'TEXT'/'ttxt'` file containing the Read Me text so double-clicking opens Read Me in SimpleText rather than an empty folder or missing-app error.
- **Offline validator extensions:** extend `SheepShaver/tools/sheeplib/hfs.py` and `SheepStation/core/src/hfs_classic.rs` to decode `frRect`, `frLocation`, `frView`, `DXInfo`, `fdLocation`, and `FolderRec.frFlags`; keep installers and Finder automation resilient to List View and Clean Up.

### 2.5 Staged Rollout and Dogfooding Matrix (#434)

| Scenario | Core check (all `UNMEASURED` on unified CD) |
|---|---|
| Fresh `Enhanced` Mac (Stage 2 baseline) | Apple 9.2.2 CD + unified `SheepStation` CD (no AutoStart); `SheepStation Setup` installs OS + Apps + optional file-based Guest Tools (`Pointer`, `Hibernate`, `Webcam`, `Settings`) onto HD; writes versioned OS receipt; one Restart; auto-detach + Apple CD eject; first HD boot already has Pointer/Hibernate loaded |
| Fresh `Faithful` Mac (Stage 2 baseline) | Stock 9.2.2 install untouched; insert unified CD via ATAPI (Coherent NewWorld); `SheepStation Setup` queries `[SHEEPSTATION-SETTINGS]capability` (`enhanced == 0`) and shows Guest Tools + Classic Apps only; OS installer refuses with zero writes; Hibernate + Resume retains exact `atapi0` image across app updates |
| Live OS upgrade experiment (Stage 3) | Running Enhanced Mac upgrades forward-only without Apple 9.2.2 CD (separate experiment after baseline two-disc flow); interruption, partial-copy, and recovery checks; user-edited `Read Me` / custom `StartupScreen` preserved; stopped-disk adoption updates Library even when `os93_setup == None`; restoring 9.2.2 backup retires newer receipt |
| Running Mac (occupied ATAPI + Work Disk, Stage 2) | Coherent NewWorld attaches via read-only `.Disk` fallback after Work-mount settle; live `timezone` (DST) + `NS_GS_FLAG_SHEEPSSL_EFFECTIVE` + `http://10.0.2.2:4430/` fingerprints work without disc rebuild; Suspend refused while `.Disk` attached; Detach + Hibernate/Resume succeeds |
| Finder layout (640x480 & 1024x768, Stage 4) | Auto-opens at `(46, 18, 386, 514)` keeping Desktop drives visible at 640x480; 6 items with `-16455` icons; clean List View and Clean Up; copied apps land unpositioned on HD |

Consolidation follows four simplified stages on the post-Beta-2 / 9.4 horizon and does not block [#409](https://github.com/khawkins98/SheepStation/issues/409) (open bounded leaf issues before coding):

1. **Stage 1: Unified CD** (Guest Tools, Applications, and OS installers on one immutable 16 MiB CD, single versioned disc schema and builder, `sheepstation-apps-disc.lock.json`, unified `Licenses/sheepstation-disc/`, migrate `classic_software.py`, `mcp_guest.py`, and `printer.rs`, zero boot-block AutoStart `106..122` + `MDB drFndrInfo[2] = 2`).
2. **Stage 2: Unified `SheepStation Setup`, host queries, and baseline two-disc + snapshot safety** (dedicated `[SHEEPSTATION-SETTINGS]capability` query, `NS_GS_FLAG_SHEEPSSL_EFFECTIVE` in `setup_guest_tools.c`, live SHA-1/MD5 fingerprints on `sheepssl_guide.h`, remove dead `.crt` link in `install-in-netscape.html`, `timezone`/`tzname` queries, `gt_boot_volume_is_writable()` guard, lift `kMaxWizardItems = 16`, versioned guest OS receipt going forward without legacy Beta 1 migration, baseline two-disc `#432` install with optional file-based Guest Tools pre-install for one Restart, Coherent NewWorld ATAPI-first / `.Disk`-fallback with `#432` invariants (`7ac80b92c`), exact `atapi0` image retention across SheepStation updates or clean pre-Hibernate eject, and Suspend refusal on any transient `.Disk` including `hle_disk_0`).
3. **Stage 3: Live OS upgrades (independent experiment)** (upgrading a running Mac without the Apple 9.2.2 CD, gated behind independent interruption, partial-copy, non-destructive `Read Me` / `StartupScreen` preservation, and stopped-disk receipt adoption recovery tests even when `os93_setup == None`).
4. **Stage 4: Downloadable disc updates and Classic Finder visual polish (separate enhancements)** (`PackageTrustStore` `SSPKG-UNIFIED-DISC-V1` out-of-band disc refresh replacing compile-time `update_cache.rs` SHA-256 pin; optional Classic Finder layout, `-16455` icons including `SheepBatchImage`, `sheeplib/hfs.py` + `hfs_classic.rs` decoders, and emblem tiles per Section 2.4).

## 3. Unifying the Four App Classes Without Merging Trust Boundaries

Per [`docs/planning/HOST-SERVICE-ARCHITECTURE.md`](../HOST-SERVICE-ARCHITECTURE.md), **shared UI/delivery plumbing must never merge security trust boundaries**, and **enabling the `enhanced` profile must NEVER auto-enable Lane A (Hybrid), Lane B (WebView), UnClassic, or MCP automation**. Every capability lane stays default-OFF and retains its independent host JSON policy store:

| App Class | Execution Substrate | Trust Lane & Default State | Host Capabilities | Packaging |
|---|---|---|---|---|
| **1. Classic & Sheep Apps (PPC/68k)** | Guest CPU inside Blue Task (9.3) or Multi-Process Blue Sandbox (9.6) | Guest-untrusted (standard Classic OS) | Standard emulated hardware + explicit per-Mac opt-in services (`ExtFS`, `PDF Printer`, `Station Disk` grant) | Standard 2-fork Mac `APPL` / `INIT` via `SheepPkg` v2 |
| **2. `SheepOS Native` (research)** | New PPC clients only | Untrusted until Spike 4 proves isolation and caller binding | No new grants by default | Proposed PEF + capability metadata |
| **3. Hybrid Apps (`Hybrid 1.0`/`1.1`+)** | Guest PPC UI shell + host Seatbelt-sandboxed Wasm compute worker | **Lane A** (`hybrid-approvals.json`, **default OFF**, `SHSG` v1 ECDSA P-256 signing, kill-switch) | **Zero** host FS, network, or clipboard access; pure compute + double-buffered SHM surface (`SURFACE_ACQUIRE`) | Canonical 2-fork `APPL` (`PEF` + `.wasm` + `'ShHM'` 128 + optional `SHSG` v1) |
| **4. Host-Capability & UnClassic Apps (`SheepWeb`, Linux Flatpaks)** | Host-trusted `WKWebView` helper (Lane B) or Debian 13 Flatpak VM (UnClassic) | **Lane B** (`host-services.json`, `LOCAL_PEERPID`, **default OFF**) & **UnClassic** (egress firewall + Flatpak sandbox + focus-gated clipboard, **default OFF**) | Explicit user opt-in per Mac; isolated profiles; native macOS/Linux capabilities bridged into Mac windows | `SheepWeb` via `SheepPkg` v2; Linux apps via `Software Center` (`UnclassicApp.bin`) |

### Unifying Presentation & Input Across Classes

- **Later candidate for 9.3** Evaluate one small static Retro68 client library (`libsheepsurface.a`) shared by `Hybrid 1.1`, `SheepWeb`, and `UnclassicApp.bin` for `HostShmSurface` blitting, resize coalescing, WindowShade pause, and focus-grant handshakes while keeping wire prefixes and host trust lanes strictly separate.
- **Conditional 9.5 research.** If an app requires a compositor, test hosting both guest backing surfaces and `HostShmSurface`-backed windows directly when `SheepStation Display` is active.

## 4. Solving the Snapshot & Hibernate Blocking Gap (Honest Boundaries)

**VERIFIED source.** `Unix/vm_snapshot_runtime.cpp:1258-1266,1688-1704` checks UnClassic, the service registry and enabled Hosted OpenGL. `emul_op.cpp:1255-1264,1290-1296` checks WebView and Hybrid activity and additionally refuses save after Hybrid Gestalt registration. Preserve refusals until independently qualified.

1. **Deferred service lifecycle experiment (UNMEASURED).**
   - Stop new dispatch and drain work before capture. Test cancellation and failed save with the original client still usable. Require a negotiated client version that handles session loss and reopens from guest document state. Keep legacy clients blocked. A new helper cannot reconstruct arbitrary in-flight Wasm or web state.
   - **Replay.** The current process-local epoch starts at 1 (`host_service.cpp:9-18`). The earlier post-increment recipe can repeat 11 twice with saved epoch 10 and a counter starting at 1. Atomically reserve and persist `next = max(last_reserved, saved_epoch) + 1` under a stable host lock before exposure. Include restarts, concurrent restores, failure after reservation and overflow refusal. Allow gaps. Bind sessions to a fresh random host instance, recheck current host grants, reject stale tokens and rotate the agent nonce when enabled. Test independent restores of the same bundle. PID uniqueness is insufficient.
   - **UnClassic idle trial.** Require zero sessions, drained requests, released appliance resources and recoverable media before relaxing the blocker.
   - **Hosted OpenGL honesty rule:** 1999–2002 OpenGL 1.2 apps do **not** survive asynchronous `AGL_BAD_CONTEXT` / lost textures. **Keep Hosted OpenGL snapshot-blocked** unless/until complete host GL object state (textures, display lists, matrices, contexts) is faithfully serialized.
2. **Release 9.6 (Live Active Appliances):**
   - Optional clean disconnect/re-attach for active UnClassic sessions on Hibernate/resume (saving app launch specs and reopening or cleanly closing stale Linux windows on resume).

## 5. Guest SDK ownership and handoff

Follow the [Apps source guide](https://github.com/khawkins98/SheepStation-Apps/blob/main/docs/start-here.md#1-identify-the-source).
**SheepStation-Apps is the source of truth for the guest SDK.** Keep one set of
toolchain pins, starter projects and application packaging recipes there. The
[original experiments](RISKS-AND-RED-TEAM-LEDGER.md#7-second-independent-review-and-live-guest-spikes) used local fixtures. Their toolchains remain historical inputs.

| Repository | Deliverables |
|---|---|
| SheepStation-Apps | Native Rust build, existing C starter, SheepKit shims, guest fixtures, resources, app source, fork verification, application packaging, developer guides and app-level tests |
| SheepStation | CPU and machine model, host services, launch and acceptance tools, host policy, signed disc assembly and verification, upgrade and recovery tests |
| SheepStation-Assets | Editable artwork and previews under the [Apps artwork workflow](https://github.com/khawkins98/SheepStation-Apps/blob/main/docs/artwork.md) |

**9.3 build and acceptance.** [SheepStation #324](https://github.com/khawkins98/SheepStation/issues/324)
tracks the handoff. The three implementation issues live in Apps.

1. [Apps #47](https://github.com/khawkins98/SheepStation-Apps/issues/47)
   adds the native PowerPC target to the [pinned Retro68 build](https://github.com/khawkins98/SheepStation-Apps/blob/main/tools/retro68.lock).
   Use [SheepCount](https://github.com/khawkins98/SheepStation-Apps/blob/main/docs/first-app.md)
   as the C baseline. Keep Rust optional for ordinary Apps builds.
2. [Apps #48](https://github.com/khawkins98/SheepStation-Apps/issues/48)
   verifies the Rust boundary against the existing LabKit event loop. Coordinate
   Toolbox declarations with [Apps #28](https://github.com/khawkins98/SheepStation-Apps/issues/28).
   Keep adapters local until a second caller demonstrates a shared need.
3. [Apps #49](https://github.com/khawkins98/SheepStation-Apps/issues/49)
   builds the converter using those two deliverables. Supply deterministic inputs,
   independent C results, the build recipe and the guest test procedure.

Record the Apps revision, toolchain identities, executable hash, data and resource
fork digests, file type and creator. Verify the app against that record before
launch. Reject a changed fork or stale build. Pair the Apps record with the
engine revision, medium, actual VM state and host observations for
[G93-7](RELEASE-9.3-RESILIENCE-AND-FOUNDATION.md#4-verification--acceptance-criteria-host-observed-witnesses).
The local fixture build runs rustc on the host and Retro68 in
a container. For two-machine reproducibility, record the same OS, architecture,
host triple, compiler and LLVM versions, target digest, path remapping and
resolved container image. Compare executable hashes separately from wrapper
timestamps. A Linux host gives a different executable hash with identical machine
code (**VERIFIED**): Cargo puts the host platform into one crate ID, which reaches symbol names. Use the same
qualified converter for the release install after the SheepCount trial.

**Existing and future tooling.** Reuse the [Apps Hybrid SDK](https://github.com/khawkins98/SheepStation-Apps/blob/main/docs/SDK-QUICKSTART.md)
for three-selector discovery, the `0xfe67` client, `ShHM` and `SHSG` handling,
signing and verification. Keep host approvals separate. Future dual-architecture
INIT templates retain the 68k loader, embedded PPC PEF and `SHST`/`Baah` host
presence check. Package tooling must preserve both forks, set reproducible
MacBinary timestamps and validate the manifest before disc assembly. Defer
native hypercall headers until Spike 4.

### 5.1 Rust inside the guest

**Goal.** Cross-compile on the development host and ship an ordinary Classic
PowerPC application. Finder launches it and the emulated G4 executes its Rust
code even with Hybrid, WebView, networking and host folder sharing disabled.
Building the compiler inside Classic is a separate question.

**VERIFIED on 9.2.2.** Rust with `core`, `alloc`, atomics, MP tasks and `async`
runs in a Classic application and calls the Toolbox directly. See the
[results](RISKS-AND-RED-TEAM-LEDGER.md#spike-a-modern-languages-and-containment-in-the-guest) and build notes in the ledger.
[Wesley Moore's earlier work](https://www.wezm.net/v2/posts/2023/rust-classic-mac-os-app/)
established the AIX-target route. rustc supports no 32-bit AIX or Classic target
([list](https://doc.rust-lang.org/rustc/platform-support.html)), so Apps
will maintain the target file and its tests.

**Rules for the 9.3 SDK.**

- Reject by-value aggregates in Rust FFI arguments, returns and callbacks.
  Use C shims that reconstruct Toolbox types from scalar fields and return
  results through output pointers. Test both call directions. The successful
  `Point` probe establishes one packing case only.
- Prefer opaque Toolbox pointers. For directly shared records, verify C and Rust
  size, alignment and field offsets with the selected headers. Test possible
  `mac68k` packing on `EventRecord.message`, `FSSpec` and other shared records.
  Require a mismatched-layout control. Use C accessors for incompatible layouts.
- Exercise mixed integer and floating-point arguments across registers and
  stack, callbacks and small and large returns in both directions. Probe hidden
  result storage separately. Keep unsupported signatures out of public bindings.
- Pin rustc, the target file, Retro68 and its headers by hash. Check the Apps
  fork for existing declarations first. Use public documentation for gaps and
  coordinate additions through the Apps ABI review.
- Allocate only on the application thread. The tested allocator refused calls
  from tasks. Return out-of-memory errors where the app can handle them.
- Panics end the application. Do not unwind across C or Toolbox callbacks.
- No Rust `std`. Publish which crates build and which were run.
- Never keep a pointer into a movable Handle across a Toolbox call.

**One shared computation, three targets (UNMEASURED).** Evaluate a small
pure filter from [SheepPhoto](https://github.com/khawkins98/SheepStation-Apps/blob/main/apps/SheepPhoto/engine/src/filters.rs).
Check dependencies, licensing, byte order, allocation and memory limits before
reuse. A local filter is sufficient for the converter if reuse is impractical.

| Target | Execution | Evidence required |
|---|---|---|
| Native Rust, 9.3 | PowerPC code in the Classic app | G93-7 on one guest CPU with host services disabled |
| Checked module, 9.5 research | Wasm translated through checked C to guest PowerPC | G95-3 and G95-3b for preemption and recovery |
| Optional Hybrid | Wasm in an approved host worker, as in [BounceRust and SheepPhoto](https://github.com/khawkins98/SheepStation-Apps/blob/main/docs/hybrid-applications.md) | Hybrid conformance, explicit opt-in and execution-location evidence |

Start with a pure local `#![no_std]` filter and target-specific adapters.
Test padded rows and odd widths on the host and native guest. Compare identical tiles with
the C reference, including transfer and presentation costs. Treat a two-CPU run
separately. Hybrid results cannot qualify guest execution or SMP. Source sharing
across all three targets is independent of 9.3 acceptance.

### 5.2 Other languages and contained modules

**Recommendation.** Treat Wasm translated to PowerPC as the common route. Rust
was run this way. C, Zig and other languages that emit plain Wasm should work
through the same template (**SUSPECTED**). It avoids a compiler port per
language. Qualify [trap recovery and cancellation](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md#20-contained-modules-first).
Use native Rust or C where speed or Toolbox access matters.

Add embedded Lua next for scripts inside an app, exposing only explicit app
operations. Give its interpreter a memory limit and run long scripts in a
module only after its cancellation path passes G95-3b.

**License check before publishing.** w2c2 is MIT. Retro68's tools are GPL and
its runtime has separate terms. Record both in the SDK's license file.

**9.6 candidate.** Publish a tested crate and API compatibility list. Add
file, timer and event-loop adapters as applications need them. A full Rust
standard library, arbitrary threaded crates and a security boundary for guest
scripts each require separate evidence.
