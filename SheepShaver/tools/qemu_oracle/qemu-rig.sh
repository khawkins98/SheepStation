#!/bin/bash
# qemu-rig.sh — QEMU mac99 differential boot oracle
#
# Boots the 9.0.1 ROM on QEMU mac99 + 9.2.1 installer CD (the S1 reference)
# as a routine instrument: produces a per-run directory with trace logs,
# a monitor socket for post-boot virtual-memory inspection, and a ladder
# probe file that captures key addresses at multiple points during the boot.
#
# Usage:
#   ./qemu-rig.sh [--rundir DIR] [--timeout SECS] [--trace EVENTS_FILE]
#                 [--ladder SECS[,SECS,...]] [--screendump-at SECS[,SECS,...]]
#                 [--no-probes] [--log-cap BYTES] [--ram-mib 256|512]
#                 [--gdbstub]
#                 [--vnc | --vnc-display N | --vnc-port PORT | --no-vnc] [--qmp]
#                 [--derive-authorizer EXECUTABLE]
#   QEMU_DISK_IMAGE=/path/to/apm.dsk ./qemu-rig.sh ...   # read-only, snapshot=on
#   CD_IMAGE=/path/to/retail.toast  ./qemu-rig.sh ...   # boot retail media as-is
#   QEMU_DISK_DERIVE=/path/to/apm.dsk ./qemu-rig.sh ... # WRITABLE rig-owned clone
#   QEMU_DISK_DERIVE=/path/to/apm.dsk \
#     QEMU_921_INSTALLER_CD=/path/to/macos_921_ppc.iso ./qemu-rig.sh ...
#                                                    # boot pinned CD + owned target
#   QEMU_DISK_DERIVE=/path/to/4g-source.dsk \
#     QEMU_922_INSTALLER_ISO=/path/to/macos-922-uni.iso \
#     QEMU_922_ROM=/path/to/9.0.1.rom ./qemu-rig.sh ...
#       # pinned sources -> private ROM-swapped CD + owned 4 GiB target, 256 MiB RAM
#
# QEMU_DISK_DERIVE is the only writable-disk mode, and the writable object is
# always one the rig created: it clones the named SOURCE (cp -c only) into its own
# run directory and attaches ONLY that clone, snapshot=off. The caller cannot name
# a writable target, the source is never an -drive argument, and every invocation
# derives fresh so a retained clone can never be continued into a later run. It is
# mutually exclusive with QEMU_DISK_IMAGE and CD_IMAGE, and fails closed without
# launching QEMU on any validation or clone failure. Use it when the experiment
# must read back what the guest actually wrote; snapshot=on discards that.
# --derive-authorizer EXECUTABLE is a derive-only pre-execution handshake. The
# rig launches QEMU with -S and QMP, passes derive-record.txt to the executable,
# and sends QMP `cont` only after that verifier exits zero. A refusal, missing
# socket, or QMP failure terminates the still-paused exact PID and produces no
# derive-cont-receipt.txt. The caller still cannot choose the clone target.
#
# CD_IMAGE / QEMU_DISK_IMAGE bypass the ROM-swap path entirely: the medium boots on
# its OWN System Folder ROM. The rig cannot identify that ROM, so it stamps
# `ROM=from-cd` / `ROM=from-disk` with `ss_delta=unverified` instead of naming the
# default pairing. Identify the medium's ROM yourself (rom_variant_classifier.py)
# before citing any cross-rig claim. Booting retail media this way is how the v02.13
# and v02.21 families reach Finder on mac99 (#974) — see qemu-boot-ladder.py.
#
# TIME BASE -- READ THIS BEFORE TIMING ANYTHING AGAINST THIS RIG (#1349).
# t0 is the instant QEMU is LAUNCHED, and every second this rig reports (ladder
# stages, screendumps.txt rows) and every t_ms a loaded TCG plugin prints is
# relative to t0. It is NOT when you invoked the script: before launch the rig
# resolves media, may BUILD a test ISO, and on QEMU_DISK_DERIVE clones and
# SHA-256s a multi-GB disk -- unbounded, and different on every machine and
# medium. A side-poller started with the rig will therefore read its own t=33
# against the plugin's t_ms=33000 and be wrong by that whole setup interval.
# The anchor is emitted, not left to be inferred:
#   * stdout, beside the `QEMU PID:` line:
#       QEMU t0: epoch=1757630000 (2026-09-12 00:33:20) — ... setup before launch took 41s
#   * <rundir>/run-policy.txt: t0_epoch=, t0_iso=, rig_invoked_epoch=,
#     prelaunch_setup_secs=
# Anchor an external observer on t0_epoch (or on the `QEMU t0:` line), never on
# the moment you started the rig.
#
# Defaults:
#   rundir  = /tmp/qemu-rig-<timestamp>
#             KEEP IT SHORT. The monitor socket lives at <rundir>/mon.sock and a
#             Unix socket path is capped at sizeof(sun_path) (104 bytes on macOS,
#             108 on Linux). An over-long --rundir -- an agent scratchpad path is
#             typically ~120 characters -- used to yield a full-length run with
#             `(monitor not ready at Ns)` at every stage and zero frames. The rig
#             now BINDS a probe socket in the rundir before launching QEMU and
#             REFUSES with the measured length if it will not fit.
#   timeout = 50  (Finder boot is ~30s; extra slack for slow machines)
#   RAM     = 512 MiB, except the pinned 9.2.2 installer arm's 256 MiB.
#             --ram-mib 256|512 selects the other supported geometry for an
#             ordinary or derived run; the pinned 9.2.2 arm remains 256 MiB.
#   trace   = (none — for speed; supply --trace for device-event capture)
#   ladder  = "3,5,10,30" — probe the interrupt vector and Hnfo record at each
#             of these offsets (seconds after QEMU launch).  Values past --timeout
#             are ignored.
#             Each offset is a DEADLINE AGAINST t0, not a sum of sleeps (#1349):
#             a stage that ran long no longer pushes every later stage back (it
#             used to -- measured on a real 25 s run, the t=15 frame landed at
#             t=20 and the terminal one at t=35). A stage whose deadline has
#             already passed fires immediately; none is skipped, the order is
#             unchanged, and TIMEOUT is still the last stage, so the run still
#             occupies its full window. Each probes.txt block records the
#             REQUESTED second and the measured `(actual: t0+Ns)`.
#             `--ladder ''` BOUNDS STAGE TIMING ONLY. It removes the intermediate
#             stages; it does NOT remove probing. TIMEOUT is always appended as a
#             final stage, so an empty ladder still performs the FULL terminal
#             probe set: `info qtree` + `info mtree` (device-tree.txt), the nine
#             `x /Nwx` guest-memory reads plus a 32-instruction disassembly
#             (probes.txt), and a `screendump` (finder.ppm). Use --no-probes to
#             actually suppress them. (#1231 — the previous wording said
#             `--ladder ''` "remains supported", which is true only in the narrow
#             sense that it does not crash under `set -u`, and cost real
#             investigation time by reading as a promise of a probe-free capture.)
#             MITIGATING ORDERING, deliberate and preserved: with `--ladder ''`
#             the single stage IS TIMEOUT, so the loop sleeps the whole window
#             FIRST and probes only afterwards. Every probe therefore fires
#             strictly AFTER the observation window closes, which is why a
#             capture taken during the window is still usable. Do not reorder.
#   screendumps = EXACTLY ONE, at --timeout, written as finder.ppm (+finder.png
#             via sips). That is the whole default: the ladder produces probes.txt
#             blocks at every stage but NO frame at any of them, so this rig on
#             its own cannot answer "what was on screen at t=33s?" -- the single
#             most important fact about it for any ordering question against a
#             screen landmark, and previously discoverable only by reading the
#             ladder loop.
#             --screendump-at S[,S,...] adds a SERIES: one screendump at each
#             listed second (values > --timeout are ignored with a note), written
#             as screen-t<NNN>.ppm/.png and indexed in screendumps.txt with the
#             requested second, the ACTUAL seconds after t0, the epoch, and
#             whether a file was really written. The times are merged into the
#             ladder's own walk, so a shot and the probe stage it is compared
#             with share one clock and one wakeup.
#             finder.ppm is still taken at --timeout and still has that name; the
#             series is additive. --no-probes suppresses the series too.
#   probes  = on. --no-probes (alias --no-final-probes) suppresses ALL monitor-
#             driven probing for the whole run: capture_device_tree, every ladder
#             stage's run_probe_stage, and the terminal screendump. A live child
#             keeps the same stage deadlines. With --quit, an exited exact child
#             ends the otherwise empty wait early and proceeds to finalization;
#             process exit alone does not establish guest-initiated shutdown.
#             Suppression is RECORDED, not merely
#             absent: run-policy.txt carries `final_probes=suppressed` and
#             probes.txt is written with a single explanatory line, so a receipt
#             can assert the probes were suppressed rather than silently missing.
#   log-cap = off. --log-cap BYTES bounds the SIZE OF THE FILE <rundir>/qemu.log
#             to at most BYTES -- including the rig's own provenance preamble,
#             which is written before launch and is therefore subtracted from the
#             consumer's budget. A cap not larger than that preamble (~0.5 KiB)
#             is refused before launch rather than silently overshot.
#             ENFORCER (named, per #1231's "a polling threshold is not a cap"):
#             QEMU's stdout+stderr are redirected into a FIFO whose SOLE consumer
#             is `head -c BUDGET`, which stops writing at the budget and exits. Both
#             outcomes hold the bound: if QEMU dies on SIGPIPE the file stopped at
#             the cap, and if it ignores SIGPIPE its subsequent writes fail with
#             EPIPE and the file still stopped at the cap. THE COST IS REAL — a run
#             that exceeds the cap will usually lose QEMU at that moment. Choose a
#             cap you are willing to end the run on.
#             SCOPE, honestly: this bounds only the sink the rig owns. If a caller
#             threads `-D FILE` (or a plugin's own output path) through
#             QEMU_EXTRA_ARGS, QEMU writes there instead and the rig cannot bound
#             it. With --quit the R24 dump lines are in qemu.log too, so a cap can
#             truncate them.
#             `ulimit -f` IS DISQUALIFIED AND MUST NOT BE PROPOSED AGAIN: it is a
#             genuine hard cap, but it applies to EVERY file the QEMU process
#             writes — including the multi-GiB derived disk clone. Constraining
#             the guest disk is out of bounds (#1231 "Boundaries"), so a
#             per-process file-size rlimit cannot be the mechanism here.
#   gdbstub = off (add --gdbstub to enable on port 1234)
#   qmp     = off; --qmp adds a SECOND socket at <rundir>/qmp.sock alongside the
#             HMP monitor, which is left exactly as it was. QMP is the only
#             channel carrying asynchronous RESET/SHUTDOWN events, so it is what
#             distinguishes a guest-initiated restart from a shutdown or from a
#             harness kill. Default off keeps every existing composed command
#             byte-identical. This script never drives the UI; the client is
#             SheepShaver/e2e/sse2e/qemu_ui.py.
#   vnc     = off; --vnc allocates a free loopback display, while
#             --vnc-display N / --vnc-port PORT select one explicitly
#   media   = canonical 9.2.1 CD; QEMU_DISK_IMAGE selects a caller-supplied
#             APM disk instead, attached snapshot-on and booted with -boot c;
#             QEMU_DISK_DERIVE instead attaches a rig-owned writable clone
#
# Outputs inside rundir:
#   qemu.pid      — QEMU process ID
#   qemu.log      — stdout/stderr from QEMU. UNBOUNDED unless --log-cap is given.
#   run-policy.txt — always written: which probe/output policy this run actually
#                   ran under, plus the final qemu.log size. Read this instead of
#                   inferring policy from which artifacts happen to exist.
#   mon.sock      — QEMU monitor Unix socket
#   trace.log     — trace-events output (if --trace supplied)
#   probes.txt    — ladder probe results (one block per stage); under --no-probes
#                   it holds one explanatory suppression line instead
#   device-tree.txt — one-shot `info qtree` + `info mtree`; NOT written under
#                   --no-probes
#   finder.ppm    — screenshot captured at --timeout; NOT taken under --no-probes
#   screen-t<NNN>.ppm/.png — --screendump-at only: one frame per requested second
#   screendumps.txt — index of EVERY screendump this run took (finder.ppm
#                   included): file, requested second, actual seconds after t0,
#                   epoch, and whether the file was really written. Not written
#                   under --no-probes.
#   finder.png    — PNG version of above (if sips available)
#   qemu-executable.json — every composed ordinary/derived launch attempt:
#                   requested/resolved executable, SHA-256, complete --version
#                   stdout/stderr/status (10s timeout), exact argv JSON array.
#                   Per-field UNAVAILABLE is not same-binary evidence. This is a
#                   PRE-LAUNCH file observation, not proof of launch or protection
#                   against replacement during launch; old runs remain unknown.
#                   Receipt write failure refuses launch. Early CLI/media errors
#                   before command composition do not produce this receipt.
#   qemu-finalization.txt — `--quit` only: exact launched PID, bounded shutdown
#                   method, whether this shell reaped it, and the raw Bash
#                   `wait` status. A raw status is not an emulator-success claim:
#                   an ordinary exit and a signal can share a value (for example,
#                   143), and no receipt is written in the default no-quit mode.
#   derived-*.dsk — QEMU_DISK_DERIVE only: the rig-owned writable clone.
#   derive-record.txt — QEMU_DISK_DERIVE only, written PRE-LAUNCH: source
#                   lexical+resolved path, size/mtime/dev:ino/SHA-256, clone
#                   path/method/size/dev:ino/SHA-256, and the exact composed QEMU
#                   command/version summary and shared executable-receipt hash.
#                   `record_phase=pre-launch` means the clone
#                   and command composition succeeded -- NOT that QEMU ran. Launch
#                   is established by qemu.pid and qemu.log.
#   derive-post-record.txt — QEMU_DISK_DERIVE only, written after QEMU exits:
#                   source SHA-256/dev:ino re-read and source_unchanged=yes|no.
#                   Its ABSENCE means the post-check did not complete and must
#                   never be read as "unchanged"; while QEMU is still running the
#                   verdict is `unknown`. A mutated source is a loud non-zero
#                   failure that still retains all evidence.
#   derive-authorization.{out,err} — verifier output from --derive-authorizer.
#   derive-cont-receipt.txt — atomic JSON receipt binding QMP cont to its command
#                   ID, exact PID, pre-launch record, and callback outputs;
#                   absent on every fail-closed path.
#
# DISK SPACE / RETENTION (derived runs): the default run directory is
# /tmp/qemu-rig-<timestamp>, which is OUTSIDE the /tmp/ss-slots slot tree --
# ss-reap.sh does not know about it and will never prune it, and this rig has no
# retention policy of its own. A derived clone starts as a cheap copy-on-write
# clone but diverges into real blocks as the guest writes, so several retained
# derived runs can consume many GB. Deleting the run directory reclaims the
# clone with it; nobody else will.
#
# Key probe addresses (see Architecture notes for interpretation):
#   0x64          — 68k level-1 autovector (changes as boot progresses)
#   0x168         — Ticks (non-zero once Mac OS is ticking)
#   0x68ffefd0    — [KDP+0xfd0]: pointer to Hnfo record (when KDP=0x68ffe000)
#   0x68ff4f14    — hnfo_rec+0x14: source-table pointer (NIL = bug, must be set)
#   0x68ff4f28    — hnfo_rec+0x28: pending interrupt bits (0x80000000 = NK set)
#   0xd90         — $d94 flag (tst.l at 0x5000ee98; non-zero = dispatch $6e4)
#   0x6e0         — $6e4 VBL chain pointer (non-zero at Finder)
#
# Architecture notes (from S1 + rig bringup, 2026-06-12; corrections 2026-06-12):
#   - QEMU mac99 MacIO is at PCI BAR0 = 0x80000000 (NOT 0xF3000000 like real HW)
#   - VIA (Cuda) = 0x80016000, SCC (ESCC) = 0x80012000
#   - 68k low memory IS at virtual address 0 (NK maps it identically)
#   - *(0x64) EVOLVES during boot — probe multiple stages to see the ladder:
#       ~3s  : 0x0000xxxx (ROM/NK writing; may still be transitioning)
#       ~5s  : 0x5000ec50 (9.0.1 ROM default — primary dispatch table; `jmp 0x5000ef20`)
#       ~10s : 0x0047d0ba (Mac OS 9.2.1 system handler, RAM-installed)
#     **SheepShaver early-boot** shows 0x5000ed08 (secondary NK PIC dispatch table)
#     at the *first* EXT interrupt — before Mac OS switches it.  The QEMU 5s value
#     (0x5000ec50) may reflect a different 9.0.1 ROM initialization path than ours,
#     or a later stage — exact cause is unresolved.  Use NS_PROBE_68K=0x5000ed08
#     in SheepShaver to observe our actual handler, not this rig.
#   - Hnfo record (KDP+0xfd0 chain, when KDP=0x68ffe000):
#       0x68ffefd0 = pointer to hnfo_rec (= 0x68ff4f00 in our trampoline)
#       hnfo_rec+0x14 = source-table pointer (NIL in our boot — the VIA-IFR bug)
#       hnfo_rec+0x28 = pending bits (0x80000000 set by NK/init in our boot)
#     CAVEAT: QEMU's KDP may differ from our 0x68ffe000 so these addresses may
#     not be meaningful in the QEMU context — read the pointer at 0x68ffefd0 first
#     and dereference only if it is a plausible address.
#   - 60 Hz tick arrives via ppc_irq_set pin 5 level 1 (OpenPIC)
#   - VIA MMIO registers NOT directly read by 68k tick handler in QEMU mac99
#   - ROM dispatch at 0x5000ee98 is `tst.l $d94.w; beq; movea.l $6e4.w,a0`
#     (AGENT-CONTEXT said "btst d6,(a4)" — WRONG; corrected 2026-06-12)
#
# Limitations vs real hardware:
#   - OpenBIOS, not Apple OF: oracle valid from NK entry onward
#   - Bare HFS images (.dsk) are not OpenBIOS-bootable; use real-format CD/HD
#   - The ROM-SWAP path (default CD) does not boot every ROM family: a bare v02.13
#     .rom swapped into the 9.2.1 CD stops in OpenBIOS. That is a property of the
#     swapped artifact, not of the ROM family — booting 9.0.4 retail media directly
#     (CD_IMAGE=) runs the same v02.13 ROM to a live Finder (VERIFIED 2026-08-13).
#   - QEMU_DISK_IMAGE / CD_IMAGE are provenance-sensitive: qemu-rig does not rewrite or
#     independently identify the disk's Mac OS ROM. Verify it before comparing
#     ROM trajectories; the disk is attached snapshot-on so QEMU cannot alter it.
#   - QEMU_DISK_DERIVE is equally provenance-sensitive and the rig still cannot
#     identify the medium's ROM; it stamps ROM=from-derived-disk with the SOURCE's
#     identity (the clone basename is a per-run artifact). Writable derivation is
#     rig-owned and run-dir retained by design: there is no supported way to write
#     a caller-named image in place.
#   - MacIO MMIO addresses differ from real hardware (PCI-assigned vs hardwired)
#   - The default CD mode boots Mac OS 9.2.1 while SheepShaver's canonical disk
#     boots a 9.0.1 system. Values at Finder may differ. Early values (before
#     Mac OS installs handlers) are the best hardware-state comparison point.
#
# Offline contracts: SheepShaver/tools/test_qemu_rig_derive.py, registered in
# .github/workflows/tool-tests.yml. That workflow is workflow_dispatch-only, so it
# is dormant/manual and no hosted CI result is claimed.
#
# READ THIS BEFORE TRUSTING CI FOR THIS MODE. Of its 27 tests only **12 are
# portable** (golden existing command, mutual exclusion, fail-closed validation);
# the other **15 -- every test that clones or inspects clone state -- are
# Darwin-only**, because `cp -c` and BSD `stat -f` do not exist on the Linux
# runner. That majority includes ALL of the clone-safety, post-exit source-check
# and source-mutation-detection coverage. So the derive mode's real guarantees are
# exercised only on a developer Mac and are **not CI-verified**: a green Linux run
# says nothing about them.
#
# See also: docs/planning/spikes/SPIKE-S1-QEMU-GATE-CHECK.md (S1 results)
#           docs/archive/2026-06/machine/VIA-IFR-RECON.md §5 (session-2 probe findings)

