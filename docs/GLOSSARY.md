# Glossary for newcomers

> **Status:** Active · **Created:** 2026-10-19 · **Owner issue:** [#2527](https://github.com/khawkins98/NewSheep/issues/2527)
> **Why this doc exists:** the README, [GETTING-STARTED](GETTING-STARTED.md) and the tooling use
> project shorthand that a first-time reader cannot look up anywhere else. Each entry is a
> plain-language meaning plus a link to the page that owns the detail. Emulator internals
> (KDP, RDYQ, ECB and similar) are in the
> [internals glossary](newworld-boot/glossary-and-sources.md), which also explains
> [where to look up how Apple's ROM works](newworld-boot/glossary-and-sources.md#published-sources).

## Mac hardware and Mac OS

| Term | Meaning |
|---|---|
| **Classic Mac OS** | Apple's operating system before Mac OS X: System 7 through Mac OS 9.2.2. SheepStation runs it as guest software. |
| **Guest / host** | The guest is the emulated Mac and the Mac OS running in it. The host is your Apple Silicon Mac running macOS. |
| **PowerPC (PPC)** | The CPU family in the Macs that ran Mac OS 9. The guest's code is PowerPC; SheepStation translates it to ARM64. |
| **OldWorld / NewWorld** | Two generations of PowerPC Mac. OldWorld machines carry their ROM in hardware. NewWorld machines (iMac and later, 1998 onwards) load a `Mac OS ROM` file from the System Folder or install CD. Mac OS 9.2.2, the supported path, is NewWorld. |
| **Mac OS ROM** | The low-level Apple firmware and system code a Mac needs before Mac OS proper starts. SheepStation never ships one. For 9.2.2 the tools read it from your installer, so you do not need a separate ROM file. |
| **NanoKernel (NK)** | The small PowerPC kernel inside a NewWorld Mac OS ROM. It manages memory, exceptions and tasks underneath Mac OS. |
| **v02.28, v02.27, v02.24** | NanoKernel version numbers, used here as the name of a ROM family. **v02.28** is the ROM inside the universal Mac OS 9.2.2 installer: the supported pairing. v02.27 (Mac OS ROM 9.0.1) is a development and performance baseline. |
| **Universal 9.2.2 installer** | The Mac OS 9.2.2 install CD that boots many Mac models, as opposed to a model-specific restore CD. The accepted image and its checksum are on [INSTALLER-MEDIA](INSTALLER-MEDIA.md). |
| **APM, HFS** | Apple Partition Map, the disk partition scheme; and Hierarchical File System, the Mac OS 9 file system. |
| **ATA6, partition 6** | A disk image prepared like a Mac internal ATA hard disk, with its Mac OS volume at APM partition index 6, which is where the modeled machine looks for it. `sheep boot --media` accepts these. See the [launcher guide](../SheepShaver/tools/README.md). |
| **Bare volume** | A raw HFS volume with no partition map or driver. Automatic boots refuse it; use a prepared ATA6 disk. |
| **Finder, settled Finder** | The Mac OS desktop. "Settled" means boot has finished and the desktop stopped changing, which is what `make e2e` waits for. |
| **Virtual Memory (VM), VM-on / VM-off** | A Mac OS 9 setting (Memory control panel) that pages memory to disk. It is unrelated to "virtual machine". On the supported path (Mac OS 9.2.2, v02.28, Coherent Memory, 128/256/512 MiB) Mac OS's own setting decides by default ("guest-controlled", [#3451](https://github.com/khawkins98/NewSheep/issues/3451)); elsewhere the hybrid VM policy applies. |
| **Hybrid VM policy** | How SheepStation keeps guest Virtual Memory off outside the supported scope (64 MiB, other ROMs, New Classic), or when `NS_M18_GUEST_VM_OFF=1` asks for it. If Mac OS's saved setting asks for VM (or there is none, since Mac OS defaults to on), the request is declined through Mac OS's own "VM unavailable" exit, so the guest boots normally with VM off. Details: [I1897-VM-OFF-VMOFFERR](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1897-VM-OFF-VMOFFERR.md). |
| **Authentic shutdown** | Shutting down through Mac OS's own **Special → Shut Down**, which ends in a power-off command to the emulated Cuda chip (logged as Cuda POWERDOWN), rather than the host killing the process. |
| **Power key, Shut Down dialog** | SheepStation and the test harness shut a Mac down by pressing the emulated keyboard's Power key (ADB code `0x7f`); Mac OS shows its "Are you sure you want to shut down?" dialog and the emulator confirms it. This is still an authentic shutdown, because Mac OS itself ends in Cuda POWERDOWN. |
| **Quiet shutdown, `NS_QUIET_SHUTDOWN`** | Since [#2561](https://github.com/khawkins98/NewSheep/issues/2561) the emulator mutes its own audio output during automated Shut Down and Restart, from the Power-key press until the dialog clears or is abandoned, so the dialog's alert sound is not heard. The guest's sound settings and your own mute are never changed. `NS_QUIET_SHUTDOWN=0` keeps the beep; log lines are in [DIAGNOSTICS](../SheepShaver/docs/DIAGNOSTICS.md#machine-layer--mmio--devices). |
| **MicroBug, Command-Power NMI** | On ADB Macs, Command+Power is the "programmer's interrupt", a non-maskable interrupt (NMI). With no debugger installed, the ROM enters its built-in MicroBug debugger (a `>` prompt) and Mac OS stops responding. If the guest wrongly believes Command is held, the harness's Power press lands there instead of the Shut Down dialog ([#2502](https://github.com/khawkins98/NewSheep/issues/2502)). MicroBug clears the system error code `$AF0` on entry, so `$AF0=0000` does **not** show the guest is healthy here. Since [#2562](https://github.com/khawkins98/NewSheep/issues/2562) the emulator releases any modifier the guest thinks is held before pressing Power. |

## The project and its tools

| Term | Meaning |
|---|---|
| **SheepStation** | This project's one public name, for both the project and its macOS app, which manages virtual machines and runs the emulator for you ([README](../SheepStation/README.md)). The emulator inside is "the SheepStation engine": a SheepShaver descendant with an ARM64 JIT, focused on Mac OS 9.2.2 on Apple Silicon. It has no separate brand. Lineage: [UPSTREAM-LINEAGE-SYNC](UPSTREAM-LINEAGE-SYNC.md#lineage). |
| **NewSheep** | The project's internal codename. Names that predate SheepStation keep it on purpose: `NS_*` environment variables, `ns-*` tools, the private repository `khawkins98/NewSheep`, the `operation-newsheep` label, `docs/planning/newsheep/`, and older issues, PRs and history. They all mean SheepStation. |
| **SiliconSheep** | The app's earlier name, retired in December 2026 ([#3651](https://github.com/khawkins98/NewSheep/issues/3651)). Alpha releases up to v0.1.0-alpha.3 shipped as `SiliconSheep.app`, and some test and variable names keep it (`e2e-siliconsheep-*`, `NS_SILICONSHEEP_*`). |
| **SheepShaver** | The emulator this project forks. Its binary is `SheepShaver/src/Unix/SheepShaver`. |
| **Console** | SheepStation's window for one running Mac: its screen, input and runtime controls. |
| **Native console (`RpcConsole`)** | The default automated guest-driving transport (`shm`, `SheepShaver/e2e/sse2e/console_frame.py`): owner-bound C2.0 Unix-socket RPC (`INPUT_POINTER`/`INPUT_BUTTON`/`INPUT_KEY`) paired with `CONSOLE_FRAME` shared-memory frame capture, replacing `vncdotool` in Wave 4 (`#156`). |
| **Guest agent (`SheepStation Agent`)** | Opt-in background-only Mac OS 9 helper (`#159`, Guest Tools v14, creator `'NSGA'`) behind the `'SHST'`/`'Baah'` host guard. Polls `OP_DEBUG_STR` (`0xfe67`) when armed per session (`NS_GUEST_AGENT_ARM=1` + nonce) and executes allowlisted Apple Event verbs (`open`, `quit`, `activate`, `list Finder windows`). Replies are `guest-cooperative` convenience only and never gate verdicts. |
| **Capability tiers** | Three distinct trust levels for guest observation and control (`#154`): **host-observed read-only** (witness-grade memory/host reads), **host-initiated guest queries** (witness-grade only with nonce, guards, receipts, and named-arm qualification, e.g. `foreground-v1` / `census-v1`), and **guest-cooperative** (Guest Agent verbs, never a gate verdict), plus **dev-only** inspection tools compiled out of release builds. |
| **JIT, interpreter** | The JIT translates PowerPC code to ARM64 at run time and is the default. The interpreter runs one instruction at a time; `NS_USE_JIT=0` selects it, mostly for debugging. |
| **`sheep`** | The command-line launcher, `SheepShaver/tools/sheep`. `sheep doctor` checks readiness, `sheep boot` boots, `sheep profiles` lists recipes, `sheep resolve NAME` prints where an asset was found. |
| **`sheep doctor`** | The readiness report (`make doctor` from `SheepShaver/`). It checks the build, assets and test prerequisites and prints a remedy for each failure. |
| **Asset, logical asset name** | A proprietary file the tools need but the project cannot ship, such as an installer or ROM. Each has a short name in [`assets.toml`](../SheepShaver/tools/assets.toml): `iso-922` is the 9.2.2 installer, `rom-newworld-922` the v02.28 ROM extracted from it. |
| **Profile** | A named launch recipe (ROM, media, preferences, environment) that `sheep boot --profile NAME` uses. Most are advanced or diagnostic; a bare `sheep boot` picks the supported one for you. |
| **Prefs** | A SheepShaver preferences file. Your own is `~/.sheepshaver_prefs`; the tools generate separate prefs for their boots and never touch yours. |
| **HEAVY / LIGHT** | Two internal strategies for starting Mac OS's 68k emulator on NewWorld. HEAVY, which runs Apple's real code, is the default. You only meet these names in diagnostic profiles. |
| **Slot, lease** | The shared-host boot protocol: each diagnostic boot claims a numbered slot with its own logs and ports, recorded in a lease file, so concurrent boots do not collide. See [README-slots](../SheepShaver/tools/README-slots.md). |
| **Oracle** | A reference implementation used for comparison, usually QEMU booting the same media, to show what correct behaviour looks like. |
| **Release app, bundled engine** | `pnpm build:release` (in `SheepStation/`) makes a SheepStation `.app` that carries its own SheepShaver binary and libraries (the bundled, or built-in, engine), `mcp-stdio-bridge`, and licence notices, with native Rust launch/disk helpers and no bundled Python runtime, so it runs without a source checkout or Homebrew. `pnpm build` makes the development app, which uses the checkout's freshly built emulator. The release app is arm64-only and ad hoc signed, not notarised. See [Release app with a built-in engine](../SheepStation/DEVELOPMENT.md#release-app-with-a-built-in-engine) and the [clean-Mac test plan](dev/RELEASE-CLEAN-MAC-TEST.md). |
| **Private asset store** | The maintainer's private LFS repository holding backups of maintainer-only test disks and moved research material. Contributors never need it: the public tools and merge gates need only your own 9.2.2 installer. This repository records only which files are stored there ([maintainer media recipes](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/newsheep/MAINTAINER-MEDIA-RECIPES.md)). |

## Tests and evidence

| Term | Meaning |
|---|---|
| **Gate** | A check a change must pass before merge, run with `tools/gates.sh TIER` from the repository root. [CONTRIBUTING](../CONTRIBUTING.md#build-and-gate-selection) says which tier your change needs. |
| **`make test-jit`** | The differential JIT test: runs hundreds of PowerPC test vectors through the interpreter and the JIT and compares results. Expect `score=100`. Needs no Apple files. |
| **Product smoke** | `make e2e-smoke`: SheepStation typecheck, unit tests, Rust tests and a scripted tour of the app's windows. No guest boots. |
| **`make e2e`** | The supported-path lifecycle test: boot the 9.2.2 installer to a settled Finder and shut it down authentically. |
| **Golden path, golden journey** | The full first-user journey through SheepStation: create a VM, install Mac OS 9.2.2, use the Console, restart and close. Run with `tools/gates.sh golden`; it takes 10-20 minutes. |
| **Variation** | Any other `make e2e-*` target. It tests one advanced configuration and does not replace `make e2e` or the golden path. |
| **PASS, FAIL, UNMEASURED** | UNMEASURED means the check could not run, for example because an asset is missing; it never counts as a pass. The golden journey ends with one `GOLDEN-PATH:` line. `UNMEASURED host-desktop-locked stage=X` means the host screen was locked, so the app window could not be measured (unlock and rerun from that stage); `UNMEASURED load-confounded-shutdown stage=install` means an install-stage shutdown was still progressing when the wait ran out on a busy host (see below; rerun on a quieter host). See [TESTING](TESTING.md#test-tiers). |
| **Progress-aware shutdown wait** | How the e2e harness waits for an authentic Shut Down ([#2569](https://github.com/khawkins98/NewSheep/issues/2569)): after its base time limit (90 s, 120 s or the scenario's own) it keeps extending in 30 s steps, up to 300 s from the request, but only while the boot log shows new progress (not repeating heartbeats). `NS_E2E_SHUTDOWN_PROGRESS_CAP_S` changes the cap. Without the JIT the wait is the old fixed limit. Exact rules: [TESTING](TESTING.md) ("Shutdown wait"). |
| **Load-confounded shutdown** | The verdict `UNMEASURED: load-confounded shutdown`: the guest was still making progress at the 300 s cap **and** the host's 5-minute load average was above 4, so slow could not be told from stuck. Any other timeout is a FAIL, named `shutdown stalled` (no recent progress) or `slow shutdown`. How each runner reports it: [TESTING](TESTING.md) ("Shutdown wait"). |
| **VERIFIED, SUSPECTED** | Tags on a claim in a PR or issue: VERIFIED was measured, SUSPECTED was not yet. See [HOW-WE-WORK](dev/HOW-WE-WORK.md). |
| **Arm** | The configuration a result was measured under: ROM version, guest VM on or off, and boot medium. A result without its arm is not comparable. |
| **Witness** | A log line or artefact, recorded during the run, that shows the thing being claimed actually happened. |
| **Receipt** | A log line that records what the emulator or a tool observed, or which setting it used, usually tagged in square brackets such as `[POWER-RECEIPT]`. A missing receipt means unmeasured, not zero. |
| **`[POWER-RECEIPT]`, `microbug-nmi`** | A log line printed at each host Shut Down or Restart request, and again at intervals while that request stalls (no dialog yet, or confirmed but not powered down); a passing shutdown prints no follow-ups. It records the keys the guest thinks are held, a few low-memory flags, the front window and the current application. `verdict=microbug-nmi` means the Power press became a Command-Power NMI and the guest is at the MicroBug prompt; a missing receipt is not evidence against MicroBug. When it prints: [TESTING](TESTING.md) and [DIAGNOSTICS](../SheepShaver/docs/DIAGNOSTICS.md#machine-layer--mmio--devices). |
| **Installer exit evidence** | When the golden journey's installer run fails or is killed, it keeps the emulator's exit counters (`[TERM-DUMP]`) and an image of guest RAM with the install artifacts ([#2558](https://github.com/khawkins98/NewSheep/issues/2558)); a clean run deletes the image. The three later boots of the installed disk (post-Restart, mutated, restored) do the same per boot. `NS_E2E_INSTALL_FAILURE_EVIDENCE=0` turns this off. Details: [TESTING](TESTING.md). |
| **Fresh-element helpers** | SheepStation's WebView tests find a page element again by its selector on every try (`freshClick`, `waitForFreshDisplayed` and others in `SheepStation/test/webview/fresh-element.ts`), because the app redraws its page on every change. `pnpm check` rejects a raw `.click()` or `waitForDisplayed()` in the smoke, confirms and tour specs ([#2567](https://github.com/khawkins98/NewSheep/issues/2567)). |
| **PARK** | A screen verdict meaning the guest stopped making visible progress. It does not by itself mean the guest is healthy; see [AGENTS.md](../AGENTS.md#4-debugging). |
| **HANDOFF** | [`docs/dev/HANDOFF.md`](dev/HANDOFF.md): the maintainer's current engineering frontier. Not needed to build or run SheepStation. |
| **Softly deprecated** | Still available and best effort, but no longer the focus of defaults, optimisation or product testing. Applies to OldWorld and non-9.2.2 pairings. See the [support policy](newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy). |

## Emulator internals you may meet in the changelog

Plain meanings only; the linked records own the detail. You need these only if you work on the
emulator's memory model.

| Term | Meaning |
|---|---|
| **NK split, gap 1, gap 2** | **Retired ([#2871](https://github.com/khawkins98/NewSheep/issues/2871) Phase C).** Historical Routed Memory reconciliation for two address ranges (`[0x00eff000,0x01000000)` and `[0x01181000,0x01184000)`) superseded by Coherent Memory (`NS_M18_XLATE`). Design archive: [I1882-NK-WINDOW-DESIGN](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1882-NK-WINDOW-DESIGN.md). |
