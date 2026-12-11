# Ideas from the macemu fork network, 2026-12

**Status:** active idea register from the 2026-12-10 upstream and fork audit. The tips and verdicts
are already folded into [`UPSTREAM-LINEAGE-SYNC.md`](../UPSTREAM-LINEAGE-SYNC.md) (the canonical
ledger) and [`FORK-ECOSYSTEM.md`](../FORK-ECOSYSTEM.md). **Retire when:** every P1 and P2 below has
an issue or an explicit "won't do".

This is the first full sweep since the **2026-08-11** audit. It covers:

- the vertical lineage (`cebix`, `kanjitalk755`, `rcarmo`);
- every row of the lateral watchlist;
- the full fork networks of `kanjitalk755/macemu`, `cebix/macemu`, `rcarmo/macemu-jit`,
  `carbjo/PocketShaver` and `khawkins98/SheepStation`, with all branches compared, not just the
  default branch;
- forks of those forks;
- a GitHub search for non-fork projects;
- the related-project registry (DingusPPC, Snow, Infinite Mac, UTM, VirtualBuddy), plus QEMU's
  `mac99` code, which is our trajectory oracle.

Every "SheepStation today" claim was checked against `origin/main` (`13242c2c`/`07c6343a`). Nothing
from a third party was built or run.

**Corrections after an independent red-team review (2026-12-10):**

- **§1.4 was not a bug.** `clip_macosx64.mm` already guards the offsets, so the item is demoted to
  P3, leaving three confirmed bugs.
- **§6.1's fog claim was wrong.** A single fogged draw is not rejected. Fog may be drawn without fog
  rather than falling back.
- **Additions:** §1.1 (another writer, plus an A/B lever), §1.3 (two more overruns), and the
  zenwheel fork (§9).
- **Smaller wording fixes** throughout.

**Corrections after a second, deeper audit (2026-12-10):**

- **§1.2 demoted to P2.** The default clamp clock already runs the bounded 10 ms re-check, so a lost
  wake-up costs at most about 10 ms. The port is kept for the `TimerExit` join and a suspected
  semaphore-abort hazard.
- **§1.1 worst cases and rate.** It can stall HLE audio permanently, and a lost timer bit is the
  likelier cause of overdue Time Manager tasks. The rate is now estimated. `NS_VIRT_EVENTS` is a
  weak A/B arm only; a compare-and-swap retry counter is both the fix and the measurement.
- **§1.3 rescoped.** `HParamBlockRec` is 122 bytes, so the get-side overrun is narrow. New: a
  set-side write of caller bytes 84–99 into host Finder info. The NavChooseFolder crash is tied to
  the name write-back.
- **§6.1 corrected.** Falling back does not fix fog, because the CPU renderer is fogless too. The
  first step is now a pixel test against a reference.
- **§5.3 commit fixed.** The rcarmo commit is `14f0965710`, not `ba4a541f7a`. PocketShaver has no
  open PRs.