set -euo pipefail

# WALL-CLOCK ANCHOR (#1349). Everything this rig reports in seconds -- ladder
# stages, screendump rows, a TCG plugin's own t_ms -- is measured from the
# instant QEMU is LAUNCHED, not from the instant this script is invoked. Those
# two are minutes apart on a derive run: the rig clones a multi-GB disk, hashes
# it, and composes provenance first, and that work is unbounded and undocumented.
# A side-poller that starts its stopwatch when it starts the rig therefore reads
# its own t=33 against the plugin's t_ms=33000 and is wrong by the whole setup
# interval -- "this is the thing I most nearly got wrong". So the launch instant
# is captured, PRINTED, and written into run-policy.txt, and the setup interval
# is reported next to it so the size of that error is visible rather than
# inferred.
RIG_INVOKED_EPOCH="$(date +%s)"
# BSD `date -r EPOCH` and GNU `date -d @EPOCH` are the two spellings; this rig runs
# on the maintainer's Mac and on a Linux CI runner, and a wrong-by-hours timestamp
# in an anchor line is worse than none.
_fmt_epoch() {
    date -r "$1" "$2" 2>/dev/null || date -d "@$1" "$2" 2>/dev/null || echo "epoch:$1"
}

# Range widened with the header (#1231, again #1349): the Defaults block now runs
# past the old line-80 cut, and --help that silently drops the --no-probes /
# --log-cap / --screendump-at entries or the TIME BASE section is how the
# "--ladder '' suppresses probes" and "a stage produces a screendump" misreadings
# happen again. The end line is the last line of the DISK SPACE note; move it
# whenever the header grows, and the help test in
# test_qemu_rig_probe_policy.py is what catches a stale cut.
_print_help() {
    # `\{0,1\}`, not `\?`: `\?` is a GNU sed extension. BSD sed (macOS, the
    # primary dev host here) treats it as a literal '?', so the substitution
    # matched nothing and --help printed every line with its '# ' still on --
    # cosmetic, but this is a script agents reach for under time pressure.
    # Every sibling tool in this directory already uses the portable form.
    # Anchored on a heading rather than a hardcoded line number: the old
    # `3,186p` silently started truncating the help every time the header grew.
    sed -n '3,/^# DISK SPACE \/ RETENTION/p' "$0" | sed '$d' \
        | grep '^#' | sed 's/^# \{0,1\}//'
    exit 0
}

# --help is answered BEFORE any media work, and that ordering is load-bearing.
# It used to live in the main argument loop, which runs AFTER the CD-image
# preflight -- so on any machine without the proprietary 9.2.1 ISO (every CI
# runner, and any fresh clone) `qemu-rig.sh --help` tried to BUILD a test ISO,
# printed nothing to stdout and exited 1. #1326's Linux runner caught it as
# `'--no-probes' not found in ''`; macOS had missed it for as long as a 671 MB
# cached ISO from some earlier run happened to be sitting in /tmp. Help text that
# depends on proprietary assets is not help text.
for _arg in "$@"; do
    case "$_arg" in
        -h|--help) _print_help ;;
    esac
done

QEMU_BIN="${QEMU_BIN:-/opt/homebrew/bin/qemu-system-ppc}"
# Canonical test image: 9.2.1 installer with 9.0.1 ROM swapped in.
# If the S1 ephemeral cache doesn't exist, we rebuild it from persistent assets.
CD_IMAGE="${CD_IMAGE:-}"
DISK_IMAGE="${QEMU_DISK_IMAGE:-}"
ROM_NOTE=""
# Did the caller supply their own CD? If so the rig performs NO ROM swap: the ROM in
# play is whatever that medium's System Folder carries, which the rig cannot identify.
# The default SRC_ROM/SRC_ISO pairing must therefore NOT appear in the provenance stamp.
CD_IMAGE_CALLER_SUPPLIED=0
[[ -n "$CD_IMAGE" ]] && CD_IMAGE_CALLER_SUPPLIED=1

# ---------------------------------------------------------------------------
# QEMU_DISK_DERIVE — the ONLY writable-disk mode.
#
# QEMU_DISK_IMAGE is attached snapshot-on precisely so the rig cannot alter a
# caller's medium, which also means the guest's writes are discarded when QEMU
# exits: an experiment that needs to inspect what the guest actually wrote
# cannot use it, and reading a zero-sector delta off such a run would be a
# vacuous pass rather than a measurement.
#
# Derivation answers that without handing the caller a writable target. The
# caller names a SOURCE; the rig makes its own copy-on-write clone inside its
# own run directory and attaches only that clone, snapshot=off. The source is
# opened read-only, is hashed before and recorded, and is never an -drive
# argument. There is deliberately no flag to attach a caller-named image
# writable: the writable object is always one this script created.
#
# Everything here is fail-closed. Any validation or clone failure exits non-zero
# BEFORE QEMU is launched, because a half-derived run would produce disk
# evidence whose provenance nobody could reconstruct.
DERIVE_SOURCE="${QEMU_DISK_DERIVE:-}"
DERIVE_INSTALLER_CD="${QEMU_921_INSTALLER_CD:-}"
DERIVE_922_ISO="${QEMU_922_INSTALLER_ISO:-}"
DERIVE_922_ROM="${QEMU_922_ROM:-}"
DERIVE_922_MEDIA_RECEIPT=""
# Exact canonical 9.2.1 image already admitted by the #1151 native-installer arm.
# Keeping this identity here prevents a similarly named retail image from silently
# becoming the behavioral oracle for a different installer or System version.
DERIVE_INSTALLER_CD_SHA256="279d29d84366c13ea3f3a808f82b306f109d85681d27c60a4c4c0109f87d00d0"
DERIVED_CLONE=""
if [[ -n "$DERIVE_INSTALLER_CD" && -z "$DERIVE_SOURCE" ]]; then
    echo "ERROR: QEMU_921_INSTALLER_CD requires QEMU_DISK_DERIVE." >&2
    exit 1
fi
if [[ -n "$DERIVE_922_ISO" || -n "$DERIVE_922_ROM" ]]; then
    if [[ -z "$DERIVE_SOURCE" || -z "$DERIVE_922_ISO" || -z "$DERIVE_922_ROM" ]]; then
        echo "ERROR: QEMU_922_INSTALLER_ISO and QEMU_922_ROM require each other and QEMU_DISK_DERIVE." >&2
        exit 1
    fi
    if [[ -n "$DERIVE_INSTALLER_CD" ]]; then
        echo "ERROR: the 9.2.1 and 9.2.2 installer CD modes are mutually exclusive." >&2
        exit 1
    fi
    # Arbitrary appended arguments could override RAM or attach another drive
    # after the checked clauses.  This first zero-input slice has no allowlist.
    if [[ -n "${QEMU_EXTRA_ARGS:-}" ]]; then
        echo "ERROR: 9.2.2 zero-input oracle refuses QEMU_EXTRA_ARGS until a narrow allowlist exists." >&2
        exit 1
    fi
