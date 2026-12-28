# Handoff — pickup point
<!-- RIGHT-NOW-VERIFIED-AT: 28a743057a0b523ec7c8b26812d06c143979b2a2 -->
<!-- RIGHT-NOW-IMPORTED-FROM: c2c6b8bad426123ff94b6f193ad6ae47a6be905f d00040c9bf31d432a12403798cc24c6b9544e3b0 -->

> **Public baseline.** RC3 was published on 21 December 2026 and is the current public release. RC4 is
> not tagged or published. At `28a743057` (`origin/main`), the `task` gate (`test-jit` 1520/1520),
> `observer-full` and `tools` passed on 28 December. Live guest checks for the RC4 tag are still to do.
> Older commit IDs missing from this history refer to the private archive.
>
> Fetch and check for changes since the latest stamp before acting on this frontier:
> ```
> git fetch && git log --oneline 28a743057a0b523ec7c8b26812d06c143979b2a2..origin/main
> ```
> `python3 tools/check_handoff_freshness.py` prints changes since the latest stamp.

## RIGHT NOW

- **Next: the RC4 tag.** Remaining, in order:
  1. Gate the final commit. The RC4 hardening PR that carries this update lands after the stamp, so the
     results above do not cover it. It adds Force Stop escalation, survival of an app crash,
     interrupted disk-mount recovery, MCP pause across reconnects, and closing the Settings window.
  2. Run the live checks in the [RC4 release checklist](MAINTAINER-RUNBOOK.md#7-rc4-release-checklist)
     on that commit. All are `UNMEASURED` there until run.
  3. The maintainer tags, publishes and deploys the website.

  A fresh full benchmark sweep is also pending; only CINEBENCH 2003 and cold boot have quiet-host
  cumulative Round 2 and 3 results ([BENCHMARKS](../BENCHMARKS.md#december-26-round-3-polish-and-cumulative-quiet-host-ab)).
- **Landed since `92fb5a154`:**
  - **CPU and JIT:** AltiVec rounding fix for Round 3B (`#206`), instruction-cache, alignment and
    page-straddle fixes (`#241`), and diagnostic observers compiled out of the release dispatcher (`#234`).
  - **Hardening:** engine, snapshot and virtual-hardware bounds (`#232`, `#240`), app IPC and storage
    leases (`#229`), and web view sinks and capabilities (`#237`).
  - **Features:** hosted OpenGL compiled vertex arrays (`#248`), guest-timed pointer gestures with MCP
    `input_gesture` (`#269`), and input release on focus loss and Restart (`#207`).
  - **Tests and tooling:** the `#205` regression and API-compatibility series (`#208`..`#268`), faster
    `test-jit` (`#238`, `#259`), shared compiler caches (`#236`, `#239`), and `NS_GATES_SHARED_MAX`
    now 2 (`#258`).
- **Supported product path:** Universal **Mac OS 9.2.2** (`v02.28` ROM read from the user's own
  installer ISO) on Apple silicon macOS (`arm64`). Coherent Memory is the sole NewWorld memory
  model; Virtual Memory follows Mac OS's Memory control panel by default on `128`/`256`/`512`/
  `768 MiB` RAM (with `1024 MiB` VM-off), native NVRAM persists PRAM across restarts, and
  **Special → Restart** resets in place on the same PID.
- **RC4 architectural consolidation (`#98`, Waves 0-5 + RC4 hardening through `f3e15c08`):**
  - **Native Rust launcher & disk helpers (`#98` 1A-1B):** `SheepStation.app` spawns
    `SheepStation Machine.app` directly in Rust with kernel `flock` lease custody (`ns_flock`
    `LOCK_SH` holder custody + refcounted same-PID inherit) and bounded native HFS+, APM, ATA
    driver, update, and shutdown helpers, retiring the ~39 MB bundled CPython runtime and
    `sheep -> ss-slot-boot.sh` stderr scraping from packaged `.app` bundles.
  - **Legacy prune & symlink collapse (`#98` 2A-2C):** Removed ~65k LOC of dead `dyngen`/x86/MIPS/
    Windows/NetBSD/X11/GTK/SDL1-2 code behind `archive/pre-legacy-prune`, collapsed all 101 `shared/`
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
  - **Test/Makefile hygiene & doc slimming (`#98` 5A-5E):** Retired closed-campaign source-text
    scrapers and `ns_source_shape.py` callers (`0` remaining users; `151/158` source-inspecting
    tool tests deferred; `tool-test-runner-backlog.json` `102 -> 60`),
    moved `test-tools-ci`/`test-sheep` inventories to `SheepShaver/mk/*.txt`, reorganized
    `src/machine/tests/` and `SheepShaver/tools/{core,qemu_oracle,diagnostics,tests}/`, added
    `tools/gates.sh auto`, and slimmed `CONTRIBUTING.md` / `docs/dev/HOW-WE-WORK.md` vs
    `docs/dev/MAINTAINER-RUNBOOK.md`.
  - **Single-source schemas (`#98` 6A-6C):** Automated Rust/TS IPC codegen (`ipc_codegen.rs`), backend-owned
    RAM/VM/Architecture DTOs, and declarative `tools/rpc_schema.json` -> C/Rust/Python codegen.
- **RC4 Guest-Driving API & Wave 5 Hardening (`#154`, `#156`-`#163`, `f3e15c08`):**
  - **Native console default (`#156`):** `resolve_console_transport()` defaults to `shm` (`RpcConsole`
    over owner-bound C2.0 RPC + `CONSOLE_FRAME` SHM), `vncdotool` test dependencies are retired, and
    `--without-vnc` is qualified on 9.2.2 x `v02.28` (`docs/dev/W4-VNC-RETIRE-RECEIPT.md`).
  - **Qualified read API (`#157`):** Typed `RpcClient` wrappers in Rust and Python share
    `tools/rpc_schema.json`, with `foreground-v1` and `processes:"census-v1"` qualified on
    `9.2.2 x v02.28` (`docs/dev/W1-READ-QUAL-922-RECEIPT.md`).
  - **Cooperative Guest Agent (`#158`, `#159`):** C2 retro68 background-only `SheepStation Agent`
    (creator `'NSGA'` / `'NSGT'`, Guest Tools v14, unchecked by default) behind VM-safe `0xfe67`
    bridge (`RPC_METHOD_GUEST_AGENT_REQUEST` `75`) and `'SHST'`/`'Baah'` handles allowlisted Apple
    Events (`open`, `quit`, `activate`, `list Finder windows`) only when armed per session
    (`NS_GUEST_AGENT_ARM=1` + nonce), tagged `guest-cooperative` and refused as gate verdicts
    (`test_gate_verdict_boundaries.py`, `#163`; `docs/dev/W4-GUEST-AGENT-C2-RECEIPT.md`).
  - **In-app MCP server & Wave 5 wire-up (`#160`, `#161`, `#162`):** Tauri-free Rust MCP server in
    `SheepStation/core/src/mcp/` (`0600` UDS + bundled `mcp-stdio-bridge` + `mcp-headless`)
    ships with Q1-Q3 defaults (off by default behind per-Mac **Allow automation (MCP)**, pairing
    tokens, Settings UI with per-capability consent keeping `share_screen` separate from
    `observe_ui`, audit log, revocation, and compile-time `mcp-dev-tools` exclusion). Wave 5 wired
    C2 guest-agent verbs (`docs/dev/W5-MCP-LIVE-RECEIPT.md`), physical `UserInputObserved` pause
    end-to-end, `mcp-stdio-bridge` socket-EOF exit, `kClocks v2` desktop-readiness restore across
    `NS_RESTORE_SNAPSHOT`, and `SlotRunner` PGID teardown.
- **Round 2 (`78e8229b4` / `#192`, gated `b1daca9ec` / `7b03bd5e`; A/B on `bb2fae126a` / `86fae0c5`), Round 3A (`0e624980b` / `#196`), and Round 3B (`92fb5a154` / `#204`) AArch64 JIT optimizations (`VERIFIED`):**
  - Round 2 default ON (`=0` rollback): `NS_JIT_SELF_LOOP_SEGMENTED`, `NS_JIT_SIGNED_UPDATE_DIRECT`,
    and `NS_JIT_REV_CANCEL`; `NS_JIT_EXIT_CENSUS=1` `TBZ imm14` overflow fixed and Track C (`#179`)
    closed (`1512/1512` `run.sh`).
  - Round 3A (`#196`, default ON, `=0` rollback) and JIT/runtime hardening (`#197`..`#202`,
    `1032d1199`): `NS_JIT_XLATE_STRADDLE` (Track 3.4, eliminates `straddle_ram_wide` slow exits
    `-100.00%`) and `NS_JIT_SELF_LOOP_SINK_CR_MEM` (Track 3.2, sinks CR on XLATE `mem_before_cr`
    loops via `0x50000000` sentinel); `NS_JIT_PIN_R1_R2` removed after `18/18` negative A/B
    (`ri_instructions` regressions), keeping the 2 Wave 2A soundness fixes, plus `#197`
    split-value preservation (`emit_flush_rc_pending` cached/unmapped `rev_rT` repair) and
    short-branch bounding (`jit_cold_tbz_near_limit` + `xl_cold_fits`), `#198` graphics/host I/O
    bounds, `#199` automation/resize prompt control, `#200` CI host/packaging validation, `#201`
    UnClassic supervision/machine-state reset, and `#202` ecosystem review docs.
  - Round 3B (`perf/jit-round3b`, default ON, `=0` rollback): `NS_JIT_SAME_PAGE_EBB` (Track 3.3,
    `K=4` same-page non-loop EBBs with 3-way compare fusion, compile-entry signature anchor stop
    guard, and deferred cold tails after `TBZ` bounds; pre-`#197` tip `fbfd4f2c8` passed Gate 1
    `15/15` + plain `test-jit` `1512/1512` `score=100` + `13/13` switches + `16/16` PASS
    `C,T,C,T` A/B on `9.2.2 x v02.28 x VM-on`, `load5=3.86..5.01` `ACCEPTED-HIGH/INVADED` except
    MacBench 5 Run 1 pre `3.98 PASS`: Cold Boot `-2.94%` `ready_ri_instructions` / `-7.93%`
    `ready_wall_s`, CINEBENCH `-4.12%` `render_ri_instructions` / `+1.53%` `CB-CPU`, MacBench 5
    `+2.26%` Processor / `+1.77%` Graphics / `+2.00%` CD-ROM / `-0.51%` Disk / `-2.14%`
    `suite_ri_instructions`, Photoshop `-0.02%` / `+1.82%` `filter_s` with zero extra flushes;
    merged onto `1032d1199`). See `docs/dev/DOOM-CPU-JIT-OPTIMIZATIONS.md`,
    `docs/dev/OPTIMIZATION-STATUS.md`, and `docs/BENCHMARKS.md`.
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
