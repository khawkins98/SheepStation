# Booting Mac OS 9.2.2 to a settled Finder with guest VM **ON**

> **Post-`#3509`/`#3510`/`#3451` status (`origin/main`, updated 2026-11-29):** This page preserves the
> **historical `v02.27` Routed Memory recipe** (`heavy-finder-v0227-vmon` + the 15 Routed flags in §1.3,
> written 2026-09-18). On current `origin/main`, that §1.3 Routed command **does not boot** (it fails
> closed at startup with `exit(78)`: `#3509` and `#3510` retired Routed Memory and `ns_m18_vm_shadow_publish()`,
> and `ns_xlate_prepare()` refuses `NS_M18_EDP_REDIRECT=1` with `[XLATE] REFUSED reason=edp-redirect-requested`;
> `#2210` also deleted `NS_M18_VECTOR_LANE`).
>
> **Live NewWorld VM-on on `origin/main`:** runs exclusively under **Coherent Memory** on exact universal
> **Mac OS 9.2.2 (`v02.28`)** at **128 / 256 / 512 MiB** (`newworld-native-product-v0228`,
> `newworld-e2e-v0228`, or `sheep boot --optical <iso-922>` / `--system <disk-922>`), where `#3451`
> honours the guest's Memory control panel setting by default when `NS_M18_GUEST_VM_OFF` is unset. See
> [`../planning/2026-11-27-COHERENT-VM-ON-DESIGN.md`](../planning/2026-11-27-COHERENT-VM-ON-DESIGN.md)
> and [`../TESTING.md#virtual-memory-arms-in-live-newworld-tests`](../TESTING.md#virtual-memory-arms-in-live-newworld-tests).

**Historical status (2026-09-18..2026-09-24, Routed `v02.27` era): a recipe with a measured success rate, not a promise.** Written 2026-09-18 because the
Routed `v02.27` VM-on arm had reached a settled Finder desktop and no document said how. Everything
in §1–§6 below preserves that historical `v02.27` Routed campaign and its retained artifacts verbatim.

This is the **VM-on** counterpart to [`FINDER-BASELINE-RECIPE.md`](FINDER-BASELINE-RECIPE.md),
which is the **VM-off** anchor on different media. They are different arms; do not substitute one
for the other.

⚠ **Reaching Finder is not "the VM-on frontier is closed."**
<!-- CLAIM-REF: 1691-VMON-DESKTOP-SURVIVES-TO-THE-CAP status=PARTLY_WITHDRAWN -->

★ **What this recipe reliably produces: a desktop that RENDERS COMPLETELY.** ⛔ **What it does
NOT produce, and what this line claimed until 2026-09-19: a run that survives to the 900 s cap.**
With `NS_M18_HLE_GUEST_BUFFER_XLATE=1` (added to §1.3 by [#1740](https://github.com/khawkins98/NewSheep/issues/1740)) an interleaved C,T,C,T pair had
controls dying 50.6 / 59.1 s past `[READY]` and treatments **ended by our own 900 s cap** at
≥498 / ≥485 s (`/Users/Shared/macemu/dumps/i1691-ctct-20260919/`) — and that was written here as
*"and were ended by our own 900 s cap, not by a fault"*, which read as a property of the arm.
**It is not.** A run of this recipe **exactly as published — canonical prefs, zero env deltas —**
reached a complete desktop and then **died at ~755 s on `SIGSEGV ea 0x4000102d64e8` in
`ReadMacInt32`** (`EXIT=70 TIMED_OUT=0`; `/Users/Shared/macemu/dumps/ken-watch2-20260919/`, run
dir `S/`). ⚠ *2026-09-24: two later recipe runs, on binaries that carry [#1772](https://github.com/khawkins98/NewSheep/issues/1772)'s guard for that site,
reached `[READY]` and ran to the 900 s cap with 0 `SIGSEGV` (n=1 each, host INVADED, not a rate, not
attributable to one PR): [#1883 `B1`](https://github.com/khawkins98/NewSheep/issues/1883#issuecomment-5801741324) and [#1958 `vmon-i1958-S`](https://github.com/khawkins98/NewSheep/issues/1958#issuecomment-5802014528).*
★ That is the next flat-accessor site along, **1,768 bytes** past the buffer [#1703](https://github.com/khawkins98/NewSheep/issues/1703)'s
gate refuses — the prediction in
[#1760](https://github.com/khawkins98/NewSheep/issues/1760) §1b, reproduced. Ledger row:
`1691-VMON-DESKTOP-SURVIVES-TO-THE-CAP`.

⚠ **So a survival figure here is a floor on one run, never a lifetime, and never a rate** — see
[§6 Honest n](#6-honest-n), which withdrew the rate headline because the denominator had never been
defined. Since 2026-09-24 §6.1 defines it, and §6.4 says how a rate may be quoted. ⛔ And **nobody has DRIVEN this desktop**: no click or
keystroke has ever been delivered on this arm. See [§5 What still fails](#5-what-still-fails).

---

## 1. The recipe

### 1.1 Build

Fresh worktree on the commit you are quoting — a stale binary is not evidence.

⚠ **Pick your own worktree path.** This block hardcoded `/tmp/wt-vmon` until 2026-09-19, on a host
several agents share: two recipe-followers collide on the same directory, and the survivors
accumulate ([#1697](https://github.com/khawkins98/NewSheep/issues/1697) counts ~160 worktrees /
41 GB). `$WT` below is yours; `git worktree remove` it when you are done.

⛔ **A fresh worktree is missing every ignored bootstrap artefact** — configure state, the e2e
venv, `SheepStation/node_modules`. `CONTRIBUTING.md`'s worktree block states the class and
`SheepShaver/tools/sheep doctor` (= `make doctor`) reports all of it in one command; the block
below covers only what **this** recipe needs.

⛔ **The venv is NOT in a fresh worktree, and §1.3 will not run without it.**
`SheepShaver/e2e/.gitignore` line 1 is `.venv/`, so a new checkout has none, and §1.3's
`SheepShaver/e2e/.venv/bin/python` dies `exit 127`. `e2e` uses `shm`/`RpcConsole` by default, while
`ss-visual-capture.py` / `sse2e.vnc` only use `vncdotool` if installed optionally for legacy VNC
capture (and still require the venv for `sse2e`/Pillow). Build the venv in the same pass; `make e2e-setup`
owns it (`SheepShaver/Makefile`, target `e2e/.venv/.installed`). Measured 2026-09-19: an agent hit
the `127` **after** its seventh load-gate attempt finally passed, i.e. after ~50 minutes of
refusals, and had to start the wait over.

```bash
WT=$(mktemp -d /tmp/wt-vmon.XXXXXX)   # or any path of your own; NOT a shared fixed name
cd /path/to/sheepstation
git fetch
git worktree add --detach "$WT" origin/main

cd "$WT/SheepShaver/src/Unix"
NO_CONFIGURE=1 ./autogen.sh
./configure --enable-sdl-video --enable-sdl-audio --enable-jit \
  --without-gtk --without-x --without-esd --with-vdeplug \
  CPPFLAGS=-I/opt/homebrew/include LDFLAGS=-L/opt/homebrew/lib \
  CC="$PWD/../../tools/ns-ccache gcc" CXX="$PWD/../../tools/ns-ccache g++"
make -C "$WT/SheepShaver" build-ss
make -C "$WT/SheepShaver" e2e-setup     # creates e2e/.venv -- §1.3 needs it
```

**Minimum commit: `336d3b445`** (`fix(1620): admit composite READS on attested host apertures`,
PR [#1690](https://github.com/khawkins98/NewSheep/issues/1690)). Earlier commits on this arm die at ~166 s on
`[GUEST-DATA-MMU] FATAL pc=3f975e14 op=7c6060ce composite=3 reject=8`.

### 1.2 Host precondition — this is not optional

**Scope:** this section retains the registered, window-dependent VM-on convergence
protocol, not admission for every functional test. For ordinary window, Finder-pixel,
input or shutdown correctness, [HOW-WE-WORK §Boots](../dev/HOW-WE-WORK.md#boots) instead
requires load recording without a threshold wait. A functional run is not qualified
for this recipe's matched-regime timing/convergence comparisons. Historical receipts
and their original void rules are unchanged by that policy distinction.

**Every earlier arm on this path was right-censored by a busy host.** That is why a boot that
works was not seen for months: the runs were real, the host was not quiet, and the guest never
got far enough to settle a desktop. Gate on the canonical load gate and **do not bypass it**:

```bash
sh SheepShaver/tools/diagnostics/ns-loadgate.sh wait --log $D/S-loadgate.log   # exit 3 = REFUSED, do not boot
```

⚠ **`ns-loadgate.sh` has no `--help`.** `sh ns-loadgate.sh --help` prints
`ns-loadgate.sh: unknown command '--help'` and exits **2** (verified 2026-09-19). The commands are
`wait | sample | monitor | report`; the exit-code contract is in the script's own header comment —
**0** PASS or ACCEPTED-HIGH, **2** usage or unreadable load source, **3** REFUSED, and `report` and
`monitor` always exit 0 because they describe rather than adjudicate.

- **Do NOT set `NS_LOADGATE_ACCEPT_HIGH`.** A refusal is the outcome; run later.
- Run `ns-loadgate.sh monitor` for the whole boot and `report --phase pre|during` afterwards, so
  a mid-run invasion is visible in the evidence.
- Use `SheepShaver/tools/ns-host-lease exclusive --purpose "..." --` (or `--boot-arg=--exclusive`
  to `ss-slot-boot.sh`), which acquires the unified FIFO-fair kernel `flock(2)` at
  `/tmp/ns-boot-flock` ([`README-slots.md`](../../SheepShaver/tools/README-slots.md#the-tmpns-boot-lock-owner-file-and-when-a-lock-is-dead-1608-follow-up)).
  Do not hand-roll `mkdir /tmp/ns-boot-lock` anymore.
- Never kill a process you did not start, and never by name. Kill your own monitor by its PID.

⛔ **Do NOT hold exclusive boot admission across the load-gate wait.** `ns-loadgate.sh wait` caps each
attempt at 300 s and is *expected* to refuse repeatedly — holding an exclusive boot lock through an
hour of load-gate refusals silently blocks every other agent on the host. The order that avoids it:

1. **Run the gate without the boot lock**, looping `ns-loadgate.sh wait` until it exits 0.
2. **Then** enter `ns-host-lease exclusive` (which queues in FIFO order on `/tmp/ns-boot-flock`).
3. **Re-sample once while holding it** (`ns-loadgate.sh sample --phase pre --log $D/S-loadgate.log`)
   and only boot if that sample is still under threshold — otherwise exit the lock and go back to 1.
   This is what makes the pass you act on a pass you hold the lock for.
4. Boot; the kernel `flock` releases automatically when the wrapped command exits.

⚠ **This ordering is a stated convention, not a measured result.** It trades a small window
(between the gate pass and acquiring the lock) for not blocking the host during the wait; nothing here
measures how often another agent wins that window. If you deliberately hold across the wait
anyway, say so in `--purpose` so queued waiters can read your hold as legitimate.

### 1.3 The boot

> ⛔ **Historical Routed `v02.27` recipe — retired on `origin/main` after `#3509` / `#3510`:** On
> `origin/main`, `NS_M18_EDP_REDIRECT=1` is refused at startup (`[XLATE] REFUSED
> reason=edp-redirect-requested` → `[ARCHITECTURE] REFUSED ... xlate-refused`, `exit(78)`) and
> `ns_m18_vm_shadow_publish()` is permanently retired (`[NW-VM-SHADOW] RETIRED`). Use Coherent
> VM-on on exact `v02.28` (`newworld-native-product-v0228` / `newworld-e2e-v0228`) for current
> VM-on runs; the 15-flag `v02.27` command below is preserved strictly for reproducing historical
> pre-`#3509` artifacts.

ROM 9.0.1 NewWorld **v02.27** x guest **VM-on** x `photoshop701-clean-benchmark-v2.dsk`
(profile `heavy-finder-v0227-vmon`), 256 MiB, prefs
`SheepShaver/tools/prefs-templates/visual-park-v0227.prefs`.

```bash
D="$(SheepShaver/tools/ns-dumps-root.sh --create)/<your-evidence-dir>"
SheepShaver/e2e/.venv/bin/python SheepShaver/tools/core/ss-visual-capture.py \
  --label vmon-finder --out $D/S \
  --profile heavy-finder-v0227-vmon \
  --prefs SheepShaver/tools/prefs-templates/visual-park-v0227.prefs \
  --timeout 900 \
  --schedule 30,60,90,150,210,270,330,390,450,510,570,630,690,750,810,870,895 \
  --boot-arg=--exclusive \
  --env NS_M18_INTERP_EMULOP_DEPTH1=1 \
  --env NS_TERM_DUMP=1 \
  --env NS_VM_SELECTOR_CENSUS=1 \
  --env NS_UI_AUTH=1 \
  --env NS_M18_ARENA_PAST_RAM_FAULT=1 \
  --env NS_M18_EDP_REDIRECT=1 \
  --env NS_M18_EDP_REDIRECT_ALLOW_IPL_MIRROR=1 \
  --env NS_M18_DATA_TXN_HOST_APERTURE=1 \
  --env NS_FATAL_EXIT_DUMPS=1 \
  --env NS_M18_ARENA_PAST_RAM_FAULT_FLOOR=bank0 \
  --env NS_MEMRETRY_TOKEN_ROUTE=1 \
  --env NS_M18_APR_EXT_BOUND=logical \
  --env NS_M18_COMPOSITE_APERTURE_WRITES=1 \
  --env NS_M18_HLE_GUEST_BUFFER_XLATE=1 \
  --env NS_EXIT_RAMDUMP=$D/S-ram-at-exit.bin
```

ⓘ **`NS_M18_EDP_REDIRECT_ALLOW_IPL_MIRROR=1` is here only so the EDP redirect will arm. On this
arm it has no effect.** The profile sets `NS_M18_IPL_MIRROR=1`, and without this override
`NS_M18_EDP_REDIRECT` refuses that combination and calls `exit(2)` before the guest starts. That
is a harness exit, so dropping the override alone is **not** a valid ablation. Once armed, the
mirror copies nothing on this arm: all 12 retained recipe-arm logs print `copies=0` at all three
copy sites, both before and after the redirect activates ([#1883](https://github.com/khawkins98/NewSheep/issues/1883), VERIFIED from retained logs).
The one alternative, `NS_M18_IPL_MIRROR=0` in place of the override, has **not** been measured and
is only SUSPECTED to be equivalent, so the recipe keeps the override
([#1883 plan](https://github.com/khawkins98/NewSheep/issues/1883#issuecomment-5790021458), Z2/Z3).

`NS_M18_APR_EXT_BOUND=logical` is **now the default** ([#1883](https://github.com/khawkins98/NewSheep/issues/1883) Z6), so on a binary built after that
change the line above is redundant. It stays in the command on purpose, for two reasons:

- **The same command runs the same arm on older binaries.** A pre-Z6 binary still defaults to the
  wrong-field `configured` bound ([#1653](https://github.com/khawkins98/NewSheep/issues/1653)). Dropping the line would silently change the arm whenever
  someone re-runs the recipe on a retained or bisected build.
- **The run records its own intent.** With the line, the arm-time receipt reads
  `EXT-BOUND logical: … source=env [NS_M18_APR_EXT_BOUND='logical']`. Without it, the receipt
  reads `source=default`. Both are the same arm, so the §1.4 greps accept either.

`NS_M18_APR_EXT_BOUND=configured` is the retained rollback control that restores the pre-[#1653](https://github.com/khawkins98/NewSheep/issues/1653)
bound (kept permanently, [#1955](https://github.com/khawkins98/NewSheep/issues/1955)). Use it only to reproduce a historical control or to diagnose a
field report.

`NS_M18_DATA_TXN_HOST_APERTURE=1` and `NS_M18_COMPOSITE_APERTURE_WRITES=1` are **also now the
default** ([#1883](https://github.com/khawkins98/NewSheep/issues/1883)), for the same reasons and with the same caveat: the lines stay so the command runs
the same arm on a binary built before the flip. With either gate off, an attested framebuffer
aperture endpoint is refused and the canonical DR=1 callers `abort()` with `[GUEST-DATA-MMU] FATAL`,
so the flip changes only runs that would otherwise have died there. On a post-flip binary the arming
line reads `[DATA-TXN-HOST-APERTURE] ARMED (#1620 T8) source=env … which is ARMED (source=env; …)`;
without the env lines both say `source=default`. The §1.4 grep matches either. `=0` on either env is
the retained rollback control ([#1955](https://github.com/khawkins98/NewSheep/issues/1955)). With the parent gate at `=0` the line becomes `[DATA-TXN-HOST-APERTURE] OFF
(OPT-OUT …)` and the sub-gate is not consulted.

`NS_M18_HLE_GUEST_BUFFER_XLATE=1` is **also now the default** ([#1883](https://github.com/khawkins98/NewSheep/issues/1883)), and its line stays for the
same reason as the bound's: the same command must run the same arm on a pre-flip binary. On a
post-flip binary the banner reads `[HLE-GUEST-BUFFER-XLATE] gate=ARMED source=env …` with the line
and `source=default` without it. `NS_M18_HLE_GUEST_BUFFER_XLATE=0` is the retained rollback control
([#1955](https://github.com/khawkins98/NewSheep/issues/1955)) and prints `gate=off (OPT-OUT, retained temporarily; …)`; that log text predates [#1955](https://github.com/khawkins98/NewSheep/issues/1955).

`NS_M18_INTERP_EMULOP_DEPTH1=1` is **also now the default** ([#1883](https://github.com/khawkins98/NewSheep/issues/1883), following the TD2 necessity
arm and [I1883-DEPTH1-EMULOP-REVIEW.md](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1883-DEPTH1-EMULOP-REVIEW.md)). Its line stays for the
same reason as the bound's: on a pre-flip binary, dropping it brings back the [#1451](https://github.com/khawkins98/NewSheep/issues/1451) `fe73` bomb
(`$AF0` → `000a`, `$FE06` silent from ordinal ~195,730). On a post-flip binary the arming line
reads `[EMULOP-BRIDGE-D1] ARMED: NS_M18_INTERP_EMULOP_DEPTH1=ON source=env …` with the line and
`source=default` without it, and the exit summary ends `gate_source=…`. `=0` is the retained
rollback control ([#1955](https://github.com/khawkins98/NewSheep/issues/1955)) and prints `NOT-REQUESTED: … =OFF source=env`. The arming line is **lazy**: it prints on
the first depth-1 arrival after `[NW-VM-SHADOW] INSTALLED`, so a VM-off, OldWorld or paravirtual
run never prints it and reports `UNRESOLVED (site never reached)` at exit.

The past-RAM fault cluster, `NS_M18_ARENA_PAST_RAM_FAULT=1`, `NS_M18_ARENA_PAST_RAM_FAULT_FLOOR=bank0`
and `NS_MEMRETRY_TOKEN_ROUTE=1`, is **also now the default** ([#1883](https://github.com/khawkins98/NewSheep/issues/1883), after the TF necessity arm and
[I1883-PAST-RAM-FAULT-REVIEW.md](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1883-PAST-RAM-FAULT-REVIEW.md)). The three lines stay for the same
reason as the bound's: on a pre-flip binary, dropping the floor brings back the [#1621](https://github.com/khawkins98/NewSheep/issues/1621) `SIGSEGV ea
0x440098000053` at ordinal ~269,327, and dropping the gate brings back the [#1603](https://github.com/khawkins98/NewSheep/issues/1603) storm. On a
post-flip binary the receipts end `source=env` with the lines and `source=default` without them:
`[ARENA-PAST-RAM-FAULT] ARMED: … source=…`, `[ARENA-PAST-RAM-FAULT] ARMED floor=bank0: … source=…`
and `[MEMRETRY-TOKEN] ARMED … source=…`; the exit lines carry `source= floor= floor_source=` and
`SUMMARY armed= track= source=`. `=0` on any of the three is a retained rollback control ([#1955](https://github.com/khawkins98/NewSheep/issues/1955))
(`… OFF (OPT-OUT …)`, `floor NOT armed (…OPT-OUT…)`, `NOT-ARMED NS_MEMRETRY_TOKEN_ROUTE=0 (OPT-OUT …)`).
With the defaults these receipts also print on VM-off and OldWorld runs; they reroute nothing there,
because every rerouting path is behind the VM-shadow publish.

#### Watching it while it runs ([#1701](https://github.com/khawkins98/NewSheep/issues/1701))

★★ **THE RUN IS ALREADY ON YOUR SCREEN. YOU DO NOT NEED TO ADD ANYTHING, AND YOU MUST NOT ADD
`--gui` TO GET A WINDOW.** §1.3's command opens a **native SDL3 window** titled
`slot 0 · #ISSUE · <branch> · <your --label> — JIT …`. If you have been asked to *show* someone a boot, point at that
window; reaching for `--gui` lands you on a different prefs arm for no gain.

**Why, in source (VERIFIED by reading, 0 boots):**

- `nogui true` in `visual-park-v0227.prefs` does **not** mean headless. It sets `use_gui`
  (`SheepShaver/src/Unix/main_unix.cpp`), and the only thing `use_gui` gates is `PrefsEditor()` —
  the settings dialog. The emulator's video window is not conditioned on it.
- ⚠ **Not reproducible as written since #173:** the engine VNC server was removed, `vncserver`/`vncport`
  are ignored, and nothing listens on the printed `vncport`. Watch the SDL3 window; capture through
  the native console (`CONSOLE_FRAME` SHM / `RpcConsole.capture()`). The VNC text below is the
  2026-09 record.
- (Historical) `vncserver true` started VNC **in addition to** SDL video, not instead of it.
  `VNCServerInitFromPrefs()` is called from `VideoInit()` in `shared/SDL/video_sdl3.cpp` and
  execution continues straight on into the window setup in the same function.
- The title comes from `NS_WINDOW_TITLE`, which the slot wrapper sets from your `--label`;
  `set_window_name()` in the same file appends the periodic `— JIT N blk · cache P%` status suffix.

⚠ **The live window geometry is a single reported reading, not something this document measured.**
On 2026-09-19 an agent read the running process with
`osascript -e 'tell application "System Events" to tell process "SheepShaver" to get {name,size,position} of every window'`
and got one window, `slot 0 · vmon-finder-watch — JIT: …`, 960x543. Treat the *existence* of the
window as VERIFIED in source and the *numbers* as one observation.

⚠ **VNC is an agent instrument.** The capture client is what uses it: it connects once per
scheduled frame (16 connections on a 900 s run, `rfbProcessClientSecurityType … type 1`, i.e. no
authentication) and disconnects. The maintainer watches the SDL3 window instead. So "the VNC arm"
is a name for *how the tool captures*, never a statement that the boot is invisible.

Three surfaces exist; pick by what you need, because one of them is a different arm:

| what you want | what to do | what it costs |
|---|---|---|
| **watch this exact arm** | **change nothing.** The native SDL3 window is already open (above). The VNC server is also already up: the capture prints `[visual] rundir=… vncport=N`, so `open vnc://localhost:N` shows the same run | nothing, either way. **Zero prefs delta.** This is the only way to watch a result you intend to cite |
| a window on a template that does **not** set `vncserver` | add `--gui` to the capture command. It relays `ss-slot-boot.sh --gui-with-vnc` ([#1770](https://github.com/khawkins98/NewSheep/issues/1770), landed 2026-09-19), which keeps `vncserver`/`vncport` and changes nothing else — no timeout, expectation or prefs delta | ⚠ redundant on **this** recipe, whose prefs already set `vncserver true`. Window+VNC coexistence at runtime is still **UNMEASURED** as a general claim; if no window appears, the capture is unaffected |
| ⛔ `sheep boot --gui`, `ss-slot-boot.sh --gui` | **not this recipe.** `--gui` *strips* `vncserver`/`vncport`, so the capture client cannot attach | a different tool on a different prefs set. Per `CLAUDE.md` §7 its outcome is not comparable to the runs cited below |

The strip is the whole of the exclusivity: nothing else in the launch path separates the two
surfaces. Its stated reason — that a leftover `vncserver` "can keep the run on the remote
surface" — is an assertion in a code comment, **not a measured incident**: [#1116](https://github.com/khawkins98/NewSheep/issues/1116) reports a
failing offline test and a contradiction with `--gui`'s documented intent, and the PR that
fixed it ([#1119](https://github.com/khawkins98/NewSheep/issues/1119)) reports no boot in which a window and a VNC server conflicted. The question is
open in **both** directions, which is why `--gui-with-vnc` ships as something to measure.

⚠ **A fully successful run of this recipe exits `4`.** `ss-visual-capture.py` propagates
`ss-screen-verdict.py`'s exit code, and that tool **refuses** the pixel verdict on this profile on
purpose ([#1653](https://github.com/khawkins98/NewSheep/issues/1653)), printing `SCREEN-VERDICT: NOT-AUTHENTICATED` and returning `4` (INCONCLUSIVE).
So `$?` is `4` on the best run this recipe can produce. **Do not gate a wrapper on it**; score the
run on `[SYSV]`, `[BOOT] idle`, `[READY]`, the arming receipts of §1.4 and the counters of §2.

★ **`NS_M18_HLE_GUEST_BUFFER_XLATE=1` added 2026-09-19 ([#1691](https://github.com/khawkins98/NewSheep/issues/1691), PR [#1703](https://github.com/khawkins98/NewSheep/issues/1703)).** Without it the run
reaches the desktop and then **dies 52-100 s later** on `SIGSEGV ea 0x4000102d5ec0` in
`ExtFSComm`, with the desktop frozen half-painted. With it, the Finder's icon request is refused
with `-5012 afpItemNotFound` instead of walking off the NATMEM mapping, and the desktop finishes.

**VERIFIED, matched pair, one env apart on one binary (`32532cd46`), both gate-QUIET, both
reaching `[READY]`** -- `/Users/Shared/macemu/dumps/i1691-cond12-boots-20260919/`:

| | `E` (gate off) | `D` (gate armed) |
|---|---|---|
| `[READY]` | 416.1 s | 436.4 s |
| `SIGSEGV` | **1** | **0** |
| survived past settle | **~51 s**, then died | **~460 s**, ended by the 900 s cap |
| desktop | bare -- menu bar and clock only | **full**: menu titles, icon set, two open windows |

⚠ **n=1 per arm.** The interleaved C,T,C,T pair is pre-registered on [#1703](https://github.com/khawkins98/NewSheep/issues/1703) as the
**default-flip** condition and has **not** been run. Arming it here is a recipe decision, not a
claim that the rung is met.
⚠ **It REFUSES, it does not translate.** The witness prints
`[EXTFS-ICON] buf=102d5e00 len=256 verdict=REFUSED reason=no-translation pa=089a2e00 arch=1`.
The cost is a generic volume icon; `[EXTFS-ICON]` fired exactly **once** in 900 s, so there is no
retry. ⛔ Do **not** read a `REFUSED` line as a failure of this arm -- it is the intended path.
⚠ Its `gate=off` banner says **SEMANTICALLY unchanged, NOT byte-identical**: the branch's
`icon_buffer` local moves the unarmed fault EA to the buffer base via an out-of-line copy.

⛔ **`NS_M18_COMPOSITE_APERTURE_WRITES=1` is MANDATORY and was missing until 2026-09-19.**
(It is default-on since [#1883](https://github.com/khawkins98/NewSheep/issues/1883), so on a newer binary it is only mandatory not to set it to `=0`.)
[#1704](https://github.com/khawkins98/NewSheep/issues/1704)'s fix merged default-off (`c1fe0052e`, PR [#1706](https://github.com/khawkins98/NewSheep/issues/1706)) and this block was never updated to arm
it, so the recipe as published walked into the wall the fix removes. Without it the guest-data
MMU rejects the AltiVec `stvx` composite **write** and `abort()`s, typically **before** `[READY]`
-- the log says so in band: `[DATA-TXN-HOST-APERTURE] ARMED ... composite WRITES back attested
apertures only with NS_M18_COMPOSITE_APERTURE_WRITES=1 ([#1704](https://github.com/khawkins98/NewSheep/issues/1704)), which is off.`

**VERIFIED, n=2 against 1 on one binary** (`32532cd46`, gate-QUIET throughout,
`/Users/Shared/macemu/dumps/i1691-cond12-boots-20260919/`). ⚠ **"one env apart" is only true of
the `B`/`D` pair.** Read back from the three `launch` files: `D` = `B` + this gate; `E` = `D`
minus `NS_M18_HLE_GUEST_BUFFER_XLATE=1`, so `B` and `E` are **two** envs apart and are not a
matched pair:

| run | this env | outcome |
|---|---|---|
| `B` | **off** | `[GUEST-DATA-MMU] FATAL ... composite=3 reject=8` at 337 s; terminal ordinal 382,104 -- CENSORED, no `[SYSV]`, no `[READY]` |
| `D` | **on** | `[READY]` 436.4 s, terminal ordinal 437,543 |
| `E` | **on** | `[READY]` 416.1 s, terminal ordinal 432,628 |

⚠ This is a **precondition of the arm, not a treatment**: it is what lets the run reach the
desktop at all. It is not evidence about anything downstream of `[READY]`.

Every one of those gates was **default-off** in the tree when this was written. Since [#1883](https://github.com/khawkins98/NewSheep/issues/1883) these
are the default: `NS_M18_APR_EXT_BOUND=logical` ([#1932](https://github.com/khawkins98/NewSheep/issues/1932)), `NS_M18_DATA_TXN_HOST_APERTURE` and
`NS_M18_COMPOSITE_APERTURE_WRITES` ([#1933](https://github.com/khawkins98/NewSheep/issues/1933)), `NS_M18_HLE_GUEST_BUFFER_XLATE` ([#1934](https://github.com/khawkins98/NewSheep/issues/1934)) and
`NS_M18_INTERP_EMULOP_DEPTH1` ([#1946](https://github.com/khawkins98/NewSheep/issues/1946)). The past-RAM fault cluster is also default-on ([#1962](https://github.com/khawkins98/NewSheep/issues/1962); see
the paragraph on it below), and the remaining gates are still default-off. The §1.3 lines for those
five stay in the command. They are redundant on current main but harmless: the [#1883](https://github.com/khawkins98/NewSheep/issues/1883) regression
pair's B1 printed `source=env` in each banner. Keeping them also keeps the command stable on older
binaries ([#1883 regression pair](https://github.com/khawkins98/NewSheep/issues/1883#issuecomment-5801741324)). **Necessity is now partly
measured** ([#1883](https://github.com/khawkins98/NewSheep/issues/1883), `docs/newworld-boot/I1883-GATE-ABLATION-PLAN.md`):
- the floor (`NS_M18_ARENA_PAST_RAM_FAULT_FLOOR=bank0`) and the depth-1 bridge are each shown
  necessary at n=1;
- composite writes and the HLE translation are shown necessary by earlier runs;
- the IPL-mirror override is a measured no-op.

The remaining gates' necessity is unmeasured, so the whole set stays the recipe.

⚠ **`--timeout 900` is a sanctioned convergence run**, the one exception to the 6-minute boot cap
(`docs/dev/HOW-WE-WORK.md` §Boots, maintainer-authorised 2026-09-18). It is needed: the fastest
recorded `[READY]` on this path is **400.8 s** and the slowest is **581.8 s**, so the ordinary
330 s cap cannot tell "did not reach Finder" from "was cut off before Finder". Anyone re-running
this must say in their pre-registration which window-dependent rung the long window converts.

⚠ **The same holds for the first sel 9 (`VMMarkCleanUnused`).** On a loaded host it arrived
anywhere from **179 s to 461 s** after launch across [#1883](https://github.com/khawkins98/NewSheep/issues/1883) sessions 3-5, on two binaries (CTL1 228.9 s,
DEFU 293.4 s and DEFL 460.8 s on one binary). A pre-registered "reaches sel 9" clause under a 330 s
cap will censor valid runs. Use 600 s, or score the ordinal reached rather than the sel 9 event.

⛔ **STOP STATING A `[READY]` WINDOW. IT HAS BEEN WRONG THREE TIMES IN TWO DAYS.** It was widened
on 2026-09-18, re-censused on 2026-09-19 to `400.8 – 533.0 s` — and the very next canonical run
came in at **581.8 s** (`ken-watch2-20260919/S/boot.log`), 48.8 s outside it. Patching the numbers
a fourth time would repeat the mistake, because **the window was never the measurement**. A
`[READY]` time on this arm is a host-wall figure that moves with load, binary and instrument set,
and `HOW-WE-WORK.md` already treats cross-binary timings as a confound. It supports exactly one
decision and nothing else:

★ **What the list below is FOR: sizing `--timeout`, and nothing else.** It tells you that 330 s
cannot reach the desktop and 900 s has so far always been enough. It is **not** a pass/fail band,
**not** evidence the arm got faster or slower, and **not** something to compare two runs on.
⛔ **A `[READY]` outside it is not a defect** — score a run on `[SYSV]`, `[BOOT] idle`, `[READY]`
*present at all*, the §1.4 arming receipts and the ordinals in §2, none of which are wall-clock.
⚠ **If you extend the list, add your own run and re-derive its arm from its `launch` `env=`;
never inherit a membership.**

The nine `[READY]` times recorded so far, each read from its own `boot.log`, are **400.8 / 416.1 /
430.4 / 436.4 / 442.5 / 443.7 / 472.5 / 533.0 / 581.8 s** — and the `env=` line of each run's own
`launch` file decides which of them is on **this** arm:

| s | run | deltas from the §1.3 env above |
|---:|---|---|
| 400.8 | `i1691-fix-20260919/T` ([#1703](https://github.com/khawkins98/NewSheep/issues/1703) binary) | **1** — no `NS_M18_COMPOSITE_APERTURE_WRITES` |
| 416.1 | `i1691-cond12-boots-20260919/E` | **1** — no `NS_M18_HLE_GUEST_BUFFER_XLATE` |
| 430.4 | `i1704-composite-write-20260919/A` ([#1704](https://github.com/khawkins98/NewSheep/issues/1704) binary) | **1** — no `NS_M18_HLE_GUEST_BUFFER_XLATE` |
| 436.4 | `i1691-cond12-boots-20260919/D` | **0 — this arm exactly** |
| 442.5 | `ken-visual-20260918/V` | **2** — neither of the two gates above |
| 443.7 | `i1691-repro-20260918/S` | **2** — neither of the two gates above |
| 472.5 | `i1690-composite-read-20260918/R` | **2** — neither of the two gates above |
| 533.0 | `i1653-quiet-20260918/Q` | **2** — neither of the two gates above |
| **581.8** | `ken-watch2-20260919/S` (binary `8935fee53`) | **0 — this arm exactly** |

⛔ **This block moved TWICE on 2026-09-19 and the table above is re-derived against its current
state.** [#1714](https://github.com/khawkins98/NewSheep/issues/1714) added `NS_M18_COMPOSITE_APERTURE_WRITES=1`, [#1740](https://github.com/khawkins98/NewSheep/issues/1740) added
`NS_M18_HLE_GUEST_BUFFER_XLATE=1`. Measured from each run's own `launch` `env=` line, **two
runs match the block as it now stands with zero deltas: `D` and `S`** — and their `[READY]`
times differ by **145.4 s**, which is the plainest available demonstration that this column is not
a performance measurement. Between those two edits the
answer was `A` and `E`; before [#1714](https://github.com/khawkins98/NewSheep/issues/1714) it was `Q`, `R`, `S` and `V`. All three partitions were
correct on the day they were written.

⚠ **So "the canonical arm" is a moving target, and a run's membership has to be re-derived, never
inherited.** This is a **re-partition, not a retraction** — nothing about any of these runs
changed, only the definition they are measured against. Any claim of the form "n runs on the
canonical arm" must name the §1.3 revision it was computed against, or it is unfalsifiable.

All of them carry canonical `[LOADGATE] verdict=` lines with `accept_high=0`; **none is K2-class**.
⚠ **This is NOT evidence the arm got faster.** T and A are different binaries, and `HOW-WE-WORK.md`
treats cross-binary timings as a confound. It is evidence that **the stated window did not bound
the evidence already on disk.** ⚠ Q and S show `verdict=INVADED` in their *pre* phase; no void rule
was applied here.

### 1.4 Arming receipts — check these before reading anything else

A run without all three is **VOID**, not a failure — but **read which receipts exist yet**. Two
fire early, the bound receipt has a live form and an exit-only form, and this heading's
*"check these before reading anything else"* is only satisfiable mid-run with the live one.

**Mid-run.** ⛔ Corrected 2026-09-23 ([#1883](https://github.com/khawkins98/NewSheep/issues/1883)): only the last two lines below are arm-time
printers. `[DATA-TXN-HOST-APERTURE] ARMED` is **lazy**. `host_aperture_gate_on()` in
`SheepShaver/src/kpx_cpu/guest_data_mmu_live.cpp` prints it at the first aperture endpoint
classification, not at launch. The comment on that function says so (since [#1933](https://github.com/khawkins98/NewSheep/issues/1933)): *"a run that
never classifies an aperture endpoint prints neither line"*. VERIFIED on one binary (sha256
`f75fd78d…f34d7`), `/Users/Shared/macemu/dumps/i1883-ablation-20260923/`:
- in the full-recipe control `c1/boot.log` it is at line **4,673 of 6,873**;
- in `td/boot.log` it is **absent**, although that run's `launch` `env=` carries
  `NS_M18_DATA_TXN_HOST_APERTURE=1`. That run stopped doing VM work at `$FE06` ordinal 195,730,
  before any aperture access.

So its absence means only "armed but never reached". For a run that stops early, do not void
it on this line. Check the gate from the `launch` `env=` line instead: the gate is on when that
line sets `NS_M18_DATA_TXN_HOST_APERTURE=1`, or, on a binary at or after [#1933](https://github.com/khawkins98/NewSheep/issues/1933) (default on),
when it carries no `=0` opt-out.

```bash
grep -a '\[DATA-TXN-HOST-APERTURE\] ARMED'                $D/S/boot.log
grep -a '\[MEMRETRY-TOKEN\] ARMED'                        $D/S/boot.log
grep -a '\[ARENA-PAST-RAM-FAULT\] EXT-BOUND logical'      $D/S/boot.log
```

**After the run ends**, the bound also has an exit receipt, which is the one to quote in a claim
because it carries the latch state and the re-validation denominator:

```bash
grep -a 'ext_bound=logical' $D/S/boot.log                 # EXIT-ONLY -- absent mid-run
```

⛔ **`ext_bound=` is printed at exit, and this section's own instruction to "check these before
reading anything else" scored it 0 on a correctly armed run mid-flight.** VERIFIED by symbol, 0
boots: `ext_bound=` appears in exactly one format string, in `ns_arena_past_ram_fault_report()`
(`SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp`), and that function is **registered**, not
called inline — `NSExitDumpRegisterNamed("arena_past_ram_fault_report", …)` at arm time, plus the
`[FATAL-EXIT-DUMPS]` abort list. It cannot appear while the guest is still running.

★ **The live equivalents, and what each one proves.** Both come from the same file, by symbol:

| line | printed by | when | what it establishes |
|---|---|---|---|
| `[ARENA-PAST-RAM-FAULT] EXT-BOUND logical: …` | `ns_apr_ext_bound_mode()` | **arm time**, seconds into the run | the env was read and the **selector** is `logical`. The `configured` arm prints `EXT-BOUND configured (default): …` on pre-[#1883](https://github.com/khawkins98/NewSheep/issues/1883)-Z6 binaries and `EXT-BOUND configured (OPT-OUT, retained temporarily): …` after, so the word is the value. Since Z6 the line also ends in `source=default` or `source=env`, which says where the value came from |
| `[ARENA-PAST-RAM-FAULT] EXTENSION latched bound=logical … extension=[10000000,3fef9000)` | `ns_apr_extension_end()` | first consult, once the guest's VMGlobals are readable | the bound was actually **latched** at the logical end, with the cross-check and the range |
| `[ARENA-PAST-RAM-FAULT] ext_bound=logical primary_pages=… revalidations=…` (since Z6: `ext_bound=logical ext_bound_source=… primary_pages=…`) | `ns_arena_past_ram_fault_report()` | **exit only** | the final state **and** the denominator — `relatched=0` with `revalidations=0` has abstained, not passed |

⛔ **Do not grep the bare string `bound=logical`** — it also appears inside the *explanatory tail*
of the exit line (*"(`bound=logical` reads VMGlobals+0x17c …; `bound=configured` reads
VMGlobals+0x00 …)"*), which prints in **both** arms. VERIFIED against retained logs, zero boots:
`i1653-bound-20260917/C/boot.log` and `i1691-cond12-boots-20260919/C-boot.log` both print
`ext_bound=configured` — the wrong bound, the exact [#1653](https://github.com/khawkins98/NewSheep/issues/1653) defect this receipt exists to catch —
and both still match `grep -a 'bound=logical'` (1 hit each). Re-scored 2026-09-19 across three
retained logs, adding the canonical armed run `ken-watch2-20260919/S/boot.log`: the two `configured`
logs score **0** on each of `EXT-BOUND logical`, `EXTENSION latched bound=logical` and
`ext_bound=logical`, and the `logical` log scores **1** on each. **3/3 discrimination on all three
anchors**; only the first two are available before the process exits.

⚠ Note for a reader auditing the other two: `grep '\[MEMRETRY-TOKEN\] ARMED'` finds **nothing in
the source tree**, because that word is a `"%s"` argument (`ARMED` vs `TRACK-ONLY (routing OFF)`),
not a literal. It does fire at runtime. Absence from a `git grep` is not absence from a run —
but absence from a *run*'s log still voids.

**Route receipts (added 2026-10-03; not part of the VOID rule above).** Two DR1 routes are default on
and each prints one line per process, at its first use (`ns_m18_2043_narrow_route.h`). Only a literal
`=0` on its env opts out, and then the line reads `armed=0`:

```bash
grep -a '\[NARROW-DR1-ROUTE\] armed=1'   $D/S/boot.log   # NS_M18_2043_NARROW_DR1_ROUTE, #2250
grep -a '\[NK-WINDOW-ROUTE\] armed=1'    $D/S/boot.log   # NS_M18_2288_NK_WINDOW_ROUTE, #2333
```

Quote the arm of either route by this receipt, not by the env you meant to set. The historical
`v02.27` census-witnessed Photoshop lifecycle from [#2319](https://github.com/khawkins98/NewSheep/issues/2319) is available through the
[direct runner recipe](../../SheepShaver/e2e/README.md#legacy-v0227-vm-on-photoshop).
`make -C SheepShaver e2e-newworld-photoshop` exercises the
[supported `v02.28` Coherent VM-on lifecycle](../../SheepShaver/e2e/README.md#photoshop-coherent-vm-on).

Recent `[READY]` times on ROM 9.0.1 v02.27 × guest-authored VM on × Photoshop 9.2.2 clones on a quiet
host are about 200-220 s: 202.3 and 204.2 s with the narrow route on in
[#2295](https://github.com/khawkins98/NewSheep/issues/2295#issuecomment-5947202128) (main `ae62f0a83`,
before [#2333](https://github.com/khawkins98/NewSheep/issues/2333)), and 216.4 s with both routes on in [#2082](https://github.com/khawkins98/NewSheep/issues/2082)'s R4
([result](https://github.com/khawkins98/NewSheep/issues/2082#issuecomment-5966456169), main `3effb83a6`).
They come from later binaries and a different env from the §1.3 table, so the warning against stating
a `[READY]` window still applies; these are descriptive, not a bound.

---

## 2. The expected timeline

| marker | `Q` (i1653-quiet) | `R` (i1690-composite-read) |
|---|---:|---:|
| `[SYSV] osVersion=0x0922 (9.2.2)` | present | present |
| `[BOOT] idle frontApp='Finder' ... title='Desktop'` | 514.9 s | 456.9 s |
| `[READY] desktop settled frontApp='Finder' menubar=20 modal=0` | **533.0 s** | **472.5 s** |
| terminal `$FE06` ordinal (`[PHASE] POST STREAM last{call=}`) | **431,508** | **432,625** |
| first sel 7 `VMMarkResident` | call 195,732, `a0=0003fef9` | call 195,732, `a0=0003fef9` |
| first sel 9 `VMMarkCleanUnused` | call 290,863, `a0=0003f4ea` | call 290,863, `a0=0003f4ea` |
| ends with | `SIGSEGV ea 0x4000102d5ec0` `ExtFSComm` | same EA, same symbol |

⚠ **The EA is binary-dependent, and we found that out the hard way (2026-09-19).** On a binary
carrying [#1703](https://github.com/khawkins98/NewSheep/issues/1703)'s `icon_buffer` local (a draft branch when this was measured; **merged to `main` as
`bbae5784a` on 2026-09-19**), the *unarmed* run faults at
`ea 0x4000102d5e00` — the buffer **base**, via an out-of-line copy — rather
than at `…5ec0` in `ExtFSComm`, where the inlined copy scheduled the `+0xc0` chunk first.
✅ **That run's symbol IS now confirmed (2026-09-19, [#1733](https://github.com/khawkins98/NewSheep/issues/1733)).** The retained historical log printed
`host-sym _platform_memmove+0xa8`; its `host-atos` command was then run:
`atos -o /usr/lib/system/libsystem_platform.dylib -l 0x18d0f6000 0x18d0f9468` returns
`_platform_memmove (in libsystem_platform.dylib) + 888`. The **name** is verified.
⛔ That raw `+0xa8` is preserved as a historical record, not an instruction attribution: it disagreed
with atos's +888 (`0x378`) by `0x2d0`. **[#1784](https://github.com/khawkins98/NewSheep/issues/1784) stopped printing `dladdr`-relative offsets**;
use the exact `host-atos` command for an instruction, and cite the EA and name rather than a
symbol-relative offset. The root cause of the `dladdr`/atos disagreement remains uninvestigated
([#1734](https://github.com/khawkins98/NewSheep/issues/1734)). `pc - load = 0x3468` either way,
so the address is sound. Same buffer, same page, same defect. **An instrument changed the shape of the thing it was measuring**,
so match on the *buffer* (`0x102d5e00`) rather than on the EA when you compare runs across
binaries.

Expect a terminal ordinal around **430,000**. ⛔ **Do not expect a `[READY]` time** — §1.3 says why
the window is a `--timeout` sizing aid and not a scoring band, and the two runs whose env matches
§1.3 with **zero** deltas are **145.4 s apart** (`D` 436.4 s, `S` 581.8 s). What you should expect
is that `[READY]` **arrives at all**, inside a 900 s timeout.

⚠ **If your terminal ordinal falls well short of ~430,000, your run is CENSORED** — it did not do
as much guest work as the two successes, and it says nothing either way about whether Finder is
reachable. Do not report a short run as a failure to reproduce.

⚠ Timings across different binaries are a confound; the two columns above are **descriptive**, not
a comparison.

**The first-arrival ordinals are invariant across both runs** (sel 7 at call 195,732 with
`a0=0003fef9`; sel 9 at call 290,863 with `a0=0003f4ea`). They are a cheap mid-run check that a
run is on the same trajectory. ⚠ The sel-9 point **broke once** on a void run (call 290,547,
`a0=0003f4cd`), so treat a mismatch as a signal to look, not as a verdict.

**The screen verdict is `NOT-AUTHENTICATED` even on a good run.** `ss-screen-verdict.py` refuses
this profile on purpose: counter-identical control runs returned PARK vs CHANGING ([#1653](https://github.com/khawkins98/NewSheep/issues/1653)). Read
`[SYSV]`/`[BOOT] idle`/`[READY]` and the counters, not the pixel verdict.

---

## 3. What a good run looks like

Frames are retained by the capture schedule.

⛔ **Corrected 2026-09-19.** This section used to say that in `R`, `t510.png` is *"the clearest
settled desktop"*. It is not: `R/t510.png` is a **half-painted** desktop — wallpaper and a menu
bar with a live clock, but **no menu titles, no icons, no windows** — because the process died
mid-draw (§5, [#1691](https://github.com/khawkins98/NewSheep/issues/1691)/[#1692](https://github.com/khawkins98/NewSheep/issues/1692)). A **complete** Mac OS 9.2 desktop, with File/Edit/View/Window/Special
drawn, the Finder application menu, the desktop icon set and two open windows, is
`i1691-cond12-boots-20260919/D/t510.png`. ⚠ That run is **one** env off this arm and n=1 — it
carries `NS_M18_HLE_GUEST_BUFFER_XLATE=1` ([#1703](https://github.com/khawkins98/NewSheep/issues/1703), since merged; default-OFF in the tree until [#1883](https://github.com/khawkins98/NewSheep/issues/1883) made it default-on). ⚠ **Corrected 2026-09-19:** this line
said "**two** off-arm gates", which stopped being true when [#1714](https://github.com/khawkins98/NewSheep/issues/1714) made
`NS_M18_COMPOSITE_APERTURE_WRITES=1` part of §1.3.

⛔ **"The Finder spends ~60–90 s populating the desktop" is TOO NARROW, and the "~90 s past
`[READY]`" rule it licensed would have scored a half-painted desktop as the outcome. Corrected
2026-09-19.** Both frames below were opened and viewed, from `ken-watch2-20260919/S`
(`[READY]` at **581.8 s**, canonical prefs, zero env deltas):

| frame | past `[READY]` | what is actually on screen |
|---|---:|---|
| `S/t690.png` | **108.2 s** | wallpaper, menu bar and a live clock (`10:22 PM`) — **no menu titles, no icons, no windows**. Under the old rule this was already scoreable, and it would have been scored as a bare desktop |
| `S/t750.png` | **168.2 s** | **complete**: File/Edit/View/Window/Special/Help, the Finder application menu, the `untitled` and `Unix` volumes, Sherlock 2 and the full right-hand icon column, and an open **AppleWorks 6** window |

★ **So the paint can still be unfinished 108 s past settle, and the population window is at least
~110–170 s, not ~60–90 s.** ⚠ Two runs (`D` and `S`) are not a distribution: read the bound as
*"longer than anyone had written down"*, not as a new number to quote.

⛔ **Do not score a bare frame as "the desktop is bare" at all unless the process is still alive
when you score it.** A half-painted frame is ambiguous between *painting* and *died mid-draw*
(§5, [#1691](https://github.com/khawkins98/NewSheep/issues/1691)/[#1692](https://github.com/khawkins98/NewSheep/issues/1692)), and only the log separates them. Score the **last** frame of a run, cross-read
against whether the run ended on a `SIGSEGV`, and prefer a frame taken after any `[APP]` line
naming a window title over one taken on a clock.

⚠ `t895.png` on a 900 s run is byte-identical to the `t030` splash and is a **teardown artefact**,
not a screen state.

---

## 4. The controls — why this is a result and not an artefact

These are stated so the claim can be falsified.

1. **The `[READY]` emitter predates these binaries.** It is `SheepShaver/src/emul_op.cpp`,
   introduced by `0e9a73e60` (**2026-06-05**), and it is byte-present in `d8a91186e`, `351771b47`,
   `18f1b9c53`, `b6a8f365a` and `336d3b445` alike. Nothing in the fix stack added the printer that
   reports success. Same for `[SYSV] osVersion=`.
2. **The prior silence is measured, not assumed.** Of **234** recorded runs on this exact arm
   (`heavy-finder-v0227-vmon`), **11** ever ran a capture window reaching >= 500 s. **9 of those 11
   emitted neither `[SYSV]` nor `[READY]`**; the 2 that did are `Q` and `R`. The other 223 runs are
   right-censored by their own short windows and are not evidence either way.
3. **Host quiet separates the two groups exactly.** Among those 11 long-window runs:

   | run | load gate `during` | outcome |
   |---|---|---|
   | `i1653-quiet-20260918/Q` | `QUIET` mean 3.42 max 4.00 | **Finder** |
   | `i1690-composite-read-20260918/R` | `QUIET` mean 2.09 max 2.18 | **Finder** |
   | `i1653-finder-repro-20260918/R` | `INVADED` mean 11.99 max 17.30 | composite FATAL |
   | `i1653-finder-repro2-20260918/S` | `INVADED` mean 3.50 max 4.66 | composite FATAL at 166 s |
   | `i1653-scribble-20260918/A` | `INVADED` mean 147.80 max 183.41 | no `[SYSV]` |
   | 6 x `i1451-*` / `i1300-*` / `i1568-*` (2026-09-14) | predate the load gate | no `[SYSV]` |

   **On a load-gate-`QUIET` host with the full fix stack, Finder is 2 for 2. On an invaded host it
   is 0 for 3.** SUSPECTED as a causal statement; the host-quiet arms also carry the newer fixes,
   so quiet and stack are not separated by these five runs.

4. **Use a BAND for an invasion void rule, not a boundary.** `i1653-finder-repro2/S` voided at
   `mean 3.50 max 4.66` while the successful `Q` was `mean 3.42 max 4.00`. Those are the same
   regime. A workable rule is **VOID only if `during` reports `mean > 6` or `max > 8`**; a bare
   `verdict=INVADED` inside that band is recorded, not voiding. The gate never kills a boot.

⛔ **A RUN NOW CONTRADICTS BOTH 3 AND 4, AND THIS SECTION DOES NOT RESOLVE IT (2026-09-19).**
`ken-watch2-20260919/S` reports `[LOADGATE] verdict=INVADED phase=during metric=load5 threshold=4
samples=27 min=3.37 mean=7.18 max=14.51 last=12.28` — **past item 4's proposed void rule on both
terms** (`mean > 6`, `max > 8`) — and it **reached a complete Mac OS 9.2 desktop**, against item
3's *"on an invaded host it is 0 for 3"*. Both readings cannot stand as written:

- either the **void rule** is wrong (an `INVADED` `during` at `mean 7.18 / max 14.51` does not void
  a run that reached `[SYSV]`, `[BOOT] idle` and `[READY]` with every arming receipt in band), or
- item 3's **causal reading** is wrong (host quiet is not what separates the Finder runs from the
  non-Finder ones — and item 3 already labels itself SUSPECTED and confounded with the fix stack).

★ **Both the rule and the causal claim are therefore marked NEEDS RE-DERIVATION.** Do not apply
item 4's threshold to void a run until it has been re-derived against this counter-example, and do
not quote item 3's "0 for 3" as a rate.
⚠ **What would separate them, and has not been run:** this run's load **rose during the boot**
(`load5` 3.72 at launch to 14.51 near the end, 27 samples in `S-loadgate-during.log`), so *"invaded
late, past the work that matters"* and *"invaded throughout"* are **not** separated here. The
five runs in item 3's table do not record a load *trajectory* either, only a mean and a max. A
re-derivation needs the phase the invasion lands in, not a scalar.

---

## 5. What still fails

Reaching the desktop is a rung on the ladder, not the top of it.

- ⚠ **2026-09-24: a second pre-`[SYSV]` bomb shape, [#1959](https://github.com/khawkins98/NewSheep/issues/1959).**
  `$AF0` → `0005` (`dsChkErr`): a wild 68k transfer to address 0, where the vector table runs as code
  into `chk.w` (VERIFIED on two exit dumps). [#1959](https://github.com/khawkins98/NewSheep/issues/1959)'s census of retained runs since 2026-09-21 counts
  10 pre-`[SYSV]` bombs (5 CFM, 5 wild-transfer) against 10 full passes: a census, not a rate.
  Addresses: `addresses.tsv` rows `0x500049b8`, `0x50004a0e`, `[0x00000000,0x00000014)`,
  `0x00001e0c`, `0x008c90f0`.
- **Some runs bomb before `[SYSV]`, during extension loading ([#1937](https://github.com/khawkins98/NewSheep/issues/1937),
  added 2026-09-23).** The alert reads "address error" (`$AF0` → `0002`), often half-drawn, so
  the pixel bomb matcher misses it; read `$AF0`. Decoded from exit dumps (VERIFIED): ROM CFM
  loads through a field holding half of an IEEE double, the NK raises `ecDataInvalidAddress`
  (code `0x12`), and the emulator's `$E` frame delivers it correctly. A frame carrying
  `0x6806e244` names the delivery path, not a fault site. The last clean-pass commit
  `5a53e009c` also bombed on its first matched run, so there is **no commit onset**. Whether the
  cause is intermittency or host load is **not** separated, and the field's writer is not
  identified. Addresses: `addresses.tsv` rows `0x5036e2a0`, `0x5036e244`, `0x500e4d08`,
  `0x00805748`; closures: ledger `1937-*`. ~~SUSPECTED link: [#1938](https://github.com/khawkins98/NewSheep/issues/1938)~~
  (guest time is host time), because the bad field holds a value equal to 340.27 s of 25 MHz
  timebase, against a bomb at about 340.5 s.
  ⛔ **Superseded 2026-09-26:** the time link is withdrawn. The writer is ROM BlockMove with stale
  FP/vector registers, because the NanoKernel's lazy switch never gets its FP/Vector Unavailable trap
  ([#2051](https://github.com/khawkins98/NewSheep/issues/2051), [#2053](https://github.com/khawkins98/NewSheep/issues/2053)).
  With `NS_VEC_GATE=1 NS_FP_GATE=1` (PR [#2052](https://github.com/khawkins98/NewSheep/issues/2052), interpreted form; on main default-off since 2026-09-26, native form [#2061](https://github.com/khawkins98/NewSheep/issues/2061)) pre-`[SYSV]` failures fell from U 4/11
  to VF 0/13 on this arm ([result](https://github.com/khawkins98/NewSheep/issues/2051#issuecomment-5843724541)). The runs stopped 45 s after `[READY]`, so later post-READY failures are not covered. This recipe's env is unchanged until the default-on decision ([#2079](https://github.com/khawkins98/NewSheep/issues/2079)).

- **Rendering is degraded — ⚠ but SUSPECTED to be a symptom of [#1691](https://github.com/khawkins98/NewSheep/issues/1691), not a rendering defect
  (re-scoped 2026-09-19).** The menu bar is present with a working clock, but File/Edit/View/
  Special/Help are missing and the desktop carries no icons or windows.
  [**#1692**](https://github.com/khawkins98/NewSheep/issues/1692) owns this.
  **A matched pair one env apart (`D`/`E`, `i1691-cond12-boots-20260919`) points elsewhere:** the
  Finder reaches `[READY]` and then spends a further ~60–90 s populating the desktop — `D/t450.png`
  is still near-bare at 450 s and only completes by `t510`. The ExtFS icon request lands inside
  that window. With [#1703](https://github.com/khawkins98/NewSheep/issues/1703)'s gate **off** the process dies at ~467 s mid-draw and the desktop stays
  half-painted (`E/t450.png`, and reference `R/t510.png`); with it **on** the desktop completes
  (`D/t510.png` — menu titles, icons, two open windows, live clock).
  ⛔ An earlier note here blamed [#1704](https://github.com/khawkins98/NewSheep/issues/1704)'s composite-write rejection; **REFUTED** — `E` has that gate
  armed and still renders bare. ⚠ The "wrong palette" half looks like a non-defect: `D`, `E` and
  `R` all show the same standard Mac OS 9 Finder-face wallpaper.
  ⚠ SUSPECTED, n=1 pair. The VM-**off** same-medium discriminator is still unrun.
- **The run still dies after the desktop settles — the SITE moved, the outcome did not.**
  ⛔ **This bullet said "NO LONGER TRUE of §1.3's arm" earlier on 2026-09-19. That is WITHDRAWN.**
  With `NS_M18_HLE_GUEST_BUFFER_XLATE=1` armed ([#1703](https://github.com/khawkins98/NewSheep/issues/1703), put into §1.3 by [#1740](https://github.com/khawkins98/NewSheep/issues/1740)) an interleaved
  C,T,C,T pair is **2/2 on each arm**, one binary (`17a1fd2f5`), one env apart, every arm
  load-gate `QUIET` and uncensored (`/Users/Shared/macemu/dumps/i1691-ctct-20260919/RESULTS.md`):
  controls `C1`/`C2` die 50.6 / 59.1 s past `[READY]` with `SIGSEGV ea 0x4000102d5e00`;
  treatments `T1`/`T2` show **zero** `SIGSEGV` and were **ended by our own 900 s cap** at
  ≥498.1 / ≥484.8 s (`window_end_ms` 899,253 / 899,308).
  ⛔ **But the armed arm is not safe past the desktop.** A canonical-prefs, zero-env-delta run
  (`ken-watch2-20260919/S`, binary `8935fee53`) reached `[READY]` at 581.8 s, painted a complete
  desktop by `t750.png`, and **died at ~755 s on `SIGSEGV ea 0x4000102d64e8` in `ReadMacInt32`** —
  `EXIT=70 TIMED_OUT=0`. Its `[EXTFS-ICON]` line refused correctly, so **[#1691](https://github.com/khawkins98/NewSheep/issues/1691) did not recur**;
  the fatal EA is **1,768 bytes** further on, the next site in the [#1695](https://github.com/khawkins98/NewSheep/issues/1695)/[#1760](https://github.com/khawkins98/NewSheep/issues/1760) class.
  ⚠ **Floor, not lifetime, and not a rate** — nobody has run past 900 s. Do not score 2-of-3 or
  3-of-4 from these four armed runs by hand; §6.3 scores them under §6.1's definition (drive3 is
  excluded, the other three are admitted).
  ⚠ *2026-09-24: two later runs ran to the 900 s cap with 0 `SIGSEGV` ([#1883 `B1`](https://github.com/khawkins98/NewSheep/issues/1883#issuecomment-5801741324),
  [#1958 `vmon-i1958-S`](https://github.com/khawkins98/NewSheep/issues/1958#issuecomment-5802014528)). The same rule applies: n=1 each, not a rate.*
  ⚠ The gate **REFUSES**; it does not translate — every treatment printed
  `[EXTFS-ICON] … verdict=REFUSED reason=no-translation pa=089a2e00 arch=1`, and the cost is a
  generic volume icon. ⚠ `NS_M18_HLE_GUEST_BUFFER_XLATE` is **default-ON since [#1883](https://github.com/khawkins98/NewSheep/issues/1883)**
  (`SheepShaver/src/machine/vm_guest_buffer.cpp`, maintainer decision); `=0` is the retained
  rollback control ([#1955](https://github.com/khawkins98/NewSheep/issues/1955)). The paragraph below describes the **unarmed** (`=0`, or pre-[#1883](https://github.com/khawkins98/NewSheep/issues/1883) binary) arm, which
  still fails exactly as written:
  [**#1691**](https://github.com/khawkins98/NewSheep/issues/1691): `SIGSEGV`, `ea 0x4000102d5ec0`,
  host symbol `_Z9ExtFSCommtjj+0xfc` (`ExtFSComm`) — byte-identical EA and symbol on all three
  runs **of binaries without [#1703](https://github.com/khawkins98/NewSheep/issues/1703)'s `icon_buffer` local** (see the note under §2; on a binary
  carrying it the unarmed fault moves to `0x4000102d5e00`, the buffer base),
  ~67 s after `[READY]` in `Q` and ~100 s in `R`. Prefix `0x4000…` is NATMEM/PPC, **not** the
  `0x4400…` 68k-arena family of [#1653](https://github.com/khawkins98/NewSheep/issues/1653); do not merge the threads. **The exit RAM dump IS written on this path** - corrected
  2026-09-18, an earlier draft of this section claimed it was not. All three runs retained a full
  268,435,456-byte `<run>-ram-at-exit.bin`, and on `S` the dump's mtime matches `boot.log`'s final
  mtime to the second (`[DUMP-REGISTRY] pre-barrier rescue done: ran=5 held=1`). The [#1656](https://github.com/khawkins98/NewSheep/issues/1656) atexit
  dump fires here, not only on `Quit()`.
  ⚠ **SCOPED 2026-09-19: that is true of the SIGSEGV path ONLY.** There are two exit paths past
  the desktop and they behave differently. A run that exits via **`abort()` from
  `[FATAL-EXIT-DUMPS]`** — the composite-reject wall, [#1704](https://github.com/khawkins98/NewSheep/issues/1704) —
  writes **no** RAM dump even with `NS_EXIT_RAMDUMP` set (measured: `i1691-fix-20260919/`, dump
  requested, none produced). So "the exit dump is written" must always carry *which* exit. If the
  artefact you need is an exit image, check the run actually ended on the SIGSEGV path before
  planning any analysis that depends on one.
  ★ **That offline HTAB walk has now been RUN, and [#1691](https://github.com/khawkins98/NewSheep/issues/1691) is root-caused — zero boots.** `0x102d5ec0`
  has a **valid PTE** (PTEG `0x0fe0b540` slot 0, `w0=88000000 w1=089a2192`, VSID `0x100000`,
  RPN `0x089a2000`, R=1, C=1), byte-identical 3/3. The out-of-RAM pointer is
  **`iconBufferPtr = 0x102d5e00`**, read out of an `FSMGetIconRec` at the **in-RAM**
  `paramBlock = 0x0f432e98`; the faulting access is the inlined 256-byte `Host2Mac_memcpy`'s first
  store (**no bytes landed**), and the guest 68k caller PC is `0x006bcdc0`. So this is a translation
  we held and discarded in HLE host code — the same shape as [#1653](https://github.com/khawkins98/NewSheep/issues/1653), one layer up. Class tracker:
  <!-- CLAIM-REF: 1695-GREP-R-DOES-NOT-FOLLOW-SYMLINKS status=WITHDRAWN -->
  [**#1695**](https://github.com/khawkins98/NewSheep/issues/1695), whose actionable subclass is
  **≥47 logical sites in 14 files (62 line citations)**, not the withdrawn 1,826-call-site headline
  and ⛔ **not** the "~10 logical sites in 4 files" figure, **withdrawn 2026-09-19** because the
  sweep behind it used `grep -r`, which does not follow symlinks, and missed the whole `shared/`
  tree (1,248 matching lines, 20 files). 47 is a floor — see [#1695 comment](https://github.com/khawkins98/NewSheep/issues/1695#issuecomment-5744405536). ⚠ **That caveat STILL STANDS — an earlier note here said "DISCHARGED" and was
  over-claimed (narrowed 2026-09-19, same day).** The evidence improved but does not reach fault
  time, because
  `[EXTFS-ICON] buf=102d5e00 len=256 verdict=REFUSED reason=no-translation pa=089a2e00 arch=1` is
  a live architectural walk, and `0x089a2e00` = RPN `0x089a2000` + `0xe00` —
  byte-exact against all three exit dumps. ⛔ **But it was taken on the gate-ARMED run, in which
  no fault occurred**, so it is the mapping at the *counterfactual* fault instant; the arm that
  actually faulted took no walk. Read it as **VERIFIED at call time on the armed arm, fault-time
  identity SUSPECTED by construction** — strictly better than an exit image, still not "at fault
  time". ⚠ The link to [#1650](https://github.com/khawkins98/NewSheep/issues/1650)/[#1652](https://github.com/khawkins98/NewSheep/issues/1652) is still **only the symbol name** — nothing has been measured that
  connects them, and three identical EAs do not harden a name into a diagnosis.
- **The [#1621](https://github.com/khawkins98/NewSheep/issues/1621) frontier is not closed by this.** Flat logical=physical serving still ignores the
  NK's logical->physical map; this recipe reaches a desktop with that defect present.
- **The pointer transport on this arm reports NO WORKING POINTER, and it says so in band
  (VERIFIED, 7/7 runs, 2026-09-19).** `boot.log:38` on every retained run of this recipe reads
  `[input] mouse transport: usb (mousebus=auto, USB hardware available)`, and ~60 s later every
  one of them prints

  ```
  [WARN] usb-mouse: no working USB pointer 60s in (configured=0). The guest initialised the
  controller but did not configure the device.
  ```

  7 of 7: `C1`/`C2`/`T1`/`T2` of `i1691-ctct-20260919`, `boot.log` of `i1691-drive-20260919`,
  `A` of `i1704-composite-write-20260919`, `V` of `ken-visual-20260918`. This is the [#574](https://github.com/khawkins98/NewSheep/issues/574)/[#431](https://github.com/khawkins98/NewSheep/issues/431) USB
  pointer family, not a VM-on symptom, and it is **independent of `NS_M18_HLE_GUEST_BUFFER_XLATE`**
  — it fires identically on control and treatment arms.

  ⛔ **Consequence for anyone trying to DRIVE this desktop:** a click sent over VNC goes to
  `HostMouseDown()` → `usb_host_mouse_button()` (`main_unix.cpp:5408`), i.e. into the USB HID
  device the guest has not configured — **not** into the ADB sink. `[ADB-MM]` is therefore a
  structural zero on this arm and cannot be used as a delivery witness (see
  `SheepShaver/docs/DIAGNOSTICS.md`). The documented `mousebus=auto` fallback to ADB
  (`main_unix.cpp:4202`, which prints `[input] mouse transport: adb (mousebus=auto fallback; …)`)
  **did not print** on the one run that sent a button.

  ⚠ **What is UNMEASURED:** the transport's state at the moment input was sent. The `[WARN]` is a
  one-shot at 60 s; nothing reports `configured` afterwards, and the drive run's click came
  ~7,000 s of log later. The absence of the fallback line is consistent with the device having been
  configured by then, and also with the MMIO region lock failing silently
  (`route->lock_failures++`). **A drive attempt must therefore either select `mousebus=adb`
  explicitly** (precedent: `BOOT-PAIRING-MATRIX.md` line 149, `--mousebus adb`) **or pre-register a
  witness of the transport's state at input time.** Without one, an `ALIVE-BUT-IGNORED` outcome is
  unreadable: it cannot separate "the Finder ignored the click" from "the click went into an
  unconfigured USB device".

---

## 6. Honest n

⛔ **"Four successes out of eight gate-passing attempts" is NOT REPRODUCIBLE from the evidence, and
is withdrawn as a headline (2026-09-19).** It never closed arithmetically — 4 successes + 3
gate-passing failures = 7 — and re-auditing the evidence directories shows the problem is worse
than a missing eighth row: **at least five runs reached `[READY]` on this exact arm**, and the
"four successes" list has silently changed membership between documents. The set quoted in
`ken-diagcost-20260918/README.md` on 2026-09-18 was **442.5 / 443.7 / 472.5 / 533.0 s**; the set
quoted here a day later was **430.4 / 443.7 / 472.5 / 533.0 s**. The run at **442.5 s**
(`ken-visual-20260918/V`) was dropped from the table when the 430.4 s run was added, and the count
stayed at four.

★ **2026-09-24: the denominator is now defined ([§6.1](#61-definition-a-gate-passing-attempt-and-its-outcomes))
and scored by a tool ([§6.2](#62-the-scorer)).** Quote a rate only as [§6.4](#64-how-to-quote-a-rate)
says. The 2026-09-19 census ([§6.5](#65-historical-the-audited-census-of-2026-09-19)) is kept as the
historical record. Its "definition-dependent" warnings are what §6.1 settles. Before this date, what
counted as a "gate-passing attempt" had never been written down.

### 6.1 Definition: a gate-passing attempt, and its outcomes

A **gate-passing attempt** is a retained run directory that passes every check below. Admission
reads only records written before the guest could influence them, plus §1.4's arm-time receipts.
**No outcome ever enters admission.** Dropping censored, slow or loaded runs after reading their
outcomes is how the withdrawn "4 of 8" was built. For the same reason a short-cap run is excluded
even when it bombed inside its cap: bombs come early and `[READY]` comes late, so counting a
short-cap run only when it failed would inflate the failure rate.

**Domain.** A `launch` record with `profile=heavy-finder-v0227-vmon`. Copies of one slot run (the
same slot rundir in `launch`'s `prefs=`) count once. The same env on another profile is a different
launch path and is not in the domain.

| check | passes when | otherwise |
|---|---|---|
| source | `launch` records `binary_build_id` or `binary_md5`, `git_head`, and `src_tree_dirty=no` | EXCLUDED |
| ROM | `rom_md5=66210b4f71df8a580eb175f52b9d0f88` (9.0.1, v02.27) | EXCLUDED |
| prefs | `prefs_md5=a39a5725904b29cb939349843c54c253` (`visual-park-v0227.prefs` with the run dir tokenised out) | EXCLUDED |
| medium | `ata_identity` names `disk-ata-921-photoshop`, and `NS_M18_ATA_IMAGE` is a private clone of `photoshop701-clean-benchmark-v2.dsk`, not the canonical file | EXCLUDED |
| env | the launch `env=` is exactly the profile's resolved env plus §1.3's `--env` set. Per-run plumbing is ignored (`HOME`, `NS_JIT_DIAG_LOG`, `NS_WINDOW_TITLE`, `NS_M18_ASSET`, `NS_M18_ATA_IMAGE`, `NS_M18_DISK_ISO`). `NS_EXIT_RAMDUMP` must be present, with any path. **Any extra key excludes the run, instruments included**, and so does any missing or changed key | EXCLUDED `env-delta` |
| cap | `timeout=900`, §1.3's own value | EXCLUDED `cap=` |
| lease | `host_exclusive=acquired`, the slot `--exclusive` lease | EXCLUDED |
| load bypass | no `accept_high=1` or `ACCEPTED-HIGH` in the run's load records | EXCLUDED |
| run identity | `launcher.out`'s `RUNDIR=` is the slot rundir named in `launch`, and so is the directory in `boot.log`'s `[JIT] diagnostic log:` line when that line exists (refusal only; it is never used to find a run) | **FATAL-HARNESS**, never scored |
| exit record | `launcher.out` `EXIT= TIMED_OUT=`, or `verdict` `exit=` read with the `.timeout-fired` sentinel | VOID |
| external end | not ended from outside: exit 143/137/130/129 without a fault line, or exit 0 after a `term-drain` with no cap | VOID |
| receipts | `[MEMRETRY-TOKEN] ARMED`, `[ARENA-PAST-RAM-FAULT] EXT-BOUND logical:` and `[UI-AUTH] ARMED` in `boot.log`. `[DATA-TXN-HOST-APERTURE] ARMED` is lazy and is **not** required (§1.4) | VOID |

**Recorded, not used for admission:**
- **Host load**: the run's `[LOADGATE] verdict=… phase=during` (QUIET, INVADED or UNRECORDED).
  INVADED runs are admitted, because reaching `[READY]` is a functional outcome and
  [HOW-WE-WORK §Boots](../dev/HOW-WE-WORK.md#boots) records load for those rather than gating on it. A
  quiet-host rate is a different, load-sensitive claim and needs §1.2's admission.
- **The mkdir boot-lock owner file**: `lock=RECORDED` or `UNRECORDED`. It survives as a sidecar in
  only 17 of the 250 retained `launch` records since 2026-09-16, so requiring it retrospectively
  would empty the census. A prospective rate arm must retain it (§6.4).

**Outcomes**, read from in-band witnesses. Seconds are descriptive only ([#1608](https://github.com/khawkins98/NewSheep/issues/1608)).

| outcome | witness |
|---|---|
| `READY-TO-CAP` | `[READY] desktop settled frontApp='Finder'`, no death, final `$AF0` is `0000` or `ffff`, ended by the cap |
| `READY-THEN-DIED` | `[READY]`, then `SIGSEGV`, a line-start `[GUEST-DATA-MMU] FATAL`, or a non-zero exit before the cap |
| `READY-THEN-AF0-HELD:<v>` | `[READY]`, and the final `$AF0` is an error code. Whether the desktop still answered is **not** established |
| `BOMB-PRE-SYSV:<shape>` | no `[SYSV]`, and the final `$AF0` is an error code. Shape from the exit dump's saved SR `$C74`: `CFM-S1` (S bit set, [#1937](https://github.com/khawkins98/NewSheep/issues/1937)), `WILD-S0` (S bit clear, [#1959](https://github.com/khawkins98/NewSheep/issues/1959)), `UNSHAPED` (no dump) |
| `BOMB-POST-SYSV:<v>` | `[SYSV]` but no `[READY]`, and the final `$AF0` is an error code |
| `DIED-PRE-READY` | no `[READY]`, and a death as above |
| `NO-READY-AT-CAP` | no `[READY]`, no error code, no death, ended by the cap, with the `$AF0` witness live |
| `UNSCORABLE` (VOID) | none of the above can be read: `$AF0` unmeasured and no exit dump |

⚠ The **final** `$AF0` is UI-AUTH's `LAST_SAMPLED_STATE` sample, else the exit dump's `$AF0`. It is
the final value, not "any error sample". `i1691-ctct-20260919/T1` went `0000 → 0003 → 0000` within
about 0.2 s, some 460 s into a run whose desktop was complete and alive at the cap (VERIFIED from its
`boot.log` UI-AUTH records). The scorer records that as an `af0_excursion`, not as a failure. The
line-start anchor on `[GUEST-DATA-MMU] FATAL` matters as well: the `[FATAL-EXIT-DUMPS] ARMED` banner
contains that phrase on every recipe run.

**A success** for the rate is any `READY-*` outcome, because the rung is "reaches a settled Finder".
Survival past `[READY]` is the next rung. Read it from the `READY-*` split; it is not a rate of its
own until someone pre-registers one.

### 6.2 The scorer

[`SheepShaver/tools/diagnostics/ss-vmon-census.py`](../../SheepShaver/tools/diagnostics/ss-vmon-census.py) implements §6.1.
It reads the reference env from this file's §1.3 block at run time, so an edit to §1.3 changes what
counts. Every rate line prints `recipe_env_fp`, which names the §1.3 it was computed against.

```bash
python3 SheepShaver/tools/diagnostics/ss-vmon-census.py census --since 2026-09-16 --tsv /tmp/vmon-census.tsv
python3 SheepShaver/tools/diagnostics/ss-vmon-census.py classify "$(SheepShaver/tools/ns-dumps-root.sh)/<dir>/S"
```

With nothing admitted, it prints `RATE …: REFUSED -- admitted=0` and exits 3. Its offline tests,
[`test_vmon_census.py`](../../SheepShaver/tools/tests/test_vmon_census.py), run in `make test-tools-ci`.

### 6.3 The census on 2026-09-24

Run at 11:08 CEST over `/Users/Shared/macemu/dumps`, `--since 2026-09-16`,
`recipe_env_fp=f1651bd111af` (§1.3 unchanged since `17a1fd2f5`, 2026-09-19), zero boots. The domain
had **238** distinct slot runs in 252 retained copies; it grows as agents boot. **12 are admitted**,
224 are excluded, and 2 are FATAL-HARNESS. VERIFIED from
the scorer's output; each row below was read from its own run directory.

| run dir | commit | binary (`binary_md5`) | outcome | `[READY]` | ticks@READY | final `$AF0` | load |
|---|---|---|---|---:|---:|---|---|
| `i1691-ctct-20260919/T1` | `17a1fd2f5` | `cf992fd9ba9a` | READY-TO-CAP (excursion `0003`) | 401.2 s | 24,070 | `0000` | QUIET |
| `i1691-ctct-20260919/T2` | `17a1fd2f5` | `cf992fd9ba9a` | READY-TO-CAP | 414.5 s | 24,869 | `0000` | QUIET |
| `ken-watch2-20260919/S` | `8935fee53` | `341468c3532a` | READY-THEN-DIED, `SIGSEGV ea 0x4000102d64e8` | 581.8 s | 34,905 | dump `0000` | INVADED |
| `i1704-pair-20260920/T3` | `ceba0a08b` | `2eaec4b70d81` | READY-THEN-AF0-HELD:0002 | 441.1 s | 26,467 | dump `0002` | INVADED |
| `i1704-t4-20260920/T4` | `5a53e009c` | `32dc1f10550d` | READY-TO-CAP | 409.6 s | 24,579 | `0000` | QUIET |
| `i1650-canonical-baseline-20260921/S` | `9d74c1a23` | `e23dbdbecc31` | BOMB-PRE-SYSV:CFM-S1 | — | — | `0002` | UNRECORDED |
| `i1650-canonical-after1850-20260921/S` | `5dbf6e8c7` | `cf1ef917f703` | READY-THEN-AF0-HELD:0002 | 437.2 s | 26,234 | dump `0002` | INVADED |
| `i1882-phase2d-20260923/VC/S` | `3cd9ef6fa` | `6e3566b07988` | BOMB-PRE-SYSV:CFM-S1 | — | — | `0002` | INVADED |
| `i1883-regression-pair-20260923/A1` | `46d0ceaa5` | `3b84d64d9c56` | NO-READY-AT-CAP (pre-`[SYSV]`) | — | — | `ffff` | INVADED |
| `i1883-regression-pair-20260923/B1` | `0e85f29c1` | `dd581214ab95` | READY-TO-CAP | 434.3 s | 26,059 | `0000` | INVADED |
| `i1883-regression-pair-20260923/A2` | `46d0ceaa5` | `3b84d64d9c56` | BOMB-PRE-SYSV:WILD-S0 | — | — | `0003` | INVADED |
| `i1883-regression-pair-20260923/B2` | `0e85f29c1` | `dd581214ab95` | BOMB-PRE-SYSV:CFM-S1 | — | — | `0002` | INVADED |

The pooled line, verbatim:

```
RATE POOLED over 9 binaries -- NOT a single-binary rate: READY 7/12 admitted (Wilson95 0.32-0.81); outcomes {BOMB-PRE-SYSV:CFM-S1=3 BOMB-PRE-SYSV:WILD-S0=1 NO-READY-AT-CAP(pre-SYSV)=1 READY-THEN-AF0-HELD:0002=2 READY-THEN-DIED=1 READY-TO-CAP=4}; load {INVADED=8 QUIET=3 UNRECORDED=1}; binaries=9; recipe_env_fp=f1651bd111af
```

**Per binary** no line has n above 2: `17a1fd2f5` 2/2, `0e85f29c1` 1/2, `46d0ceaa5` 0/2, and six
binaries at n=1. **No single-binary rate is quotable at useful precision**, and none is quoted here.

**Exclusions, itemised** (a run can carry several reasons): `env-delta` 217, `cap` 191 (150 to
1800 s caps), missing §1.4 receipt 150, no `--exclusive` lease 77, UNSCORABLE 10, other
prefs 7, no exit record 4, dirty source 3, other medium 3, external SIGTERM 2, bypassed load gate 2,
no `boot.log` 1.

**Worth knowing about the exclusions:**
- ⛔ **`i1691-cond12-boots-20260919/D`, §6.5's only zero-delta success, is FATAL-HARNESS.** Its
  `launch` names slot run `20260919-104629.65695` and its `launcher.out` names
  `20260919-110131.69285`. The directory mixes two runs' records, so which run its `boot.log`
  belongs to is not established, and it is not scored. The other FATAL-HARNESS row,
  `i1704-pair-20260920/C2`, was already refused by its owner (`C2-FATAL-HARNESS.md`).
- **Seven runs are one instrument key off the arm:** `NS_M18_GUEST_BUFFER_CENSUS` five times
  (including [#1958](https://github.com/khawkins98/NewSheep/issues/1958) `S`) and `NS_DSI_BAND_CENSUS` twice ([#1937](https://github.com/khawkins98/NewSheep/issues/1937) `O1`/`N1`). They are not counted.
  Pooling them would mix instrument sets, which HOW-WE-WORK forbids for a comparison.
- **Seven zero-delta runs had a short cap:** four at 330 s, all `NO-READY-AT-CAP`; and three at 600 s
  (`i1947-f2-pair-20260923/t1` READY at 593.5 s, `/t2` `[SYSV]` without `[READY]`, and
  `i1954-checkload-20260923/S` a `WILD-S0` bomb). None is counted, whichever way it went.
- **Relation to [#1959](https://github.com/khawkins98/NewSheep/issues/1959)'s census** ("10 pre-`[SYSV]` bombs against 10 full passes since 2026-09-21"):
  that count admitted instrumented and 600 s runs. Since 2026-09-21, §6.1 admits 7 runs: 2
  `[READY]`, 4 pre-`[SYSV]` bombs (3 `CFM-S1`, 1 `WILD-S0`) and 1 `NO-READY-AT-CAP`. The bomb shapes
  agree with [#1959](https://github.com/khawkins98/NewSheep/issues/1959)'s own classification of the same runs.

**What this does NOT settle.** 12 runs over 9 binaries, from 2026-09-19 to 2026-09-23. The pooled
line is the first rate this document can quote, and it describes *retained runs across nine
binaries*, not any one binary or `main`. It cannot separate a commit effect from run-to-run
intermittency. It says nothing about runs that were never retained. Eight of the twelve were INVADED,
so it is not a quiet-host figure.

### 6.4 How to quote a rate

1. **Quote the whole `RATE` line verbatim**: denominator, interval, outcome split, load strata,
   binary count and `recipe_env_fp`. Never the ratio alone.
2. **Name the arm in the sentence** (ROM 9.0.1 v02.27 × VM on ×
   `photoshop701-clean-benchmark-v2.dsk`), plus the census date and `--since`.
3. **A claim about one binary uses that binary's line.** The pooled line keeps its "POOLED over k
   binaries -- NOT a single-binary rate" wording wherever it is repeated.
4. **`REFUSED` is not 0.** An empty denominator has no rate.
5. **INVADED runs are in the denominator.** Do not quote a pooled line as a quiet-host rate.
6. **A different `recipe_env_fp` is a different arm.** If §1.3 has changed since the census, re-run
   it rather than carrying the old line forward.
7. **A prospective rate arm** is pre-registered and uses §1.3 verbatim with no extra `--env`,
   `--timeout 900`, `--boot-arg=--exclusive` and a unique `--label`. Retain next to the run
   directory the lock owner file as `<run-dir-name>-lock.txt` (with `measurement=1` if the arm is
   scored; see [README-slots](../../SheepShaver/tools/README-slots.md#measurement-leases-hold-builds-and-gates-1938-host-hygiene)),
   and the load `sample`/`monitor`/`report` output as `<run-dir-name>-loadgate*.txt`. Keep
   `NS_EXIT_RAMDUMP` so a bomb's shape is readable. Then score each run with the tool, not by hand.

### 6.5 Historical: the audited census of 2026-09-19

⚠ Superseded by §6.1–§6.3 for any rate. Kept because the rows below are the evidence §4's controls
rest on, and because its reasoning shows why the definition was needed.

Every row below was read from the run's own retained files: the `[LOADGATE] verdict=… waited_s=…`
line for the gate, and `[READY] desktop settled frontApp='Finder'` in a real `boot.log` for the
outcome. Rows are the canonical VNC recipe arm (`heavy-finder-v0227-vmon`, prefs
`visual-park-v0227.prefs`) unless noted.

**Reached `[READY]` — eight runs, partitioned by env, not by date.**

⛔ **The partition below was re-derived 2026-09-19 and it MOVED.** It used to read "on the
canonical arm — five" (`Q`, `R`, `S`, `V`, `A`) against "not on the canonical arm — two", a
header that already disagreed with its own four-row table. [#1714](https://github.com/khawkins98/NewSheep/issues/1714) then made
`NS_M18_COMPOSITE_APERTURE_WRITES=1` part of §1.3, and the four 2026-09-18 runs do not carry it.
[#1740](https://github.com/khawkins98/NewSheep/issues/1740) then added `NS_M18_HLE_GUEST_BUFFER_XLATE=1` the same day. Measured from each run's own
`launch` `env=` line against §1.3 **as it now stands**, **only `D` has zero deltas** (§1.3's delta
table; between the two edits the answer was `A` and `E`). Nothing about any run changed — only
what they are being measured against. They remain the evidence the §4 controls rest on.

**Zero deltas from §1.3 — one:**

| run | evidence dir | gate (`wait`, pre) | `[READY]` |
|---|---|---|---:|
| `D` | `i1691-cond12-boots-20260919/D` | PASS 3.11, QUIET during | 436.4 s |

**One delta — missing `NS_M18_HLE_GUEST_BUFFER_XLATE`, i.e. the arm as §1.3 read it between [#1714](https://github.com/khawkins98/NewSheep/issues/1714)
and [#1740](https://github.com/khawkins98/NewSheep/issues/1740) — two:**

| run | evidence dir | gate (`wait`, pre) | `[READY]` |
|---|---|---|---:|
| `A` | `i1704-composite-write-20260919/A` | PASS, observed 3.64 | 430.4 s |
| `E` | `i1691-cond12-boots-20260919/E` | see `E-loadgate.log` | 416.1 s |

**Two deltas — neither gate, i.e. the arm as §1.3 read it before [#1714](https://github.com/khawkins98/NewSheep/issues/1714) — four:**

| run | evidence dir | gate (`wait`, pre) | `[READY]` |
|---|---|---|---:|
| `Q` | `i1653-quiet-20260918/Q` | ⚠ no `wait` line retained; `report` phase=pre INVADED (mean 4.24), phase=during QUIET | 533.0 s |
| `R` | `i1690-composite-read-20260918/R` | PASS, observed 1.95 | 472.5 s |
| `S` | `i1691-repro-20260918/S` | PASS, observed 3.27 — **on the 7th attempt; 6 prior REFUSALs** | 443.7 s |
| `V` | `ken-visual-20260918/V` | PASS, observed 3.17 | 442.5 s |

**Other deltas — one, plus one row that has no log at all:**

| run | evidence dir | delta from the recipe | `[READY]` |
|---|---|---|---:|
| `T` | `i1691-fix-20260919` | **no `NS_M18_COMPOSITE_APERTURE_WRITES`** — one delta | 400.8 s |
| diagcost arm B v2 | `ken-diagcost-20260918` | **4 diagnostics dropped** ([#1702](https://github.com/khawkins98/NewSheep/issues/1702)) | ⚠ 413.9 s — **no boot log found under that dir**; the figure is quoted only in [#1702](https://github.com/khawkins98/NewSheep/issues/1702)'s text. Treat as UNVERIFIED until the log is located. |

⚠ `D` and `E` are an interleaved pair one env apart; `E` is where the fault EA moved (§2).
⛔ **The old reason for excluding both from every timing census — "both carry the composite-write
gate, which the recipe only started arming on 2026-09-19 ([#1714](https://github.com/khawkins98/NewSheep/issues/1714))" — is self-refuting and is
withdrawn.** §1.3 arms that gate, so carrying it is what puts a run ON this arm, not off it.

**Gate-passing, did NOT reach `[READY]` — four.** ⚠ All four predate [#1714](https://github.com/khawkins98/NewSheep/issues/1714) and [#1740](https://github.com/khawkins98/NewSheep/issues/1740) and lack
both gates; by the partition above they are two deltas from §1.3, and [#1704](https://github.com/khawkins98/NewSheep/issues/1704)'s wall is exactly what
one of those envs removes:

| run | evidence dir | gate (`wait`, pre) |
|---|---|---|
| `R` | `i1653-finder-repro-20260918` | ⚠ PASS, observed 4.00 — **`samples=1 waited_s=1`**, a degenerate pass at exactly the threshold |
| `S` | `i1653-finder-repro2-20260918` | PASS, observed 2.97 |
| control | `i1704-control-20260919` | PASS, observed 2.65 |
| `T` | `finder-vmon-repro-20260918T` | PASS, observed 3.60 — **after 10 REFUSALs** |

**Excluded, with the reason stated:**

- `ken-gui-20260918` — 3 gate passes, no `[READY]`. **Different prefs arm** (`--gui`), and its own
  pre-registration says its result does not join the Finder record. Counting it would be a
  prefs-confound; CLAUDE.md §7 makes outcomes prefs-specific.
- `i1653-scribble-20260918` — `ACCEPTED-HIGH` at `load5 119.83` with `NS_LOADGATE_ACCEPT_HIGH=1`.
  **The gate was bypassed**, so this is not a gate-passing attempt in any sense.

### What this census does and does not settle

- ✅ **Settled:** the "4 of 8" enumeration is wrong, and the membership of the four-success list is
  unstable across documents. **Eight** `[READY]` runs are documented above with their artefacts,
  each tagged with its measured delta from §1.3.
- ⛔ **Not settled, deliberately:** the success *rate*. Depending on how `Q`'s missing `wait` line,
  `i1653-finder-repro`'s one-sample pass, and the off-arm successes are ruled on, the ratio
  moves — and after [#1714](https://github.com/khawkins98/NewSheep/issues/1714) the arm itself is a moving definition, so a rate has to name the date
  of the §1.3 block it was computed against. **This document does not mint a replacement headline**; defining "gate-passing attempt" is
  a maintainer decision and the rows above are what any definition has to be applied to.
- ⚠ **Unresolved:** `Q`, the first success, has no retained `ns-loadgate.sh wait` receipt — only a
  `report` over pre-phase samples, which returned INVADED. §4's "on a load-gate-`QUIET` host" claim
  rests on `during` verdicts, not on `wait` verdicts, and should be read that way.

⛔ **"On the current stack it is 2 of 2" is WITHDRAWN (2026-09-19).** It was true when written and
is now falsified: three further gate-QUIET runs on that same stack did **not** reach the desktop,
each ended by the `stvx` composite-write wall
([#1704](https://github.com/khawkins98/NewSheep/issues/1704)), which can abort *before* `[READY]`.
⚠ Note that [#1704](https://github.com/khawkins98/NewSheep/issues/1704)'s **title** says the abort happens *after* `[READY]`; on these runs it happened
before. The title is narrower than the behaviour.

### What the three documented successes agree on

- **Terminal `$FE06` ordinal** 431,508 / 432,625 / 432,637 — the two current-stack runs are
  **12 calls apart**.
- **`ExtFSComm` SIGSEGV at `ea 0x4000102d5ec0`, byte-identical 3 of 3**, across three binaries.
  ⚠ Across *those* three binaries. A fourth ([#1703](https://github.com/khawkins98/NewSheep/issues/1703)'s, then a draft, now merged) faults at the buffer base in
  `_platform_memmove` instead — §2's note. That symbol is **atos-confirmed** as of 2026-09-19
  ([#1733](https://github.com/khawkins98/NewSheep/issues/1733)). Its retained historical `+0xa8` is not an instruction offset; [#1784](https://github.com/khawkins98/NewSheep/issues/1784) stopped printing
  `dladdr`-relative offsets, so resolve an exact instruction with `host-atos` ([#1734](https://github.com/khawkins98/NewSheep/issues/1734)).
- **Settle time falls monotonically**, 533.0 -> 472.5 -> 443.7 s, tracking the fixes that landed
  between them rather than scattering.

### What n=3 does NOT license

- **Not "reproducible" without the host clause.** Every success ran on a host the load gate
  passed on its own terms (`ns-loadgate.sh`, `load5 <= 4`, three consecutive samples). Run `S`
  needed **seven attempts to get a gate pass**; six were refused before any emulator started. A
  refusal is not a failed boot, but it is also not a boot you can schedule.
- **Quiet and recent are confounded.** All three successes are both gate-QUIET *and* on a recent
  stack; the three failures were invaded *and* older. Five runs cannot separate those two
  variables. The causal reading is **SUSPECTED**, not VERIFIED.
- **Nothing here is a boot.** All three runs die (section 5). "Reaches a settled Finder" is the
  claim; "boots" is not.
- **The denominator that matters is still 234** (2026-09-19; superseded by §6.3's admitted count).
  Of the recorded runs on this arm, only **11**
  ever ran a capture window long enough to reach 500 s. The other 223 are right-censored and are
  evidence of neither success nor failure.

---

## 7. Evidence

| run | directory |
|---|---|
| `Q` | `/Users/Shared/macemu/dumps/i1653-quiet-20260918/` |
| `R` | `/Users/Shared/macemu/dumps/i1690-composite-read-20260918/` |
| `S` | `/Users/Shared/macemu/dumps/i1691-repro-20260918/` |
| `V` | `/Users/Shared/macemu/dumps/ken-visual-20260918/` |
| `A` | `/Users/Shared/macemu/dumps/i1704-composite-write-20260919/` |

Off-arm runs that also reached `[READY]`, kept separate on purpose (see §6):
`/Users/Shared/macemu/dumps/i1691-fix-20260919/` (PR [#1703](https://github.com/khawkins98/NewSheep/issues/1703) gate armed) and
`/Users/Shared/macemu/dumps/ken-diagcost-20260918/` (diagnostics ablated; ⚠ no boot log retained).

Each carries a pre-registration written before its boot (`README.md`), the full `boot.log`, the
load-gate log and `pre`/`during` reports, all capture frames, the arming receipts (`*-VALIDITY`)
and a 256 MiB exit RAM dump. ⚠ An earlier draft said "where the run did not `abort()`" — **all
three of these runs ended in the `ExtFSComm` SIGSEGV and all three carry a full dump**; see §5.