**Claim labels.** **VERIFIED** means the commit or code was read. **SUSPECTED** means inferred and
not measured. A guest-visible effect on Mac OS 9.2.2 is SUSPECTED unless stated otherwise. These are
ideas and leads, not ports. Each one goes through the
[donor policy](../../CONTRIBUTING.md#sources-and-donor-policy):

- **Tier 1:** behavioural oracle.
- **Tier 2:** specification or reference.
- **Tier 3:** exact-provenance code port, which is rare.

Credit goes in the code comment where a technique is used, not only in the PR (see
[Credits](#credits)).

## At a glance

| # | Idea | Pri | Source / credit | SheepStation today |
|---|---|---|---|---|
| [1.1](#11-arm64-spin_lock-is-a-no-op-so-interruptflags-updates-are-not-atomic) | `spin_lock` is a no-op on arm64, so `InterruptFlags` updates are not atomic (lost audio/timer interrupts) | **P1** | e-z-g | **Bug present** (VERIFIED, preprocessor-probed); rate unmeasured |
| [1.2](#12-mach-timer-thread-loses-wake-ups) | Mach timer thread loses wake-ups | P2 (corrected) | invariablyafk; asvitkine | Present, but the default clamp clock bounds it to about 10 ms (VERIFIED) |
| [1.3](#13-extfs-writes-past-the-80-byte-hfileparam-and-lacks-os-9-fsm-selectors) | ExtFS: `PBHSetFInfo` writes caller bytes into host Finder info, input names are overwritten, a narrow 80-byte overrun, two missing FSM selectors | **P1** | asvitkine | **Bug present** (VERIFIED) |
| [1.4](#14-p3-styled-clipboard-already-guarded) | Malformed `styl` data: keep the valid runs' styling | P3 (corrected) | Pit Förster (LoetLuemmel) | Already guarded; we drop all styling instead of crashing |
| [1.5](#15-openpic-loses-edge-irqs-masked-by-ctpr) | OpenPIC loses edge IRQs masked by CTPR (QEMU fix) | P1, measure first | Kirill A. Korinsky (QEMU) | Old oracle behaviour, copied on purpose |
| [6.1](#61-fog-and-the-pm4-envelope-scenario-inventory) | Fogged draws render without fog on both Metal and CPU paths; per-vertex fog is dropped; scenario inventory | P1, measure first | Sierra Burkhart, Cronocide, RandoOnSteam, asvitkine | `TEX_CNTL` bit 7 never read (VERIFIED); frequency unmeasured |
| [2.1](#21-slirp-sends-protocol-0-segments-while-a-connect-is-pending) | slirp sends protocol-0, zero-address segments while a connect is pending | P2 | invariablyafk | Present (VERIFIED) |
| [2.2](#22-re-read-host-dns-after-network-changes) | Re-read the host DNS server after network changes | P2 | Benjamin Herrenschmidt (Snow) | Missing |
| [2.3](#23-nat-policy-lan-https-and-host-loopback) | NAT policy: keep LAN HTTPS out of SheepSSL; make host-loopback access deliberate | P2 | Benjamin Herrenschmidt (Snow) | Always on (VERIFIED) |
| [3.1](#31-keep-the-guest-audio-clock-running-without-a-host-device) | Keep the guest audio clock running with no host device ("silent sink") | P2 | carbjo; DingusPPC; Snow | Returns early (VERIFIED); stall SUSPECTED |
| [3.2](#32-working-applesoundinput) | Working `.AppleSoundInput` (microphone) | P2 | cat7 | Stub |
| [4.1](#41-clamp-2-gib-host-files) | Clamp host files larger than 2 GiB | P2 | Photosounder; asvitkine | Missing. A size-only clamp was dropped from [PR #48](https://github.com/khawkins98/SheepStation/pull/48); a safe version is still to do |
| [4.2](#42-unique-mac-names-and-folder-scale-lookups) | Unique Mac names and folder-scale lookups | P2 | Benjamin Herrenschmidt (Snow) | Missing |
| [5.1](#51-interpreter-blocks-should-end-at-isync) | Interpreter decode blocks should end at `isync` | P2 | Mihai Parparita | JIT fine; interpreter open |
| [5.2](#52-rotlrotr-shift-by-32-ub) | `rotl`/`rotr` shift-by-32 undefined behaviour | done | Photosounder | **Fixed in [PR #48](https://github.com/khawkins98/SheepStation/pull/48)** (ported) |
| [6.2](#62-cap-idle-sleep-while-a-3d-client-owns-the-screen) | Cap idle sleep while a 3D client owns the screen | P2 | Sierra Burkhart | Missing |
| [7.1](#71-trackpad-scroll-accumulation) | Accumulate trackpad scroll deltas | P2 | carbjo | **Fixed in [PR #48](https://github.com/khawkins98/SheepStation/pull/48)** |
| [7.2](#72-sdl3-init-failure-is-undetectable) | SDL3 init failure cannot be detected; no renderer fallback | P2 | asvitkine | **Fixed in [PR #48](https://github.com/khawkins98/SheepStation/pull/48)** |
| [7.3](#73-app-nap) | App Nap opt-out | P2, measure first | Bill Cavalieri | No reference |
| [7.4](#74-serial-parity-set-in-the-wrong-flag-field) | Serial parity set in `c_oflag` | P2 | nerdistmonk | **Fixed in [PR #48](https://github.com/khawkins98/SheepStation/pull/48)** |
| [8.1](#81-fuzz-harnesses) | Fuzz harnesses (slirp, ROM decode, prefs, printer) | P2 | SavantEnvs | Missing |
| [8.2](#82-resource-load-trace) | Resource-load trace | P2 | MetalSnake; Mihai Parparita | Missing |
| [8.3](#83-mcp-adapter-and-guest-readiness-agent) | MCP adapter and guest readiness agent | P2 | Bill Cavalieri | RPC present, no MCP |
| P3 | Smaller items: [§2.4](#24-p3-etherhelper-deadlock), [§3.3](#33-p3-sdl-disk-audio-timing), [§4.3](#43-p3-extfs-items), [§5.3](#53-p3-cpu-items), [§6.3](#63-p3-graphics-adjacent), [§6.4](#64-p3-cronocide-nqd-raster-ops), [§7.5](#75-p3-host-and-ux), [§8.4](#84-p3-tooling) | P3 | see sections | |

The two new forks most worth watching are billcavalieri `sheepforce` and cat7/macemu-cat7 (see
[§9](#9-projects-to-watch)). The headline graphics news is that kanjitalk755's maintainer does not
expect to merge PR #332 (see [§6.5](#65-decision-note-kanjitalk755-pr-332)).

---

## 1. Correctness bugs SheepStation still has

### 1.1 arm64 `spin_lock` is a no-op, so `InterruptFlags` updates are not atomic

> **Status 2026-12-11: fixed in [PR #51](https://github.com/khawkins98/SheepStation/pull/51) (`1472cbe6`).**

- **Credit:** e-z-g. Commit
  [`2abc99f02e`](https://github.com/e-z-g/macemu/commit/2abc99f02eec6d90390c99ed62f15cb03f8b8876)
  (2026-10-23; the same change is
  [`9d210a1305`](https://github.com/e-z-g/macemu/commit/9d210a1305301598860b12e9aee36cde0dd76bf4)).
  Its message reads "a test-and-set and a release unlock for arm64, where spin_lock did nothing".
  The symptom they saw was a lost update that revived `SPCFLAG_CPU_EXEC_RETURN`.
- **What we have:**
  - `SheepShaver/src/Unix/sysdeps.h` defines `testandset` only for ppc, x86, s390, alpha, sparc and
    32-bit `__arm__`, with no `__aarch64__` case. So `HAVE_SPINLOCKS` is never set, and `spin_lock`
    and `spin_unlock` fall back to empty functions. VERIFIED by reading the source and by running
    `clang++ -E` against a macOS arm64 `config.h`, which printed `SPIN=no TAS=no`.
  - As a result, `atomic_or`/`atomic_and`/`atomic_add` in `Unix/main_unix.cpp` (`#if EMULATED_PPC`)
    are plain read-modify-writes.
  - Apart from a boot-generation reset (`__atomic_store_n` at `main_unix.cpp:16837`), they are the
    only writers of `InterruptFlags`. Host threads set bits (the 60 Hz VIA tick, the Time Manager,
    audio, ether, serial and ADB in `shared/adb.cpp`). The CPU thread clears them
    (`ClearInterruptFlag`, called from OP_IRQ in `emul_op.cpp`).
  - Two kinds of race result. A set racing a clear can drop a pending bit or revive one that was just
    cleared. Two host threads setting bits at the same time can also lose one of them.
  - **Worst consequences (SUSPECTED, from the code paths):**
    - **Audio:** `shared/SDL/audio_sdl3.cpp:942-945` sets `INTFLAG_AUDIO` and then blocks in an
      *untimed* `SDL_WaitSemaphore(audio_irq_done_sem)`. A lost set stalls the HLE audio stream for
      good, whenever that stream has sources.
    - **Time Manager:** under `PRECISE_TIMING`, `TimerInterrupt` runs only from OP_IRQ's TIMER bit
      (`emul_op.cpp:3509-3510`), and `timer_func` has already reset `wakeup_time` to the maximum. A
      lost `INTFLAG_TIMER` therefore leaves tasks overdue until the next PrimeTime/InsTime. On the
      product path this is a more likely cause of overdue Time Manager tasks than §1.2, which the
      default clock bounds to about 10 ms.
    - A lost VIA bit only drops one tick, and a lost bit that is already pending changes nothing.
  - **How often (ESTIMATE, unmeasured):** each update is load, OR, then store. The cache line moves
    between cores, so the window is roughly 10–100 ns, and P ≈ 2·window·sets/s·clears/s.
    - At an idle Finder (about 100/s each way), that is one overlap every ~10 minutes.
    - Under audio or network load (about 2,000/s each way), it is up to about one a second.
    - Most overlaps are harmless.
  - **Weak A/B arm only:** the opt-in `NS_VIRT_EVENTS=cpu` mode (off by default, part of the
    `NS_TIME_MODE=deterministic` preset; `main_unix.cpp:24403-24416`) queues off-thread
    `SetInterruptFlag` calls and applies them on the CPU thread. That removes the race, but it also
    changes when events are delivered, so an A/B confounds timing with atomicity.
  - `spcflags` itself is `std::atomic` and not affected. But #717's argument that its relaxed readers
    are correct relied on interrupt payloads being locked. Re-check that argument once `InterruptFlags`
    is really atomic (SUSPECTED still fine).
- **Docs now wrong:**
  - `SheepShaver/docs/CONCURRENCY-MODEL.md` cited `atomic_or`/`atomic_and` as the synchronisation.
    [#51](https://github.com/khawkins98/SheepStation/pull/51) corrected it together with the fix.
  - The #717 note in `docs/FORK-ECOSYSTEM.md` assumes the lock is real.
  - `ClearInterruptFlag`'s "racy-benign" comment also assumes it.
- **Class:** technique (simpler to write locally). **Tier:** 2. Credit e-z-g for finding it.
- **First step:** a red-first host test. Four threads each run 10⁷ `atomic_or(bit_i)`/`atomic_and(~bit_i)`
  pairs on disjoint bits of one word, and each checks that its own bit is still set after each `or`.
  The fix, which also measures: reimplement `atomic_or`/`atomic_and` as `__atomic_compare_exchange`
  loops that count retries in a relaxed counter printed at exit. Each retry is a race the old code
  would have lost, so one 9.2.2 soak with audio playing and a slirp download gives the real rate.
  Use `__atomic_fetch_add` for `atomic_add`. Add an aarch64 `testandset` plus a release-store unlock
  so any future `spin_lock` user is real, and consider a `static_assert` or configure check so the
  no-op cannot silently come back.
- **Effort:** S. **Risk:** low; ordering only gets stronger. **Gates:** `make test-jit` and a 9.2.2
  e2e run. **Tracker:** no existing issue in either repo.

### 1.2 Mach timer thread loses wake-ups

- **Credit:**
  - invariablyafk wrote the fix and the analysis:
    [`c338b1edab`](https://github.com/invariablyafk/macemu/commit/c338b1edab90fa0355134ab71d7f20de9f1819c3)
    (2026-11-19). It was cherry-picked to kanjitalk755 as
    [`2d6e326e9e`](https://github.com/kanjitalk755/macemu/commit/2d6e326e9e92d995c2fe25074597a923ac27c694).
  - Alexei Svitkine (asvitkine) followed up with
    [`92f6dd6a75`](https://github.com/kanjitalk755/macemu/commit/92f6dd6a756e24be1d2a9d1c01964b6c99a8ed27),
    which covers thread join, lock scope and a `clock_serv_t` port leak.
- **What it does:**
  - **The race:** `timer_func` sleeps in `clock_sleep()` on a `wakeup_time` it has already read.
    `PrimeTime`/`RmvTime`/`TimerInterrupt` cut the sleep short with
    `thread_suspend`/`thread_abort`/`thread_resume`. An abort that lands between the read and the
    sleep does nothing, so the thread sleeps on the stale deadline and newly due Time Manager tasks
    stay overdue.
  - **Upstream reproduction:** MacTCP under a 250 KB/s slirp stream froze within 4–100 s on every run.
    With the fix it did not freeze.
  - **The fix:** a mutex and condition variable, with `wakeup_time` re-checked on every wake.
- **What we have:** VERIFIED.
  - `shared/timer.cpp`, which builds as `SheepShaver/src/timer.cpp` through a symlink, still uses the
    semaphore, `thread_abort` and `clock_sleep(TIME_ABSOLUTE, wakeup_time)`.
  - `PRECISE_TIMING_MACH` is on for macOS (`Unix/sysdeps.h:435`).
  - On NewWorld, `NS_NW_TM_TRAPS` routes Mac OS 9.2.2 Time Manager calls here by default.
  - `TimerExit` never joins the thread.
  - **The race is bounded on the default clock (corrected, VERIFIED).**
    - An unset `NS_GUEST_CLOCK` resolves to clamp (`main_unix.cpp:3461-3466`; the #1938 default
      flip).
    - Clamp arms `TimerConfigurePacedClock` (`main_unix.cpp:3529`), so `TimerPacedClockActive()` is
      true and `timer_func` takes the #1981 bounded relative re-check sleep of at most 10 ms
      (`timer.cpp:649-669`), not the absolute `clock_sleep`.
    - `NS_TIME_MODE=deterministic` also installs a paced clock, through `NS_VIRT_CLOCK=icount`.
    - Only `NS_GUEST_CLOCK=host`, or a determinism switch without `NS_VIRT_CLOCK`, runs the
      absolute sleep.
    - So on the product path, a lost wake-up costs at most about 10 ms of lateness. The upstream
      freeze does not transfer. Overdue Time Manager tasks on the product path are more likely a
      lost `INTFLAG_TIMER` from §1.1.
  - **Still worth porting:** the missing `TimerExit` join, and a SUSPECTED hazard (from Mach
    semantics): a `thread_abort` landing while the timer thread waits in `semaphore_wait`
    (`timer.cpp:665`, return value ignored) would enter the critical section without the semaphore,
    and the following `semaphore_signal` would inflate its count. The condition-variable port
    removes both problems.
- **Priority:** P2 (corrected from P1). **Effort:** S–M. **Risk:** low to medium; the timer thread
  carries every host Time Manager task. **Related:** #1938 and #1981 (closed; they own the paced
  clock).
- **Class:** already upstream, direct. **Tier:** 3, a small port that cites both SHAs. It must keep the
  #1981 bounded relative sleep and move it onto the same `cond_timedwait`; keeping `thread_abort` for
  that branch keeps the race.
- **First step:** a host fixture that links `timer.cpp` with stubbed interrupt hooks and with the
  paced-clock hook installed, as on the product path. It calls `PrimeTime` every 2 ms while the thread
  sleeps on a far deadline and records the lateness histogram: expect at most 10 ms today and about
  0 after the port. Also add a teardown/join gate for `TimerExit`.

### 1.3 ExtFS writes past the 80-byte `HFileParam` and lacks OS 9 FSM selectors

> **Status 2026-12-11: the block-safety items are fixed in [PR #52](https://github.com/khawkins98/SheepStation/pull/52) (`84a80c09`); the selectors and catalog items are still deferred.**

- **Credit:** Alexei Svitkine (asvitkine), "ExtFS: minimal Mac OS 9 crash and File Manager
  compatibility fixes". This is kanjitalk
  [`9107beb254`](https://github.com/kanjitalk755/macemu/commit/9107beb254) (PR
  [#330](https://github.com/kanjitalk755/macemu/pull/330)) and cebix
  [`32b0e8757a`](https://github.com/cebix/macemu/commit/32b0e8757a) (PR
  [#298](https://github.com/cebix/macemu/pull/298)), dated 2026-11-14.
- **What we have:** VERIFIED in `shared/extfs.cpp`.
  - **Scope of the get-side overrun (corrected):** when `hfs` is set, `fs_get_file_info` writes
    `ioFlXFndrInfo`, `ioFlBkDat`/`ioFlParID` and `ioFlClpSiz` (offsets 80–107). `HFileParam` ends at
    80.
    - The common `HParamBlockRec` is 122 bytes (`HVolumeParam` ends at `ioVFndrInfo` 90 + 32) and
      `CInfoPBRec` is 108, so those callers are not overrun.
    - Only callers that pass a bare 80-byte `HFileParam` or `ParamBlockRec` with the HFS bit set are
      overrun. No such 9.2.2 caller has been identified.
    - Upstream fixed this by deleting the `hfs` branch.
    - Our own #1958 page-safety table, `extfs_hfs_pb_extent`, explicitly admits `ioFlClpSiz+4`, so
      the overrun is mapped rather than prevented.
  - **Set side: caller bytes reach host Finder info (new, SUSPECTED effect).**
    - With `hfs` set, `fs_set_file_info` passes `pb+ioFlXFndrInfo` (offset 84) to `set_finfo`
      (`extfs.cpp:1895-1897`).
    - `set_finfo` then writes those 16 bytes to the host FinderInfo xattr and the native extended
      flags (`extfs_macosx.cpp:514-538`).
    - `HFileParam` has no extended Finder info, so every `PBHSetFInfo`/`FSpSetFInfo` on `/Unix`
      persists whatever sits at bytes 84–99 of the caller's block (union tail or stack residue).
      This happens even with a correctly sized 122-byte block.
    - That routing assumes the File Manager hands FSp calls to the external FS with the HFS bit
      set, which is standard but unmeasured here.
  - **A second overrun in the same commit:** non-HFS `PBGetVol` passes a 50-byte `IOParam` straight
    to `UTGetDefaultVol`, which writes `ioWDDirID` past its end (`fs_get_vol`, `extfs.cpp:1709-1720`).
  - **`GetVolParms`** writes a whole field when `actual > offset`, so `ioReqCount = 1` writes 2 bytes,
    and a NULL `ioBuffer` is not rejected (`extfs.cpp:1699-1704`).
  - **Already fixed here:** the 16-bit `vRefNum` read in `fs_volume_mount` (`extfs.cpp:1578`). Do not
    re-port it.
  - **Name write-back:** `ioNamePtr` is written back unconditionally, not only when indexing, in both
    `fs_get_file_info` and `fs_get_cat_info` (`extfs.cpp:1968`). With `ioFDirIndex ≤ 0` the name is
    the caller's *input*, so a partial pathname or a constant name buffer is overwritten with the
    leaf name. Upstream's message ties this to the crash: "avoid clobbering input ioNamePtr when
    ioFDirIndex <= 0 (fixes NavigationLib / NavChooseFolder crashes)". For GetCatInfo, check
    *Inside Macintosh: Files* for which indexes return a name before changing it.
  - **Error mapping:** `errno2oserr` still has `case 0: return noErr`.
  - **Missing dispatch:** there is none for `kFSMOpenDF`/`kFSMMakeFSSpec`, although the enum values
    exist.
  - **Missing volume and catalog fields:** there is no `ioVSigWord`, and no `retire_fsitem`, so
    deleted paths keep stale CNIDs.
  - **macOS resource-fork open** (fixed in [PR #48](https://github.com/khawkins98/SheepStation/pull/48))**:** `shared/MacOSX/extfs_macosx.cpp` called `open(..., O_CREAT)` with
    no mode argument and compares `flag == O_RDWR` instead of masking with `O_ACCMODE`.
- **Why it matters:** NavigationLib (`NavChooseFolder`) crashed upstream, most likely from the name
  write-back. The set-side write persists bad metadata on host files. Our own guest-tools launcher
  uses `FSMakeFSSpec`/`FSpOpenDF` and links NavigationLib, and `guest-file-mapping-probe` run from a
  `/Unix` folder is a ready guest journey for the two missing selectors.
- **Priority:** P1 for the set side and the name write-back; P2 for the get-side overrun and the
  selectors. **Effort:** S for the bounded fixes, M with the selectors and guest journeys.
  **Risk:** medium; the Finder relies on GetCatInfo names, so gate with the extfs fixture and
  `tools/test_hle_guest_span.py`. **Related:** #1958 (closed, page-safety table) and #3735 (open,
  live mounts and native metadata).
- **Class:** direct. Adapt it to the #1958/#2871 page-safe accessors. **Tier:** 3 for the bounded fixes,
  with *Inside Macintosh* parameter-block sizes as the Tier 2 contract.
- **First step:** add three cases in `SheepShaver/tools/extfs-metadata-fixture`:
  1. PBHSetFInfo with canary `0xA5` at bytes 84–99. Assert that the host FinderInfo bytes 16–31 are
     unchanged.
  2. PBHGetFInfo with `ioFDirIndex=0`. Assert that it does not write `ioNamePtr`.
  3. PBHGetFInfo with an 80-byte block followed by canaries. Assert that bytes 80–107 are unchanged. Fix `extfs_hfs_pb_extent` and its span gate in the same
  change. Then add guest journeys for `FSpOpenDF`/`FSMakeFSSpec` on `/Unix`.

### 1.4 (P3) Styled clipboard: already guarded

**Corrected.** This was listed as a P1 crash. In fact `shared/MacOSX/clip_macosx64.mm:491` already
checks `startChar < 0 || nextChar < startChar || nextChar > length` before the `subdataWithRange:`
call at line 496, and the `styl` size check is already present at line 406. A malformed `styl`
returns nil, and the caller falls back to a plain-text paste rather than crashing (VERIFIED).

What remains is the donor's refinement. Pit Förster (LoetLuemmel,
[`f06fa0ed1f`](https://github.com/LoetLuemmel/macemu/commit/f06fa0ed1f415ac7a77817359485e935bb63747b))
clamps each run and skips only the empty ones, so valid runs keep their styling. We drop styling for
the whole scrap. This is a small UX item. If done, a host test should feed the six run layouts from
the commit message and expect styled output for the valid runs.

### 1.5 OpenPIC loses edge IRQs masked by CTPR

- **Credit:** QEMU
  [`2c87618bcc`](https://github.com/qemu/qemu/commit/2c87618bcc39894477944c7cf5a25d2ccdad5cbc)
  "openpic: Preserve IRQs masked by CTPR" by Kirill A. Korinsky (2026-10-01), merged by Mark
  Cave-Ayland. `openpic.c` carries an MIT-style header, but the fix is two conditions, so re-derive it
  rather than copy it.
- **What it does:** EOI re-raised the next pending source without checking CTPR. IACK then returned
  the spurious vector **and still consumed the edge source**. The fix gates the re-raise on
  `priority > ctpr`, and makes IACK return SPVE without consuming a source that CTPR masks.
- **What we have:** VERIFIED. `SheepShaver/src/machine/dev_openpic.cpp` `do_eoi`/`do_iack` match the
  old QEMU behaviour on purpose, and the comments say so. The counters `iacks_bad` and `lp_ctpr_gated`
  already exist.
- **Class:** technique (oracle drift). **Tier:** 1.
- **First step:** read those counters on a 9.2.2 boot with network and audio load. Only if they are
  non-zero, add a red-first `test_dev_openpic` case: an edge source with CTPR ≥ its priority, then EOI,
  then IACK, which should return SPVE with the source still pending. Either way, record that the
  pinned QEMU 11.0.2 oracle predates this change, so `ss-trajdiff` will diverge here after any
  upgrade (see [§8.4](#84-p3-tooling)).

---

## 2. Networking

### 2.1 slirp sends protocol-0 segments while a connect is pending

- **Credit:** invariablyafk,
  [`143db2951b`](https://github.com/invariablyafk/macemu/commit/143db2951bffd6e425796d77f0ab71e1e48b824a)
  (branch `fix-slirp-syn-template`). It is unmerged anywhere and has no PR.
- **What it does:** `tcp_template()` runs only after the host `connect()` succeeds. Until then a
  retransmit or keepalive copies an empty template, so the frame goes out with IP protocol 0 and
  0.0.0.0 addresses. MacTCP 2.0.4 jumps through a null pointer on this (System Error 3). The fix calls
  `tcp_template(tp)` in the `TCPS_LISTEN` case.
- **What we have:** VERIFIED. In `shared/slirp/tcp_input.c` the only call is at `cont_input` (line 708).
  The effect on Open Transport 9.2.2 is unmeasured.
- **Class:** direct. **Tier:** 3. The licence is slirp's existing BSD-style one.
- **First step:** connect the guest to a blackholed host port and capture egress frames during the
  pending connect. The red result is any frame with `ip_p == 0` or a 0.0.0.0 address.

### 2.2 Re-read host DNS after network changes

- **Credit:** Benjamin Herrenschmidt (ozbenh), Snow
  [`acb229d380`](https://github.com/twvd/snow/commit/acb229d380b406a3ac17080e7d8e813aafcf3fd4). Snow is
  MIT-licensed, but the code is Rust, so this is a technique only.
- **What we have:** VERIFIED. `shared/slirp/slirp.c` calls `get_dns_addr()` once, in `slirp_init`. If
  the host moves to another Wi-Fi network or a VPN, a running guest keeps querying a dead DNS server.
  **Tier:** 2.
- **First step:** a rate-limited refresh (for example, when the cached value is 10 s old or more) in
  the CTL_DNS forward path, with a unit test. Then a manual check: switch the host network and run
  Guest Tools Network Check.

### 2.3 NAT policy: LAN HTTPS and host loopback

- **Credit:** Benjamin Herrenschmidt, Snow
  [`85608d80e9`](https://github.com/twvd/snow/commit/85608d80e9cdb5ce2d684daaf2a5b059a7c5cf91) (never
  TLS-intercept RFC 1918 or link-local destinations) and
  [`40068aa037`](https://github.com/twvd/snow/commit/40068aa037d61c6edfa82a82d5f25b6724a93acb)
  (gateway-to-host loopback is opt-in). Design reference only.
- **What we have:**
  - (a) `sheepssl_route_decide` sends **every** port-443 destination through SheepSSL, with no
    RFC 1918 case. A guest opening `https://` to a LAN router or NAS with a self-signed certificate is
    SUSPECTED to fail.
  - (b) In `shared/slirp/tcp_subr.c`, every `10.0.2.x` destination other than DNS connects to host
    `127.0.0.1`, and this is always on. VERIFIED.
- **First step:** decide the intended outcome and add a `sheepssl_test.cpp` route-decision case for
  `192.168.1.1:443`. For (b), first document the exposure in the user networking docs, then consider a
  pref. Changing it could break Guest Tools flows that rely on `10.0.2.2`.
- **Effort:** S for the docs and route test, M for a pref. **Related:** #3757 (SheepSSL on by default, closed).

### 2.4 (P3) etherhelper deadlock

Credit: Pit Förster,
[`fbbb0c8af5`](https://github.com/LoetLuemmel/macemu/commit/fbbb0c8af5e68e053bf6cb1659edd94e8a747b81)
(one thread per direction) and
[`6e00b7e64f`](https://github.com/LoetLuemmel/macemu/commit/6e00b7e64f49b02c1d8e8d66520889224484f4c4)
(any free `bpfN`). The helper in `shared/MacOSX/etherhelpertool.c` has a single `select()` loop and
does blocking writes, so a bulk transfer from the guest can deadlock against a full BPF buffer
(VERIFIED structure). This affects only the `NET_IF_ETHERHELPER` bridged mode, not the VDE or slirp
defaults.

---

## 3. Audio

### 3.1 Keep the guest audio clock running without a host device

Three projects hit the same failure independently. If the host does not drain guest audio, the
guest's completions stop and it stalls.

- Carl Björkman (carbjo), PocketShaver
  [`99b4523714`](https://github.com/carbjo/PocketShaver/commit/99b45237140c7e0d4da9b3a100fffda232e97598):
  a "silent sink" thread clocks the guest stream at the real rate when Sound is off.
- DingusPPC
  [`57eb29e26c`](https://github.com/dingusdev/dingusppc/commit/57eb29e26c6a72566dbde173ed1b10ddfa7dd254)
  (probonopd): drains DMA with a cyclic timer when the host stream fails to start. DingusPPC is
  GPL-3.0, so it is a behavioural oracle only.
- Snow
  [`7ef3ab81bf`](https://github.com/twvd/snow/commit/7ef3ab81bf2f5a025a3a7e5b1d9982a74e6db011)
  (Benjamin Herrenschmidt): marks the stream dead after the first error, logs it once and tells the
  user.

**What we have:** VERIFIED. `shared/SDL/audio_sdl3.cpp` returns before any device setup when `nosound`
is set, and returns `false` when `SDL_OpenAudioDeviceStream` fails. The app exposes a Sound Off
setting. #888 showed Deus Ex hanging when Sound Manager completions starve. Whether
`completionRtn`/PlayBuf pacing under the #3630 `nift -20489` intercept still advances with no device
is SUSPECTED not to.

**First step:** boot 9.2.2 once with `nosound true` and once with the SDL audio driver forced to fail.
Play the alert sound and one streaming app, and compare `[AUDIO-AWACS-REFILL] completion_calls`
against a normal run. A zero there is the red witness for a timer-paced null sink. Build #3630's
Stage 2 `dev_awacs` + DBDMA around that drain clock. **Tier:** 1–2.
**Effort:** S to measure, M for a null sink. **Risk:** medium (audio pacing). **Related:** #3630 (open), #888, and #2328 (closed; a sound-on hang with a different cause).

### 3.2 Working `.AppleSoundInput`

- **Credit:** cat7, `macemu-cat7` branch `usb-passthrough`:
  [`fba7fde7e2`](https://github.com/cat7/macemu-cat7/commit/fba7fde7e20f3a913913cc17a74cd2e1b05610c0)
  (SDL3 capture),
  [`ac37c7685e`](https://github.com/cat7/macemu-cat7/commit/ac37c7685ec6987b10ac1edc4dba7845bd60ea0c)
  (`inav`/`inpt` selectors) and
  [`2e99ca59a2`](https://github.com/cat7/macemu-cat7/commit/2e99ca59a2b87055e3e65d901ee9610aeecd2f5b)
  (replaces every `.AppleSoundInput`, ROM copies included).
- **What it does:** an incremental Prime fill driven by a new `INTFLAG_SOUNDIN`. `ioActCount` is kept
  current so SPBStop reports the length recorded, and completion goes through `DTInstall`. The author
  reports it works on 9.2 with the NewWorld ROM.
- **What we have:** VERIFIED. `SoundInPrime`/`SoundInControl` in `shared/audio.cpp` are stubs.
- **Tier:** 2, with a possible Tier 3 later. The licence is inherited GPL-2.0-or-later, but the repo is
  a copy rather than a GitHub fork and has no licence metadata, so check the files before any port.
- **First step:** decide macOS microphone permission (TCC) and the Tauri entitlement first. Then a
  red-first 9.2.2 e2e: record 2 s in SimpleSound from a fake capture source and check that the length
  is above zero.
- **Effort:** L (TCC permission, entitlement, driver). **Risk:** medium. **Related:** #3630 (open). P3 in practice until there is demand.

### 3.3 (P3) SDL disk-audio timing

e-z-g [`19c0937064`](https://github.com/e-z-g/macemu/commit/19c0937064fe2b253b019a9b367f40da1e83606c)
reports that SDL's `disk` audio driver runs about 25 % fast against host time. Our e2e audio uses
`SDL_AUDIODRIVER=disk`. Check whether any test derives duration or tempo from that PCM: play a 10 s
clip, compare the sample count with wall time, and note the result in `SheepShaver/e2e/README.md`.

---

## 4. Shared folders (ExtFS)

### 4.1 Clamp >2 GiB host files

> **Status 2026-12-11: safe handling (clamp, locked, read-only, bounded EOF) is fixed in [PR #52](https://github.com/khawkins98/SheepStation/pull/52) (`84a80c09`).**

> **Status 2026-12-11:** a size-only clamp was tried and **dropped** from [PR #48](https://github.com/khawkins98/SheepStation/pull/48). It capped the
> reported size, but `fsFromLEOF` seeks, reads, writes and `SetEOF` still used the real host size,
> so a guest `SetEOF` could truncate a large host file. The wrapped `(uint32)` size on `main` has
> the same hazard.
>
> The safe follow-up, for any host file over the limit:
> - report the clamped size;
> - force read-only opens (`fsCurPerm` → read, a write request → `permErr`);
> - make `fs_set_eof` refuse with `wrPermErr`;
> - make `fsFromLEOF` seeks and reads relative to the clamped EOF, with `eofErr` past it;
> - consider setting the locked bit so the Finder shows the file as read-only.

- **Credit:** Photosounder,
  [`6ee810156b`](https://github.com/kanjitalk755/macemu/commit/6ee810156b); asvitkine follow-up
  [`e6d6dd5187`](https://github.com/kanjitalk755/macemu/commit/e6d6dd5187) (`int64` argument, `size <= 0`
  treated as 0).
- **What we have:** VERIFIED. `shared/extfs.cpp` reports `(uint32) st.st_size` in four places. A 5 GiB
  DMG in `/Unix` reports as 1 GiB, and a 3 GiB file gives a negative EOF.
- **Tier:** 3 for the single helper, or reimplement.
- **First step:** sparse 2.5 GiB and 4.5 GiB fixtures. Assert that `ioFlLgLen`/`ioFlPyLen` stay at or
  below `0x7fffffff` and that open and GetEOF agree.
- **Effort:** S (four sites: `extfs.cpp` 1860, 2021, 2146, 2285). **Risk:** low. **Related:** #3735.

### 4.2 Unique Mac names and folder-scale lookups

- **Credit:** Benjamin Herrenschmidt, Snow AFP server:
  [`a405e4ab05`](https://github.com/twvd/snow/commit/a405e4ab05b2902f8c183d55f0c69056194913f6) (distinct
  names for collisions),
  [`d34329c67d`](https://github.com/twvd/snow/commit/d34329c67d9bc6b0cf599193b874315905edb5d9) (hash the
  host bytes of non-UTF-8 names) and
  [`2879c86653`](https://github.com/twvd/snow/commit/2879c86653d19c4c42eff92df73478618586edc1)
  (10,000-entry benchmark). Their contract is *Inside AppleTalk* 2e ch. 13. Technique only (Rust/MIT).
- **What we have:** VERIFIED.
  - `create_fsitem()` truncates names to 31 bytes and does not de-duplicate.
  - `find_fsitem_guest()` returns the first match, so two host names that share their first 31 bytes,
    or that fail MacRoman conversion, look the same to the guest and only one can be opened.
  - Lookups walk one global list.
  - Upstream asvitkine cebix PR [#297](https://github.com/cebix/macemu/pull/297) solves the same
    problem with an O(1) CNID hash and `#N` suffixes (see [§4.3](#43-p3-extfs-items)).
- **First step:** an offline red test next to `extfs_unit62_state_test.cpp`: two 40-character names
  with a common 31-byte prefix, plus `café` and its decomposed form. Then time a 10,000-file
  enumeration as the baseline before #3735 adds more roots.
- **Effort:** M. **Risk:** medium (CNID stability for names the Finder already holds). **Related:** fold into #3735.

### 4.3 (P3) ExtFS items

- **cebix PR [#297](https://github.com/cebix/macemu/pull/297)** (asvitkine, open, head `b5205563aa`):
  a larger catalog and CNID rework. It adds case-insensitive MacRoman lookup, in-place rename and
  CatMove, `kFSMXGetVolInfo`, `wrPermErr` on read-only FCBs, `O_CREAT|O_EXCL`, `fBsyErr` on deleting
  a non-empty folder, and `<sys/xattr.h>` on macOS. Use it as a Tier 2 checklist of File Manager edge
  cases: turn each bullet into a guest-journey case and measure which ones fail today.
- **`.mp3` as type `MPEG` (fixed in [PR #48](https://github.com/khawkins98/SheepStation/pull/48)):** Mihai Parparita,
  [`8a0941a1c7`](https://github.com/mihaip/macemu/commit/8a0941a1c7) /
  [`a4e5c43093`](https://github.com/kanjitalk755/macemu/commit/a4e5c43093). QuickTime and Audion both
  claim `MPEG` in their `BNDL`. Change **both** `shared/Unix/extfs_unix.cpp:180` and the macOS table
  in `shared/MacOSX/extfs_macosx.cpp:323` (the one the product uses), after confirming against the
  9.2.2 QuickTime `FREF`.
- **Live shared-folder edits:** Guilherme Rambo, VirtualBuddy
  [`ff855c2808`](https://github.com/insidegui/VirtualBuddy/commit/ff855c2808ab4252f285e30db8db12a73298db7d)
  (BSD-2-Clause, UX reference). Fold it into #3735 as a requirement: adding or removing a root while
  the guest runs must not invalidate CNIDs the Finder holds.

---

## 5. CPU and JIT

**Tracking note (2026-12-10).** The JIT, CPU, and performance leads from this register are tracked
for offline analysis and follow-on evaluation in
[khawkins98/SheepStation#36](https://github.com/khawkins98/SheepStation/issues/36), preserving all
upstream attribution requirements in the [Credits](#credits) table.

### 5.1 Interpreter blocks should end at `isync`

- **Credit:** Mihai Parparita,
  [`f44bedce69`](https://github.com/mihaip/macemu/commit/f44bedce698ff5bf600185a7b15c904b9c43758a)
  "Fix SheepShaver PowerPC code cache invalidation" (2026-09-17), shipped in Infinite Mac.
- **What we have:**
  - **Already fixed independently in #3008:** three of the commit's four fixes (block bounds,
    interval `intersect`, the `clear_range` scan). Cite mihaip in the #3008 ledger entry as outside
    corroboration.
  - **The product JIT is fine:** `isync` (case 150) falls back to the interpreter and ends the block.
  - **Still open:** `ppc-decode.cpp:518` marks `isync` `CFLOW_NORMAL`. With `NS_USE_JIT=0`, the
    unrolled loop runs the whole decoded block before it checks `SPCFLAG_JIT_EXEC_RETURN`. Words after
    a mid-block `isync` may therefore run stale, and `di` may walk a `blockinfo` that `clear_range`
    has already deleted. SUSPECTED.
- **Tier:** 3 for the one-line flag change, with provenance.
- **First step:** a red fixture that stores a new word to X, then runs `icbi X; isync; <X>` with
  `NS_USE_JIT=0`, built with ASan. The gate tier is `make test-jit`. Also note one leftover `bi->max_pc`
  reader at `ppc-cpu.cpp:43008` that its own comment says selects the wrong blocks.

### 5.2 `rotl`/`rotr` shift-by-32 UB

> **Status 2026-12-11: fixed in [PR #48](https://github.com/khawkins98/SheepStation/pull/48) (`27e047f8`).** Credits and port/reimplementation provenance are in the PR body and the code comments.

- **Credit:** Photosounder,
  [`3d20150d57`](https://github.com/Photosounder/macemu/commit/3d20150d579e71c33680a9c9074974747ebe459b).
- **What we have:** VERIFIED. `kpx_cpu/src/cpu/ppc/ppc-operations.hpp:133-134` computes
  `(x << y) | (x >> (32 - y))`, which is undefined when `y == 0`. It feeds `rlwinm`/`rlwimi`/`rlwnm`,
  and `rlwinm` with SH=0 is extremely common. AArch64 `LSR` masks the shift amount, so the result is
  probably right, but by luck rather than by contract.
- **Fix:** `(x << (y & 31)) | (x >> ((0U - y) & 31))`.
- **First step:** a UBSan opcode test with SH=0 and SH=31.

### 5.3 (P3) CPU items

- **`addeo`/`subfeo` and other OE carry forms inline:** rcarmo (Rui Carmo) compiles 648 `subfeo`,
  650 `addeo` and 1003 `divwo` inline (ADCS plus the V flag for OV) in
  [`14f0965710`](https://github.com/rcarmo/macemu-jit/commit/14f0965710bc) "SheepShaver: compile
  remaining OE trap blockers" (2026-06-17). An earlier draft cited `ba4a541f7a`, which is an
  unrelated BasiliskII commit. Our JIT compiles only 520/522/552/616/778 and 747. We leave
  648/650/746/744/714/712 and `divwo` to the interpreter (VERIFIED). Do this only if
  `NS_JIT_COMPILE_CENSUS` shows them in hot blocks. **Effort:** S each. **Risk:** low (XER.OV/SO).
- **Unicorn as an in-process oracle:** Andy Vandijck, rcarmo PR
  [#2](https://github.com/rcarmo/macemu-jit/pull/2) (also in the `vampirecat35/macemu-jit` fork). It
  is a backend swap, not a lockstep comparator, and QEMU already covers the oracle role. Revisit only
  if per-opcode QEMU checks become a bottleneck.
- **alollini/ShapeShiftShaver:** a "bit for bit G4" probe compared against real G4 hardware. It is a
  candidate Tier 1 CPU oracle with no licence metadata yet. Hand it to the next CPU-accuracy pass.

---

## 6. Graphics (Rage128 PM4 / Metal route)

### 6.1 Fog and the PM4 envelope: scenario inventory

Our Metal path (`SheepShaver/src/MacOSX/ati_pm4_metal.mm`) **falls back** on texture address-mode
bits, on filters other than nearest/nearest or trilinear, on combine values other than the two
supported ones, on blend state outside the supported set, on draws with both Z test and Z write off,
and on `PRIM_TEX_CNTL` bit 14. A *batch* whose members differ in any context word, `FOG_COLOR`
included, also falls back. That is the only fog-related test (`test_ati_pm4_metal.mm:341`).

**Fog is never read (VERIFIED).**

- **The enable bit.** It is `TEX_CNTL_C` bit 7, `R128_FOG_ENABLE` in the Linux/XFree86 `r128`
  headers. Our code follows the same layout for bits 0/1 (Z), 4 (TEX_EN), 9 (alpha blend) and 10
  (alpha test). The bit is unconfirmed against ATI's own documentation.
- **What reads it.** No code reads `0x80`. `FOG_COLOR` (context slot 11) is copied only for batch
  homogeneity. The fog table registers (`FOG_3D_TABLE_*`, `FOG_TABLE_INDEX/DATA` in `r128`) are not
  modelled.
- **What a fogged draw does today.**
  - A table-fog draw that uses an admitted vertex format (0x85 or 0x87) is rendered **without fog**.
    `AtiPM4HostUnsupportedStateMask` (`ati_pm4_host_renderer.cpp`) and the Metal preflight check
    only the depth, texture, blend and perspective bits.
  - A per-vertex-fog draw, whose format carries the `r128` fog factor (VC bit 0x20), fails the
    vertex-format check and is **dropped**. It is counted in the reject ledger as `VC_FORMAT`.
- **Falling back does not help.** Metal falls back to the CPU emulated-engine renderer
  (`ati_pm4_prim32_cpu` in `main_unix.cpp`), which also ignores fog.
- **The comparison is blind.** For the same reason, the Metal-vs-CPU comparison
  (`ati_pm4_host_compare_*`) counts a fogless draw as a match.
- **Other ignored bits.** The same silent pass applies to every other unmodelled `TEX_CNTL` bit:
  stencil (3), specular (11) and chroma key (12). An ignored chroma key would be more visible than
  missing fog.
- **Measured lane.** Every measured Deus Ex `TEX_CNTL` word in our tests has bit 7 clear.

The HLE forks are the best available inventory of which games exercise which states. Our route runs
ATI's own guest RAVE/GL driver, so in every gate the **expected pixels come from the guest's own
software rendering** of the same draw, never from an HLE's interpretation (Tier 1).

| # | Scenario | Title / API | Lead (credit) | Today |
|---|---|---|---|---|
| 1 | Fog mode 4 with density = yon (QD3D menus) | Bugdom | Cronocide [`3402b69947`](https://github.com/Cronocide/macemu/commit/3402b69947950e9a80accf48c62a713367e3e209) | fog ignored (SUSPECTED) |
| 2 | ATI private fog tags (`kQATIFog*`) | Myth II "Salvation" | asvitkine via RandoOnSteam PR #2 `82309e2106` | fog ignored (SUSPECTED) |
| 3 | Flat shading / provoking vertex | `glShadeModel(GL_FLAT)` | Sierra Burkhart [`9c464f0fd3`](https://github.com/carbjo/PocketShaver/commit/9c464f0fd37bed94c8a17ef9a926977b4b24937e); Cronocide [`c44a78369b`](https://github.com/Cronocide/macemu/commit/c44a78369b09fe572746d4ffc4fcd1c84861a491) | SUSPECTED handled |
| 4 | Multiplicative blend must not show the desktop through | Quake III | Sierra [`b0de08f86e`](https://github.com/carbjo/PocketShaver/commit/b0de08f86e908ee4c21956e822a188a23f16a69d) | blend subset |
| 5 | Sorted transparency; ties keep submission order | RAVE z-sort | Sierra [`5b21d6d84a`](https://github.com/carbjo/PocketShaver/commit/5b21d6d84ada30948c056615ba52999142346d63) | driver side |
| 6 | Offscreen GL plus depth readback with no trails | The Sims | Sierra [`095576ceb2`](https://github.com/carbjo/PocketShaver/commit/095576ceb29fe5d98717832cc2ec536800eebfaf) | Z-off draws fall back |
| 7 | Texture budget exhausted must return `kQAOutOfMemory` | Diablo II soak | Sierra [`04c2033ec8`](https://github.com/carbjo/PocketShaver/commit/04c2033ec86d8291a70703feb862dd7e5a5ca9cc) | the ATI driver handles it |
| 8 | Repeated display-mode switches leave the system heap locked | Diablo II | RandoOnSteam [`9a57ba3847`](https://github.com/RandoOnSteam/PocketShaver/commit/9a57ba3847427d9900a67f3c8b869a2755f67b6b) | authentic DSp |
| 9 | RAVE frames stay visible through DSp gamma fades | DSp games | Sierra [`80cee37ac1`](https://github.com/carbjo/PocketShaver/commit/80cee37ac1049e2300f7b98638b3c61d7fd5af8a) | compositor |
| 10 | DSp VBL procs run from the VBL interrupt | DSp games | Sierra [`cba64683b6`](https://github.com/carbjo/PocketShaver/commit/cba64683b6ca41eff438dc5715579e217627b535) | authentic DSp |
| 11 | Cursor and windows over 3D | Bugdom, Myth II | RandoOnSteam PR 30; asvitkine | PM4/scanout |
| 12 | `GL_LINE`/`GL_POINT` polygon modes | GL apps | Sierra [`fae7d3712e`](https://github.com/carbjo/PocketShaver/commit/fae7d3712e586dd0bf5317cc6ccf7b6489b46ffd) | unchecked |
| 13 | Indexed textures; mips generated from level 0 | RAVE | Sierra [`88940fc05e`](https://github.com/carbjo/PocketShaver/commit/88940fc05e2c380d641b896b15d225ec47788a84) | trilinear only |
| 14 | Streaming reads at 30–40 fps | 4x4 Evolution | Sierra [`7985478505`](https://github.com/carbjo/PocketShaver/commit/798547850500a82078ea0ffcb0e6b5f19c284051) | see [§6.2](#62-cap-idle-sleep-while-a-3d-client-owns-the-screen) |

**First step:**

1. Build a pixel test against a reference. Take a fogged draw captured from a Bugdom or Myth II PM4
   trace, render it, and compare the output with the guest's own software rendering of the scene
   (software RAVE) or with a reference image. **Metal-vs-CPU agreement is not a reference**, because
   both renderers are fogless.
2. Add a default-off census counter for each unmodelled `TEX_CNTL` bit (7, 3, 11 and 12) at the
   top of `ati_pm4_prim32`, and print the first `VC_FORMAT` reject exemplar. Run it once in Bugdom,
   Myth II and Deus Ex. No existing counter sees fog: `FALLBACK_STATE` reads zero because fog never
   causes a fallback.
3. Do not add bit 7 to the fallback mask until fog is implemented. Rejecting drops the draw, which
   usually looks worse than drawing it unfogged.

**Effort:** S for the counter; M–L for fog itself, because the table registers are unmodelled.
**Related:** #888 (closed, host 3D path) and #2852 (the `TEX_CACHE_SPLIT` admission).

Open question: how ATI's driver programs Rage128 fog for mode 4 with
density = yon. Cronocide's ramp is a fitted guess, so this needs a real-hardware or QEMU-plus-ATI
trace.

### 6.2 Cap idle sleep while a 3D client owns the screen

- **Credit:** Sierra Burkhart,
  [`7985478505`](https://github.com/carbjo/PocketShaver/commit/798547850500a82078ea0ffcb0e6b5f19c284051)
  (2026-10-31). Capping the SynchIdleTime sleep at 1 ms during 3D took 4x4 Evolution from about 15 fps
  with freezes to 30–40 fps.
- **What we have:** VERIFIED. `emul_op.cpp` calls `idle_wait()` with no cap, and the app sets
  `idlewait true` by default.
- **First step:** record the `NS_IDLE_STAT=1` histogram and the fps during Deus Ex gameplay. Build a
  capped arm only if 3D spends more than 10 % of wall time in idle sleeps of 8 ms or more. The
  ownership signal would be "Rage128 3D submissions in the last N ms", not an HLE context.
- **Effort:** S to measure, M for the capped arm. **Risk:** medium (host CPU while idle). **Related:** #888.

### 6.3 (P3) Graphics-adjacent

- **Sharp-bilinear scaling:** carbjo
  [`c0f2a22867`](https://github.com/carbjo/PocketShaver/commit/c0f2a2286796788d9323a559c9377a0b656fe0a4).
  Use `SDL_SCALEMODE_PIXELART` (SDL 3.4 or later) as a `pixelart` value next to `scale_integer`
  rather than a custom shader.
- **CD-ROM read pacing for FMV titles:** carbjo
  [`ffed6682fb`](https://github.com/carbjo/PocketShaver/commit/ffed6682fb7c534ffefee872d487417930d25968).
  Build it only after finding a 9.2.2 title whose FMV runs too fast from an ISO.

### 6.4 (P3) Cronocide NQD raster ops

Cronocide's NQD raster ops (`aeb5a3c4`, `fc7f29d9`) are worth revisiting only if an NQD-hit census
shows them in use. ATI's 2D path does most 9.2.2 drawing.

### 6.5 Decision note: kanjitalk755 PR #332

[PR #332](https://github.com/kanjitalk755/macemu/pull/332) (asvitkine, +67.5k lines) ports the HLE
`gfxaccel` engine to SDL2 desktop OpenGL.

- **Merge likelihood: very low (VERIFIED from the thread; the PR is still open).** kanjitalk755
  asked for it to be put on hold, then wrote "I don't think this PR will be merged". In the same
  thread, carbjo said they want their repository to stay hand-written. RonaldPR said they are
  uncomfortable with the amount of AI-written code and will keep building from the existing fork.
  asvitkine plans a separate fork.
- **Provenance:** 100 of its 105 new files are byte-identical to RandoOnSteam `master` `5e993413ce`.
  That branch forked before Sierra Burkhart's November fixes (carbjo PR #38), so #332 lacks them.
- **Credit and licence:**
  - The PR credits RandoOnSteam by link only.
  - Sierra's credit survives only in file headers.
  - Of the 79 Sierra-copyright files, **35 have no GPL grant line**, and 6 files have no header at all.
  - RandoOnSteam's 19 files do carry GPL-2.0-or-later grants, which resolves the August caveat about
    Rando's files.
- **If it lands anywhere in our ancestry:**
  - Do **not** import `gfxaccel/`. It fabricates guest-visible RAVE/GL/Glide capability and bypasses
    the authentic Rage128 path that #681/#888 chose.
  - Triage the shared-file changes (`emul_op.cpp`, `thunks`, `rsrc_patches`, `video_sdl2`, `sony.cpp`
    and so on) one at a time, each with its own red test.
  - Use builds of it only as a Tier 1 *visual* differential, never as a Rage128 oracle.
  - Any adaptation would need written GPL confirmation for the files with no grant, and credit to
    Sierra's exact commits.

**Credit chain (VERIFIED):**

1. Sierra Burkhart wrote the Metal NQD/RAVE/GL/DSp engine (PocketShaver
   [`3fe2e32999`](https://github.com/carbjo/PocketShaver/commit/3fe2e329999aaeaa1503edf6e838c8d7697c142f),
   2026-06-09, plus PR #38).
2. Cronocide ported it to GLES (`35ca6d61b2`).
3. RandoOnSteam ported it to desktop OpenGL/SDL (PocketShaver PR 30, which RandoOnSteam closed without
   comment on 2026-09-14, then continued on their own `master`).
4. asvitkine opened #332 (`asvitkine/macemu:feat/gfxaccel-gl-sdl2`, `5c8c439b8e`), based on
   RandoOnSteam's `master`: 100 of 105 added files are identical, 5 differ, and 18 existing files are
   modified.

---

## 7. Host integration and app UX

### 7.1 Trackpad scroll accumulation

> **Status 2026-12-11: fixed in [PR #48](https://github.com/khawkins98/SheepStation/pull/48) (`27e047f8`).** Credits and port/reimplementation provenance are in the PR body and the code comments.

- **Credit:** carbjo,
  [`761d66fcb1`](https://github.com/carbjo/PocketShaver/commit/761d66fcb19920e84c6ae604c8b1ed866337adc8).
- **What we have:** VERIFIED. `shared/SDL/video_sdl3.cpp` calls `deliver_mouse_wheel(event.wheel.y < 0)`
  once per event regardless of magnitude, so a macOS trackpad's stream of fractional events
  over-scrolls.
- **Fix:** use SDL3's accumulated `event.wheel.integer_y` (added in SDL 3.2.12), or keep a local
  accumulator if older SDL3 must still build.
- **First step:** a unit test that feeds 20 events of `y = 0.1` and expects 2 steps, not 20.

### 7.2 SDL3 init failure is undetectable

> **Status 2026-12-11: fixed in [PR #48](https://github.com/khawkins98/SheepStation/pull/48) (`27e047f8`).** Credits and port/reimplementation provenance are in the PR body and the code comments.

- **Credit:** asvitkine,
  [`052ed9c02f`](https://github.com/kanjitalk755/macemu/commit/052ed9c02f684ba0086a411d56b443abc9f5cea1).
- **What we have:** VERIFIED.
  - `Unix/main_unix.cpp:2865` tests `SDL_Init(...) == -1`, but SDL3 returns `bool`, so failure passes
    silently.
  - `video_sdl3.cpp` passes `sdlrender` through verbatim, even though `"auto"` is documented as valid.
  - It does not fall back when `SDL_CreateRenderer` fails.
- **First step:** a unit test of the wrapper's polarity, then an injected-failure launch
  (`SDL_VIDEO_DRIVER=bogus`) that must surface a Console error rather than hang.

### 7.3 App Nap

- **Credit:** Bill Cavalieri (`sheepforce`
  [`MULTI-VM-AND-MCP.md`](https://github.com/billcavalieri/macemu/blob/6e90d26cde9eb59c268f1a6a7c650000ca02e186/SheepShaver/src/MacOSX/MULTI-VM-AND-MCP.md)).
- **What we have:** no reference to `beginActivityWithOptions`, `NSAppSleepDisabled` or App Nap
  anywhere.
- **First step:** occlude the window for 120 s and compare the rates of guest Ticks and presented
  frames against wall time. Adopt the opt-out only if the ratio drops.

### 7.4 Serial parity set in the wrong flag field

> **Status 2026-12-11: fixed in [PR #48](https://github.com/khawkins98/SheepStation/pull/48) (`27e047f8`).** Credits and port/reimplementation provenance are in the PR body and the code comments.

- **Credit:** nerdistmonk,
  [`f33c6a9b99`](https://github.com/nerdistmonk/basilisk68k/commit/f33c6a9b99bb6456a695e1527d66e21806be657b).
- **What we have:** VERIFIED. `shared/Unix/serial_unix.cpp` ORs `PARENB`/`PARODD` into `c_oflag`, so parity
  is never set in `c_cflag`. On Darwin those bit values mean `CRDLY` in `c_oflag`, and they do nothing
  only because `OPOST` is cleared (`serial_unix.cpp:82`). Non-standard rates (3600, 7200, 14400, 28800) are
  also rounded. Our KillIO and close hangs are already fixed independently.
- **First step:** extend `check_serial_unix_open_test.py` to assert that `c_cflag` has
  `PARENB|PARODD` after an odd-parity `SerReset`. For exact rates, use `IOSSIOSPEED` on macOS.

### 7.5 (P3) Host and UX

- **SDL3 recentre on guest resolution switch:** asvitkine
  [`4ca9d4bf35`](https://github.com/asvitkine/macemu/commit/4ca9d4bf35) (unmerged). Our code recentres
  only on non-macOS hosts.
- **`PrefsRemoveItem` head unlink (fixed in [PR #48](https://github.com/khawkins98/SheepStation/pull/48)):** `shared/prefs.cpp:500` drops the whole list when it removes the
  first node (asvitkine `052ed9c02f`). The fix is trivial and the impact low.
- **Printing alternatives:**
  - cat7's raster "Host Printer" DRVR (PDF or CUPS with no PostScript,
    [`3a8278dd18`](https://github.com/cat7/macemu-cat7/commit/3a8278dd187a8bee69c9b411006374f9544d417a)).
  - nerdistmonk's FileWriter, an ImageWriter II that writes PNG pages
    ([`0a1a072cd1`](https://github.com/nerdistmonk/basilisk68k/commit/0a1a072cd16d93a9a27671313ca3bba11613f0c3)).

  Relevant only if we find 9.2.2 apps that fail with LaserWriter 8 on our LPD/PostScript printer.
- **Toolchain hygiene:**
  - K&R-to-ANSI in slirp: Ricky Zhang
    [`3a528c50e5`](https://github.com/cebix/macemu/commit/3a528c50e5), with an asvitkine follow-up.
  - `std::unary_function` removal in `nvmemfun.hpp`: Terence Ordona
    [`d820e9bc7c`](https://github.com/kanjitalk755/macemu/commit/d820e9bc7c).
  - `sprintf` to `snprintf`: asvitkine.

  Red test: build with `-std=c++20 -Werror=deprecated-declarations`, and with C23 without the gnu89
  probe.

---

## 8. Tooling, diagnostics and automation

### 8.1 Fuzz harnesses

- **Credit:** SavantEnvs (authored by the bot account `fas-devbot`, committed by `mayhem-sync`),
  [`274123c42c`](https://github.com/SavantEnvs/macemu/commit/274123c42cc5069fef65ecc100960e5a54ff3621)
  (Mayhem/libFuzzer targets for `slirp_input`, `tcp_emu`, `DecodeROM`, prefs, sparsebundle and
  bincue). The harness files have no licence headers, so write fresh ones (Tier 2).
- **What we have:** no fuzz targets. Guest-controlled parsers include slirp, the new printer's LPD
  control file and PostScript intake, and the clipboard codecs (§1.4 shows that codec already guards
  its offsets, which is the kind of check a fuzzer would confirm).
- **First step:** ASan libFuzzer targets for `slirp_input` and the LPD control-file parser in the
  `tools` tier, each run for a fixed number of executions in CI.

### 8.2 Resource-load trace

- **Credit:** MetalSnake, ouro-macemu
  [`f3401c262e`](https://github.com/metalsnake-classic-mac-ports/ouro-macemu/commit/f3401c262ef156a8f2f636bbb1a291234002a88e)
  (`MACEMU_TRACE_RSRC`, explicit GPL-2.0-or-later), building on Mihai Parparita's hook
  ([`21d0ae3135`](https://github.com/mihaip/macemu/commit/21d0ae3135cffc4c367a6bd4b9b1900234f34661),
  [`678e5ca152`](https://github.com/mihaip/macemu/commit/678e5ca152943940ed11b83a7d873eb5949163fe)).
- **What it does:** writes one TSV row per resource handed out. Both authors found independently that
  the type left in D3 at CheckLoad is often stale during preload, so they resolve type and ID **by
  handle through the resource-map chain**.
- **What we have:** targeted `[RSRC-CHECKLOAD]` witnesses only. Check whether our own `OP_CHECKLOAD`
  type and ID reads (`a[7]`/`a[2]`) can be stale in the same way before any diagnostic keys on them.
- **First step:** a default-off `NS_TRACE_RSRC=path` on a boot to Finder. Spot-check rows against the
  System file's resource map, and resolve 9.2.2 file names through the FCB extension table.

### 8.3 MCP adapter and guest readiness agent

- **Credit:** Bill Cavalieri, `sheepforce`
  ([`2df196c6c3`](https://github.com/billcavalieri/macemu/commit/2df196c6c3f3419f3485e6f027d410845ece28f5),
  plus `MULTI-VM-AND-MCP.md`, `SHEEP-SHEARS-PLAN.md` and `SHEEPBENCH.md`). Prior art:
  LoetLuemmel/AppleBridge (MIT) and cesarse/vintage-utm-mcp (Unlicense).
- **What it does:**
  - Each VM has a 0600 Unix socket that speaks newline-delimited JSON: status, screenshot, closed-loop
    mouse moves, typing, and clean shutdown.
  - The manager runs an MCP server on loopback, protected by a Keychain bearer token, `Host` checks and
    `Origin` rejection, and limited to VMs the user has opted in.
  - A Retro68 guest agent signals readiness through a guarded native opcode.
  - SheepBench reports JIT on/off and the percentage of native speed.
- **What we have:** an extensive RPC control plane (`Unix/rpc_server.cpp`), guest tools, image locking
  and NVRAM custody. There is **no MCP endpoint and no guest readiness channel**.
- **Licence:** `shears.cpp` has no permission text, so this is design-only (Tier 2).
- **First step:** a thin, opt-in, per-VM MCP adapter over the existing RPC that copies the
  Host/Origin/token rules. The e2e gate: an MCP client boots 9.2.2, waits until ready, takes a
  screenshot and shuts down cleanly.

### 8.4 (P3) Tooling

- **QEMU oracle drift to record before any upgrade of the pinned 11.0.2:**
  - [§1.5](#15-openpic-loses-edge-irqs-masked-by-ctpr), the OpenPIC CTPR change.
  - Writing zero to DEC now raises the edge
    ([`901bb23ef4`](https://github.com/qemu/qemu/commit/901bb23ef4ef7ef18833630830723486705b1b74),
    Kirill A. Korinsky). Our `VirtClockWriteDEC` latches only an MSB 0→1 edge.
  - The macio IDE DMA callback fix
    ([`defe8cc7d4`](https://github.com/qemu/qemu/commit/defe8cc7d4b4a4659899e3b8e775a6d7a6f867b1),
    Mark Cave-Ayland).

  Add a "known oracle deltas after 11.0.2" row to the oracle docs, and give QEMU a row in the
  related-project registry.
- **Toolbox-trap enter/return observer:** Mihai Parparita's `resedit-mode` ring buffer pairs each trap
  entry with its return by PC and SP. It is a BasiliskII-only technique for a future trap-level tracer.

---

## 9. Projects to watch

| Project | Why | Licence notes |
|---|---|---|
| [billcavalieri/macemu](https://github.com/billcavalieri/macemu) `sheepforce` (`6e90d26cde`, 303 commits, +137k) | An independent NewWorld Mac OS 9.2.1 effort with its own ARM64 JIT, per-VM NVRAM, the MCP plane and "SheepBlaster" audio. Its notes cite SheepStation's published invariants and say no SheepStation code was copied. **Its JIT and audio work was not reviewed in depth this pass.** | New files say "(C) Bill Cavalieri / Part of SheepShaver"; some have no grant |
| [cat7/macemu-cat7](https://github.com/cat7/macemu-cat7) | A third independent 9.1/9.2 path (stock SheepShaver, host-side NanoKernel 2 services, presented as a G4), plus USB pass-through, sound input and a host printer. It is not a GitHub fork, so fork enumeration misses it. | Inherited GPL-2.0-or-later; no repo licence metadata |
| [asvitkine/macemu](https://github.com/asvitkine/macemu) | Source of most of the upstream fixes this window. It will likely become asvitkine's own fork with gfxaccel. Watch `extfs-macos9-fixes`, `fix/sdl3-recenter-on-resize`, `vm-bundle-support` and `imgui-prefs-*`. | GPL-2.0-or-later headers |
| [RandoOnSteam/PocketShaver](https://github.com/RandoOnSteam/PocketShaver) | Continues the desktop OpenGL/Glide line; source of #332. | Its own files carry GPL grants; Sierra's files vary |
| [invariablyafk/macemu](https://github.com/invariablyafk/macemu), [LoetLuemmel/macemu](https://github.com/LoetLuemmel/macemu) | Small, carefully analysed macOS bug fixes (§1.2, §2.1, §2.4; §1.4 turned out to be guarded here already). Watch all branches, not just `master`. | GPL-2.0-or-later |
| [metalsnake-classic-mac-ports/ouro-macemu](https://github.com/metalsnake-classic-mac-ports/ouro-macemu) `ouro` | Collects fixes from other forks, plus headless runs, a scripting monitor and the resource trace. | GPL-2.0-or-later |
| [e-z-g/macemu](https://github.com/e-z-g/macemu) | arm64 concurrency (§1.1) and scripted macOS runs. | GPL-2.0-or-later |
| alollini/ShapeShiftShaver, matjam/os9-enforcer (MIT) | A G4 bit-accuracy probe (possible CPU oracle), and a memory-protection and preemption patch for 9.2.2 NewWorld that could serve as a stress target. | ShapeShiftShaver has no licence metadata |
| [zenwheel/macemu](https://github.com/zenwheel/macemu) (Scott Jann) | `sheepshaver-udptunnel` (`4207d527dd` "SheepShaver: build and run natively on arm64 macOS", `2606c90bae` udptunnel) and `appletalk-bridge` (AMQP Ethernet), 2026-11-19. Another arm64 macOS SheepShaver build, and AppleTalk bridging relevant to #3580. **Missed by the first pass** (it was recorded as a mirror). | Inherited GPL-2.0-or-later |
| [Shaah/SheepStation](https://github.com/Shaah/SheepStation) | The first fork of the public SheepStation repo. It is a pure mirror (0 ahead) and was recorded only. | — |

These are dropped from active watching: robxnano (four refs dormant since late 2024) and uyjulian
`core_cleanup`. Check them at a slower cadence.

---

## 10. Ledger refresh

The branch tips, new watchlist rows and refresh-procedure changes from this sweep live in
[`UPSTREAM-LINEAGE-SYNC.md`](../UPSTREAM-LINEAGE-SYNC.md), the one canonical home for tips. The
ledger also records #681's closure (2026-08-25) and the closed PocketShaver PR 30. The #717 note in
`FORK-ECOSYSTEM.md` records the §1.1 falsification and its fix in [#51](https://github.com/khawkins98/SheepStation/pull/51).

The fork-network sweep covered about 340 forks across the kanjitalk755, cebix, rcarmo, PocketShaver
and SheepStation networks, plus 112 search hits.

- Forks with relevant work of their own are in §9.
- Forks with their own but out-of-scope work are in Considered and dropped.
- The rest were mirrors.
- The red-team review found one relevant fork the first pass had labelled a mirror (zenwheel, §9).

---

## Credits

These are the people whose work this register draws on. Name them in code comments where a technique
is used.

| Person (login) | Ideas |
|---|---|
| e-z-g | §1.1, §3.3 |
| invariablyafk | §1.2, §2.1 |
| Alexei Svitkine (asvitkine) | §1.2, §1.3, §4.1, §4.3, §7.2, §7.5; #332 |
| Pit Förster (LoetLuemmel) | §1.4 (P3), §2.4 |
| Kirill A. Korinsky (QEMU) and Mark Cave-Ayland (QEMU maintainer) | §1.5, §8.4 |
| Benjamin Herrenschmidt (ozbenh, Snow) | §2.2, §2.3, §3.1, §4.2 |
| Carl Björkman (carbjo) | §3.1, §6.3, §7.1 |
| probonopd (DingusPPC) | §3.1 |
| cat7 | §3.2, §7.5 |
| Photosounder | §4.1, §5.2 |
| Mihai Parparita (mihaip) | §4.3, §5.1, §8.2, §8.4 |
| Guilherme Rambo (insidegui) | §4.3 |
| Rui Carmo (rcarmo) | §5.3 |
| Andy Vandijck (andyvand) | §5.3 |
| Sierra Burkhart (sierra760) | §6.1, §6.2; original Metal HLE engine |
| Cronocide | §6.1, §6.4 |
| RandoOnSteam | §6.1 |
| Bill Cavalieri (billcavalieri) | §7.3, §8.3 |
| nerdistmonk | §7.4, §7.5 |
| Ricky Zhang (rickyzhang82), Terence Ordona (tordona) | §7.5 |
| SavantEnvs | §8.1 |
| MetalSnake (`Metal-Snake`; org `metalsnake-classic-mac-ports`) | §8.2 |
| Scott Jann (zenwheel) | §9 |

Several donor commits (Cronocide, cat7, LoetLuemmel, SavantEnvs, MetalSnake, nerdistmonk, e-z-g) carry
AI-assistant co-author or session trailers. That does not change their licence, but it is one more reason to
check each file's header before any Tier 3 port.

## Considered and dropped

- **Same-bug-but-unreachable or minor (kanjitalk755 window):**
  - `052ed9c02f` also fixes `ZapPRAM` ignoring `vmdir`. `shared/Unix/xpram_unix.cpp` has the same bug,
    but only the GTK prefs editor calls it.
  - `78c5a920df` switches slirp to `-std=gnu99`. Ours uses a gnu89 probe in `configure.ac`. File it
    with §7.5 toolchain hygiene.
  - kanjitalk755 PR #329 (asvitkine's larger ExtFS rework, closed in favour of #330) is the twin of
    cebix #297 (§4.3).
- **Forks with their own commits, out of scope or minor:**
  - dbarth `patches`: UDP tunnel peer, IOSurface screen share, `onclose` pref.
  - benbaez `apple-silicon-build-fixes`: a macOS 26 build fix that does **not** add an aarch64
    `testandset`.
  - takasky85/sheepshaverimagewriter: ImageWriter output to a file; compare §7.5 printing.
  - Ploos-AS/MacSandbox, raytran08 `netbsd-wscons`, quatric/macemu-wii, sierra760 `jit-ios`.
- **Already in SheepStation:**
  - The styled-clipboard offset guard (LoetLuemmel `f06fa0ed1f`): see §1.4.
  - `stfiwx` (asvitkine `40bbf669e2`): in both the interpreter and the JIT, with a QEMU-oracle test.
  - The audio_sdl3 shutdown deadlock fix.
  - Fatal Mach exceptions without GUI teardown (lucaji `e2989b6552`): a different design.
  - The slirp `%256s` overflows.
  - The subfe/adde carry fix (rcarmo PR #1). It is our own PR from 2026-06-03, and rcarmo master now
    uses the same CMP+ADCS pattern, so **it can be closed**.
  - The AltiVec merge/permute aliasing fix (alollini, kanjitalk #333/#335).
  - The serial KillIO and close hangs.
  - mihaip's block-bounds fixes (#3008).
  - DingusPPC's trap operand order, `tlbie` flush, DBDMA run-until-STOP, ATI VBL latch, VIA T2 race,
    screensaver and Command/Option swap.
  - Snow's clipboard logical addressing and AFP type synthesis.
  - The Cuda ADB reply format.
  - e-z-g's `[present]` metrics and disk-audio receipts (mostly present).
- **Doesn't apply:**
  - The dtseto `macosnewgoto` and `repair` branches: BasiliskII UAE 68k JIT and a 68000 test corpus.
  - Cronocide's AltiVec-to-NEON lowering: we are already ahead.
  - rcarmo's order-insensitive checksum, constant-fold widths and exit-status masking: we use
    `memcmp` reuse and #1925 zero-extension, and our scripts are already correct.
  - The UDP tunnel and AppleTalk-only mode, the 68k FPU and `uae_cpu` work, the SCC (omega1119), Windows
    and Win64 work, the Wii and NetBSD ports, Windows ARM64, CI-only forks, FreeDesktop metadata, the
    cxmon Ctrl+Z trigger, VM bundles, and the ImGui prefs (the Tauri app owns these).
- **Rejected by design:**
  - Importing `gfxaccel` or the Glide engine (see §6.5).
  - Gestalt RAVE descriptors.
  - Rando's automatic disk-image repair on mount.
  - billcavalieri's statically linked qcow/CHD support through the QEMU block layer: a large
    dependency and licence surface.
  - Snow's AFP-over-AppleTalk transport: slirp drops non-IP frames, so the VDE route (#3580) is the
    better place for it.
  - UTM's mac99 EDID modes and Infinite Mac's archive unwrapping (Apache-2.0, already covered).
  - DingusPPC's THRMn SPRs and its ARM64 FPSR test-and-clear (GPL-3.0; no consumer or profile yet).

## Open questions

1. Does Mac OS 9.2.2 hit §1.1 or §1.2 in practice? Do any known stalls, "network hesitates" reports or
   `INTFLAG` flakes in the falsification ledger correlate with them? Both fixes stand on their own,
   but a guest-visible claim needs a measurement.
2. Does 9.2.2's NanoKernel ever raise CTPR above 0 while an edge source is pending (§1.5)? The
   counters exist.
3. Do Sound Manager completions stall with no host audio device (§3.1)?
4. Should a JIT/audio reviewer go through billcavalieri `sheepforce` (its "mill" JIT and SheepBlaster's
   Apple Mixer pull design, including the QuickTime/iTunes end-of-song hazards in `b9086202d2`)?
5. Is the always-on mapping from `10.0.2.x` to host loopback intended policy (§2.3)? If so, it belongs
   in the user networking docs.
6. Should the oracle pin move from QEMU 11.0.2 now that §1.5 and §8.4 are known deltas?
7. Courtesy: once we credit scenario leads publicly, should we tell Sierra Burkhart, RandoOnSteam and
   carbjo? A follow-up note to carbjo was promised in the PR 30 thread on 2026-08-12. This audit made
   no outside contact.