fi
if [[ -n "$DERIVE_SOURCE" ]]; then
    # Mutual exclusion is checked before anything else. Silently honouring one
    # of two supplied media is how a run ends up measuring a medium nobody
    # intended; refuse instead of choosing.
    if [[ -n "$DISK_IMAGE" ]]; then
        echo "ERROR: QEMU_DISK_DERIVE cannot be combined with QEMU_DISK_IMAGE." >&2
        echo "       DERIVE makes its own writable clone; DISK_IMAGE attaches yours snapshot-on." >&2
        exit 1
    fi
    if [[ -n "$CD_IMAGE" ]]; then
        echo "ERROR: QEMU_DISK_DERIVE cannot be combined with CD_IMAGE." >&2
        exit 1
    fi
fi

# Persistent paths
# ORACLE VERSION PIN (2026-07-04): the faithful #101 differential for HEAVY is the
# NewWorld **9.0.1 ROM** (HEAVY runs 9.0.1) swapped into the 9.2.1 installer CD. The
# CFM/NRLib connect chain that #101 cares about is ROM-driven (PCs 0x500dxxxx), so it
# transfers from this oracle under Rule 0 (SS-virt = QEMU-virt - 0xafc00000). The System
# is 9.2.1 (CD) and its RAM VAs do NOT transfer by version. Override SRC_ROM/SRC_ISO via
# env if you MUST use a different pairing -- but then the printed ORACLE-VERSION line will
# no longer match the corpus and cross-rig claims are void. Canonical corpus + certified
# verdicts: docs/archive/2026-07/planning/newsheep/2026-07-04-oracle-trace-corpus.md
# Derived from a resolved asset when possible (#361), so the rig follows the asset registry
# instead of pinning one machine's layout. NS_QEMU_ASSETS_DIR overrides; the literal is the
# historical fallback.
ASSETS_DIR="${NS_QEMU_ASSETS_DIR:-$(dirname "$("$(dirname "${BASH_SOURCE[0]}")/../sheep" resolve rom-newworld 2>/dev/null || echo /Users/Shared/macemu/x)")}"
SRC_ISO="${SRC_ISO:-$ASSETS_DIR/Apple Mac OS 9.2.1/macos_921_ppc.iso}"
SRC_ROM="${SRC_ROM:-$ASSETS_DIR/2001-12-19 - Mac OS ROM 9.0.1.rom}"
CACHED_ISO="/tmp/qemu-rig-cd_test_901.iso"   # shared cache, survives across rig runs

if [[ -z "$CD_IMAGE" && -z "$DISK_IMAGE" && -z "$DERIVE_SOURCE" ]]; then
    CD_IMAGE="$CACHED_ISO"
fi

build_test_iso() {
    echo "Building test ISO ($(basename "$SRC_ISO") + $(basename "$SRC_ROM") ROM swap)..." >&2
    if [[ ! -f "$SRC_ISO" ]]; then
        echo "ERROR: source ISO not found: $SRC_ISO" >&2; exit 1
    fi
    if [[ ! -f "$SRC_ROM" ]]; then
        echo "ERROR: source ROM not found: $SRC_ROM" >&2; exit 1
    fi
    command -v hmount >/dev/null 2>&1 || { echo "ERROR: hfsutils not installed (brew install hfsutils)" >&2; exit 1; }
    command -v python3 >/dev/null 2>&1 || { echo "ERROR: python3 not found" >&2; exit 1; }

    local WORK_ISO="${CD_IMAGE}.tmp"
    cp "$SRC_ISO" "$WORK_ISO"

    # Build MacBinary wrapper for the ROM (type tbxi, creator chrp)
    local MACBIN
    MACBIN=$(mktemp /tmp/qemu-rig-rombin.XXXXXX)
    python3 - "$SRC_ROM" "$MACBIN" << 'PYEOF'
import os, struct, sys
src, dst = sys.argv[1], sys.argv[2]
data = open(src, 'rb').read()
name = "Mac OS ROM"
nb = name.encode("mac_roman")[:63]
h = bytearray(128)
h[1] = len(nb); h[2:2+len(nb)] = nb
h[65:69] = b'tbxi'
h[69:73] = b'chrp'
struct.pack_into(">I", h, 83, len(data))
struct.pack_into(">I", h, 87, 0)                        # no resource fork
mt = int(os.stat(src).st_mtime) + 2082844800
struct.pack_into(">I", h, 91, mt); struct.pack_into(">I", h, 95, mt)
h[122] = 129; h[123] = 129                              # MacBinary III version
def crc16(b):
    c = 0
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if (c & 0x8000) else (c << 1) & 0xFFFF
    return c
struct.pack_into(">H", h, 124, crc16(bytes(h[0:124])))
pad = lambda b: b + b"\x00" * ((128 - len(b) % 128) % 128)
open(dst, "wb").write(bytes(h) + pad(data))
PYEOF

    # Swap ROM into the ISO copy using hfsutils
    hmount "$WORK_ISO" 1 2>/dev/null
    hdel ':System Folder:Mac OS ROM' 2>/dev/null || true
    hcopy -m "$MACBIN" ':System Folder:Mac OS ROM'
    humount 2>/dev/null || true
    rm -f "$MACBIN"
    mv "$WORK_ISO" "$CD_IMAGE"
    echo "Test ISO built: $CD_IMAGE" >&2
}

if [[ -z "$DISK_IMAGE" && -z "$DERIVE_SOURCE" && ! -f "$CD_IMAGE" ]]; then
    build_test_iso
fi
if [[ -n "$DISK_IMAGE" ]]; then
    if [[ ! -f "$DISK_IMAGE" ]]; then
        echo "ERROR: QEMU disk image not found: $DISK_IMAGE" >&2
        exit 1
    fi
    ROM_NOTE="from disk image (not independently pinned by qemu-rig)"
elif [[ -n "$DERIVE_SOURCE" ]]; then
    # Validate the source here, before the run directory exists, so an unusable
    # source costs nothing and leaves no partial run behind.
    if [[ ! -e "$DERIVE_SOURCE" ]]; then
        echo "ERROR: QEMU_DISK_DERIVE source not found: $DERIVE_SOURCE" >&2
        exit 1
    fi
    if [[ ! -f "$DERIVE_SOURCE" ]]; then
        echo "ERROR: QEMU_DISK_DERIVE source is not a regular file: $DERIVE_SOURCE" >&2
        exit 1
    fi
    if [[ ! -r "$DERIVE_SOURCE" ]]; then
        echo "ERROR: QEMU_DISK_DERIVE source is not readable: $DERIVE_SOURCE" >&2
        exit 1
    fi
    if [[ -n "$DERIVE_INSTALLER_CD" ]]; then
        if [[ ! -e "$DERIVE_INSTALLER_CD" ]]; then
            echo "ERROR: QEMU_921_INSTALLER_CD not found: $DERIVE_INSTALLER_CD" >&2
            exit 1
        fi
        if [[ ! -f "$DERIVE_INSTALLER_CD" || ! -r "$DERIVE_INSTALLER_CD" ]]; then
            echo "ERROR: QEMU_921_INSTALLER_CD must be a readable regular file." >&2
            exit 1
        fi
        _installer_cd_sha="$(shasum -a 256 "$DERIVE_INSTALLER_CD" | awk '{print $1}')"
        if [[ "$_installer_cd_sha" != "$DERIVE_INSTALLER_CD_SHA256" ]]; then
            echo "ERROR: QEMU_921_INSTALLER_CD identity mismatch." >&2
            echo "       expected=$DERIVE_INSTALLER_CD_SHA256" >&2
            echo "       actual=$_installer_cd_sha" >&2
            exit 1
        fi
    fi
    ROM_NOTE="from derived disk clone (not independently pinned by qemu-rig)"
elif [[ "$CD_IMAGE_CALLER_SUPPLIED" == "1" ]]; then
    ROM_NOTE="from CD image (not independently pinned by qemu-rig)"
else
    ROM_NOTE="$(basename "$SRC_ISO") + $(basename "$SRC_ROM" 2>/dev/null || echo 'see S1 spike')"
fi

RUNDIR=""
TIMEOUT=50
TRACE_FILE=""
GDBSTUB=0
NO_VNC=0
VNC_ENABLED=0
VNC_DISPLAY=""
VNC_PORT=""
QMP_ENABLED=0            # --qmp: additionally open a QMP socket (see the QMP note in
                         #   the header). Default OFF so the composed command for every
                         #   existing caller stays byte-identical.
QUIT_AT_END=0            # --quit: send `quit` to the monitor at the end so a loaded
                         # TCG plugin (e.g. qemu-r24-plugin.so) fires its atexit dump.
LADDER_ARG="3,5,10,30"   # default ladder stages (seconds after QEMU launch)
DERIVE_AUTHORIZER=""     # derive-only verifier invoked while QEMU is paused
PROBES_ENABLED=1         # --no-probes: suppress ALL monitor-driven probing (device
                         #   tree, every stage's probe set, terminal screendump).
                         #   Default ON so every existing recipe is unchanged.
LOG_CAP_BYTES=""         # --log-cap N: bound qemu.log to N bytes via a FIFO whose
                         #   sole consumer is `head -c N`. Empty = no bound, and the
                         #   launch line stays the original plain `>>` append.
SHOTS_ARG=""             # --screendump-at S[,S,...]: extra screendumps DURING the run.
                         #   Empty = the historical behaviour, exactly one screendump
                         #   (finder.ppm) at --timeout. See the header (#1349).
RAM_MIB_REQUEST=""
RAM_MIB_SPECIFIED=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --rundir)   RUNDIR="$2"; shift 2 ;;
        --timeout)  TIMEOUT="$2"; shift 2 ;;
        --trace)    TRACE_FILE="$2"; shift 2 ;;
        --ladder)   LADDER_ARG="$2"; shift 2 ;;
        --screendump-at) SHOTS_ARG="$2"; shift 2 ;;
        # --no-final-probes is accepted as an alias because that is the name the
        # #1231 report used; --no-probes is canonical because the flag suppresses
        # every stage's probes, not only the terminal one.
        --no-probes|--no-final-probes) PROBES_ENABLED=0; shift ;;
        --log-cap)  LOG_CAP_BYTES="$2"; shift 2 ;;
        --ram-mib)
            [[ $# -ge 2 ]] || { echo "ERROR: --ram-mib requires 256 or 512." >&2; exit 1; }
            [[ "$RAM_MIB_SPECIFIED" != "1" ]] || { echo "ERROR: --ram-mib may be supplied only once." >&2; exit 1; }
            RAM_MIB_REQUEST="$2"; RAM_MIB_SPECIFIED=1; shift 2 ;;
        --gdbstub)  GDBSTUB=1; shift ;;
        --vnc)      VNC_ENABLED=1; shift ;;
        --vnc-display) VNC_ENABLED=1; VNC_DISPLAY="$2"; shift 2 ;;
        --vnc-port) VNC_ENABLED=1; VNC_PORT="$2"; shift 2 ;;
        --no-vnc)   NO_VNC=1; shift ;;
        --qmp)      QMP_ENABLED=1; shift ;;
        --derive-authorizer) DERIVE_AUTHORIZER="$2"; QMP_ENABLED=1; shift 2 ;;
        --quit)     QUIT_AT_END=1; shift ;;
        -h|--help) _print_help ;;
        *) echo "Unknown argument: $1" >&2; exit 1 ;;
    esac
done

# Fail closed on a malformed cap. A cap silently reinterpreted as "no cap" is the
# exact failure #1231 is about: the caller believes the output is bounded and it
# is not. Bytes only -- no k/M suffixes, so "16M" is a refusal, never 16 bytes.
if [[ -n "$LOG_CAP_BYTES" ]]; then
    if ! [[ "$LOG_CAP_BYTES" =~ ^[0-9]+$ ]] || [[ "$LOG_CAP_BYTES" -le 0 ]]; then
        echo "ERROR: --log-cap takes a positive integer count of BYTES (no suffixes)." >&2
        exit 1
    fi
    command -v mkfifo >/dev/null 2>&1 || {
        echo "ERROR: --log-cap needs mkfifo; refusing rather than running uncapped." >&2
        exit 1
    }
fi

if [[ -n "$DERIVE_AUTHORIZER" ]]; then
    if [[ -z "$DERIVE_SOURCE" ]]; then
        echo "ERROR: --derive-authorizer requires QEMU_DISK_DERIVE." >&2
        exit 1
    fi
    if [[ ! -f "$DERIVE_AUTHORIZER" || ! -x "$DERIVE_AUTHORIZER" ]]; then
        echo "ERROR: --derive-authorizer must name an executable regular file." >&2
        exit 1
    fi
fi

if [[ "$NO_VNC" == "1" && "$VNC_ENABLED" == "1" ]]; then
    echo "ERROR: --no-vnc cannot be combined with --vnc, --vnc-display, or --vnc-port" >&2
    exit 1
fi
if [[ -n "$VNC_DISPLAY" && ! "$VNC_DISPLAY" =~ ^[0-9]+$ ]]; then
    echo "ERROR: --vnc-display must be a non-negative integer" >&2
    exit 1
fi
if [[ -n "$VNC_PORT" ]]; then
    if [[ ! "$VNC_PORT" =~ ^[0-9]+$ ]] || (( VNC_PORT < 5900 || VNC_PORT > 65535 )); then
        echo "ERROR: --vnc-port must be an integer from 5900 through 65535" >&2
        exit 1
    fi
    VNC_DISPLAY=$((VNC_PORT - 5900))
elif [[ -n "$VNC_DISPLAY" ]]; then
    VNC_PORT=$((5900 + VNC_DISPLAY))
    if (( VNC_PORT > 65535 )); then
        echo "ERROR: --vnc-display maps beyond TCP port 65535" >&2
        exit 1
    fi
