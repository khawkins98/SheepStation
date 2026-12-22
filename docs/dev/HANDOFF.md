# Handoff — pickup point
<!-- RIGHT-NOW-VERIFIED-AT: a1acf4dd71247e9d10e3fc97d68ac190f17425d3 -->
<!-- RIGHT-NOW-IMPORTED-FROM: c2c6b8bad426123ff94b6f193ad6ae47a6be905f d00040c9bf31d432a12403798cc24c6b9544e3b0 -->

> **Public baseline.** RC2 shipped on 18 December 2026; RC4 architecture consolidation (`#98`, `#154`)
> is integrated through `a1acf4dd` (`rc4-wave-4`). Older commit IDs missing from this history refer
> to the private archive.
>
> Fetch and check for changes since the latest stamp before acting on this frontier:
> ```
> git fetch && git log --oneline a1acf4dd71247e9d10e3fc97d68ac190f17425d3..origin/main
> ```
> `python3 tools/check_handoff_freshness.py` prints changes since the latest stamp.

## RIGHT NOW

- **Supported product path:** Universal **Mac OS 9.2.2** (`v02.28` ROM read from the user's own
  installer ISO) on Apple silicon macOS (`arm64`). Coherent Memory is the sole NewWorld memory
  model; Virtual Memory follows Mac OS's Memory control panel by default on `128`/`256`/`512`/
  `768 MiB` RAM (with `1024 MiB` VM-off), native NVRAM persists PRAM across restarts, and
  **Special → Restart** resets in place on the same PID.
- **RC4 architectural consolidation (`#98`, Waves 0-4 landed through `rc4-wave-4`):**
  - **Native Rust launcher & disk helpers (`#98` 1A-1B):** `SheepStation.app` spawns
    `SheepStation Machine.app` directly in Rust with kernel `flock` lease custody and native HFS+,
    APM, ATA driver, update, and shutdown helpers, retiring the ~39 MB bundled CPython runtime and
    `sheep -> ss-slot-boot.sh` stderr scraping from packaged `.app` bundles.
  - **Legacy prune & symlink collapse (`#98` 2A-2C):** Removed ~65k LOC of dead `dyngen`/x86/MIPS/
    Windows/NetBSD/X11/GTK/SDL1-2 code behind `archive/pre-legacy-prune`, collapsed all 104 `shared/`
    symlinks directly under `SheepShaver/src/`, and replaced the Linux SDL2 gate with SDL3.
  - **Diagnostic gating & probe cleanup (`#98` 3A-3B):** Retired orphaned/closed-campaign `NS_*`
    probes, moved guest-visible policy into `MachineConfigResolve()`, and gated retained diagnostics
    + dev RPCs under `#if NS_ENABLE_DIAGNOSTICS` (`0` in `SheepStation/tools/build-release.sh`).
  - **Monolith decomposition & CPU/thread contracts (`#98` 4A-4E):** Extracted `A64EmitContext` /
    split `ppc-jit.cpp` + `ppc-jit-fixtures.cpp`, encapsulated `CpuBootState` across warm Restart,
    completed `NewWorldMachine` device ownership + `main_unix.cpp` split, modularized `src-tauri`
    (`commands/`, `supervisor.rs`) and `SheepStation/src/` (`library/`, `wizard/`, `settings-window/`),
    and retired `pthread_cancel` teardown in `timer.cpp` / `serial_unix.cpp` alongside `#1952`,
    `#2041`, and `NS_USE_JIT=0` clean refusal/fallback.
  - **Test/Makefile hygiene & doc slimming (`#98` 5A-5E):** Replaced C++ source-text scrapers,
    moved `test-tools-ci`/`test-sheep` inventories to `SheepShaver/mk/*.txt`, separated
    `src/machine/tests/` and `SheepShaver/tools/{core,qemu_oracle,diagnostics,tests}/`, added
    `tools/gates.sh auto`, and split `CONTRIBUTING.md` / `HOW-WE-WORK.md` from
    `docs/dev/MAINTAINER-RUNBOOK.md`.
  - **Single-source schemas (`#98` 6A-6C):** Automated Rust/TS IPC codegen (`ts-rs`), backend-owned
    RAM/VM/Architecture DTOs, and declarative `tools/rpc_schema.json` -> C/Rust/Python codegen.
- **RC4 Guest-Driving API (`#154`, `#156`-`#163`):**
  - **Native console default (`#156`):** `resolve_console_transport()` defaults to `shm` (`RpcConsole`
    over owner-bound C2.0 RPC + `CONSOLE_FRAME` SHM), `vncdotool` test dependencies are retired, and
    `--without-vnc` is qualified on 9.2.2 x `v02.28`.
  - **Qualified read API (`#157`):** Typed `RpcClient` wrappers in Rust and Python share
    `tools/rpc_schema.json`, with `foreground-v1` and `processes:"census-v1"` qualified on
    `9.2.2 x v02.28` (`docs/dev/W1-READ-QUAL-922-RECEIPT.md`).
  - **Cooperative Guest Agent (`#158`, `#159`):** Background-only `SheepStation Agent` (creator
    `'NSGA'`, Guest Tools v14, unchecked by default) behind `'SHST'`/`'Baah'` handles allowlisted
    Apple Events (`open`, `quit`, `activate`, `list Finder windows`) via `RPC_METHOD_GUEST_AGENT_REQUEST`
    (`75`) only when armed per session (`NS_GUEST_AGENT_ARM=1` + nonce), tagged `guest-cooperative`
    and refused as gate verdicts (`test_gate_verdict_boundaries.py`, `#163`).
  - **In-app MCP server (`#160`, `#161`, `#162`):** Tauri-free Rust MCP core in
    `SheepStation/src-tauri/src/mcp/` (shared with `mcp-headless` and bundled `mcp-stdio-bridge`)
    ships off by default behind per-Mac **Allow automation (MCP)**, `0600` Unix socket, pairing
    tokens, per-capability consent (`share_screen` separate from `observe_ui`), user-input pause
    priority, audit log, revocation, and compile-time `mcp-dev-tools` exclusion.
- **Build and test entry points:** Run `SheepShaver/tools/core/sheep doctor` (`make -C SheepShaver doctor`)
  first. Offline gates: `tools/gates.sh auto`, `tools/gates.sh tools`,
  `make -C SheepShaver test-jit`, `make -C SheepShaver test-powerpc`, and `cd SheepStation && pnpm check`.

### 3 — What not to trust

- **Skipped or timed-out gates are `UNMEASURED`, not passing.** Never quote a figure or status
  without its arm (ROM, RAM, guest VM policy, medium, and commit SHA).
- **`PARK` / `PARK_LIVE` is not healthy on its own.** Always check `SCREEN-VERDICT-DSERR` /
  `DSErrCode [$AF0]` so undrawn system errors cannot pass as a clean desktop.
- **Guest Agent and MCP replies are cooperative, never a gate verdict.** Confirm effects with
  host-observed witnesses (`UI_SNAPSHOT`, `CONSOLE_FRAME`, `DSErrCode [$AF0]`); only
  `NS_TESTBENCH=1` nonce-bound `[SHEEPSTATION-TESTBENCH]` exit codes are an exception.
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
- `docs/dev/AGENT-CONTEXT.md`, `docs/dev/HOW-WE-WORK.md`, and `docs/dev/MAINTAINER-RUNBOOK.md` — standing probes, profiles, process, and maintainer runbook
- `CONTRIBUTING.md` — contributor quickstart, build/gate selection, and PR protocol
