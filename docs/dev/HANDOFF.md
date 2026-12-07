# Handoff — pickup point
<!-- RIGHT-NOW-VERIFIED-AT: b1926a181b2080d24c9709e1e9a63c10b79f3c54 -->
<!-- RIGHT-NOW-IMPORTED-FROM: c2c6b8bad426123ff94b6f193ad6ae47a6be905f d00040c9bf31d432a12403798cc24c6b9544e3b0 -->

> **Public import.** RIGHT NOW reflects the private development state at
> `c2c6b8bad426123ff94b6f193ad6ae47a6be905f`, imported in `b1926a181b2080d24c9709e1e9a63c10b79f3c54`.
> Commit IDs below that this history lacks name the private archive.

> **Initial public 1.0 baseline, verified against `d00040c9bf31d432a12403798cc24c6b9544e3b0` on 2026-12-07.**
> Fetch and check for changes since the latest stamp before acting on this frontier:
> ```
> git fetch && git log --oneline b1926a181b2080d24c9709e1e9a63c10b79f3c54..origin/main
> ```
> `python3 tools/check_handoff_freshness.py` prints changes since the latest stamp.

## RIGHT NOW

- **Supported product path:** Universal **Mac OS 9.2.2** (`v02.28` ROM read from the user's own
  installer ISO) on Apple silicon macOS (`arm64`). Coherent Memory is the sole NewWorld memory
  model (legacy Routed Memory is retired); Virtual Memory follows Mac OS's Memory control panel
  by default on 128/256/512 MiB RAM, native NVRAM persists PRAM across restarts, and
  **Special → Restart** resets in place without relaunching.
- **Native SDL3 Console and GPLv2-compatible builds:** Running Macs open in the native macOS
  `SheepStation Machine.app` helper window (SDL3/Metal presentation, compact native toolbar and
  menus, 4-way safe close confirmation, resize confirmation, drag-and-drop staging and Work Disk
  handover, two-way Unicode clipboard, and RPC/SHM frame capture for E2E). Release bundles build
  `--without-vnc` (zero `libvncserver` or OpenSSL), isolate the JIT entitlement to the helper app
  via bottom-up signing, and verify the full dependency licence closure in `package-release.py`.
- **SheepSSL and Guest Tools:** Statically linked GnuTLS 3.8.14-p1 (LGPLv2.1+) plus macOS
  `Network.framework` trust bridges modern port-443 `https://` for Netscape 4.77 and Internet
  Explorer 5 (Automatic/on by default in `--with-sheepssl` and release builds). **Insert Guest
  Tools** mounts the component-based disc with the **Setup Guest Tools** wizard, **Install
  Certificate**, **Classic Web Starter**, **Set Time Zone**, **Network Check**, **Shared Folder
  Helper**, and **Guest System Report**.
- **Networking, audio, CPU/JIT:** Outbound NAT + DHCP is on by default (Apple GMAC default,
  experimental paravirtual host-call Ethernet optional, optional VDE Bridge). Streaming PCM audio
  works; compressed QuickTime audio (such as `'QDM2'`) remains silent. Native AltiVec NEON
  translation and scalar PowerPC FP conformance fixes are live.
- **Build and test entry points:** Run `SheepShaver/tools/sheep doctor` (`make doctor`) first.
  Offline test suites need no Apple ROMs or OS media: `tools/gates.sh tools`,
  `make -C SheepShaver test-jit`, and `cd SheepStation && pnpm check`.
- **Near-term post-1.0 areas:** Multi-root live-mount ExtFS shared folders, compressed QuickTime
  audio (`'QDM2'`), VDE Bridge hardening, nested EmulOp follow-up measurements
  (`docs/dev/NESTED-EMULOP-AUDIT.md`), continued CPU/JIT dispatch thinning
  (`docs/planning/2026-11-12-CPU-DISPATCH-THINNING.md`), and Linux SDL3 packaging polish.

### 3 — What not to trust

- **Skipped or timed-out gates are `UNMEASURED`, not passing.** Never quote a figure or status
  without its arm (ROM, RAM, guest VM policy, medium, and commit SHA).
- **`PARK` / `PARK_LIVE` is not healthy on its own.** Always check `SCREEN-VERDICT-DSERR` /
  `DSErrCode [$AF0]` so undrawn system errors cannot pass as a clean desktop.
- **VM-on outcomes are medium-specific.** Quote exact medium and prefs; see
  `docs/dev/FALSIFICATION-LEDGER.md` for standing method limits and withdrawn claims.

## Background

This public repository starts from upstream SheepShaver lineage (`cebix/macemu` ->
`kanjitalk755/macemu` -> `rcarmo/macemu-jit`) plus one squashed import of the 1.0 SheepStation
source tree. Earlier campaign logs and full pre-1.0 development history (2026-06 to 2026-12) stay
whole in the private archive `khawkins98/NewSheep` (access on request).

Key standing guides in this repository:
- `README.md` and `SheepStation/README.md` — product overview, installation, and packaging
- `docs/README.md` — full documentation map
- `docs/dev/AGENT-CONTEXT.md` and `docs/dev/HOW-WE-WORK.md` — standing probes, profiles, and process
- `CONTRIBUTING.md` — build/gate selection, host lock, and PR protocol