elif [[ "$VNC_ENABLED" == "1" ]]; then
    # Bind-probe only loopback displays. This is deliberately an allocator hint,
    # not a reservation; QEMU remains the authority that either binds the chosen
    # endpoint or fails, preventing a false claim that a remote listener exists.
    VNC_PORT=$(python3 - <<'PYEOF'
import socket

for port in range(5900, 6000):
    sock = socket.socket()
    try:
        sock.bind(("127.0.0.1", port))
    except OSError:
        continue
    finally:
        sock.close()
    print(port)
    break
else:
    raise SystemExit("no free loopback VNC port in 5900..5999")
PYEOF
    ) || { echo "ERROR: could not allocate a loopback VNC display" >&2; exit 1; }
    VNC_DISPLAY=$((VNC_PORT - 5900))
fi

# Allow callers to inject extra QEMU args without editing this script.
# Example: QEMU_EXTRA_ARGS="-nographic -vga none" ./qemu-rig.sh
IFS=' ' read -ra QEMU_EXTRA_ARGS_ARR <<< "${QEMU_EXTRA_ARGS:-}"

# The default command stays byte-identical for every existing mode. Validate
# before the derived disk is cloned: an unsupported geometry must not create a
# writable artifact, and the receipt must agree with the composed -m argument.
if [[ -n "$DERIVE_922_ISO" ]]; then
    GUEST_RAM_MIB=256
else
    GUEST_RAM_MIB=512
fi
if [[ "$RAM_MIB_SPECIFIED" == "1" ]]; then
    case "$RAM_MIB_REQUEST" in
        256|512) ;;
        *) echo "ERROR: --ram-mib accepts only 256 or 512 MiB." >&2; exit 1 ;;
    esac
    if [[ -n "$DERIVE_922_ISO" && "$RAM_MIB_REQUEST" != "256" ]]; then
        echo "ERROR: the pinned 9.2.2 installer arm requires 256 MiB RAM." >&2
        exit 1
    fi
    # Extras are split on spaces below. Reject every -m spelling QEMU can
    # interpret, rather than recording a policy that an appended override
    # silently defeats. Other extra arguments remain available for plugins.
    if [[ ${#QEMU_EXTRA_ARGS_ARR[@]} -gt 0 && -n "${QEMU_EXTRA_ARGS_ARR[0]}" ]]; then
        for _extra_arg in "${QEMU_EXTRA_ARGS_ARR[@]}"; do
            case "$_extra_arg" in
                -m|-m=*|-m[0-9]*)
                    echo "ERROR: --ram-mib cannot be combined with QEMU_EXTRA_ARGS -m." >&2
                    exit 1 ;;
            esac
        done
    fi
    GUEST_RAM_MIB="$RAM_MIB_REQUEST"
fi

if [[ -z "$RUNDIR" ]]; then
    RUNDIR="/tmp/qemu-rig-$(date +%Y%m%d-%H%M%S)"
fi
mkdir -p "$RUNDIR"

# ── Monitor-socket path length: refuse BEFORE launching, never mid-run. ───────
#
# WHY (technical): a Unix-domain socket address is a fixed-size `sun_path`
# character array -- 104 bytes on Darwin, 108 on Linux, one of which is the NUL
# terminator. QEMU's `-monitor unix:<path>` cannot bind a longer path, and the
# rig's every probe, screendump and `quit` goes through that socket.
#
# WHY (plain): with a long --rundir this rig used to run to completion and
# produce `(monitor not ready at Ns)` at every ladder stage, zero frames, and no
# stated reason -- one of the "four silent-failure traps" in DIAGNOSTICS.md,
# where it was documented but never enforced. Agent scratchpad directories are
# ~120 characters, so this fired routinely and read as a broken oracle rather
# than as a too-long path. Refuse here, naming the measured length, so nobody
# spends a boot's worth of wall time discovering it from an empty probes.txt.
#
# The BIND below is the measurement; the printed cap is the documented constant
# that explains it. A bind that fails for any OTHER reason warns rather than
# refuses -- we do not want an unrelated errno to masquerade as a length verdict.
_sock_probe_out="$(python3 - "$RUNDIR" <<'PYEOF'
import errno, os, socket, sys

rundir = os.path.abspath(sys.argv[1])
# Both sockets this rig can create are 8-character names, so either measures the
# worst case; --qmp adds qmp.sock alongside the always-present mon.sock.
worst = os.path.join(rundir, "qmp.sock")
# sizeof(sun_path); the usable path is one byte shorter (NUL terminator).
cap = 104 if sys.platform == "darwin" else 108
usable = cap - 1
# Same LENGTH as the real socket name, so the probe measures the real path and
# not a longer stand-in.
probe = os.path.join(rundir, "mon.prob")
sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
try:
    sock.bind(probe)
except OSError as exc:
    if exc.errno in (errno.ENAMETOOLONG, errno.EINVAL) or len(worst) > usable:
        print("TOOLONG %d %d %s" % (len(worst), usable, worst))
    else:
        print("UNKNOWN %d %d %s -- %s" % (len(worst), usable, worst, exc))
else:
    print("OK %d %d %s" % (len(worst), usable, worst))
finally:
    sock.close()
    try:
        os.unlink(probe)
    except OSError:
        pass
PYEOF
)" || { echo "ERROR: monitor-socket path probe failed to run (python3 missing?)." >&2
        echo "       Refusing: an unmeasured socket path is exactly the silent" >&2
        echo "       zero-frame failure this check exists to prevent." >&2
        exit 1; }
read -r _sock_status _sock_len _sock_usable _sock_path <<< "$_sock_probe_out"
if [[ "$_sock_status" == "TOOLONG" ]]; then
    echo "ERROR: --rundir is too long for a Unix monitor socket." >&2
    echo "       socket path : $_sock_path" >&2
    echo "       measured    : ${_sock_len} bytes" >&2
    echo "       limit       : ${_sock_usable} bytes usable (sun_path is $((_sock_usable + 1)) incl. NUL)" >&2
    echo "       rundir      : $RUNDIR" >&2
    echo "" >&2
    echo "       QEMU would start, the monitor would never bind, and every ladder" >&2
    echo "       stage would print '(monitor not ready at Ns)' with ZERO frames and" >&2
    echo "       no stated cause. Refusing instead." >&2
    echo "       FIX: re-run with a shorter --rundir, e.g. --rundir /tmp/qr-\$\$" >&2
    echo "       (any directory whose path leaves room for '/qmp.sock' within" >&2
    echo "       ${_sock_usable} bytes). The rundir may be moved or symlinked afterwards;" >&2
    echo "       only the path handed to QEMU at bind time is bounded." >&2
    exit 1
elif [[ "$_sock_status" == "UNKNOWN" ]]; then
    echo "WARNING: could not bind a probe socket in the rundir: $_sock_probe_out" >&2
    echo "         Length is within the limit, so this is NOT a path-length verdict;" >&2
    echo "         proceeding, but expect monitor trouble if it recurs for QEMU." >&2
fi
unset _sock_probe_out _sock_status _sock_len _sock_usable _sock_path

# The 9.2.2 source ISO carries its own System Folder ROM.  QEMU boots that ROM,
# unlike SheepShaver's separately configured v02.27 ROM, so a retail CD by
# itself would be a different arm.  Prepare a private COW CD and authenticate
# its ROM read-back before the QEMU command is even composed.  The old 9.2.1
# pinned-media path above remains byte-for-byte unchanged.
if [[ -n "$DERIVE_922_ISO" ]]; then
    DERIVE_INSTALLER_CD="$RUNDIR/installer-922-rom901.iso"
    DERIVE_922_MEDIA_RECEIPT="$RUNDIR/installer-922-media.json"
    if ! python3 "$(dirname "$0")/qemu-922-installer-media.py" \
        --source-iso "$DERIVE_922_ISO" --rom "$DERIVE_922_ROM" \
        --target-source "$DERIVE_SOURCE" --out "$DERIVE_INSTALLER_CD" \
        --receipt "$DERIVE_922_MEDIA_RECEIPT"; then
        echo "ERROR: 9.2.2 CD preparation refused before QEMU launch." >&2
        exit 1
    fi
fi

# Identity of a file as (device:inode) — the pair that proves clone and source are
# genuinely two files rather than one path seen twice.
# PORTABLE stat, selected once by MEASURING the tool rather than by uname.
#
# BSD stat (macOS) spells the format `-f FMT`; GNU coreutils stat (Linux) spells
# it `-c FMT` and uses `-f` for --file-system. The trap is that GNU stat does not
# REJECT `-f '%z'`: it answers the unknown specifier with a literal "?" and exits
# 0. So the old BSD-only definitions did not fail loudly off Darwin -- they
# returned "?", which then detonated inside $(( )) and killed the rig mid-write.
# That is exactly what #1326's Linux runner saw as
# `KeyError: 'log_cap_preamble_bytes'` in test_qemu_rig_probe_policy: the rig
# died on an arithmetic error after printing part of run-policy.txt, instead of
# either working or refusing. Because "?" exits 0, the probe below checks the
# OUTPUT IS A NUMBER; a plain exit-status probe would pick BSD on Linux and
# reproduce the bug.
if [[ "$(stat -f '%z' "${BASH_SOURCE[0]}" 2>/dev/null)" =~ ^[0-9]+$ ]]; then
    _file_ident() { stat -f '%d:%i' "$1"; }
    _file_size()  { stat -f '%z'    "$1"; }
    _file_mtime() { stat -f '%m'    "$1"; }
elif [[ "$(stat -c '%s' "${BASH_SOURCE[0]}" 2>/dev/null)" =~ ^[0-9]+$ ]]; then
    _file_ident() { stat -c '%d:%i' "$1"; }
    _file_size()  { stat -c '%s'    "$1"; }
    _file_mtime() { stat -c '%Y'    "$1"; }
else
    echo "ERROR: neither BSD (stat -f) nor GNU (stat -c) stat produced a size." >&2
    echo "       Refusing: every provenance and log-cap figure this rig records" >&2
    echo "       is derived from it, and a silently wrong size is worse than none." >&2
    exit 1
fi
# sha256sum is GNU coreutils; shasum is the perl one macOS ships. Neither is
# guaranteed, so pick whichever exists instead of assuming.
if command -v shasum >/dev/null 2>&1; then
    _file_sha()   { shasum -a 256 "$1" | awk '{print $1}'; }
elif command -v sha256sum >/dev/null 2>&1; then
    _file_sha()   { sha256sum "$1" | awk '{print $1}'; }
else
    echo "ERROR: no shasum or sha256sum; refusing rather than recording an" >&2
    echo "       unverifiable medium identity." >&2
    exit 1
fi
# A symlinked source has two honest answers: the path the caller wrote and the
# file it actually resolves to. Record BOTH so the medium's identity is never
# ambiguous -- the lexical path is what a reader will try to reuse, the resolved
# path is what was actually cloned.
_resolve_path() { python3 -c 'import os,sys; print(os.path.realpath(sys.argv[1]))' "$1"; }

# Derive the rig-owned writable clone. Fail-closed throughout: every exit here
# happens before QEMU is launched.
if [[ -n "$DERIVE_SOURCE" ]]; then
    DERIVED_CLONE="$RUNDIR/derived-$(basename "$DERIVE_SOURCE")"

    # A run directory that already holds the clone means --rundir was pointed at a
    # previous run. Refuse rather than overwrite or silently reuse: reusing a clone
    # that a previous guest already wrote would contaminate this run's disk delta
    # with the earlier run's mutations, which is exactly the confound derivation
    # exists to avoid. Every invocation derives fresh.
    #
    # This check is only the friendly early message. The BINDING refusal is
    # `cp -c -n` below, which never overwrites, so a clone appearing between this
    # check and the copy is still refused rather than clobbered.
    if [[ -e "$DERIVED_CLONE" ]]; then
        echo "ERROR: refusing to reuse an existing derived clone: $DERIVED_CLONE" >&2
        echo "       Each invocation must derive fresh; use a new --rundir." >&2
        exit 1
    fi

    DERIVE_SOURCE_LEXICAL="$DERIVE_SOURCE"
    DERIVE_SOURCE_RESOLVED="$(_resolve_path "$DERIVE_SOURCE")"
    DERIVE_SOURCE_SHA="$(_file_sha "$DERIVE_SOURCE")"
    DERIVE_SOURCE_SIZE="$(_file_size "$DERIVE_SOURCE")"
    DERIVE_SOURCE_MTIME="$(_file_mtime "$DERIVE_SOURCE")"
    DERIVE_SOURCE_IDENT="$(_file_ident "$DERIVE_SOURCE")"
    if [[ -n "$DERIVE_INSTALLER_CD" ]]; then
        DERIVE_INSTALLER_CD_LEXICAL="$DERIVE_INSTALLER_CD"
        DERIVE_INSTALLER_CD_RESOLVED="$(_resolve_path "$DERIVE_INSTALLER_CD")"
        DERIVE_INSTALLER_CD_SIZE="$(_file_size "$DERIVE_INSTALLER_CD")"
        DERIVE_INSTALLER_CD_MTIME="$(_file_mtime "$DERIVE_INSTALLER_CD")"
        DERIVE_INSTALLER_CD_IDENT="$(_file_ident "$DERIVE_INSTALLER_CD")"
        DERIVE_INSTALLER_CD_SHA="$(_file_sha "$DERIVE_INSTALLER_CD")"
    fi

    # Copy-on-write ONLY, and never clobbering. `cp -c` fails rather than falling
    # back to an ordinary copy, matching ss-slot-boot.sh --clone-ata: a multi-GB
    # byte copy is a different operation with different cost and timing, and
    # silently substituting it would misreport what the run actually did. `-n`
    # closes the gap between the existence check above and this copy: measured on
    # macOS, `cp -c -n` onto an existing file exits 1 and leaves that file
    # byte-untouched, so a concurrently appearing clone is refused, never
    # overwritten. (Plain `cp -c` exits 0 and DOES overwrite -- do not drop -n.)
    if ! cp -c -n "$DERIVE_SOURCE" "$DERIVED_CLONE" 2>"$RUNDIR/derive-clone.err"; then
        if [[ -e "$DERIVED_CLONE" ]]; then
            # The destination exists, so -n refused it and left it alone. Do NOT
            # delete it: it is not ours and may be another run's evidence.
            echo "ERROR: refusing to overwrite a derived clone that appeared concurrently:" >&2
            echo "       $DERIVED_CLONE (left untouched)" >&2
            rm -f "$RUNDIR/derive-clone.err"
            exit 1
        fi
        echo "ERROR: copy-on-write clone failed (cp -c); no ordinary-copy fallback." >&2
        sed 's/^/       /' "$RUNDIR/derive-clone.err" >&2 || true
        echo "       Source: $DERIVE_SOURCE" >&2
        echo "       A non-APFS/non-reflink volume cannot host a derived run." >&2
        rm -f "$DERIVED_CLONE"
        exit 1
    fi
    rm -f "$RUNDIR/derive-clone.err"

    DERIVED_CLONE_IDENT="$(_file_ident "$DERIVED_CLONE")"
    if [[ "$DERIVED_CLONE_IDENT" == "$DERIVE_SOURCE_IDENT" ]]; then
        echo "ERROR: derived clone shares the source's inode ($DERIVED_CLONE_IDENT);" >&2
        echo "       writing it would mutate the source. Refusing to launch." >&2
        exit 1
    fi
    DERIVED_CLONE_SHA="$(_file_sha "$DERIVED_CLONE")"
    if [[ "$DERIVED_CLONE_SHA" != "$DERIVE_SOURCE_SHA" ]]; then
        echo "ERROR: derived clone does not match its source content." >&2
        exit 1
    fi

    # Only now does the clone become the attached disk. The source itself is
    # never assigned to DISK_IMAGE and so can never reach an -drive argument.
    DISK_IMAGE="$DERIVED_CLONE"
