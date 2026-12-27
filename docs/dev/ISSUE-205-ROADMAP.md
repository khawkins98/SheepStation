# Where should SheepStation hand work to the host?

26 December 2026 · [Issue 205](https://github.com/khawkins98/SheepStation/issues/205) · [Coordinator handoff](ISSUE-205-COORDINATOR.md) · [Original comparison](32SILICON-STUDY.md)

> **Historical planning snapshot (26 December 2026, Wave 1B/2A):** Superseded by closed
> [Issue #205](https://github.com/khawkins98/SheepStation/issues/205) (`origin/main` at
> `b769df5ed`) and follow-on tracking in
> [Issue #270](https://github.com/khawkins98/SheepStation/issues/270). Retained for Wave 1B/2A
> provenance; see [`docs/dev/HANDOFF.md`](HANDOFF.md) for current priorities.

**Keep Mac OS 9 in charge. Choose the handoff separately for each operation.**
The open question is whether handing work to the host earlier saves time
while preserving what applications see. The next deliverable is a breakdown
of one real replay, with a decision to try one change or leave it alone.

## How we got here

[32Silicon](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/docs/architecture.md)
loads an Intel application and binds its imports. [Ptolemy Optics](https://github.com/dadanobel/ptolemy/tree/38e560745a2ce1b018126b69d7e5e92f53a5f8ac/src/optics)
receives device commands after the guest driver runs. SheepStation can
observe a call earlier through a guest PowerPC library such as Hosted
OpenGL, leave a device path intact, or let QuickDraw decline an operation
and return control to the guest. The point of comparison is who still
owns the state when a call crosses that boundary.

The [ecosystem sweep](EMULATOR-RESEARCH-2026-12-26.md) added independent ideas
from forks, CPU tests and desktop integration. The [prototype waves](ISSUE-205-WAVES.md)
found real problems in test coverage and relative mouse input. Their
recommended order describes that work. It left graphics costs and native
calls unmeasured. Use this page for current priorities.

## Current status (updated 26 December 2026, Wave 1B and Wave 2A)

**No Wave 2 Hosted OpenGL runtime optimization has been implemented yet.** All runtime
optimization choices below remain queued behind maintainer go/no-go; Waves 2B and 2C are
queued.

### Landed and open PRs (`origin/main` at `76fa4987f`)

| PR | Status | Commit | Summary |
|---|---|---|---|
| [#207](https://github.com/khawkins98/SheepStation/pull/207) | Landed | `2ac760884` | SDL3 focus-loss hold release and input reset on restart |
| [#208](https://github.com/khawkins98/SheepStation/pull/208) | Landed | `f0bc9eac5` | JIT, transport, and app lifecycle contract tests |
| [#209](https://github.com/khawkins98/SheepStation/pull/209) | Landed | `d7d5910af` | Wave 1 readback, GL ABI, and Mixed-Mode contracts |
| [#210](https://github.com/khawkins98/SheepStation/pull/210) | Landed | `f9b7246ee` | Credits for issue #205 leads behind PRs #207, #208, and #209 |
| [#211](https://github.com/khawkins98/SheepStation/pull/211) | Landed | `8bc0a6294` | Storage, resource-fork, and `Rez` dependency contracts |
| [#212](https://github.com/khawkins98/SheepStation/pull/212) | Landed | `edcc55166` | Pending FP, loop-exit IRQ, and diagnostic PC tests |
| [#213](https://github.com/khawkins98/SheepStation/pull/213) | Open (CI green) | `268618a89` | `diag/205-selector-fault-pc`: guest PC in bogus selector fail-stops (awaiting maintainer sign-off) |
| [#214](https://github.com/khawkins98/SheepStation/pull/214) | Landed | `76fa4987f` | JIT, clock, ATI, and OpenGL regression series (includes live 9.2.2 `v02.28` ATI pixel witness `PASS`) |

PR #214 closed the live ATI witness gap: `newworld-ati-cursor-v0228` on a private clone of
`macos922-games-installed.dsk` with `NS_RTC_EPOCH=3879103029` (non-Saturday RTC seed to avoid
Mac OS 9.2.2's weekly Saturday-evening Software Update trigger) and `--native-nvram off`
passed with `journal passed=17 failed=0 interrupted=0`, `dserr=clean`, and `JIT-FASTPATH LIVE`.
Full receipts are in [Wave 1B and Wave 2A results](ISSUE-205-WAVES.md#wave-1b-quiet-host-quake-iii-profiling).

## Next decision

Wave 1B profiling on quiet-host Quake III `demo001` is complete (`diag/205-wave1b-profile` @
`efbf93989`, unmerged local branch; see [ISSUE-205-WAVES.md](ISSUE-205-WAVES.md#wave-1b-quiet-host-quake-iii-profiling)).
It cleanly rules out scalar GL bridge marshaling (`STOP`) and isolates three real targets
for maintainer go/no-go before Wave 2B/2C implementation begins:

1. **Scalar GL bridge dispatch/marshaling: `STOP`.** Uninstrumented `host_sample_off.txt`
   (`4,074` leaves) puts `gl_call` self at `22/249` = `8.8%` of `gl_call` (`0.54%` of the
   aligned window, ~`1.5%` of steady playback, ~`6.5 ns/call`). The `35.8 ns` `gl_bridge_ns`
   in `sampled1` was inner `steady_clock::now()` bracket overhead.
2. **Compiled vertex arrays + `glDrawElements` + per-draw page-cached `read_array`:
   recommended first runtime experiment (queued for Wave 2B, awaiting go/no-go).**
   `glArrayElement` + `glBegin` + `glEnd` account for `92.51%` of `20.32M` calls per
   1,088-swap replay because `OpenGLSpikeInitialize()` publishes `GL_EXTENSIONS = ""` and
   `gl_call` omits `glLockArraysEXT`/`glUnlockArraysEXT`. Enabling CVA removes ~18.4M
   `EMUL_OP` traps with zero scanout coherence risk and stacks orthogonally with GPU sync work.
3. **Synchronous `swap_win` GPU fence wait: conditional (queued for Wave 2B/2C, awaiting
   go/no-go).** Disassembly of SDL3 3.4.14 `_METAL_QueryFence` (`0x15975c`) proved an
   inverted boolean, so `100.0%` of `swap_win` fences (`47,185/47,185`) were still in-flight
   and blocked (`1,651.7 ms` / 1,088 swaps, `1,518 us/swap`, `max 12.195 ms`, `18.6-19.7%`
   playback wall). Cross-frame pipelining requires strict coherence gating (default-off opt-in
   with rollback switch) and must not rely on `SDL_QueryGPUFence` on SDL3 3.4.14 Metal.
4. **Release-build observer cleanup: separate non-GL win (queued for Wave 2B/2C, awaiting
   go/no-go).** Zero of the five hot functions in `ns_observers` (`399/4,074` = `9.79%` leaf
   CPU) carry `#if NS_ENABLE_DIAGNOSTICS`. Three of them (`172/4,074` = `4.22%` PPC thread
   CPU plus a 4 MiB hash table) still fire at full cost in `NS_ENABLE_DIAGNOSTICS=0` release
   builds.

Before any Wave 2 A/B benchmark claims single-digit `%` FPS gains, control or eliminate the
~8% bimodal shutdown-state confound observed in Wave 1B (`120.7-125.8 FPS` clean-shutdown
boots vs `129.0-135.0 FPS` delayed-shutdown boots).

## What remains of the original ideas

| Question | Evidence so far | Next test and stopping point |
|---|---|---|
| Can we trust graphics results? | PR [#214](https://github.com/khawkins98/SheepStation/pull/214) (`76fa4987f`) landed the regression series and passed the live 9.2.2 `v02.28` ATI pixel witness (`journal passed=17 failed=0 interrupted=0`, `dserr=clean`, `JIT-FASTPATH LIVE`, `--native-nvram off`, `NS_RTC_EPOCH=3879103029`). | Native NVRAM custody on ATI remains `UNMEASURED`; keep vendor assertions separated from portable Apple GL cases. |
| Can we shorten readback? | [Wave 1B](ISSUE-205-WAVES.md#wave-1b-quiet-host-quake-iii-profiling) measured `swap_win` fence waits at `1,651.7 ms` / 1,088 swaps (`1,518 us/swap`, `max 12.195 ms`, `18.6-19.7%` playback wall). SDL3 3.4.14 `_METAL_QueryFence` has an inverted boolean (`100.0%` of fences in-flight). | **Queued (no runtime change yet):** cross-frame double-buffered pipelining stays default-off behind scanout-coherence drain controls; never poll `SDL_QueryGPUFence` on SDL3 3.4.14 Metal. |
| Can we avoid pass breaks? | [Synthetic clears](32SILICON-STUDY.md) reduced nine flushes to one while increasing batches from nine to seventeen. Wave 1B found `gl_flush=0`, `flush_reuse=0`, and `gl_finish=0` in steady-state playback. | Only revisit if depth-only breaks recur on another workload; check depth visibility, masks, scissor, and preserved color. |
| Can we reduce call overhead safely? | Scalar GL bridge marshaling is ruled out (`STOP`: `gl_call` self `22/249` = `8.8%`, `0.54%` of window). Wave 2A found `GL_EXTENSIONS = ""` and missing `glLockArraysEXT`/`glUnlockArraysEXT` allowlist entries force Q3 into `glBegin`/`glArrayElement`/`glEnd` (`92.51%` of `20.32M` calls). | **Queued (no runtime change yet):** enable CVA + `glDrawElements` + per-draw page-cached `read_array` (zero scanout coherence risk); cap `glLockArraysEXT` `count <= kMaxVertices`. Keep mixed-mode callback checks scoped separately. |
| Should QuickDraw handle more shapes? | The decline counter combines fills and blits. The tiled pattern check only exercised contiguous synthetic storage. | Measure area and time by reason in Finder and a drawing app. Compare patterned fills with guest fallback only if costly. Preserve clipping, pattern origin and discontiguous mappings. Leave the size threshold alone meanwhile. |

## Keep the other work recoverable

- **Landed and open suites.** Regression suites landed in PRs [#207](https://github.com/khawkins98/SheepStation/pull/207) (`2ac760884`), [#208](https://github.com/khawkins98/SheepStation/pull/208) (`f0bc9eac5`), [#209](https://github.com/khawkins98/SheepStation/pull/209) (`d7d5910af`), [#210](https://github.com/khawkins98/SheepStation/pull/210) (`f9b7246ee`), [#211](https://github.com/khawkins98/SheepStation/pull/211) (`8bc0a6294`), [#212](https://github.com/khawkins98/SheepStation/pull/212) (`edcc55166`), and [#214](https://github.com/khawkins98/SheepStation/pull/214) (`76fa4987f`). PR [#213](https://github.com/khawkins98/SheepStation/pull/213) (`268618a89`, `diag/205-selector-fault-pc`) is open and CI-green, awaiting maintainer sign-off.
- **Wave 2B/2C queue (no runtime changes implemented).** After maintainer go/no-go: (a) CVA + `glDrawElements` + per-draw page-cached `read_array`, (b) `NS_ENABLE_DIAGNOSTICS=0` release cleanup for the three always-on observer hooks (`4.22%` PPC CPU + 4 MiB hash table), and (c) conditional `swap_win` pipelining behind default-off env toggle and coherence probes.
- **Product validation.** Local `spike/205-poll` at `6b023479` holds the
  [USB experiment](ISSUE-205-GUEST-INPUT.md#polling-interval-and-late-presses).
  Test physical capture at 2 ms against the current default, including idle CPU,
  release timing, reversals and capture loss. Keep defaults unchanged pending evidence.
- **Product idea.** If easier application launch becomes a priority, try a
  [SimpleText favorite](COMPATIBILITY-BRIDGES.md) in one already authorized
  running guest. Require independent foreground confirmation. This gives
  a way to test the application experience without building a new loader.
- **Discovery.** Keep the [repository inventory](emulator-inventory-2026-12-26.tsv)
  and [watchlist](EMULATOR-WATCHLIST.md) for provenance. Reopen a lead when a
  changed upstream implementation, measured cost or user report changes a decision.

At the end of each wave, update the affected row with the workload, evidence
link, decision and condition for reopening. Put detailed measurements in the
wave notes and mirror the current decision in issue 205. A new repository
belongs in the inventory until it changes one of these decisions.
