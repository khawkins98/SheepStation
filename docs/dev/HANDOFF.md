# Handoff — pickup point
<!-- RIGHT-NOW-VERIFIED-AT: f1d97ddbf278368b39158fcbdb721fcb076acb4f -->
<!-- RIGHT-NOW-IMPORTED-FROM: c2c6b8bad426123ff94b6f193ad6ae47a6be905f d00040c9bf31d432a12403798cc24c6b9544e3b0 -->

> **Public baseline.** RC2 shipped on 18 December 2026.
> This handoff covers main through `f1d97ddb` (#153). Older commit IDs missing from
> this history refer to the private archive.
>
> Fetch and check for changes since the latest stamp before acting on this frontier:
> ```
> git fetch && git log --oneline f1d97ddbf278368b39158fcbdb721fcb076acb4f..origin/main
> ```
> `python3 tools/check_handoff_freshness.py` prints changes since the latest stamp.

## RIGHT NOW

- **Supported product path:** Universal **Mac OS 9.2.2** (`v02.28` ROM read from the user's own
  installer ISO) on Apple silicon macOS (`arm64`). Coherent Memory is the sole NewWorld memory
  model (legacy Routed Memory is retired); Virtual Memory follows Mac OS's Memory control panel
  by default on `128`/`256`/`512`/`768 MiB` RAM, and **`1024 MiB`** is supported with VM off
  (`#125`), native NVRAM persists PRAM across restarts, ATA disk setup refuses/upgrades stale
  drivers (`#75`, `#93`), whole-machine snapshots/Hibernate carry cross-build risk checks (`#50`,
  `#74`, `#106`), `F_FULLFSYNC` + ATA `0xE7`/`0xEA` flush durability + preflight truncated-media
  bounds + localized OS 9 CD metadata (`'fld#'`/`'nfd#'`/`'itlc'`, Shift-JIS/Big5) + opt-in
  `NS_ATAPI_PACING` are landed (`#122`, `#125`), and **Special → Restart** resets in place.
- **Native SDL3 Console, Seamless & GPLv2-compatible builds:** Running Macs open in the native
  macOS `SheepStation Machine.app` helper window (SDL3/Metal presentation with opt-in `L5`
  `IOSurface` upload `#107`, presentation RGB gamma LUT + aspect-locked resize + fullscreen sync
  `#122`, console crop pixel packing `#124`, `32x32`/color cursors `#103`, live runtime
  Seamless/Coherence cutout toggle + menu-bar indicator `#105`/`#108`, compact toolbar/a11y zoom
  `#101`, 4-way safe close and resize confirmations, USB HID pointer convergence `#122` + Guest
  Tools `60 Hz` Direct Pointer `CursorDeviceMoveTo` `#125`, `1..100%` 4 ms CPU speed governor +
  `10 s` masked-DEC hang watchdog `#122`, `.sheepstation`/`.sheepvm`/disk drag-and-drop & `--open`
  `#91`, two-way Unicode clipboard, USB HID gamepad `#105`, and RPC/SHM frame capture `#99`–`#124`).
  Release bundles build `--without-vnc` (zero `libvncserver` or OpenSSL), isolate JIT + TCC
  permissions strictly to the helper via bottom-up signing (`#87`, `#109`), verify Ed25519 update
  manifests (`#106`), and enforce dependency licence closure in `package-release.py` (Developer ID
  notarisation `M3-4` deferred).
- **Guest Tools, UnClassic, Media & Printing:** Post-install onboarding offers Guest Tools and
  local software discs with interactive choice review and recoverable setup (`#120`, `#121`, `#123`).
  Guest Tools disc `v12` (`#125`) ships `tools_digest` upgrade detection, **Setup Guest Tools**,
  **Direct Pointer**, **Setup Webcam**, bounded `[SHEEPSTATION-SETTINGS]` handshake (`#104`),
  read-only host `ATI Graphics Accelerator` (`'vers' 1`) disabled/version inspection, opt-in
  clean-room **SheepStation Dock**, and `[SHEEPSTATION-TESTBENCH]` reporting (`#89`). UnClassic
  FE67 v3 runs Debian 13 ARM64 apps in Platinum Mac windows with unified Software Center/Finder
  artwork (`#116`, `#126`). KeyLargo Screamer/AWACS + DBDMA audio (`#113`), `.AppleSoundInput` mic
  (`#109`), AVFoundation/`__test_pattern__` QuickTime `'vdig'` webcam (`#110`), SheepSSL port-443
  HTTPS (`#65`, `#80`/`#89`, `#90`), multi-root live ExtFS mounts (`#114`), and direct CUPS host
  printing (`#104`) are on `main`; compressed QuickTime `'QDM2'` audio remains silent.
- **CPU/JIT, Rage 128 & Hardening:** Public G4 `ppc-testresults.dat.bz2` oracle (`test-powerpc`
  0/2,240,066 Stage A+B `#87`/`#99`), pure-fraction AltiVec/FP ISA verifiers (`#102`), AltiVec
  `FE_TONEAREST` (`#99`), `stwcx.` XLATE/SMC/`fmadds`/`isync` fixes (`#87`), diamond self-loops,
  `mftb` pairing + 25 MHz TB & direct-RAM PM4 2D fast-paths (`#94`, `#15`, `#115`), Rage 128 Pro
  2D/3D hardware acceleration verified in-guest by `RaveGlWitness.bin` (`#89`, `#102`, `#103`, `#122`),
  in-guest `IsaConformancePef` (`e2e-isa-conformance`) + multi-family fuzz shrinker + expanded SMC/IRQ
  tests (`#122`, `#125`), static `MMIOBus`/IPC boundary hardening (`#119`), sweep regression fixes
  (`#118`), and Linux Flatpak/AppImage recipes (`#106`) are on `main`.
- **Build and test entry points:** Run `SheepShaver/tools/sheep doctor` (`make -C SheepShaver doctor`)
  first. Offline suites need no Apple ROMs or OS media: `tools/gates.sh tools`,
  `make -C SheepShaver test-jit`, `make -C SheepShaver test-powerpc`, and `cd SheepStation && pnpm check`.
- **Pre-RC2 hardening and docs (2026-12-17/18):** project-review P0/P1 fixes for ExtFS restore,
  HLE spans, slirp, SheepSSL, snapshot compatibility, restart resets, disk, JIT wrap and Tauri
  concurrency (`#127`, `#129`, `#133`); `Cmd+Q` guard and async Tauri commands off the AppKit main
  thread, IPC type parity, 4096 x 2160 SHM frame caps and an honest `check:vocabulary` (`#128`,
  `#135`); **Help → Third-Party Acknowledgements…** (`#131`); print watcher rescans on `kevent`
  timeout (`#132`); Library **Open Mac** shutdown-recovery guidance for a lingering Network Time
  Error, bounded Console RPC admission and power-receipt epoch reset on generation reset
  (`#134`); and the `v1.0.0-rc.2` website, user docs and release notes (`#96`, `#136`). RC2 shipped after
  setup and documentation fixes (`#138`, `#139`).
- **RC3 preparation.** Since RC2, main includes the small-window display fix (`#141`),
  MacJapanese filename handling (`#142`), Exchange Disk import verification (`#143`),
  Guest Tools packaging and update checks (`#144`, `#145`), UnClassic recovery (`#146`)
  and snapshot fixes for shared folders, input, ATI scanout and disk driver reuse
  (`#148`, `#149`). The JIT now rejects unresolved forward branches (`#150`).
  New Macs use SheepStation Display with optional Hosted OpenGL Preview via Guest Tools 13
  (`#151`). The JIT adapts to floating-point mode changes (`#152`). See the
  [iMovie retest](../BENCHMARKS.md#december-21-imovie-retest).
  With guest VM on, mapped application code can return to the JIT after host calls
  (`#153`, on by default). See the [Quake III comparison](../BENCHMARKS.md#quake-iii-with-virtual-memory-on).
  Keep the [three performance experiments](OPTIMIZATION-STATUS.md#opt-in-decisions) off
  for release measurements. Packaged resume on a second Mac remains unmeasured. Use the
  [clean Mac checklist](RELEASE-CLEAN-MAC-TEST.md) for a browser download and an
  RC2 upgrade. Record any startup storage warning separately from early SIGTRAP exits.
- **Near-term post-1.0 areas:** `#11` physical webcam / iMovie 2 live check, `#2524` guest
  `Installer Engine` trap trace at `'fovr' -20157` `18+11` split
  ([`ISSUE-2524-BIG-SYSTEM-MORSELS-DIAGNOSIS.md`](ISSUE-2524-BIG-SYSTEM-MORSELS-DIAGNOSIS.md)),
  compressed QuickTime audio (`'QDM2'`), Rage 128 Pro next-tranche 3D (2nd TMU / `TOPOLOGY_EXPAND`),
  `#3` Bug Report summary copy, `#98` launcher/`NS_*` retirement, and `M3-4` Apple notarisation.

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
