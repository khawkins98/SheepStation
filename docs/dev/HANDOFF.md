# Handoff — pickup point
<!-- RIGHT-NOW-VERIFIED-AT: 4a7c42836011fde7a1392d2c003ed16affb4175e -->
<!-- RIGHT-NOW-IMPORTED-FROM: c2c6b8bad426123ff94b6f193ad6ae47a6be905f d00040c9bf31d432a12403798cc24c6b9544e3b0 -->

> **Public import.** RIGHT NOW reflects `origin/main` at
> `4a7c42836011fde7a1392d2c003ed16affb4175e` (PRs `#1`–`#110`).
> Commit IDs below that this history lacks name the private archive.

> **Current `origin/main` baseline: `4a7c4283` (`#110`, 2026-12-15).**
> Fetch and check for changes since the latest stamp before acting on this frontier:
> ```
> git fetch && git log --oneline 4a7c42836011fde7a1392d2c003ed16affb4175e..origin/main
> ```
> `python3 tools/check_handoff_freshness.py` prints changes since the latest stamp.

## RIGHT NOW

- **Supported product path:** Universal **Mac OS 9.2.2** (`v02.28` ROM read from the user's own
  installer ISO) on Apple silicon macOS (`arm64`). Coherent Memory is the sole NewWorld memory
  model (legacy Routed Memory is retired); Virtual Memory follows Mac OS's Memory control panel
  by default on 128/256/512 MiB RAM, native NVRAM persists PRAM across restarts, ATA disk setup
  refuses/upgrades stale drivers (`#75`, `#93`), whole-machine snapshots/Hibernate carry cross-build
  risk checks (`#50`, `#74`, `#106`), and **Special → Restart** resets in place without relaunching.
- **Native SDL3 Console, Seamless & GPLv2-compatible builds:** Running Macs open in the native
  macOS `SheepStation Machine.app` helper window (SDL3/Metal presentation with opt-in `L5`
  `IOSurface` upload `#107` and `32x32`/color cursors `#103`, live runtime Seamless/Coherence cutout
  toggle + menu-bar indicator `#105`/`#108`, compact toolbar/accessibility zoom `#101`, 4-way safe
  close and resize confirmations, `.sheepstation`/`.sheepvm`/disk drag-and-drop & `--open` `#91`,
  two-way Unicode clipboard, USB HID gamepad `#105`, and RPC/SHM frame capture `#99`–`#110`).
  Release bundles build `--without-vnc` (zero `libvncserver` or OpenSSL), isolate JIT + TCC
  permissions strictly to the helper via bottom-up signing (`#87`, `#109`), check Ed25519 update
  manifests (`#106`), and verify dependency licence closure in `package-release.py` (Developer ID
  notarisation `M3-4` deferred).
- **SheepSSL, Guest Tools, Media & Printing:** Statically linked GnuTLS 3.8.14-p1 + macOS
  `Network.framework` trust bridges modern port-443 `https://` (`#65`, `#80`/`#89`, `#90`).
  **Insert Guest Tools** mounts disc v8 (`#110`) with **Setup Guest Tools**, **Setup Webcam**,
  bounded `[SHEEPSTATION-SETTINGS]` version handshake (`#104`), and `[SHEEPSTATION-TESTBENCH]`
  reporting (`#89`). Opt-in per-Mac `.AppleSoundInput` mic (`#109`) and AVFoundation/`__test_pattern__`
  QuickTime `'vdig'` webcam (`#110`) are landed (`#11` live Sequence Grabber / iMovie 2 / physical
  camera testing open). Streaming PCM playback + pause clear + `'cmfa'` work (`#89`); compressed
  QuickTime `'QDM2'` audio remains silent. Direct CUPS host printing (`#104`) joins PDF printing.
- **CPU/JIT, Rage 128 & Hardening:** Public G4 `ppc-testresults.dat.bz2` oracle (`test-powerpc`
  0/2,240,066 Stage A+B `#87`/`#99`), pure-fraction AltiVec/FP ISA verifiers (`#102`), AltiVec
  `FE_TONEAREST` (`#99`), `stwcx.` XLATE/SMC/`fmadds`/`isync` fixes (`#87`), diamond self-loops &
  PM4 caches (`#94`, `#15`), APFS ExtFS & teardown hardening (`#89`, `#100`), Rage 128 Pro 3D/linear-Z
  parity (`#89`, `#102`, `#103`), and Linux Flatpak/AppImage recipes (`#106`) are on `main`.
- **Build and test entry points:** Run `SheepShaver/tools/sheep doctor` (`make -C SheepShaver doctor`)
  first. Offline suites need no Apple ROMs or OS media: `tools/gates.sh tools`,
  `make -C SheepShaver test-jit`, `make -C SheepShaver test-powerpc`, and `cd SheepStation && pnpm check`.
- **Near-term post-1.0 areas:** Live interactive `#11` webcam / iMovie 2 validation, compressed
  QuickTime audio (`'QDM2'`), multi-root live-mount ExtFS shared folders, `#15` follow-up CPU/JIT
  profiling under exclusive lease, `#98` launcher/`NS_*` retirement, and `M3-4` Apple notarisation.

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