fi

if [[ -z "$DISK_IMAGE" && ! -f "$CD_IMAGE" ]]; then
    echo "ERROR: CD image could not be built. Check assets in $ASSETS_DIR and hfsutils install." >&2
    exit 1
fi

# Build QEMU command. The resolved default above preserves old argv, and an
# explicit selection stays visible in both the policy and executable receipts.
QEMU_ARGS=(-M mac99 -m "$GUEST_RAM_MIB")
unset NS_QEMU_RIG_SNAPSHOT_ON
if [[ -n "$DERIVE_SOURCE" ]]; then
    # The rig-owned clone is the only image this script ever attaches writable.
    if [[ -n "$DERIVE_INSTALLER_CD" ]]; then
        # Boot the immutable installer while retaining the derived disk as the
        # only writable object. QEMU 11 rejects a frontend drive id that equals
        # its backend node-name, so keep those namespaces deliberately distinct.
        # Stable backend names make QMP attribution semantic; no MMIO address or
        # controller placement is compared.
        QEMU_ARGS+=(
            -drive "file=$DISK_IMAGE,format=raw,media=disk,snapshot=off,id=install-target-drive,node-name=install-target"
            -drive "file=$DERIVE_INSTALLER_CD,format=raw,media=cdrom,readonly=on,id=installer-cd-drive,node-name=installer-cd"
            -boot d
        )
    else
        QEMU_ARGS+=(
            -drive "file=$DISK_IMAGE,format=raw,media=disk,snapshot=off"
            -boot c
        )
    fi
elif [[ -n "$DISK_IMAGE" ]]; then
    # Plugin receipts may claim snapshot provenance only when this exact rig
    # branch supplied snapshot=on; scrub any inherited marker above.
    export NS_QEMU_RIG_SNAPSHOT_ON=1
    QEMU_ARGS+=(
        -drive "file=$DISK_IMAGE,format=raw,media=disk,snapshot=on"
        -boot c
    )
else
    QEMU_ARGS+=(
        -drive "file=$CD_IMAGE,format=raw,media=cdrom"
        -boot d
    )
fi
QEMU_ARGS+=(
    -display none
    -monitor "unix:$RUNDIR/mon.sock,server,nowait"
)

# --qmp adds a SECOND socket; the HMP monitor above is untouched because
# qemu-mon.py and every existing rig caller (including the ladder probes) speak
# HMP and would break if it were replaced. QMP is needed only where HMP cannot
# help: it is the sole channel carrying asynchronous RESET/SHUTDOWN events, which
# is how a guest-initiated restart is told apart from a shutdown or from a
# harness kill. The client lives in SheepShaver/e2e/sse2e/qemu_ui.py; this script
# only opens the socket and never drives the UI.
if [[ "$QMP_ENABLED" == "1" ]]; then
    QEMU_ARGS+=(-qmp "unix:$RUNDIR/qmp.sock,server,nowait")
fi

if [[ -n "$DERIVE_AUTHORIZER" ]]; then
    # The clone identity must be captured before its first guest write. QEMU is
    # therefore born paused; only the successful verifier below may release it.
    QEMU_ARGS+=(-S)
fi

if [[ "$VNC_ENABLED" == "1" ]]; then
    # Keep the oracle headless for deterministic monitor screendumps; VNC is an
    # additional loopback-only observation/input surface, never a remote bind.
    QEMU_ARGS+=(-vnc "127.0.0.1:$VNC_DISPLAY")
fi

if [[ -n "$TRACE_FILE" ]]; then
    QEMU_ARGS+=(
        -trace "events=$TRACE_FILE,file=$RUNDIR/trace.log"
    )
fi

if [[ "$GDBSTUB" == "1" ]]; then
    QEMU_ARGS+=(-s)
    echo "GDB stub enabled on port 1234"
fi

if [[ ${#QEMU_EXTRA_ARGS_ARR[@]} -gt 0 && -n "${QEMU_EXTRA_ARGS_ARR[0]}" ]]; then
    QEMU_ARGS+=("${QEMU_EXTRA_ARGS_ARR[@]}")
fi

echo "=== QEMU rig: $RUNDIR ===" | tee "$RUNDIR/qemu.log"
if [[ -n "$DERIVE_SOURCE" ]]; then
    echo "DISK: $DISK_IMAGE (rig-derived clone of $DERIVE_SOURCE, snapshot=off)" \
        | tee -a "$RUNDIR/qemu.log"
    if [[ -n "$DERIVE_INSTALLER_CD" ]]; then
        if [[ -n "$DERIVE_922_ISO" ]]; then
            echo "CD: $DERIVE_INSTALLER_CD (private 9.2.2 + v02.27 ROM, read-only)" | tee -a "$RUNDIR/qemu.log"
        else
            echo "CD: $DERIVE_INSTALLER_CD (pinned 9.2.1, read-only)" | tee -a "$RUNDIR/qemu.log"
        fi
    fi
elif [[ -n "$DISK_IMAGE" ]]; then
    echo "DISK: $DISK_IMAGE (snapshot=on)" | tee -a "$RUNDIR/qemu.log"
else
    echo "CD: $CD_IMAGE" | tee -a "$RUNDIR/qemu.log"
fi
echo "ROM: $ROM_NOTE" | tee -a "$RUNDIR/qemu.log"
if [[ "$VNC_ENABLED" == "1" ]]; then
    echo "VNC: enabled endpoint=127.0.0.1:$VNC_PORT display=:$VNC_DISPLAY" | tee -a "$RUNDIR/qemu.log"
else
    echo "VNC: disabled (--no-vnc/default); monitor screendumps remain enabled" | tee -a "$RUNDIR/qemu.log"
fi
# Media/ROM stamp only; qemu-executable.json separately owns executable identity.
# Rule 0: cite this media stamp on every derived line. SS-virt = QEMU-virt - 0xafc00000 for ROM PCs (0xffcd/ffce xxxx).
if [[ -n "$DERIVE_SOURCE" ]]; then
    # Name the SOURCE: the clone's basename is a per-run artifact, while the
    # source is the identity a later reader needs to reproduce the medium.
    if [[ -n "$DERIVE_922_ISO" ]]; then
        echo "ORACLE-VERSION: FIRMWARE=QEMU-OpenBIOS ROM=$(basename "$DERIVE_922_ROM") BOOT_MEDIA=installer-cd SYSTEM_CD=$(basename "$DERIVE_922_ISO") TARGET_SOURCE=$(basename "$DERIVE_SOURCE") DERIVED_CLONE=$(basename "$DERIVED_CLONE") ram_mib=256 ss_delta=unverified" | tee -a "$RUNDIR/qemu.log"
    elif [[ -n "$DERIVE_INSTALLER_CD" ]]; then
        echo "ORACLE-VERSION: FIRMWARE=QEMU-OpenBIOS BOOT_MEDIA=installer-cd SYSTEM_CD=$(basename "$DERIVE_INSTALLER_CD") TARGET_SOURCE=$(basename "$DERIVE_SOURCE") DERIVED_CLONE=$(basename "$DERIVED_CLONE") ss_delta=unverified" | tee -a "$RUNDIR/qemu.log"
    else
        echo "ORACLE-VERSION: ROM=from-derived-disk SYSTEM_DISK=$(basename "$DERIVE_SOURCE") DERIVED_CLONE=$(basename "$DERIVED_CLONE") ss_delta=unverified" | tee -a "$RUNDIR/qemu.log"
    fi
elif [[ -n "$DISK_IMAGE" ]]; then
    echo "ORACLE-VERSION: ROM=from-disk SYSTEM_DISK=$(basename "$DISK_IMAGE") ss_delta=unverified" | tee -a "$RUNDIR/qemu.log"
elif [[ "$CD_IMAGE_CALLER_SUPPLIED" == "1" ]]; then
    # No ROM swap happened, so the rig cannot name the ROM. Refuse to stamp what it
    # cannot know rather than repeat the default pairing (which would be a lie).
    echo "ORACLE-VERSION: ROM=from-cd SYSTEM_CD=$(basename "$CD_IMAGE") ss_delta=unverified" | tee -a "$RUNDIR/qemu.log"
else
    echo "ORACLE-VERSION: ROM=$(basename "$SRC_ROM") SYSTEM_CD=$(basename "$SRC_ISO") ss_delta=0xafc00000" | tee -a "$RUNDIR/qemu.log"
fi
echo "" | tee -a "$RUNDIR/qemu.log"

# Immutable receipts are observed before PID publication. Write privately, close,
# then rename in the same directory: visible growth would violate their full
# metadata pins. Readers must never pin an unfinished file. Private 0600 mode
# is retained, as for qemu-executable.json; no post-publication chmod may change
# the identity. Failed writes/renames retain the temp for failure custody. This
# is publication atomicity, not launch, crash durability or budget-fit proof.
_publish_closed_receipt() {
    python3 - "$1" "$2" <<'PY_PUBLISH'
import os, sys
os.replace(sys.argv[1], sys.argv[2])
PY_PUBLISH
}

# A single executable observation owns ordinary and derived launch identity.
# Failure to retain it aborts; unavailable identity stays explicit and does not
# claim same-binary evidence. It observes a file before launch, not the image
# eventually mapped by the OS (replacement during launch remains possible).
QEMU_EXECUTABLE_RECEIPT="$RUNDIR/qemu-executable.json"
QEMU_BIN="$(python3 "$(dirname "$0")/qemu-executable-receipt.py" \
    --out "$QEMU_EXECUTABLE_RECEIPT" --requested "$QEMU_BIN" -- "${QEMU_ARGS[@]}")" || exit 1
QEMU_EXECUTABLE_SHA="$(_file_sha "$QEMU_EXECUTABLE_RECEIPT")"

# Retained provenance for a derived run. Written BEFORE launch so it exists even
# if QEMU dies immediately. The executable receipt above is shared with ordinary
# runs; disk evidence from a derived run is only
# interpretable next to both identities and the exact command that produced it.
#
# READ THE PHASE. `record_phase=pre-launch` means the clone and the command
# composition succeeded -- it does NOT mean QEMU ran, or ran successfully. Launch
# is established by qemu.pid and qemu.log, not by this file existing. The
# post-exit source check lands in a separate derive-post-record.txt; its ABSENCE
# means the post-check did not complete, and must never be read as "unchanged".
if [[ -n "$DERIVE_SOURCE" ]]; then
    DERIVE_RECORD_TEMP="$(mktemp "$RUNDIR/.derive-record.txt.XXXXXX")"
    {
        printf 'schema=qemu-rig-derive/1\n'
        printf 'record_phase=pre-launch\n'
        printf 'post_check=pending\n'
        printf 'post_record=derive-post-record.txt\n'
        printf 'source_path=%s\n' "$DERIVE_SOURCE"
        printf 'source_path_lexical=%s\n' "$DERIVE_SOURCE_LEXICAL"
        printf 'source_path_resolved=%s\n' "$DERIVE_SOURCE_RESOLVED"
        printf 'source_size=%s\n' "$DERIVE_SOURCE_SIZE"
        printf 'source_mtime=%s\n' "$DERIVE_SOURCE_MTIME"
        printf 'source_ident=%s\n' "$DERIVE_SOURCE_IDENT"
        printf 'source_sha256=%s\n' "$DERIVE_SOURCE_SHA"
        printf 'clone_path=%s\n' "$DERIVED_CLONE"
        printf 'clone_method=cp-c\n'
        # A printf can succeed after its substitution failed. Check each
        # producer separately so incomplete evidence cannot become authority.
        DERIVE_CLONE_SIZE="$(_file_size "$DERIVED_CLONE")" || exit 1
        printf 'clone_size=%s\n' "$DERIVE_CLONE_SIZE"
        printf 'clone_ident=%s\n' "$DERIVED_CLONE_IDENT"
        printf 'clone_sha256=%s\n' "$DERIVED_CLONE_SHA"
        printf 'clone_snapshot=off\n'
        printf 'guest_ram_mib=%s\n' "$GUEST_RAM_MIB"
        if [[ -n "$DERIVE_922_ISO" ]]; then
            printf 'installer_variant=9.2.2-v02.27\n'
            printf 'installer_source_iso_path=%s\n' "$DERIVE_922_ISO"
            DERIVE_ISO_SHA="$(python3 - "$DERIVE_922_MEDIA_RECEIPT" <<'PY_MEDIA'
import json,sys
print(json.load(open(sys.argv[1]))['sourceIso']['sha256'])
PY_MEDIA
)" || exit 1
            printf 'installer_source_iso_sha256=%s\n' "$DERIVE_ISO_SHA"
            printf 'installer_source_rom_path=%s\n' "$DERIVE_922_ROM"
            DERIVE_ROM_SHA="$(python3 - "$DERIVE_922_MEDIA_RECEIPT" <<'PY_ROM'
import json,sys
print(json.load(open(sys.argv[1]))['sourceRom']['sha256'])
PY_ROM
)" || exit 1
            printf 'installer_source_rom_sha256=%s\n' "$DERIVE_ROM_SHA"
            printf 'installer_media_receipt=%s\n' "$DERIVE_922_MEDIA_RECEIPT"
            DERIVE_MEDIA_SHA="$(_file_sha "$DERIVE_922_MEDIA_RECEIPT")" || exit 1
            printf 'installer_media_receipt_sha256=%s\n' "$DERIVE_MEDIA_SHA"
        fi
        if [[ -n "$DERIVE_INSTALLER_CD" ]]; then
            printf 'installer_cd_path=%s\n' "$DERIVE_INSTALLER_CD"
            printf 'installer_cd_path_lexical=%s\n' "$DERIVE_INSTALLER_CD_LEXICAL"
            printf 'installer_cd_path_resolved=%s\n' "$DERIVE_INSTALLER_CD_RESOLVED"
            printf 'installer_cd_size=%s\n' "$DERIVE_INSTALLER_CD_SIZE"
            printf 'installer_cd_mtime=%s\n' "$DERIVE_INSTALLER_CD_MTIME"
            printf 'installer_cd_ident=%s\n' "$DERIVE_INSTALLER_CD_IDENT"
            printf 'installer_cd_sha256=%s\n' "$DERIVE_INSTALLER_CD_SHA"
            printf 'installer_cd_read_only=yes\n'
        fi
        if [[ -n "$DERIVE_AUTHORIZER" ]]; then
            printf 'launch_paused=yes\n'
            printf 'authorization_required=yes\n'
            printf 'authorizer_path=%s\n' "$DERIVE_AUTHORIZER"
        fi
        [[ "$QMP_ENABLED" == "1" ]] && printf 'qmp_socket=%s\n' "$RUNDIR/qmp.sock"
        if [[ "$VNC_ENABLED" == "1" ]]; then
            printf 'vnc_enabled=yes\n'
            printf 'vnc_host=127.0.0.1\n'
            printf 'vnc_port=%s\n' "$VNC_PORT"
            printf 'vnc_display=%s\n' "$VNC_DISPLAY"
        else
            printf 'vnc_enabled=no\n'
        fi
        printf 'qemu_bin=%s\n' "$QEMU_BIN"
        printf 'qemu_executable_receipt=qemu-executable.json\n'
        printf 'qemu_executable_receipt_sha256=%s\n' "$QEMU_EXECUTABLE_SHA"
        DERIVE_QEMU_VERSION="$(python3 - "$QEMU_EXECUTABLE_RECEIPT" <<'PY_VERSION'
import json, sys
with open(sys.argv[1]) as source:
    v = json.load(source)["version"]
print(v["stdout"].splitlines()[0] if v["status"] == "AVAILABLE" else "unavailable")
PY_VERSION
)" || exit 1
        printf 'qemu_version=%s\n' "$DERIVE_QEMU_VERSION"
        printf 'qemu_command_composed=%s' "$QEMU_BIN"
        printf ' %q' "${QEMU_ARGS[@]}"
        printf '\n'
    } > "$DERIVE_RECORD_TEMP"
    _publish_closed_receipt "$DERIVE_RECORD_TEMP" "$RUNDIR/derive-record.txt"
    DERIVE_RECORD_SHA="$(_file_sha "$RUNDIR/derive-record.txt")"
