# Issue 205 prototype results

[Current priorities and open decisions](ISSUE-205-ROADMAP.md)

December 26, 2026. Eight local patches against `48d0daea7` cover eight ideas in
[the emulator roundup](https://github.com/khawkins98/SheepStation/issues/205).
The [research index](EMULATOR-RESEARCH-2026-12-26.md) covers the other projects.
Prioritize tests that can detect a known bad result before changing emulator behavior.

The [live guest follow-up](ISSUE-205-GUEST-INPUT.md) supersedes the
device-only assessment for USB. It confirms the guest error and shows why
the first queue prototype should remain experimental.

## Wave 1. Establish what fails

1. **PowerPC rotate fixtures** (patch 01). Keep the original instructions as controls.
   On input `ABCDEF01`, the corrected halfword swap yields `EF01ABCD` and the
   wrapping mask yields `A0000001`. The old masks yield `EF010000` and
   `ABCD0000`. Check the expected result independently of agreement between
   engines. Include CR0 and both directions of the immediate conditional branch.
2. **ATI journal** (02). The old reader accepted 79 inconsistent variants of a
   synthetic 17-record pass. The new reader rejects all 79, all 34 incomplete
   variants and 12 extra corruptions. The clean and boundary controls pass.
   The guest alone checks the GL mean because it does not serialize that value.
   This was offline. No ATI guest run or rendering change.
3. **Fault recovery** (03). A store uses the old base as data. Check the
   protection fault, saved PC, unchanged base and guarded memory. Repair the
   page permission, invalidate cached translations and execute guest `rfi`
   on the same CPU. Both `stwu` and `stwux` leave the old value at the
   destination and update the base correctly. Four fast-hit and cold-flush
   combinations passed 13 cases each, plus 13 straddle cases. Identical
   repeated writes would be invisible here. Count writes before closing
   that part of the issue.
4. **Relative mouse input** (04). In software ADB the first down event for
   a 600 by 400 move and tap could arrive at (63,63) or (511,400). All six
   ordering cases failed before and passed after attaching preceding motion
   to each button edge. The tests cover taps and two drag sequences at both
   packet widths. At capacity, preserve 32 edges and converge to the final
   button state. Intermediate overflow taps can be lost. Restart, mode
   changes, callback arrivals, absolute settling and sanitizer checks passed.
   Four hardware controls retain the existing clamp. All four optional
   `NS_ADB_CARRY_EXCESS=1` cases remain red. Default USB input is untouched.
   Verify the guest receives a single destination click before shipping.

## Wave 2. Challenge the checks

- **CR0 consumption** (01). Vary whether the following instruction consumes
  or replaces CR0. A store and reload exposes the branch outcome. Across
  eight rotate and condition cases on two engines, all 16 wrong-mask or
  removed-store controls were detected. These tests establish visible
  behavior only. They do not prove an optimization ran.
- **Hosted OpenGL** (05). The Retro68 probe draws 1,100 times per frame
  using 300 textures. It checks the final writer at 256 points in a 128 by
  128 offscreen GWorld after each swap. Frame two shifts texture selection by
  53. Independent host replay found 256 mismatches for a stale frame in
  either direction and one for one incorrect cell.
  A private clone of the W4 quake-control disk ran Mac OS 9.2.2, ROM
  v02.28, SheepStation Display, shared-memory console and guest-controlled
  VM started. The guest reported zero mismatches in both frames. Metal
  reported two swaps and zero rejects. Shutdown was clean with no DSErr.
  Probe SHA-256 `054a7fdf51ba87a5cad8b08347451263e849f16d9106b6612140f85e815a2cff`.
  A second private clone used an intentionally wrong texture on draw 1,100
  of frame two. The host still reported two swaps and zero rejects. Guest
  checks found zero bad cells then exactly one, and the runner rejected the
  run. This demonstrates why host swap counts alone miss rendering errors.

## Wave 3. Test the assumptions behind the priorities

- **Carry chains** (06). An independent integer model checks r0, r3, r4,
  XER CA/OV/SO and CR0 after every prefix of a four-operation chain.
  Both engines passed 600 cases each. Replacing extended addition with
  carry-producing addition that ignores carry-in failed 326 on each.
  These deterministic operand and alias cases leave high register pressure
  and broader random inputs open.
- **Timebase** (07). The real virtual clock with a deterministic 25 MHz
  time source crossed the low-word boundary before and after the lower
  read. All 91 standalone checks passed, including five new ones. A stale
  upper word produced a torn value as intended. The test models the guest
  retry loop. Driving the generated PPC code across a forced wrap remains open.
- **Two windows** (05). The same prepared medium, display, VM and ROM
  passed four swaps and returned cleanly to shutdown. Hosted GL permits one
  context per connection. Rebind it to two visible windows with the other
  QuickDraw port current. Read back both after each pair of swaps. Red and
  green became blue and yellow. Deliberately exchanging read ports on the
  second frame returned yellow in place of blue and failed the guest check,
  even with all four swaps accepted. This covers one context across windows.
- **Captured USB input** (08). This is the first runtime change to pursue.
  Normal NewWorld 9.2.2 uses USB after enumeration. The relative producer
  accumulates motion separately from button transitions. A tap after a 600
  by 400 move reported down at (127,127) and up at (254,254). The proposed
  change records how much motion precedes each transition and drains it
  under the previous button state. The same tap now produces five movement
  reports followed by down and up. Absolute correction retains its own policy.

### What the USB fix costs

All positions below are sums of device reports. Mac OS can accelerate the
pointer. These tests cannot establish the resulting Finder coordinates.

| Synthetic input, 10,000 streams per row | Baseline misplaced edges | Prototype misplaced edges | Baseline / prototype reports |
|---|---:|---:|---:|
| Mixed movements, polls and up to eight transitions | 74,237 / 76,553 | 0 / 76,553 | 217,197 / 475,732 |
| Paced movements up to 12 units per axis | 0 / 80,000 | 0 / 80,000 | 199,822 / 239,742 |
| Paced movements up to 80 units per axis | 0 / 80,000 | 0 / 80,000 | 199,998 / 239,996 |
| Paced movements up to 600 units per axis | 43,402 / 80,000 | 0 / 80,000 | 454,902 / 580,347 |

These inputs deliberately combine motion and clicks. They do not estimate
failure rates in normal use. In the paced 600-unit arm, the 95th percentile
delay increased from one poll to six. A 5,163-unit drag could delay release by
41 additional polls, or 410 ms at 100 Hz. This is a calculation, not a timing
measurement. The queue retains eight relative positions. Overflow preserves
final button state but loses intermediate transitions. A mode switch retires
the old positions. Queued edges may still coincide with later movement.

The standalone HID, pointer convergence, queue, OHCI DMA retry and device
state tests passed. State block UHM0 stays at version 1 unless relative
positions are pending. A version 2 block requires a new reader. Review that
compatibility cost before changing the product. The first three waves measured device reports only. See the live guest
follow-up for the subsequent USB builds and guest runs.

## Recommended order

1. Review patches 01 and 02 independently. Both address known test blind
   spots. Review 03 for final-state coverage and 05 for live GL regression
   coverage. Keep the CPU and graphics implementations unchanged.
2. Follow the guest RPC comparison with physical capture testing on 9.2.2. Observe
   guest mouse-down, StillDown and release, plus the time between physical
   release and guest release. Repeat with an absolute pointer, reversals,
   capture changes and overflow. Consider a separate control that combines
   the final motion report with the transition only if guest ordering is
   established. Defer 04 until a supported route needs it.
3. Extend 06 under register pressure and 07 with a scripted clock through
   the PPC read paths. No evidence here warrants a new CPU or GPU backend.

## Verification scope

The eight patches applied together to a temporary index at the stated base
and passed the whitespace check. They were tested in separate worktrees.
A combined build has not been run.

- Patches 01 to 03 passed the machine suite and 1,520 of 1,520 plain JIT
  vectors. The instruction-count comparison had five declared exclusions
  and no unexpected differences. A separate PowerPC run passed 2,240,066
  cases per engine before the final indexed-offset fixture refinement.
  The task gate failed in the offline runner cleanup test when it read an
  empty PID file. The focused test passed unchanged. Repeating the offline
  suite yielded 5,283 passed and 28 skipped. The host integration suite
  passed 33 tests. These reruns do not replace the original gate receipt.
- Patch 04 passed all 14 individual observer steps, including 1,512 JIT
  vectors, 5,283 offline tests with 28 skips and 33 host tests. The overall
  result is **UNMEASURED**. The restart test changed after the gate began,
  so its source identity check correctly declined certification. Repeating
  the focused ADB and three restart tests on the final files passed.
- Patches 05 to 08 have only the focused evidence described above. Run
  fresh gates on any selected final patch set before merging.

## Combined review branch, December 26

The later clean branch `review/205-regressions` at `c815a1276` combines
the checks from 01, 02, 03, 05, 06 and 07 in seven commits. It excludes
both device changes. This branch passed all eight local task gates,
including 1,520 JIT vectors, 5,283 offline tests with 28 skips and 33
host integration tests. The portable and ROM plan checks are left to CI.
The 91 clock checks, 600 carry cases per engine, 16 negative controls and
ten ATI and Hosted GL journal tests also passed on this branch. The guest
input experiment remains separate and has focused validation only.

## Review follow-up

The 12-commit review series at `b572b4ede` now runs the carry model in
`test-jit` and verifies that all ten rotate and CR0 sequences complete on
the native route. The journal checks reject contradictory lifecycle and
geometry records. The Hosted OpenGL verifier accepted captured textured,
front-buffer, grid and paired-window journals and rejected both the wrong
grid cell and swapped reads. CI path filters include verifier-only edits.

The first observer run found two unbounded subprocess calls in the grid
test. After bounding compilation and execution, the full local
`task-observer` gate passed 15/15. It ran 3,167 tool tests (16 subcases
skipped), 1,520 JIT vectors, 600 carry cases per engine, 5,283 offline
tests (28 skipped) and 33 host integration tests. The machine suite
reported five advisory failure lines including the MAP_JIT remap probe.
Remote CI, portable and ROM plan checks remain unmeasured.

The independent [USB comparison](ISSUE-205-GUEST-INPUT.md#polling-interval-and-late-presses)
at `6b023479` has focused checks only. Take the 2 ms setting to physical
capture first. Keep both device changes out of the regression series.

## Landed PRs through 26 December 2026 (`origin/main` at `76fa4987f`)

| PR | Status | Commit | Notes |
|---|---|---|---|
| [#207](https://github.com/khawkins98/SheepStation/pull/207) | Landed | `2ac760884` | Focus-loss hold release and input reset on restart |
| [#208](https://github.com/khawkins98/SheepStation/pull/208) | Landed | `f0bc9eac5` | JIT, transport, and app lifecycle contract tests |
| [#209](https://github.com/khawkins98/SheepStation/pull/209) | Landed | `d7d5910af` | Wave 1 readback, GL ABI, and Mixed-Mode contracts |
| [#210](https://github.com/khawkins98/SheepStation/pull/210) | Landed | `f9b7246ee` | Credits for issue #205 leads behind PRs #207, #208, and #209 |
| [#211](https://github.com/khawkins98/SheepStation/pull/211) | Landed | `8bc0a6294` | Storage, resource-fork, and `Rez` dependency contracts |
| [#212](https://github.com/khawkins98/SheepStation/pull/212) | Landed | `edcc55166` | Pending FP, loop-exit IRQ, and diagnostic PC tests |
| [#213](https://github.com/khawkins98/SheepStation/pull/213) | Open (CI green) | `268618a89` | `diag/205-selector-fault-pc`: guest PC in bogus selector fail-stops (awaiting maintainer sign-off) |
| [#214](https://github.com/khawkins98/SheepStation/pull/214) | Landed | `76fa4987f` | Regression series; live 9.2.2 `v02.28` ATI pixel witness `PASS` |

PR #214 live ATI pixel witness receipt (`newworld-ati-cursor-v0228`, private APFS clone of
`macos922-games-installed.dsk`, `--native-nvram off`, `NS_RTC_EPOCH=3879103029` to avoid the
weekly Saturday-evening Software Update trigger, `binary_sha256=482ef1c2088fa61dee51b491badefe8c523fee5c047059d073ca1ca01bc7cd45`):
`PASS`, `rom=v02.28`, `osVersion=0x0922 (9.2.2)`, `vm=vm-on(guest-controlled, started)`,
`journal passed=17 failed=0 interrupted=0`, `dserr=clean`, `JIT-FASTPATH LIVE`
(`probe hits: 756,856,140`). Native NVRAM custody on ATI remains `UNMEASURED`.

## Wave 1B quiet-host Quake III profiling

**No Wave 2 Hosted OpenGL runtime optimization has been implemented yet.** Waves 2B and 2C
remain queued behind maintainer go/no-go.

Artifacts: `/Users/Shared/macemu/dumps/2026-12-26-issue205-wave1b/{SUMMARY.md,samples.csv,summary.json,loadgate.log,host_sample_off.txt}`
(local unmerged branch `diag/205-wave1b-profile` @ `efbf93989`, base `f9b7246ee`, binary
`sha256=3d697986d670601a1de644bfff41ab8ddeebfe4d2d11c87ebd44e21d26ac7493`,
`build_id=macho-loaded-v1:20f860f954089854cacf54293d92bcf13973cdbd81515a96c6e6f6d52ea106db`).

### Paired arms and bimodal shutdown confound

All 4 retained paired arms passed `ns-loadgate.sh` (`QUIET`, `load5 <= 4.0`, `1,346` frames,
`1,088` middle swaps, `dserr=clean`, `rejected=0`, `unknown=0`):

| Arm | `load5` max (`during` / `any`) | Timed FPS (`timed1..3`) | Shutdown regime |
|---|---|---|---|
| `off1` (`OFF`) | `3.84` / `3.84` | `125.8 / 120.7 / 121.8` | Clean shutdown |
| `counts1` (`counts`) | `3.70` / `3.70` | `131.0 / 133.6 / 130.5` | Delayed (`Software Update Engine`) |
| `sampled1` (`sampled`) | `3.56` / `3.56` | `129.9 / 131.7 / 129.9` | Delayed (`Software Update Engine`) |
| `off2` (`OFF`) | `3.26` / `3.38` | `123.7 / 123.8 / 121.2` | Clean shutdown |

Across all 7 boots (including 3 archived voids: `void-off1-1` `INVADED max=4.14`,
`void-shutdown-off1-1` `QUIET max=3.89`, `void-shutdown-counts1-2` `during QUIET max=3.93`,
`any max=4.06`), a 7/7 bimodal shutdown split appeared: clean-shutdown boots ran
`120.7-125.8 FPS`, while delayed-shutdown boots (`Software Update Engine` Saturday-evening
weekly trigger) ran ~8% faster (`129.0-135.0 FPS`) regardless of `load5`.

- Confounded primary medians (`samples[1:4]`): `OFF` `122.75 FPS` (`8.147 ms`), `counts1`
  `131.00 FPS` (`+6.72%`), `sampled1` `129.90 FPS` (`+5.82%`).
- Same-regime delayed-shutdown comparison vs `void-shutdown-off1-1` (`QUIET`, `133.00 FPS`,
  `7.519 ms`): `counts1` **`-1.50%` FPS (`+1.53%` ms)**, `sampled1` **`-2.33%` FPS (`+2.39%` ms)**.
- Missing controls (`UNMEASURED`): `rusage.ri_instructions` is not collected by `origin/main`'s
  `run_quake3_demo.py`; `counts1` and `sampled1` timed out in shutdown before `exit_proc`
  printed `dcache.ir1_hits` / `[JIT-FASTPATH] when=exit` (both verified on `off1` and `off2`).

### Scalar GL bridge ruled out (`STOP`)

Uninstrumented `host_sample_off.txt` (`4,074` leaves on PPC thread `Thread_405408674`, aligned
to ~7.4 s map load plus ~2.6 s active `demo001` playback) matches `sampled1` internally to
`0.33 pp`: `METAL_WaitForFences / present_window` = `239/281` (`85.05%`) vs
`swap_win_wait / mid_readback_ms` = `1,651.68/1,949.48` (`84.72%`).

- `gl_call` self is only `22/249` = `8.8%` of inclusive `gl_call` (`0.54%` of the aligned
  window, ~`1.5%` of steady playback, ~`6.5 ns/call`).
- `sampled1`'s `35.75 ns/call` `gl_bridge_ns` was dominated by the inner `steady_clock::now()`
  bracket. Scalar GL bridge marshaling is **STOP / do not target**.

### Upstream SDL3 3.4.14 Metal fence bug (`VERIFIED`)

Disassembly of installed Homebrew `sdl3 3.4.14` `_METAL_QueryFence` (`0x15975c`) returns `true`
iff `MTLCommandBufferStatus == Committed(2) || Scheduled(3)` (an inverted boolean compared with
`_METAL_WaitForFences` directly above it, which exits when status is neither 2 nor 3).

- `SDL_QueryGPUFence` returned `true` on `47,185/47,185` `swap_win` and `3,178/3,178`
  `gl_finish` fences, proving **100.0% were still in-flight and blocked** when
  `SDL_WaitForGPUFences` ran.
- Middle 1,088-swap `swap_win` cost (`sampled1` median): **`1,651.681 ms` (`1,518.09 us/swap`,
  `max 12.195 ms`, `18.6-19.7%` playback wall)**. `gl_finish`, `swap_off`, `gl_flush`,
  `flush_reuse`, `target_del`, and `other` were all `0` during steady-state playback.
- Do not use `SDL_QueryGPUFence` on SDL3 3.4.14 Metal as a non-blocking readiness check.

## Wave 2A read-only diagnostic deep-dives

1. **Quake III `glArrayElement` (`92.51%` of `20.32M` calls).** `counts1` median recorded
   `glArrayElement=13,223,881` (`65.07%`), `glBegin=glEnd=2,787,928` (`13.72%` each), and `0`
   `glDrawElements` or `glLockArraysEXT`. `OpenGLSpikeInitialize()` publishes
   `GL_EXTENSIONS = ""` (`opengl_spike.cpp:1081`) and `gl_call` (`opengl_spike.cpp:635-785`)
   omits `glLockArraysEXT`/`glUnlockArraysEXT` despite implementations in
   `gl_functions.inc:171,353` and `gl_context.cpp:2255-2270`. With `qglLockArraysEXT == NULL`,
   id Tech 3 falls back to `R_DrawStripElements` (`33/33` sampled `draw_polygon` calls hit
   `GL_TRIANGLE_STRIP`). Enabling CVA + `glDrawElements` + per-draw page-cached `read_array`
   (with `glLockArraysEXT` `count <= kMaxVertices`) removes ~18.4M `EMUL_OP` traps with zero
   scanout coherence risk and stacks orthogonally with `swap_win` pipelining.
2. **`ns_observers` `9.79%` CPU audit (`399/4,074` leaves in `host_sample_off.txt`).** Zero of
   the five functions carry `#if NS_ENABLE_DIAGNOSTICS` (`build-release.sh:78` passes
   `-DNS_ENABLE_DIAGNOSTICS=0`).
   - `ns_ui_auth_observe` (`128`) and `ns_vm_selector_census_observe` (`99`) were armed by
     `run_quake3_demo.py:396` setting `NS_UI_AUTH=1` (runtime-dormant in release when unset).
   - **`ns_progress_hwm_record_armed` (`64`), `ns_m18_vm_shadow_consume_jit_flush` (`60`), and
     `ns_dr_r24_live` (`48`) still fire at full cost in `NS_ENABLE_DIAGNOSTICS=0` release
     builds (`172/4,074` = `4.22%` PPC thread CPU plus a 4 MiB hash table).**

## Wave 2B/2C status (queued)

No Wave 2 Hosted OpenGL or observer runtime optimization has been implemented yet. Pending
maintainer go/no-go: (1) CVA + `glDrawElements` + per-draw page-cached `read_array`,
(2) release-build cleanup for the three always-on observer hooks (`4.22%` PPC CPU + 4 MiB),
and (3) conditional `swap_win` pipelining under a default-off env switch and scanout-coherence
probes.
