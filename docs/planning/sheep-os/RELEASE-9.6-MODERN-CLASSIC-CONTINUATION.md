# SheepStation OS 9.6: The Classic That Never Stopped

> **Status:** Proposed horizon specification (docs-only; `UNMEASURED`; post-red-team revision)
> **Created:** 2026-12-29
> **Parent:** [`README.md`](README.md) · **Related work** [`RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md`](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md)

## 1. Release Objective

These are independent research goals. A private Classic worker can be tested before Native or SMP. Neither process separation nor a shared folder alone proves host sandboxing.

1. **Multi-Process Blue Sandboxes** isolating unmodified legacy Classic/68k apps safely.
2. **Optional Seamless Desktop Mode** letting Classic, Native, Hybrid, and UnClassic windows integrate natively with macOS or render in a high-DPI Platinum desktop.
3. **Out-of-Process Sandboxed Modern Networking, Media, & 3D Services**.
4. **Unified App Storefront & Full Live Snapshot/Hibernate Continuity**.

### Dual G4 support target

**Proposed, UNMEASURED.** Dual G4 has its own schedule, and 9.6 does not wait for it. The concurrent preview is not scheduled until a named period program uses both
CPUs. Promote the [dual G4 preview](RELEASE-9.5-PREEMPTIVE-CARBON-AND-PROTECTED-MEMORY.md#42-guest-smp-milestones)
only after steps 1 to 3 there, GSMP-1 and lifecycle qualification. Compare the same
[native Apps converter](https://github.com/khawkins98/SheepStation-Apps/issues/49)
build and inputs on one and two CPUs with Hybrid disabled. Record the pinned
Apps and emulator revisions. Repeat with a verified MP-aware period app and
publish which operations benefit. Keep one CPU selectable. Budget host cores across workers so opening
several isolated Classic apps does not automatically give each two vCPUs.

## 2. Core Architectural Pillars of Release 9.6

### 2.1 Multi-Process Blue Sandboxes (Safe Legacy Isolation)

The [Spare Mac preview](RELEASE-9.3-RESILIENCE-AND-FOUNDATION.md#36-spare-mac-preview)
in [#331](https://github.com/khawkins98/SheepStation/issues/331) targets
cold-boot copies only. Warm restore, launch latency, safe document exchange
and window integration each need separate evidence.

[9.6 tracker #336](https://github.com/khawkins98/SheepStation/issues/336).
Prove that the second Mac can save and reopen a document while the first
hangs. Dotted arrows mark optional follow-up experiments.

```mermaid
flowchart TD
    Base["331 · Cold-copy baseline"] --> A["Classic Mac A<br/>Private disk and preferences"]
    Base --> B["Classic Mac B<br/>Private disk and preferences"]
    A --> Hang["One application hangs"]
    B --> Save["Keep working and save"]
    Hang --> Recover["Recover or discard A alone"]
    Save --> Open["Reopen B and verify both forks"]
    Recover --> Proof["Prove independent recovery<br/>and no cross-writes"]
    Open --> Proof
    Proof -.-> Warm["Measure warm launch<br/>through first useful input"]
    Proof -.-> Windows["Evaluate seamless windows"]
    classDef good fill:#def5ec,stroke:#16735b,color:#123d32,stroke-width:2px
    classDef warn fill:#fff1d2,stroke:#a56107,color:#643804
    class Proof good
    class Hang warn
```

**Decision.** Use separate SheepShaver processes. Start with one stopped,
cleanly shut down disk template and a private writable copy per worker. Persist
preferences on each worker's own disk. Never share writable HFS+ images. A
running Finder snapshot instead needs its exact captured storage generation,
including all mounted writable volumes, independently cloned under lease. Do
not combine its live VCB/cache state with a later clean shutdown disk.

**VERIFIED historical evidence.** [W4 Phase 2b](../../dev/W4-GUEST-AGENT-C2-RECEIPT.md#1-live-boot--session-matrix-mac-os-922-x-v0228)
records installed 9.2.2, v02.28, guest-controlled VM-on, pre-shutdown
`disk-apps-922` clone, `ram_mmap=1 ... ms=4275`, verdict PASS,
`shutdown=clean`, `dserr=clean`, fastpath LIVE. This is a prior engine
interval for one configuration. No new timing run. **UNMEASURED** from
launch request through usable app. Remove the 100 ms promise.

**VERIFIED prototype, 2026-12-31.** `SheepShaver/e2e/run_g96_1_two_macs.py` ran two
Macs from private copies of one clean 9.2.2 disk (v02.28, guest-controlled VM,
`newworld-native-product-v0228`). Mac A hung with interrupts masked. Mac B then
typed, saved and shut down. A was stopped by the host, then both disks booted
again and shut down cleanly. `G96-1-VERDICT: PASS` in runs 6 and 7. Run 7 is the
first with the one-writer disk lock, and each engine held the lock on its disk.
B's file had the typed text, its resource fork and TEXT/ttxt. A's disk did not
change while B worked.

Runs 1 to 5 did not pass. The runner was changed after each one:

| Run | Verdict | Cause |
|---|---|---|
| 1 | FAIL | The hang rule expected Ticks to stop. A host thread keeps it moving, so the rule was replaced after this result |
| 2 | FAIL | A Finder snapshot was answered by another process (test harness) |
| 3 | FAIL | A 5 s wait for a screen capture ran out; host load **SUSPECTED** |
| 4 | FAIL | The alert guard took SimpleText's own Save dialog for an alert (test harness) |
| 5 | UNMEASURED | The runner had not created the folder for B's log |

Run 3's cause is not proven, so a slowdown caused by Mac A is not ruled out there.
The runner's checks were tightened between runs 6 and 7. This does not close G96-1.
**UNMEASURED**: the app's own library, native NVRAM, saved preferences, a hang with
interrupts enabled, and document exchange.

**VERIFIED source.** The restore path includes more than a private mapping.

- Under `SheepShaver/src`, `Unix/main_unix.cpp:5110,5267,5576,5879,5921`
  initializes SDL before early restore, loads RAM, initializes subsystems and
  checks compatibility. `machine/vm_snapshot.cpp:887-902,2334,2839-2877`
  hashes regions and disks. `Unix/vm_snapshot_runtime.cpp:1787-1819` maps
  eligible RAM privately or reads it. Preserve all integrity checks.
- The same runtime restores display mode, audio, ExtFS CNIDs and VRAM
  (1083-1178, 2039), and refuses save with open ExtFS handles (1310).
  `machine/newworld_machine.cpp:2330-2353` clears timers and loads OpenPIC
  and USB state. The engine timer starts at 1705 and prints success at
  2167-2180 **before** producer restart and agent reset at 2208-2223.
- `SheepStation/src-tauri/src/commands/snapshots.rs:615-709,753-795` prepares
  overlays, checks running instances and supervises restore. Give each worker
  its own VM ID, directory, prefs, NVRAM, run identity and disk leases.
  `core/src/native_launcher.rs:473-485` under SheepStation uses a per-directory
  RPC discovery file, while `Unix/rpc_server.cpp:3150-3176` names sockets by
  PID and unlinks stale discovery. Sharing a directory can break discovery.
  SDL removes the VNC port pref (`core/src/vm.rs:1675`). Disable network,
  redirects, extra listeners, automation and host integration for the first trial.

**SUSPECTED storage risk.** A FindFolder hook cannot cover direct paths.
`Unix/configure.ac:487,528-529` selects `MacOSX/extfs_macosx.cpp` when Carbon
is present. It uses named forks and xattrs with fallbacks (421-443, 963-1002).
Locking Unix sidecars alone misses that path, and separate renames of sidecar
files cannot commit data, resource fork and Finder metadata together. On APFS the
fork and metadata belong to the file, so one rename replaces all three
(**VERIFIED** on the host). Start with explicit document
import/export through one writer, version conflicts and permission rechecks.
Test interruption, stale RPC, revoked roots and conflicting saves. Keep clipboard
and Apple Events opt-in. Compose whole desktops before individual windows.

**UNRUN comparison.** Compare cold clone, paired restore and a prestarted idle
worker. Measure request, spawn, verification bytes, RAM setup, SDL/Metal first
present, device readiness, first app frame and host-observed response to input.
Charge warm-up work and idle memory separately. Report matched guest and host
work counts, faults, peak memory and indicative latency under the
[measurement rules](../../dev/HOW-WE-WORK.md#measuring). Reject stale frames
and timeouts. Do not select a design by wall time alone.

### 2.2 Optional Seamless Desktop Mode & High-DPI Platinum

**Seamless Mode already ships for one Mac at a time** (`seamless_regions.cpp`, View menu). The open
work is what happens with several Macs: whose menu bar shows, how windows interleave, who owns the
clipboard, and what a hung Mac's overlay does with clicks. The cheapest useful version keeps each Mac in
its own titled window and allows Seamless for the front Mac only. The rest of this section is research.

Building on the Mac OS 9 seamless window architecture survey in [`docs/UPSTREAM-LINEAGE-SYNC.md`](../../UPSTREAM-LINEAGE-SYNC.md) (`CurLayer` `0x0A90` / `MBSaveLoc` `0x0B5C` / `LMGetWindowList` `0x09D6` walked safely under `ns_xlate_hle_scope` Coherent VM-on):

- **Window-Server-Native Seamless Mode:** If the proposed compositor ships, test per-window backing buffers against occlusion and redraw. Test Blue offscreen replay separately. Keep desktop mode available without a compositor.
- **Two User-Selectable Presentation Modes:**
  1. **Unified Platinum Desktop (default):** Full SheepStation OS desktop inside SheepStation's SDL3/Metal window with crisp Retina/HiDPI rendering (FreeType-backed vector typography in `SheepOS Native` + validated letterbox/integer scaling from `#141` so menu bars never clip).
  2. **Seamless macOS Mode (opt-in):** Individual SheepStation OS windows appear alongside native macOS windows with accurate guest-coordinate pointer mapping (`<= 2` guest pixels).

### 2.3 Sandboxed Modern Platform Stack (Strict Out-of-Process Security)

Red-team security review (`RISKS-AND-RED-TEAM-LEDGER.md` §2) flagged that decoding untrusted video/audio bitstreams in-process inside `SheepShaver` creates host RCE risk, and exposing unrestricted host sockets to guest code creates `localhost`/RFC1918 SSRF risk. Every 9.6 modern host service therefore enforces strict process and network isolation:

| Subsystem | 1999 Stock 9.2.2 Limit | SheepStation OS 9.6 Upgrade | Mandatory Security & Fallback Boundary |
|---|---|---|---|
| **Networking & TLS (`SheepNet`)** | Open Transport IPv4 + ancient SSL; `SheepSSL` requires MITM CA | Clean-room **SheepNet TLS 1.3 + IPv6 + DoH** CFM library (Lane B) for 9.5/9.6 & modern apps; `SheepSSL` retained for legacy Netscape/IE5 | **Out-of-process egress-filtering proxy** blocking loopback (`127.0.0.0/8`, `::1`), RFC1918, link-local, cloud metadata, and other private ranges by default; explicit per-Mac opt-in. **It protects `SheepNet` callers only:** the ordinary NAT lets any guest program reach the local network. **Deferred by the maintainer on 31 December 2026** until an app needs it ([review](RISKS-AND-RED-TEAM-LEDGER.md#8-third-review-spike-wave-of-31-december-2026)) |
| **QuickTime & Media** | Cinepak/Sorenson/old MP3; no H.264/HEVC/AV1/AAC/Opus | Clean-room **QuickTime Component Manager (`'imdc'`/`'sdec'`) bridge** delegating decode to VideoToolbox / AudioToolbox / FFmpeg over validated page-by-page buffers | **Mandatory out-of-process Seatbelt-sandboxed media helper** (Lane A's spawn path with its own profile, no user files or network). VideoToolbox and AudioToolbox work there with a few named exceptions ([result](RISKS-AND-RED-TEAM-LEDGER.md#8-third-review-spike-wave-of-31-december-2026)); disable switch per component; stock Apple codecs remain fallback |
| **3D & Gaming** | Rage 128 Pro / OpenGL 1.2 / RAVE / DrawSprocket | Matured **Metal-backed Hosted OpenGL + RAVE + Game Sprockets** (`DrawSprocket`/`InputSprocket`/`SoundSprocket`) + matured **UnClassic `libkrun` + Venus 3D** once upstream Wayland/WebGL presentation stabilizes | Per-VM opt-in toggle; stock ATI Rage 128 Pro PM4 remains on `faithful` |
| **Audio** | 16-bit 44.1 kHz legacy Sound Manager mixing | Multi-stream low-latency **CoreAudio-backed Sound Manager / MP-safe mixer** unifying Classic, Native, Hybrid, and UnClassic PipeWire (`uc.audio`) | Automatic fallback to standard emulated audio device |
| **Filesystem** | 2 GiB legacy PB limits; HFS+ quirks | 64-bit `FSForkIO` in `SheepOS Native` + safe-unmount guards + optional QuickLook/Spotlight metadata sync for Shared Folders | Never exposes host paths outside explicitly shared roots |

### 2.4 Unified App Storefront & Full Snapshot Continuity

- **Unified `Software Center` / `Sheep Depot`:** One native Platinum storefront browsing, installing, updating, and removing all four app classes with clear trust/isolation badges:
  - **Classic / Sheep App** (host-signed `SheepPkg` v2)
  - **Protected `SheepOS Native` App** (host-signed `SheepPkg` v2, isolated)
  - **Hybrid App** (Lane A sandboxed Wasm + `'ShHM'`/`SHSG` v1 signature status)
  - **UnClassic App** (Linux Flatpak appliance)
- **Live Active Snapshot Continuity:** Graceful session pause/reconnect or clean re-launch for active UnClassic sessions on Hibernate/resume (conditional on separate idle-UnClassic and Hybrid/WebView replay qualification).

### 2.5 Optional Long-Term Horizon (Explicitly Deferred)

The 9.3 through 9.6 upgrades require the user's own Mac OS 9.2.2 installation.
A standalone system that boots without Apple media is outside this roadmap.
See the [scope decisions](RISKS-AND-RED-TEAM-LEDGER.md#4-honest-buildability-triage).

## 3. Verification & Acceptance Criteria (9.6 Gate Matrix)

| Gate | Test & Controls | Host-Observed Pass Criterion |
|---|---|---|
| **G96-1 Private workers** | Two isolated writable copies, separate IDs and discovery. Hang one while the other saves. Reopen each independently. | Verify distinct leases, sibling input response, persisted prefs and both forks, conflict refusal and clean sibling shutdown. Classify the faulted worker separately. |
| **G96-2: Seamless Desktop Fidelity** | Open Classic, Native, Hybrid 1.1, and UnClassic windows in Seamless Mode across Retina scaling changes | Zero clipped menu bars, zero occlusion artifacts, pointer accuracy `<= 2` guest pixels |
| **G96-3: Sandboxed Media & Egress Firewall** | Feed malformed `.mov` fuzz corpus to QuickTime helper + attempt `127.0.0.1`/RFC1918 connects via `SheepNet` | Malformed media never affects main `SheepShaver`, whether it fails in our helper (AAC, and H.264 stream and parameter-set parsing) or in Apple's decoder service (H.264 picture data), and playback falls back cleanly; all disallowed network destinations blocked |
| **G96-4: Full-Stack Hibernate/Snapshot** | Run Classic + Native + Hybrid 1.1 + WebView + UnClassic -> `Special -> Hibernate` -> resume **twice** in fresh processes | Clean save/resume/rehydrate, zero orphan helpers, zero leaked SHM fds, persisted `BootEpoch` has distinct durable reservations allowing gaps, pairwise-distinct `host_instance_id` (does not exist yet) & `NS_GUEST_AGENT_NONCE`. Qualify one service at a time |