fi

# ---------------------------------------------------------------------------
# Run policy receipt, written PRE-LAUNCH so it exists even if the run is killed.
# Its whole purpose is that "the probes were suppressed" is a positive statement
# in the run's own output rather than something a reader infers from a missing
# file -- absence is ambiguous (suppressed? crashed? monitor never came up?).
# The final qemu.log size is appended at the end of the script.
LOG_CAP_ENFORCER="none"
[[ -n "$LOG_CAP_BYTES" ]] && LOG_CAP_ENFORCER="head-c-on-fifo"
{
    printf 'schema=qemu-rig-run-policy/1\n'
    printf 'qemu_executable_receipt=qemu-executable.json\n'
    printf 'record_phase=pre-launch\n'
    if [[ "$PROBES_ENABLED" == "1" ]]; then
        printf 'final_probes=performed\n'
        printf 'probe_set=device-tree,ladder-stage-probes,screendump\n'
    else
        printf 'final_probes=suppressed\n'
        printf 'probes_suppressed=device-tree,ladder-stage-probes,screendump\n'
        printf 'probe_suppression_flag=--no-probes\n'
    fi
    printf 'ladder_requested=%s\n' "$LADDER_ARG"
    printf 'screendump_at_requested=%s\n' "${SHOTS_ARG:-none}"
    printf 'screendump_default=one, at --timeout, named finder.ppm\n'
    printf 'timeout_secs=%s\n' "$TIMEOUT"
    printf 'guest_ram_mib=%s\n' "$GUEST_RAM_MIB"
    printf 'log_cap_bytes=%s\n' "${LOG_CAP_BYTES:-none}"
    printf 'log_cap_enforcer=%s\n' "$LOG_CAP_ENFORCER"
    # Named so a later reader does not have to re-derive why the obvious hard cap
    # is not the one in use. See the --log-cap block in the header.
    printf 'log_cap_disqualified=ulimit-f:constrains-every-file-incl-derived-disk-clone\n'
    printf 'log_cap_scope=rundir/qemu.log only; QEMU_EXTRA_ARGS -D/plugin paths are NOT bounded\n'
} > "$RUNDIR/run-policy.txt"

if [[ -n "$LOG_CAP_BYTES" ]]; then
    # THE ENFORCER. QEMU's only stdout/stderr sink is this FIFO, and the FIFO's
    # only consumer is `head -c BUDGET`. head writes at most BUDGET bytes into
    # qemu.log and then exits; from that instant the write side is a pipe with no
    # reader, so QEMU either dies on SIGPIPE or its writes fail with EPIPE. Under
    # BOTH outcomes qemu.log stopped there. That is why this is a cap and not a
    # threshold: nothing polls, and no code path can let the file grow past it.
    # The reader is started FIRST because opening a FIFO for write blocks until a
    # reader is present; the ordering is load-bearing, not stylistic.
    #
    # The cap is on the FILE, not on QEMU's contribution to it. qemu.log already
    # holds the rig's own provenance preamble (the ORACLE-VERSION / media / ROM
    # lines tee'd above), so head's budget is the cap MINUS that preamble.
    # Capping head at the full figure instead would overshoot by the preamble
    # size -- a cap that is quietly wrong by a few hundred bytes is still a cap
    # the caller cannot rely on, which is the whole complaint in #1231.
    LOG_PREAMBLE_BYTES="$(_file_size "$RUNDIR/qemu.log" 2>/dev/null || echo 0)"
    if [[ "$LOG_CAP_BYTES" -le "$LOG_PREAMBLE_BYTES" ]]; then
        echo "ERROR: --log-cap $LOG_CAP_BYTES is not larger than the rig's own" >&2
        echo "       ${LOG_PREAMBLE_BYTES}-byte provenance preamble in qemu.log." >&2
        echo "       Refusing rather than launching with a cap that cannot hold." >&2
        exit 1
    fi
    LOG_CAP_QEMU_BUDGET=$(( LOG_CAP_BYTES - LOG_PREAMBLE_BYTES ))
    {
        printf 'log_cap_preamble_bytes=%s\n' "$LOG_PREAMBLE_BYTES"
        printf 'log_cap_qemu_budget_bytes=%s\n' "$LOG_CAP_QEMU_BUDGET"
    } >> "$RUNDIR/run-policy.txt"
    LOG_FIFO="$RUNDIR/qemu.log.fifo"
    rm -f "$LOG_FIFO"
    mkfifo "$LOG_FIFO"
    head -c "$LOG_CAP_QEMU_BUDGET" < "$LOG_FIFO" >> "$RUNDIR/qemu.log" &
    LOG_CAP_PID=$!
    echo "$LOG_CAP_PID" > "$RUNDIR/qemu-log-cap.pid"
    "$QEMU_BIN" "${QEMU_ARGS[@]}" >> "$LOG_FIFO" 2>&1 &
    QPID=$!
else
    # The ordinary log sink is unchanged. QEMU_BIN now names the executable
    # resolved by the shared prelaunch receipt when resolution succeeded.
    "$QEMU_BIN" "${QEMU_ARGS[@]}" >> "$RUNDIR/qemu.log" 2>&1 &
    QPID=$!
fi
# The child already exists here. Publication failure leaves UNKNOWN guest
# custody, not a no-launch result; stop before t0/authorization and retain the
# temp without inventing cleanup or retry authority. Added publisher work uses
# the existing startup budget, which is never renewed here.
QEMU_PID_TEMP="$(mktemp "$RUNDIR/.qemu.pid.XXXXXX")"
printf '%s\n' "$QPID" > "$QEMU_PID_TEMP"
_publish_closed_receipt "$QEMU_PID_TEMP" "$RUNDIR/qemu.pid"

# t0 = the launch instant. Recorded BEFORE the derive-authorizer handshake, which
# can hold QEMU paused for as long as the verifier takes: t0 is when the process
# exists, and `cont` (if any) is a later event the receipt records separately.
T0_EPOCH="$(date +%s)"
T0_SETUP_SECS=$(( T0_EPOCH - RIG_INVOKED_EPOCH ))
{
    printf 't0_epoch=%s\n' "$T0_EPOCH"
    printf 't0_iso=%s\n' "$(_fmt_epoch "$T0_EPOCH" '+%Y-%m-%dT%H:%M:%S%z')"
    printf 't0_meaning=QEMU launch; ladder stages, screendump rows and plugin t_ms are all relative to this\n'
    printf 'rig_invoked_epoch=%s\n' "$RIG_INVOKED_EPOCH"
    printf 'prelaunch_setup_secs=%s\n' "$T0_SETUP_SECS"
} >> "$RUNDIR/run-policy.txt"

if [[ -n "$DERIVE_AUTHORIZER" ]]; then
    # Pass only the immutable rig record. It names the rig-owned clone and both
    # identities, while keeping target creation under the rig's sole control.
    # A callback failure never falls through to `cont`: the process remains
    # paused so missing provenance cannot become an apparently valid run.
    if ! "$DERIVE_AUTHORIZER" "$RUNDIR/derive-record.txt" \
            >"$RUNDIR/derive-authorization.out" \
            2>"$RUNDIR/derive-authorization.err"; then
        echo "ERROR: derive authorizer refused or failed; terminating paused QEMU." >&2
        kill "$QPID" 2>/dev/null || true
        wait "$QPID" 2>/dev/null || true
        exit 1
    fi

    # The verifier is allowed to capture provenance, never to rewrite it. Recheck
    # every pre-execution authority before release: otherwise an accidental
    # callback write could move the baseline and still buy a valid-looking cont.
    if [[ "$(_file_sha "$RUNDIR/derive-record.txt")" != "$DERIVE_RECORD_SHA" || \
          "$(_file_sha "$QEMU_EXECUTABLE_RECEIPT")" != "$QEMU_EXECUTABLE_SHA" || \
          "$(_file_sha "$DERIVE_SOURCE")" != "$DERIVE_SOURCE_SHA" || \
          "$(_file_ident "$DERIVE_SOURCE")" != "$DERIVE_SOURCE_IDENT" || \
          "$(_file_sha "$DERIVED_CLONE")" != "$DERIVED_CLONE_SHA" || \
          "$(_file_ident "$DERIVED_CLONE")" != "$DERIVED_CLONE_IDENT" || \
          ( -n "$DERIVE_INSTALLER_CD" && \
            ( "$(_file_sha "$DERIVE_INSTALLER_CD")" != "$DERIVE_INSTALLER_CD_SHA" || \
              "$(_file_ident "$DERIVE_INSTALLER_CD")" != "$DERIVE_INSTALLER_CD_IDENT" ) ) ]]; then
        echo "ERROR: derive authorizer changed pre-execution provenance; terminating paused QEMU." >&2
        kill "$QPID" 2>/dev/null || true
        wait "$QPID" 2>/dev/null || true
        exit 1
    fi

    for _qmp_wait in $(seq 1 100); do
        [[ -S "$RUNDIR/qmp.sock" ]] && break
        if ! kill -0 "$QPID" 2>/dev/null; then
            echo "ERROR: QEMU exited before the authorized QMP release." >&2
            wait "$QPID" 2>/dev/null || true
            exit 1
        fi
        sleep 0.1
    done
    if [[ ! -S "$RUNDIR/qmp.sock" ]]; then
        echo "ERROR: authorized derive run produced no QMP socket; terminating paused QEMU." >&2
        kill "$QPID" 2>/dev/null || true
        wait "$QPID" 2>/dev/null || true
        exit 1
    fi

    # QMP is the only release path. Import the reviewed client rather than
    # hand-rolling a second protocol implementation; failure leaves no receipt
    # and exits non-zero, so a caller cannot mistake a paused run for execution.
    if ! PYTHONPATH="$(dirname "$0")/../../e2e${PYTHONPATH:+:$PYTHONPATH}" \
        python3 - "$RUNDIR/qmp.sock" "$RUNDIR/derive-cont-receipt.txt" \
            "$RUNDIR/derive-record.txt" "$RUNDIR/derive-authorization.out" \
            "$RUNDIR/derive-authorization.err" "$QPID" <<'PYEOF'
import hashlib
import json
import os
import sys
import tempfile

from sse2e.qemu_ui import QmpClient

sock, receipt, record, authorization_out, authorization_err, qemu_pid = sys.argv[1:]

def digest(path):
    with open(path, "rb") as stream:
        return hashlib.sha256(stream.read()).hexdigest()

with QmpClient(sock, timeout=10.0).connect() as client:
    client.execute("cont")
    payload = {
        "schema": "qemu-rig-derive-cont/1",
        "authorization": "accepted",
        "command": "cont",
        "qmp_command_id": client.last_command_id,
        "qmp_socket": sock,
        "qemu_pid": int(qemu_pid),
        "derive_record_sha256": digest(record),
        "authorization_stdout_sha256": digest(authorization_out),
        "authorization_stderr_sha256": digest(authorization_err),
    }
directory = os.path.dirname(receipt)
fd, temporary = tempfile.mkstemp(prefix=".derive-cont.", dir=directory, text=True)
try:
    with os.fdopen(fd, "w", encoding="utf-8") as stream:
        json.dump(payload, stream, sort_keys=True)
        stream.write("\n")
    os.replace(temporary, receipt)
except BaseException:
    try:
        os.unlink(temporary)
    except FileNotFoundError:
        pass
    raise
PYEOF
    then
        echo "ERROR: authorized derive run could not be continued over QMP." >&2
        kill "$QPID" 2>/dev/null || true
        wait "$QPID" 2>/dev/null || true
        exit 1
    fi
fi
echo "QEMU PID: $QPID"
# The anchor line. Printed adjacent to (never instead of) the PID line that
# callers already grep, so an existing recipe is unaffected and a new one can
# read t0 straight off stdout.
echo "QEMU t0: epoch=$T0_EPOCH ($(_fmt_epoch "$T0_EPOCH" '+%Y-%m-%d %H:%M:%S')) — all t=N in this run are seconds AFTER this instant; rig setup before launch took ${T0_SETUP_SECS}s"
echo "Monitor: $RUNDIR/mon.sock"
echo "Waiting ${TIMEOUT}s..."

MON="$(dirname "$0")/qemu-mon.py"
PROBE_OUTPUT="$RUNDIR/probes.txt"

# Helper: run a standard probe set against the monitor socket at a given label.
# Appends output to PROBE_OUTPUT.
run_probe_stage() {
    local label="$1"
    local sock="$2"
    {
        echo "======================================================================"
        echo "=== Probes at ${label}s after launch ==="
        # The REQUESTED second is in the line above; this is when the stage
        # actually began. They differ when a previous stage's monitor work ran
        # long, and a reader comparing this block to an external clock needs the
        # measured one, not the request.
        echo "=== (actual: t0+$(( $(date +%s) - T0_EPOCH ))s, t0=$T0_EPOCH) ==="
        echo "======================================================================"
        echo ""

        echo "--- *(0x64) Level-1 interrupt vector ---"
        VEC_LINE=$(python3 "$MON" --sock "$sock" "x /1wx 0x64" 2>/dev/null || true)
        echo "  ${VEC_LINE:-"(read failed)"}"
        VEC=$(printf '%s' "$VEC_LINE" | grep -oE '0x[0-9a-f]+' | head -1 || true)
        echo ""

        echo "--- *(0x168) Ticks ---"
        python3 "$MON" --sock "$sock" "x /1wx 0x168" 2>/dev/null || echo "  (read failed)"
        echo ""

        echo "--- Hnfo record chain (valid when KDP=0x68ffe000) ---"
        echo "  [0x68ffefd0] KDP+0xfd0 pointer:"
        HNFO_PTR_LINE=$(python3 "$MON" --sock "$sock" "x /1wx 0x68ffefd0" 2>/dev/null || true)
        echo "    ${HNFO_PTR_LINE:-"(read failed)"}"
        HNFO_PTR=$(printf '%s' "$HNFO_PTR_LINE" | grep -oE '0x[0-9a-f]+' | head -1 || true)
        if [[ -n "$HNFO_PTR" && "$HNFO_PTR" != "0x00000000" ]]; then
            echo "  (Hnfo record pointer = $HNFO_PTR — reading field offsets from known addr)"
        fi
        echo "  [0x68ff4f14] hnfo_rec+0x14 source-table-ptr:"
        python3 "$MON" --sock "$sock" "x /1wx 0x68ff4f14" 2>/dev/null || echo "    (read failed)"
        echo "  [0x68ff4f28] hnfo_rec+0x28 pending-bits:"
        python3 "$MON" --sock "$sock" "x /1wx 0x68ff4f28" 2>/dev/null || echo "    (read failed)"
        echo "  [0x68ff4fa8] hnfo_rec+0xa8 source-dev-ptr:"
        python3 "$MON" --sock "$sock" "x /1wx 0x68ff4fa8" 2>/dev/null || echo "    (read failed)"
        echo ""

        echo "--- *(0xd90) \$d94 flag (non-zero → \$6e4 dispatch runs) ---"
        python3 "$MON" --sock "$sock" "x /1wx 0xd90" 2>/dev/null || echo "  (read failed)"
        echo ""

        echo "--- *(0x6e0) \$6e4 VBL chain pointer ---"
        python3 "$MON" --sock "$sock" "x /2wx 0x6e0" 2>/dev/null || echo "  (read failed)"
        echo ""

        if [[ -n "$VEC" && "$VEC" != "0x00000000" ]]; then
            echo "--- Level-1 handler disassembly at $VEC (32 insns) ---"
            python3 "$MON" --sock "$sock" --disasm "$VEC" --count 32 2>/dev/null \
                || echo "  (disasm failed)"
            echo ""
        fi
    } | tee -a "$PROBE_OUTPUT"
}

# One-time device-tree + memory-map capture. Topology is static during boot, so
# this runs ONCE (not per ladder stage). `info qtree` exposes every device + its
# gpio-in/out wiring + MMIO size; `info mtree` the live memory map incl. the
# escc-legacy alias table and NVRAM placement. These answer the device-tree /
# NVRAM / OpenPIC-input questions the machine-layer milestones otherwise re-derive
# from QEMU C source — a STANDING behavioral oracle. CAVEAT (load-bearing): these
# are QEMU-assigned addresses (MacIO BAR0 0x80000000), NEVER reference values for
# our machine layer (ours is 0xF3000000). Use for topology/wiring, not addresses.
DEVTREE_DONE=0
capture_device_tree() {
    local sock="$1"
    local out="$RUNDIR/device-tree.txt"
    {
        echo "=== QEMU device tree (info qtree) — topology/wiring oracle (NOT addresses) ==="
        python3 "$MON" --sock "$sock" "info qtree" 2>/dev/null || echo "(info qtree failed)"
        echo ""
        echo "=== QEMU memory map (info mtree) — alias table / NVRAM placement (NOT our addresses) ==="
        python3 "$MON" --sock "$sock" "info mtree" 2>/dev/null || echo "(info mtree failed)"
    } > "$out"
    echo "device tree + memory map captured → $out"
}

# Build the ladder from LADDER_ARG, filtering points past TIMEOUT. The trailing
# comma is intentional: Bash 3.2 treats an empty array expansion as unbound under
# `set -u`. The sentinel guarantees one (possibly empty) element, which the numeric
# validation below safely ignores, so `--ladder ''` does not crash -- but see the
# header: it bounds stage TIMING only. TIMEOUT is appended unconditionally below,
# so an empty ladder still runs one stage and still probes. --no-probes, not an
# empty ladder, is what removes the probes (#1231).
IFS=',' read -ra RAW_LADDER <<< "${LADDER_ARG},"
LADDER=()
for T in "${RAW_LADDER[@]}"; do
    T="${T// /}"  # strip spaces
    if [[ "$T" =~ ^[0-9]+$ ]] && [[ "$T" -lt "$TIMEOUT" ]]; then
        LADDER+=("$T")
    fi
done
# Always include TIMEOUT as the final stage.
LADDER+=("$TIMEOUT")

# Under --no-probes, say so ONCE in probes.txt before the loop. An empty or
# missing probes.txt cannot distinguish "suppressed on purpose" from "the monitor
# never came up", and that ambiguity is what a receipt has to defeat.
if [[ "$PROBES_ENABLED" != "1" ]]; then
    echo "(final probes SUPPRESSED by --no-probes: no device tree, no stage probes," \
         "no screendump. Stage timing is unchanged. See run-policy.txt.)" \
        | tee -a "$PROBE_OUTPUT"
fi

# --screendump-at: the SERIES (#1349). Without it this rig takes exactly ONE
# screendump, at --timeout -- which is the single most important fact about it
# for any ordering question against a screen landmark, and it used to be
# discoverable only by reading this loop. An agent asking "was the splash still
# up when the oracle first issued selector 7?" needs frames DURING the window,
# and wrote its own poller because the rig offered none.
#
# The times are merged into the ladder's own walk rather than driven by a second
# timer, so a shot and the probe stage it is compared with share one clock and
# one wakeup. Both are deadlines against t0 (see the loop below). Times past
# TIMEOUT are dropped exactly as ladder stages are.
SHOTS=()
if [[ -n "$SHOTS_ARG" ]]; then
    IFS=',' read -ra RAW_SHOTS <<< "${SHOTS_ARG},"
    for T in "${RAW_SHOTS[@]}"; do
        T="${T// /}"
        if [[ "$T" =~ ^[0-9]+$ ]] && [[ "$T" -le "$TIMEOUT" ]]; then
            SHOTS+=("$T")
        elif [[ -n "$T" ]]; then
            echo "(--screendump-at: ignoring '${T}' — not an integer <= --timeout ${TIMEOUT})"
        fi
    done
fi

in_list() {  # $1 = needle, rest = haystack. Bash 3.2: no associative arrays.
    local needle="$1"; shift
    local item
    for item in "$@"; do [[ "$item" == "$needle" ]] && return 0; done
    return 1
}

# One ordered, de-duplicated event list. A second at which BOTH a probe stage and
# a screendump are due is one wakeup, not two.
EVENTS=()
while read -r T; do
    [[ -n "$T" ]] && EVENTS+=("$T")
done < <(printf '%s\n' "${LADDER[@]}" ${SHOTS[@]+"${SHOTS[@]}"} | sort -n -u)

# The screendump index. It exists so a time series is READABLE later: a reader
# with a directory of .ppm files and no index cannot tell which second each one
# is, nor anchor them to the plugin/monitor clock. Every row is relative to t0
# (the launch instant printed above), never to when the script was invoked.
SHOT_INDEX="$RUNDIR/screendumps.txt"
if [[ "$PROBES_ENABLED" == "1" ]]; then
    {
        printf 'schema=qemu-rig-screendumps/1\n'
        printf '# t_rel_s is seconds after t0 (QEMU launch), epoch=%s\n' "$T0_EPOCH"
        printf '# columns: file t_requested_s t_rel_s epoch_s written\n'
        printf '# t_rel_s is when the screendump was ISSUED (before PNG conversion)\n'
    } > "$SHOT_INDEX"
fi

take_screendump() {  # $1 = output filename (in RUNDIR), $2 = requested second
    local name="$1" want="$2" now rel
    # Stamped BEFORE the monitor command, not after: the PPM->PNG conversion adds
    # about a second, and a row that timed the conversion rather than the frame
    # would misreport the very instant the series exists to pin down.
    now="$(date +%s)"
    rel=$(( now - T0_EPOCH ))
    python3 "$MON" --sock "$RUNDIR/mon.sock" "screendump $RUNDIR/$name" 2>/dev/null || true
    if [[ -f "$RUNDIR/$name" ]] && command -v sips &>/dev/null; then
        sips -s format png "$RUNDIR/$name" --out "$RUNDIR/${name%.ppm}.png" 2>/dev/null || true
    fi
    # `written` is measured, not assumed: a monitor that accepted the command
    # but produced no file must not leave a row that reads like a captured frame.
    printf '%s %s %s %s %s\n' "$name" "$want" "$rel" "$now" \
        "$([[ -f "$RUNDIR/$name" ]] && echo yes || echo no)" >> "$SHOT_INDEX"
}

if [[ "$QUIT_AT_END" == "1" ]]; then
    # An exited child remains kill -0-visible until this shell reaps it. Check
    # the exact launch PID's zombie state so a guest shutdown can finish the
    # no-probes run before its long cap without mistaking that zombie for a live
    # guest. A failed ps is conservatively live; this says nothing about whether
    # the shutdown was guest-initiated (only an independent QMP event can).
    qemu_process_live() {
        kill -0 "$QPID" 2>/dev/null || return 1
        local _state
        _state="$(ps -p "$QPID" -o stat= 2>/dev/null | tr -d '[:space:]')"
        [[ -n "$_state" && "${_state:0:1}" == "Z" ]] && return 1
        return 0
    }
fi

# Walk the ladder: sleep to each stage, probe if monitor is ready. A live child
# still gets the full window under --no-probes; --quit may finalize an exited
# exact child early because there is no remaining probe or capture to schedule.
# Stage times are DEADLINES AGAINST t0, not a sum of sleeps (#1349). The header
# has always said "seconds after QEMU launch", but the loop used to sleep
# stage-to-stage deltas, so every probe stage and screendump was pushed later by
# however long the previous stage's monitor work took: measured on a real
# 25 s mac99 run, the frame requested at t=15 landed at t=20 and the terminal one
# at t=35. For a frame you intend to line up against a plugin's t_ms that error
# is the whole answer. A stage whose deadline has already passed fires
# immediately; passing a deadline alone does not skip a stage. An unavailable
# monitor DOES skip that stage below, including any requested screenshot row;
# the terminal screenshot is also omitted without a monitor. Absence of a row
# is not evidence that a capture ran. The final deadline remains TIMEOUT.
for STAGE in "${EVENTS[@]}"; do
    DELTA=$(( T0_EPOCH + STAGE - $(date +%s) ))
    if [[ "$DELTA" -gt 0 ]]; then
        if [[ "$QUIT_AT_END" == "1" && "$PROBES_ENABLED" != "1" ]]; then
            # The no-probes lane has no scheduled capture to preserve after
            # QEMU exits. Poll only the owned child, at one-second granularity;
            # a still-live child keeps the original absolute stage deadline.
            while [[ "$DELTA" -gt 0 ]]; do
                qemu_process_live || break
                sleep 1
                DELTA=$(( T0_EPOCH + STAGE - $(date +%s) ))
            done
        else
            sleep "$DELTA"
        fi
    fi
    if [[ "$QUIT_AT_END" == "1" && "$PROBES_ENABLED" != "1" ]] &&
       ! qemu_process_live; then
        echo "QEMU exact child $QPID exited before the ${STAGE}s stage; finalizing early (guest agency unmeasured here)."
        break
    fi
    if [[ "$PROBES_ENABLED" != "1" ]]; then
        continue
    fi
    if [[ ! -S "$RUNDIR/mon.sock" ]]; then
        echo "(monitor not ready at ${STAGE}s)" | tee -a "$PROBE_OUTPUT"
        continue
    fi
    if in_list "$STAGE" ${LADDER[@]+"${LADDER[@]}"}; then
        if [[ "$DEVTREE_DONE" == "0" ]]; then
            capture_device_tree "$RUNDIR/mon.sock"
            DEVTREE_DONE=1
        fi
        run_probe_stage "$STAGE" "$RUNDIR/mon.sock"
    fi
    if in_list "$STAGE" ${SHOTS[@]+"${SHOTS[@]}"}; then
        take_screendump "$(printf 'screen-t%03d.ppm' "$STAGE")" "$STAGE"
        echo "screendump at ${STAGE}s → $(printf 'screen-t%03d.ppm' "$STAGE")"
    fi
done

# Final screenshot after the last ladder stage. Unchanged name and timing:
# finder.ppm at --timeout is what every existing recipe reads.
if [[ "$PROBES_ENABLED" == "1" && -S "$RUNDIR/mon.sock" ]]; then
    take_screendump "finder.ppm" "$TIMEOUT"
fi

echo ""
if [[ "$QUIT_AT_END" == "1" ]]; then
    # Graceful shutdown so a loaded TCG plugin flushes its atexit dump. The plugin
    # writes to QEMU's OWN stderr, which the launch line redirects to qemu.log
    # (NOT this script's stdout) -- so the dump lands in $RUNDIR/qemu.log.
    # The stage wait above and this finalizer share the same exact-child
    # liveness test, so a guest exit reaches owned wait/source checks promptly.
    wait_qemu_bounded() {
        local _i
        for _i in $(seq 1 20); do
            qemu_process_live || return 0
            sleep 0.5
        done
        return 1
    }

    _final_method="already-exited"
    if qemu_process_live; then
        _final_method="monitor-quit"
        echo "Sending 'quit' to QEMU (--quit) so plugin atexit dumps fire..."
        if [[ -S "$RUNDIR/mon.sock" ]]; then
            # QEMU normally closes the monitor before the client sees a reply;
            # client failure therefore does not prove that `quit` was rejected.
            python3 "$MON" --sock "$RUNDIR/mon.sock" "quit" 2>/dev/null || true
        fi
        if ! wait_qemu_bounded; then
            # SIGTERM is QEMU's graceful host-signal fallback and still permits
            # its main-loop teardown/plugin exit callbacks. Target only `$!`;
            # never a name, process group, reused PID file, or repository peer.
            _final_method="sigterm-fallback"
            echo "QEMU still alive after monitor quit; SIGTERM exact PID $QPID"
            kill -TERM "$QPID" 2>/dev/null || true
            if ! wait_qemu_bounded; then
                _final_method="sigkill-fallback"
                echo "QEMU still alive after SIGTERM grace; SIGKILL exact PID $QPID"
                kill -KILL "$QPID" 2>/dev/null || true
                wait_qemu_bounded || true
            fi
        fi
    fi
    _final_reaped="no"
    _final_wait_status="UNAVAILABLE"
    _final_wait_diagnostic="none"
    if qemu_process_live; then
        _final_method="failed-still-live"
        echo "WARNING: exact QEMU PID $QPID remains live after bounded finalization" >&2
    else
        # Retain the shell's actual wait result before doing anything else. Do
        # not call this an emulator *exit code*: Bash maps a signal to 128+N,
        # which collides with a program that explicitly exits with that value.
        # A wait diagnostic means no owned result was obtained; it remains
        # UNAVAILABLE instead of manufacturing a status from this rig shell.
        _wait_err="$RUNDIR/qemu-finalization-wait.stderr"
        rm -f "$_wait_err"
        if wait "$QPID" 2>"$_wait_err"; then
            _final_wait_status=0
            _final_reaped="yes"
            rm -f "$_wait_err"
        else
            _wait_rc=$?
            if test -s "$_wait_err"; then
                _final_wait_status="UNAVAILABLE"
                _final_wait_diagnostic="qemu-finalization-wait.stderr"
            else
                _final_wait_status="$_wait_rc"
                _final_reaped="yes"
                rm -f "$_wait_err"
            fi
        fi
    fi
    {
        echo "pid=$QPID"
        echo "method=$_final_method"
        echo "process_reaped=$_final_reaped"
        echo "wait_status=$_final_wait_status"
        echo "wait_diagnostic=$_final_wait_diagnostic"
        echo "wait_status_meaning=raw-bash-wait-status;signal-vs-exit-ambiguous"
    } > "$RUNDIR/qemu-finalization.txt"
    DUMP_N=$(grep -acE 'R24RING-QEMU|transitions recorded|R24STREAM' "$RUNDIR/qemu.log" 2>/dev/null || echo 0)
    echo "QEMU finalization=$_final_method reaped=$_final_reaped. Plugin/dump output is in: $RUNDIR/qemu.log  (R24 dump lines: $DUMP_N)"
else
    echo "Done. QEMU PID $QPID still running."
    echo "Attach: python3 $(dirname "$0")/qemu-mon.py --sock $RUNDIR/mon.sock '<command>'"
    echo "Kill:   kill $QPID"
fi

# Close the policy receipt with the size the cap was supposed to bound. The phase
# is stamped because a size read while QEMU is still running is a snapshot, not a
# final figure, and reporting it as final is exactly the kind of overclaim #1231
# is about. `cap_held` is only asserted when the measurement is final.
_qemu_still_running=0
kill -0 "$QPID" 2>/dev/null && _qemu_still_running=1
if [[ -n "${LOG_CAP_PID:-}" && "$_qemu_still_running" == "0" ]]; then
    # Reap the capper only once QEMU is gone. It exits of its own accord at the
    # cap or at FIFO EOF, so waiting is what makes the size below a settled
    # number rather than a race. Never wait while QEMU is still live: the rig's
    # no---quit contract is to return with the guest running, and blocking here
    # would silently turn that into a foreground run.
    wait "$LOG_CAP_PID" 2>/dev/null || true
    rm -f "$RUNDIR/qemu.log.fifo"
fi
_log_bytes="$(_file_size "$RUNDIR/qemu.log" 2>/dev/null || echo unavailable)"
{
    printf 'record_phase=post-run\n'
    printf 'log_bytes=%s\n' "$_log_bytes"
    if [[ "$_qemu_still_running" == "1" ]]; then
        printf 'log_bytes_phase=qemu-still-running\n'
        printf 'cap_held=unknown\n'
    else
        printf 'log_bytes_phase=final\n'
        if [[ -z "$LOG_CAP_BYTES" ]]; then
            printf 'cap_held=not-applicable-no-cap-requested\n'
        elif [[ "$_log_bytes" != "unavailable" && "$_log_bytes" -le "$LOG_CAP_BYTES" ]]; then
            printf 'cap_held=yes\n'
        else
            printf 'cap_held=no\n'
        fi
    fi
} >> "$RUNDIR/run-policy.txt"

# ---------------------------------------------------------------------------
# Derived-run post-check: did the SOURCE survive untouched?
#
# Source immutability is the whole point of derivation, so the rig verifies it
# itself rather than leaving it to whoever reads the run later. This is written
# as a separate record so the pre-launch one stays exactly as it was at launch,
# and so its ABSENCE is meaningful: no post record means the check did not
# complete (interrupt, kill, or QEMU left running), which must never be read as
# "unchanged". The same honesty applies to the fields below -- when QEMU is still
# alive the verdict is `unknown`, not `yes`.
#
# Evidence is never deleted on a mismatch; a changed source is a loud, non-zero
# failure that still leaves the clone, the logs and both records in place.
if [[ -n "$DERIVE_SOURCE" ]]; then
    _post_tmp="$RUNDIR/.derive-post.$$.tmp"
    _post_status="completed"
    _post_reason=""
    if kill -0 "$QPID" 2>/dev/null; then
        _post_status="not-completed"
        _post_reason="qemu-still-running"
    fi

    if [[ "$_post_status" == "completed" ]]; then
        _post_sha="$(_file_sha "$DERIVE_SOURCE" 2>/dev/null || echo unavailable)"
        _post_ident="$(_file_ident "$DERIVE_SOURCE" 2>/dev/null || echo unavailable)"
        if [[ "$_post_sha" == "unavailable" || "$_post_ident" == "unavailable" ]]; then
            _post_status="not-completed"
            _post_reason="source-unreadable-at-post-check"
            _post_unchanged="unknown"
        elif [[ "$_post_sha" == "$DERIVE_SOURCE_SHA" && "$_post_ident" == "$DERIVE_SOURCE_IDENT" ]]; then
            _post_unchanged="yes"
        else
            _post_unchanged="no"
        fi
    else
        _post_sha="unavailable"
        _post_ident="unavailable"
        _post_unchanged="unknown"
    fi

    _cd_post_sha="unavailable"
    _cd_post_ident="unavailable"
    _cd_post_unchanged="not-attached"
    if [[ -n "$DERIVE_INSTALLER_CD" ]]; then
        _cd_post_unchanged="unknown"
        if [[ "$_post_status" == "completed" ]]; then
            _cd_post_sha="$(_file_sha "$DERIVE_INSTALLER_CD" 2>/dev/null || echo unavailable)"
            _cd_post_ident="$(_file_ident "$DERIVE_INSTALLER_CD" 2>/dev/null || echo unavailable)"
            if [[ "$_cd_post_sha" != "unavailable" && \
                  "$_cd_post_ident" != "unavailable" ]]; then
                if [[ "$_cd_post_sha" == "$DERIVE_INSTALLER_CD_SHA" && \
                      "$_cd_post_ident" == "$DERIVE_INSTALLER_CD_IDENT" ]]; then
                    _cd_post_unchanged="yes"
                else
                    _cd_post_unchanged="no"
                fi
            fi
        fi
    fi

    {
        printf 'schema=qemu-rig-derive-post/1\n'
        printf 'record_phase=post-exit\n'
        printf 'pre_record=derive-record.txt\n'
        printf 'post_check=%s\n' "$_post_status"
        [[ -n "$_post_reason" ]] && printf 'post_check_reason=%s\n' "$_post_reason"
        printf 'source_path=%s\n' "$DERIVE_SOURCE"
        printf 'source_pre_sha256=%s\n' "$DERIVE_SOURCE_SHA"
        printf 'source_pre_ident=%s\n' "$DERIVE_SOURCE_IDENT"
        printf 'source_post_sha256=%s\n' "$_post_sha"
        printf 'source_post_ident=%s\n' "$_post_ident"
        printf 'source_unchanged=%s\n' "$_post_unchanged"
        if [[ -n "$DERIVE_INSTALLER_CD" ]]; then
            printf 'installer_cd_path=%s\n' "$DERIVE_INSTALLER_CD"
            printf 'installer_cd_pre_sha256=%s\n' "$DERIVE_INSTALLER_CD_SHA"
            printf 'installer_cd_pre_ident=%s\n' "$DERIVE_INSTALLER_CD_IDENT"
            printf 'installer_cd_post_sha256=%s\n' "$_cd_post_sha"
            printf 'installer_cd_post_ident=%s\n' "$_cd_post_ident"
            printf 'installer_cd_unchanged=%s\n' "$_cd_post_unchanged"
        fi
    } > "$_post_tmp"
    mv -f "$_post_tmp" "$RUNDIR/derive-post-record.txt"

    if [[ "$_post_unchanged" == "no" ]]; then
        echo "" >&2
        echo "ERROR: DERIVED-RUN SOURCE MUTATED. The source this run cloned is no longer" >&2
        echo "       the file it was at launch. Any disk evidence from this run is" >&2
        echo "       untrustworthy and must not be used." >&2
        echo "       source:     $DERIVE_SOURCE" >&2
        echo "       pre  sha256=$DERIVE_SOURCE_SHA ident=$DERIVE_SOURCE_IDENT" >&2
        echo "       post sha256=$_post_sha ident=$_post_ident" >&2
        echo "       Evidence retained in: $RUNDIR" >&2
        exit 1
    fi
    if [[ "$_cd_post_unchanged" == "no" ]]; then
        echo "ERROR: PINNED INSTALLER CD MUTATED; oracle evidence is untrustworthy." >&2
        echo "       Evidence retained in: $RUNDIR" >&2
        exit 1
    fi
fi
