#!/bin/bash
# ss-slot-boot.sh — parallel-boot slot protocol wrapper for SheepShaver diagnostic boots.
#
# Acquires a slot under /tmp/ss-slots/slotN (N=0..15) with an atomic mkdir lock + a
# lease file, generates per-slot prefs from a template, runs an isolated diagnostic
# boot with a SIGTERM timeout (so NS_TERM_DUMP atexit dumps fire), records the exit
# status in the lease, and releases the slot. Never touches other slots' processes.
#
# Usage:
#   ss-slot-boot.sh [options] [-- extra-emulator-args]
#
# Options:
#   --timeout N        Seconds before SIGTERM (default 45; 0 = no timeout)
#   --gui              GUI mode: SDL window prefs (hardcursor, 1024x768x32, sound) and no VNC. Changes default
#                      timeout to 0 (wait indefinitely for user to close window), and
#                      suppresses inherited profile EXPECT/ABSENT/REACHED (interactive session).
#                      STRIPS vncserver/vncport from the template, so a VNC capture client
#                      CANNOT attach to a --gui run.
#   --gui-with-vnc     Window AND VNC (#1701). Asks for a watchable run that a VNC capture
#                      client can still attach to: it does NOT strip vncserver/vncport the way
#                      --gui does, forces `vncserver true`, and keeps the per-slot 5900+SLOT
#                      port. Unlike --gui it changes NOTHING else -- the default timeout, the
#                      profile's EXPECT/ABSENT/REACHED and the built-in prefs stay exactly as a
#                      plain run would have them -- so the watched arm stays comparable to the
#                      documented plain recipe (docs/newworld-boot/FINDER-VM-ON-RECIPE.md).
#                      OBSERVED WORKING (#1849, 2026-09-29, one run): the SDL window stayed
#                      on screen (CGWindowList onscreen=1) while a VNC client captured the
#                      Finder desktop from the slot port; see README-slots. The [WINDOW]
#                      receipts in boot.log record intent and SDL flags, not on-screen state.
#   --label NAME       Free-text label recorded in the lease (default: "diag"). Also becomes
#                      the emulator's WINDOW TITLE ("slot N · #ISSUE · BRANCH · NAME"; the
#                      issue comes from #NNNN/iNNNN/prNNNN in NAME, else the branch, `#?` when
#                      neither has one; the branch is the binary's checkout), so concurrent boots are
#                      tellable apart on screen and traceable to the work that launched them. Override with --env NS_WINDOW_TITLE=..., drop
#                      with --unset NS_WINDOW_TITLE, or declare `title` in a --prefs template.
#   --env K=V          Extra env var for the emulator (repeatable; ONE K=V per flag,
#                      matching `sheep boot --env` and E2E runners; values with spaces
#                      are preserved without word-splitting). Legacy space-separated
#                      multi-var `--env 'K=V K=V'` is deprecated (emits a warning) and
#                      retained temporarily for backwards compatibility.
#   --setenv 'K=V'     Alias for single-assignment `--env K=V` (refuses a second
#                      ' NAME=' assignment in the value, #1938).
#   --profile NAME     THE canonical launch flag. A named, committed, self-documenting
#                      launch bundle from tools/boot-profiles/ = ONE file describing the
#                      WHOLE launch (gate-env + machine + timeout + intent). A bare NAME
#                      resolves to boot-profiles/<NAME>.profile; a path (containing '/' or
#                      ending '.profile') is used as-is. Parsed keys: ENV (gate-env, flows
#                      through the SAME space-separated parse + anti-';' guard as --env),
#                      TIMEOUT, LABEL, optional PREFS (a prefs/machine template — same
#                      handling as --prefs; omitted = built-in newworld default), and
#                      optional EXPECT/ABSENT/REACHED/HARNESS_DIAGNOSTICS. CONVENTION:
#                      pass --profile FIRST,
#                      then ad-hoc CLI overrides — a CLI --env appends/overlays the
#                      profile's vars; --timeout/--label/--prefs given after replace the
#                      profile's value. Prefer a committed profile over a hand-typed --env
#                      string (self-documenting, reproducible). See boot-profiles/README.md.
#   --prefs TEMPLATE   Low-level prefs/machine template file (rom/ramsize/machine/disk —
#                      mirrors SheepShaver's own prefs; default: built-in newworld
#                      diagnostic config, replicates /tmp/m2accept.prefs). `disk` lines are
#                      COPIED into the slot run dir and rewritten. A profile's PREFS= line
#                      feeds this same handling. (This is a DIFFERENT axis from --profile's
#                      gate-env; a profile usually references a --prefs file, not vice versa.)
#   --config TEMPLATE  DEPRECATED alias for --prefs (prints a one-line note). Kept so
#                      existing callers don't break.
#   --unset VAR        Remove VAR from the wrapper's own env defaults (ENV_DEFAULTS_CONST
#                      below), as if it had never been preset. Repeatable. Same filter a
#                      profile's UNSET= line already uses (see "Profile inheritance" below) —
#                      this is the CLI equivalent for a caller using --prefs directly, with
#                      no --profile to carry an UNSET= line (#838).
#   --clone-ata        Clone the resolved NS_M18_ATA_IMAGE into this run directory and
#                      append its path as the final, last-wins env value. Uses APFS `cp -c`
#                      or GNU `cp --reflink=always` only; never silently makes a multi-GB
#                      byte copy. The clone is retained with the run for the reaper.
#   --ata-identity ID  Canonical identity of a disposable ATA copy's source. `sheep boot`
#                      supplies this for managed assets/media so BOOT-SIG compares the input,
#                      not a random per-run temporary path. Direct callers normally omit it.
#   --slot N           Request a specific slot (default: first free of 0..15)
#   --binary PATH      Emulator binary (default: <repo>/SheepShaver/src/Unix/SheepShaver,
#                      or $NS_SLOT_BINARY)
#   --chrp-transition-pre-identity FILE --chrp-transition-elf FILE
#                      Opt-in #1516 pre-exec custody observation. The fixed local collector
#                      records the actual run directory and generated prefs after launch
#                      provenance is written but before the emulator starts; failure refuses
#                      this launch. `--chrp-transition-elf` identifies the file this custody
#                      producer hashes; it does NOT select the loader's asset. A direct launch
#                      that needs this same ELF selected must separately pass
#                      `--setenv "NS_M18_ASSET=<path>"` (not space-splitting `--env`).
#                      Ignored by --dry-run because it launches nothing.
#   --test-boot        Mark this launch as a test/harness boot (#3741). Its only effect today:
#                      run-local prefs that do not set `noclipboard` get `noclipboard true`,
#                      so the run cannot read or write the host's shared pasteboard. Every
#                      e2e runner passes it (sse2e.session.test_boot_command); hands-on boots
#                      leave it off and keep the emulator default, sharing ON.
#   --exclusive        Acquire the machine-wide lease ($NS_HOST_EXCLUSIVE_ROOT/lock, default
#                      /tmp/ss-host-exclusive/lock) for THIS run, then wait until no other
#                      SheepShaver or qemu-system-ppc process is running before launching.
#                      Other updated launchers queue behind it until this wrapper exits. It
#                      is the same lease e2e/run_newworld.py --host-exclusive holds, so the
#                      two cooperate. Stale-safe: the lock names this wrapper's PID and is
#                      reclaimed only when that PID is dead AND no emulator remains. Bounded
#                      by NS_HOST_EXCLUSIVE_WAIT_SECONDS (default 1800) for acquisition plus
#                      drain; on timeout the wrapper exits 2 and releases what it took.
#                      Recorded as host_exclusive= in lease and launch. Ignored (and recorded
#                      as not acquired) under --dry-run. Opt-in and cooperative: a launcher
#                      from an older checkout, or a hand-started emulator, does not queue.
#   --grace N          Seconds after SIGTERM before SIGKILL escalation (default 10)
#   --stop-after-ready Opt-in, default OFF. End the run at `[READY] desktop settled` instead
#                      of only at --timeout: wait --stop-settle seconds (default 10); if the
#                      latest [APP]/[READY] state is still frontApp='Finder' modal=0, request
#                      ONE guest Shut Down exactly as the e2e lifecycle runners do (SIGUSR1 ->
#                      ADB Power key -> the emulator presses Return on the default button of
#                      the dialog that appears; e2e/sse2e/shutdown_wait.py) and wait
#                      --stop-shutdown-wait seconds (default 60) for the process to exit.
#                      Still running then: the watchdog's exact-PID TERM/KILL path, recorded
#                      as TIMED_OUT=1 like any watchdog end. Prints one extra line
#                      SHUTDOWN=clean|timeout|unacknowledged|n/a (n/a carries STOP_REASON=)
#                      and appends shutdown= to the launch record and the lease. The SHUTDOWN
#                      value never changes EXIT/TIMED_OUT/BOOT-VERDICT, but ending early
#                      shortens the log --expect/--absent read and adds shutdown lines to it.
#                      NEVER use with installer media. Validated only on
#                      newworld-native-product-v0228 (README-slots.md).
#   --retain-to DIR    After the run ends, copy this run's directory (boot.log, launch, prefs,
#                      verdict, crash reports...; disk images excluded) to DIR/<run-dir-name>/
#                      (#2293). Also SS_RUN_RETAIN_DIR. Slot run dirs are pruned after
#                      SS_RUN_RETENTION_MIN (default 60) by the next boot on the slot, so a
#                      caller that scores later should retain. Soft: a failed copy is logged
#                      and never changes the exit status. Skipped under --dry-run.
#                      Env NS_SLOT_DUMP_GRACE (default 15) extends that exit-poll
#                      window for large atexit dumps. [DUMP-DONE] proves the dumps
#                      flushed, not that the process exited; only exact-PID exit
#                      skips SIGKILL. This lets #101 census / PAGED_READ / RD-DUMP
#                      finish before escalation (EXIT=137). The
#                      effective window is max(--grace, NS_SLOT_DUMP_GRACE); breaks
#                      immediately on process exit so clean boots aren't slowed.
#   --testbench        Enable [SHEEPSTATION-TESTBENCH] guest-reported verdicts (NS_TESTBENCH=1)
#                      with a fresh per-run nonce. Maps emulator exit 200..249 + matching
#                      '[TESTBENCH] rc=N nonce=X' receipt in boot.log to
#                      'GUEST-VERDICT: PASS|FAIL rc=N' (exit 0/3). Any missing or mismatched
#                      receipt maps to 'GUEST-VERDICT: UNMEASURED (REFUSE: ...)' (exit 4).
#   --testbench-nonce NONCE  Implies --testbench with an explicit nonce ([A-Za-z0-9_-]{1,64}).
#   --require-arming 'NAME;;NAME'  Require exact ARMED owner receipts in this run.
#                      Missing/unusable receipts forbid success; not observation liveness.
#   --expect 'P1;;P2'  Boot-log assertions: fixed-string patterns (';;'-separated)
#                      that MUST appear in the boot log. Prints one
#                      "EXPECT: n/m present, k absent-violations" line plus a final
#                      "BOOT-VERDICT: PASS|FAIL"; the exit status becomes the
#                      verdict (0 = all assertions hold). Missing patterns are
#                      listed as "EXPECT-MISS: <pat>" lines.
#   --absent 'P1;;P2'  Patterns that must NOT appear in the boot log (violations
#                      listed as "ABSENT-HIT:"). REQUIRES a paired --reached control
#                      (see below) — an absence with no liveness control is INCONCLUSIVE,
#                      not PASS (TRUTH-PROTOCOL Mechanism 1).
#   --reached 'P1;;P2' Liveness control(s): durable markers proving the run reached the
#                      point where an --absent pattern WOULD appear. If any is missing,
#                      the --absent result is not evidence → BOOT-VERDICT: INCONCLUSIVE
#                      (exit 4). Prefer catalog-vetted markers ('[DR68K] first
#                      instruction', 'EXT delivered #1'). Ignored when no --absent given.
#   -q | --quiet       Only print the final result lines
#   --dry-run[=DIR]    Write the per-run LAUNCH RECORD (and its prefs + BOOT-SIG) and exit 0
#                      WITHOUT acquiring a slot lease and WITHOUT launching the emulator.
#                      Output goes to DIR if given, else a fresh mktemp dir; the path is
#                      echoed as RUNDIR=/LAUNCH=. Exists because verifying the launch record
#                      used to require taking a real slot lease on a shared host with
#                      `--binary /bin/echo`, purely to check string formatting (#1362, from
#                      #1357).
#
#                      IT IS NOT A WAY TO SKIP PREFLIGHT. Everything that validates the
#                      CONFIG still runs and still refuses: the binary must exist and be
#                      executable, --timeout/HARNESS_DIAGNOSTICS must parse, a --prefs
#                      template must exist and its @asset:NAME@ placeholders must resolve,
#                      --clone-ata still requires a resolved NS_M18_ATA_IMAGE naming a real
#                      regular file, and the #1191 "no bootable disk configured" refusal
#                      still fires. A config this rejects is a config that cannot boot.
#
#                      What it skips, and why each is irrelevant when nothing launches:
#                        - the machine-wide benchmark lease wait and slot acquisition —
#                          they arbitrate a RUNNING emulator, and there is none. Waiting up
#                          to 30 min on a shared host to write 2 KB of text is precisely the
#                          cost this flag exists to remove.
#                        - run-dir retention pruning — it DELETES other runs' evidence, and
#                          a dry run creates nothing under $SLOTS_ROOT to prune.
#                        - the 512 MB free-space refusal — it guards a full-size disk-image
#                          copy and a growing boot log, neither of which happens here.
#                        - copying a template's `disk` image into the run dir, and
#                          --clone-ata's `cp -c` + writable-clone verification — these
#                          produce the multi-GB private copy a BOOT reads from. The prefs
#                          line and the launch record still name the path the real run would
#                          use, and the record says `ata_clone_method=dry-run-not-cloned`
#                          rather than claiming a clone that does not exist.
#                      The record carries `dry_run=1` as its FIRST line, so neither a reader
#                      nor a tool can mistake it for the receipt of a boot that happened.
#   --print-resolved   Print the fully resolved launch config (after --profile inheritance
#                      and CLI overlays) as machine-parseable KEY=VALUE lines, then exit 0
#                      WITHOUT acquiring a slot or booting. This script is the single source
#                      of truth for profile resolution; `sheep` and the offline tests read
#                      this instead of re-implementing the .profile parser.
#
# Profile inheritance (INHERIT=):
#   A profile may declare `INHERIT=<name|path>` to build on another profile instead of
#   copy-pasting its ENV= string. The parent is loaded FIRST (regardless of where the
#   INHERIT line sits in the file), then the child's own keys overlay it: the child's ENV
#   tokens are appended after the parent's, so a repeated var takes the CHILD's value, and
#   TIMEOUT/LABEL/PREFS/EXPECT/ABSENT/REACHED given by the child replace the parent's.
#   Inheritance cycles are a hard error, not a hang.
#
#   UNSET='VAR VAR'     Remove these vars from the inherited env entirely, as if the parent
#                       had never listed them. Inheritance can only ADD or OVERRIDE a token;
#                       without UNSET= a child needing a gate ABSENT had to set it to whatever
#                       value happened to be equivalent-to-unset for that gate's own resolver
#                       — and the two conventions in this tree disagree, so the argument had to
#                       be hand-derived and could rot silently if a gate was ever normalised
#                       onto MachineFrontierGate. UNSET= is byte-identical to not listing the
#                       var. A CLI --env is NEVER filtered, so
#                       `--profile P --env 'FOO=1'` re-adds a var P unsets.
#
# Asset declarations (consumed by `sheep`, accepted-and-ignored here):
#   ASSETS='name name'  Logical asset names (see tools/assets.toml) this profile requires.
#                       `sheep boot` preflights them BEFORE launching; a bare ss-slot-boot.sh
#                       run ignores them, so behaviour is unchanged for direct callers.
#   ATA_IMAGE=name      Logical asset name of the boot disk for the faithful ATA path.
#                       `sheep boot` makes a per-run WRITABLE copy and sets
#                       NS_M18_ATA_IMAGE itself; a bare ss-slot-boot.sh run does not (pass
#                       --env 'NS_M18_ATA_IMAGE=/abs/path' by hand as before).
#
# Default emulator env (caller --env overrides): NS_TERM_DUMP=1 NS_NW_TRAMPOLINE=1
# NS_ROM_LENIENT=1 NS_TIME_SCALE=1, plus NS_JIT_DIAG_LOG=<rundir>/jit_diag.log
# (per-slot unless the profile disables harness diagnostics or explicitly unsets it). Scale 1
# makes slot evidence truth-safe unless explicitly overridden for a tooling-only run.
# NS_NW_TRAMPOLINE and NS_ROM_LENIENT are NewWorld-only
# and are auto-dropped when the resolved --prefs template declares `machine paravirtual`
# (#838) — an OldWorld config that got them anyway used to fault (NS_ROM_LENIENT suppresses
# patch-abort diagnostics, so the guest silently branched to PC=0 instead of erroring). An
# explicit --env/profile ENV= for either var still wins.
#
# Output (stdout, machine-parseable):
#   SLOT=N RUNDIR=... EXIT=... TIMED_OUT=0|1 LOG=<rundir>/boot.log DIAG=<rundir>/jit_diag.log
#   (+ EXPECT / BOOT-VERDICT lines when --expect/--absent are given)
#
# Exit status: the exact waited emulator status, except a raw watchdog SIGTERM status
# 143 is normalized to 124. With NS_TERM_DUMP=1, the controlled drain begins with
# exit(1) but [DUMP-DONE]'s final atexit hook _exit(0)s, so it reports
# EXIT=0 TIMED_OUT=1. With --expect/--absent, the BOOT-VERDICT instead governs:
# 0=PASS, 3=FAIL, 4=INCONCLUSIVE (controls did not hold — not evidence either way).
# 5 = emulator reported EXIT=0 but never reached the "PowerPC CPU emulator" banner (#839) --
# it failed before emulation started (e.g. "Unsupported ROM type"); read the boot log.
# See SheepShaver/tools/README-slots.md for the full protocol.

set -euo pipefail

SLOTS_ROOT="${NS_SLOTS_ROOT:-/tmp/ss-slots}"
BOOT_FLOCK_ROOT="${NS_BOOT_FLOCK_ROOT:-${NS_BOOT_SHARED_ROOT:-${NS_HOST_EXCLUSIVE_ROOT:-/tmp/ns-boot-flock}}}"
MAX_SLOT=15
_SELF_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [[ -d "$_SELF_DIR/sheeplib" ]]; then
    SCRIPT_DIR="$_SELF_DIR"
    CORE_DIR="$([[ -d "$_SELF_DIR/core" ]] && printf '%s' "$_SELF_DIR/core" || printf '%s' "$_SELF_DIR")"
else
    SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
    CORE_DIR="$_SELF_DIR"
fi
DEFAULT_BINARY="${NS_SLOT_BINARY:-$SCRIPT_DIR/../src/Unix/SheepShaver}"

TIMEOUT=45
GUI_MODE=0
# --gui-with-vnc (#1701): GUI_MODE plus "keep the VNC keys". Kept as a separate flag rather
# than a mode of --gui because --gui's strip-the-VNC-keys contract is documented and pinned by
# test_slot_gui.py, and "I asked for a window, do not leave me on a remote surface" is a
# reasonable thing to keep asking for.
GUI_WITH_VNC=0
EXPLICIT_TIMEOUT=0
GRACE=10
STOP_AFTER=""            # --stop-after-ready marker; empty = OFF (the default)
STOP_SETTLE=10
STOP_SHUTDOWN_WAIT=60
RETAIN_TO="${SS_RUN_RETAIN_DIR:-}"
# After SIGTERM, poll boot.log for the emulator's [DUMP-DONE] sentinel (the last
# line of the atexit dump path) for up to this many seconds before escalating to
# SIGKILL. If the sentinel appears (or the process exits) the SIGKILL is skipped,
# so the park-time #101 atexit dumps (CFM census / PAGED_READ / RD-DUMP) flush
# completely instead of being SIGKILL-truncated (EXIT=137). Default 15; a slow
# HEAVY census can bump it (NS_SLOT_DUMP_GRACE).
DUMP_GRACE="${NS_SLOT_DUMP_GRACE:-15}"
LABEL="diag"
LABEL_EXPLICIT=0         # set by --label or a profile LABEL=; gates the profile-name fallback
ENV_PROFILE=()            # env tokens contributed by --profile (subject to UNSET=)
ENV_CLI=()                # env tokens from a CLI --env (ALWAYS win; never filtered)
ENV_EXTRA=()              # the resolved concatenation, built below
TEMPLATE=""
WANT_SLOT=""
BINARY="$DEFAULT_BINARY"
CHRP_TRANSITION_PRE_IDENTITY=""
CHRP_TRANSITION_ELF=""
QUIET=0
EXTRA_ARGS=()
REQUIRE_ARMING_RAW=""
EXPECT_RAW=""
ABSENT_RAW=""
REACHED_RAW=""
PROFILE_NAME=""
PROFILE_CHAIN=()          # resolved inheritance chain, parent-first (provenance/display)
PROFILE_STACK=()          # cycle detection: profile files currently being loaded
PROFILE_ASSETS=""         # ASSETS= — logical asset names (consumed by `sheep`)
PROFILE_ATA_IMAGE=""      # ATA_IMAGE= — boot-disk asset name (consumed by `sheep`)
PROFILE_SCREEN_EXPECT=""  # SCREEN_EXPECT= — known screen verdict (consumed by ss-screen-verdict.py)
PROFILE_SCREEN_LIVE_RECT=""  # SCREEN_LIVE_RECT= — X,Y,W,H the arm repaints (ss-visual-capture.py)
PROFILE_HARNESS_DIAGNOSTICS=1   # HARNESS_DIAGNOSTICS= — wrapper presets/tips policy
PROFILE_UNSET=()          # UNSET= — var names to REMOVE from the resolved env
PROFILE_EXPECT_RAW=""     # EXPECT= as the PROFILE declared it (a CLI --expect does not
                          # change it); the #2642 stale-profile guard reads its [SYSV] claim
PRINT_RESOLVED=0
DRY_RUN=0
DRY_RUN_DIR=""
CLONE_ATA=0
ATA_CANONICAL_IDENTITY=""
EXCLUSIVE=0               # --exclusive: acquire the machine-wide lease for this run
TEST_BOOT=0               # --test-boot: harness launch; defaults host clipboard sharing off (#3741)
TESTBENCH=0               # --testbench: [SHEEPSTATION-TESTBENCH] guest-reported verdict mode
TESTBENCH_NONCE=""
HOST_EXCLUSIVE_STATE="off"  # recorded in lease/launch: off|acquired|inherited|dry-run-not-acquired
HOST_EXCLUSIVE_HOLDER_PID=""  # background ns_flock.py hold-for-parent pid when acquired

# Print the whole header comment block (everything up to the `set -euo pipefail` line)
# rather than a hardcoded line range: a fixed `sed -n '2,69p'` silently truncated --help
# as the header grew, hiding the --expect/BOOT-VERDICT exit-status semantics.
usage() {
    sed -n '2,/^set -euo pipefail$/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'
    exit "${1:-0}"
}

# --profile loader. Resolves a bare name to boot-profiles/<name>.profile (else treats
# the argument as a path), then parses recognized KEY=VALUE lines. Blank lines and '#'
# comments are skipped. The ENV= value is split on whitespace and APPENDED to ENV_EXTRA
# so it flows through the SAME anti-';' guard as a CLI --env (see below). CLI flags given
# after --profile overlay/override these values (convention: --profile first).
# Resolve a PREFS= template path. Committed profiles write it repo-root-relative (e.g.
# `SheepShaver/tools/prefs-templates/macos86-hd.prefs`), but the documented invocation is
# `tools/ss-slot-boot.sh` from SheepShaver/ — where that path does NOT resolve, so
# oracle-86-cfm-watch failed with "template not found" from the very cwd the docs prescribe.
# Try cwd first (preserves the repo-root behaviour that used to work), then the repo root,
# then SheepShaver/, then the profile's own directory. First hit wins; unresolvable paths are
# returned unchanged so the existing "template not found" error still reports what was asked for.
resolve_template_path() {  # $1 = path as written in the profile / CLI
    local p="$1" base
    [[ "$p" == /* ]] && { printf '%s\n' "$p"; return; }
    [[ -f "$p" ]] && { printf '%s\n' "$p"; return; }
    for base in "$SCRIPT_DIR/../.." "$SCRIPT_DIR/.." "$SCRIPT_DIR"; do
        [[ -f "$base/$p" ]] && { printf '%s\n' "$base/$p"; return; }
    done
    printf '%s\n' "$p"
}

# Resolve a profile name|path to a file path (bare NAME -> boot-profiles/NAME.profile).
profile_file_for() {  # $1 = name|path
    if [[ "$1" == */* || "$1" == *.profile ]]; then printf '%s\n' "$1"; else printf '%s\n' "$SCRIPT_DIR/boot-profiles/$1.profile"; fi
}

# Read one profile file's own keys (no inheritance). Parent-first ordering is the caller's job.
apply_profile_keys() {  # $1 = file
    local file="$1" line key val
    while IFS= read -r line || [[ -n "$line" ]]; do
        [[ -z "$line" || "$line" == \#* ]] && continue
        [[ "$line" == *=* ]] || continue
        key="${line%%=*}"
        val="${line#*=}"
        # Strip one layer of surrounding single or double quotes.
        if [[ "$val" == \"*\" || "$val" == \'*\' ]]; then
            val="${val:1:${#val}-2}"
        fi
        case "$key" in
            ENV)       read -r -a _kv <<<"$val"; ENV_PROFILE+=("${_kv[@]}") ;;
            TIMEOUT)   TIMEOUT="$val" ;;
            LABEL)     LABEL="$val"; LABEL_EXPLICIT=1 ;;
            PREFS)     TEMPLATE="$(resolve_template_path "$val")" ;;
            REQUIRE_ARMING) REQUIRE_ARMING_RAW="$val" ;;
            EXPECT)    EXPECT_RAW="$val"; PROFILE_EXPECT_RAW="$val" ;;
            ABSENT)    ABSENT_RAW="$val" ;;
            REACHED)   REACHED_RAW="$val" ;;
            INHERIT)   : ;;   # handled in load_profile's parent-first pre-pass
            UNSET)     read -r -a _uk <<<"$val"; PROFILE_UNSET+=("${_uk[@]}") ;;
            ASSETS)    PROFILE_ASSETS="$val" ;;      # for `sheep`; inert here
            ATA_IMAGE) PROFILE_ATA_IMAGE="$val" ;;   # for `sheep`; inert here
            # The screen verdict this arm is known to produce
            # (FINDER|PARK|PARK_LIVE|BOMB|CHANGING),
            # for ss-screen-verdict.py. INERT HERE BY CONSTRUCTION, and that is the point:
            # this wrapper adjudicates the LOG, and a guest bomb writes zero log text, so
            # the screen claim cannot be settled at this layer. It is parsed here only so
            # that (a) it is not rejected as an unknown key and (b) --print-resolved is the
            # single parser every consumer reads it from, exactly as ASSETS=/ATA_IMAGE= are.
            SCREEN_EXPECT) PROFILE_SCREEN_EXPECT="$val" ;;
            # The rect this arm is MEASURED to repaint while making no progress, as
            # X,Y,W,H (repeatable, ';;'-separated). Inert here for the same reason
            # SCREEN_EXPECT= is: the log cannot see pixels. ss-visual-capture.py masks
            # it before hashing so "did anything OUTSIDE the live paint change?" is
            # answerable, which is what makes the PARK_LIVE verdict possible at all.
            SCREEN_LIVE_RECT) PROFILE_SCREEN_LIVE_RECT="$val" ;;
            HARNESS_DIAGNOSTICS) PROFILE_HARNESS_DIAGNOSTICS="$val" ;;
            *)         echo "ss-slot-boot: WARNING: unknown profile key '$key' in $file (ignored)" >&2 ;;
        esac
    done < "$file"
}

# --profile loader with INHERIT= support. Two passes per file so the parent is always applied
# FIRST no matter where the INHERIT line sits: (1) recurse into INHERIT, (2) apply own keys.
# Because ENV_EXTRA is append-and-later-wins, a var repeated by the child wins — which is the
# whole point (heavy-finder can inherit heavy-ata-aim-addbus and flip one gate).
load_profile() {  # $1 = name|path
    local arg="$1" file canon
    file="$(profile_file_for "$arg")"
    [[ -f "$file" ]] || { echo "ss-slot-boot: ERROR: profile not found: $arg (looked for $file)" >&2; exit 2; }
    canon="$(cd "$(dirname "$file")" && pwd)/$(basename "$file")"

    # Cycle detection: a profile already being loaded further up the chain is a hard error.
    local seen
    for seen in "${PROFILE_STACK[@]:-}"; do
        if [[ "$seen" == "$canon" ]]; then
            echo "ss-slot-boot: ERROR: profile inheritance cycle detected at '$arg' ($canon)" >&2
            echo "       chain: ${PROFILE_STACK[*]} -> $canon" >&2
            exit 2
        fi
    done
    PROFILE_STACK+=("$canon")

    # The OUTERMOST profile names the run (provenance): don't let a parent rename it.
    [[ -n "$PROFILE_NAME" ]] || PROFILE_NAME="$arg"

    # Pass 1: parents, in file order.
    local line key val
    while IFS= read -r line || [[ -n "$line" ]]; do
        [[ -z "$line" || "$line" == \#* ]] && continue
        [[ "$line" == *=* ]] || continue
        key="${line%%=*}"
        [[ "$key" == "INHERIT" ]] || continue
        val="${line#*=}"
        if [[ "$val" == \"*\" || "$val" == \'*\' ]]; then val="${val:1:${#val}-2}"; fi
        [[ -n "$val" ]] && load_profile "$val"
    done < "$file"

    # Pass 2: this profile's own keys overlay whatever the parents set.
    apply_profile_keys "$file"
    PROFILE_CHAIN+=("$arg")
    unset 'PROFILE_STACK[${#PROFILE_STACK[@]}-1]'
}

# #98 5D: unify `--env` with `sheep boot --env` and E2E runners: repeatable single-assignment
# `--env K=V` (values with spaces stay intact without word-splitting).
# Legacy deprecation shim: if a caller still passes a space-separated multi-var string
# `--env "A=1 B=2"` (detected by whitespace followed by `[A-Z][A-Z0-9_]*=`), emit a
# clear deprecation warning on stderr and split it for backwards compatibility.
parse_cli_env_token() {  # $1 = the --env argument
    local _val _multi_re='[[:space:]]+[A-Z][A-Z0-9_]*='
    if [[ "$1" == *=* ]]; then
        _val="${1#*=}"
        if [[ "$_val" =~ $_multi_re ]]; then
            echo "ss-slot-boot: DEPRECATED: space-separated multi-var --env is deprecated; repeat --env K=V instead (e.g. --env A=1 --env B=2)." >&2
            read -r -a _kv <<<"$1"
            ENV_CLI+=("${_kv[@]}")
            return 0
        fi
    fi
    ENV_CLI+=("$1")
}

# #1938: --setenv is ONE token, so a value shaped like `A=1 B=2` sets A to "1 B=2" and never
# sets B. That is the exact shape a caller carrying the legacy --env word-split habit produces,
# and `sheep boot --env` relays every token here via --setenv (sheep refuses it first; this covers
# direct callers). Plain terms: refuse the shape rather than silently run the wrong config.
# DELIBERATE LIMIT, kept identical to sheep's _SMUGGLED_ASSIGNMENT: only whitespace + an
# UPPERCASE identifier + '=' in the VALUE is refused, so asset paths with ordinary spaces
# ('2001-12-19 - Mac OS ROM 9.0.1.rom') still pass. It does not catch a lowercase or
# `;`-joined second assignment.
refuse_setenv_multi_assignment() {  # $1 = the --setenv token
    local _val _re='[[:space:]]+[A-Z][A-Z0-9_]*='
    [[ "$1" == *=* ]] || return 0
    _val="${1#*=}"
    if [[ "$_val" =~ $_re ]]; then
        echo "ss-slot-boot: --setenv '$1' packs a second assignment into ${1%%=*}'s value." >&2
        echo "ss-slot-boot: --setenv takes exactly ONE K=V; pass one --setenv or --env per variable (e.g. --env A=1 --env B=2)." >&2
        exit 2
    fi
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --timeout) TIMEOUT="$2"; EXPLICIT_TIMEOUT=1; shift 2 ;;
        --gui)     GUI_MODE=1; shift ;;
        --gui-with-vnc) GUI_MODE=1; GUI_WITH_VNC=1; shift ;;
        --label)   LABEL="$2"; LABEL_EXPLICIT=1; shift 2 ;;
        --env)     parse_cli_env_token "$2"; shift 2 ;;
        --setenv)  refuse_setenv_multi_assignment "$2"
                   ENV_CLI+=("$2"); shift 2 ;;   # exactly ONE token; NOT word-split
        --prefs)   TEMPLATE="$2"; shift 2 ;;
        --config)  echo "ss-slot-boot: NOTE: --config is a deprecated alias for --prefs (the prefs/machine template)." >&2
                   TEMPLATE="$2"; shift 2 ;;
        --profile) load_profile "$2"; shift 2 ;;
        --unset)   PROFILE_UNSET+=("$2"); shift 2 ;;
        --clone-ata) CLONE_ATA=1; shift ;;
        --exclusive) EXCLUSIVE=1; shift ;;
        --test-boot) TEST_BOOT=1; shift ;;
        --testbench) TESTBENCH=1; shift ;;
        --testbench-nonce) [[ -n "${2:-}" ]] || { echo "ss-slot-boot: --testbench-nonce needs a value" >&2; exit 2; }; TESTBENCH=1; TESTBENCH_NONCE="$2"; shift 2 ;;
        --ata-identity) ATA_CANONICAL_IDENTITY="$2"; shift 2 ;;
        --slot)    WANT_SLOT="$2"; shift 2 ;;
        --binary)  BINARY="$2"; shift 2 ;;
        --chrp-transition-pre-identity) CHRP_TRANSITION_PRE_IDENTITY="$2"; shift 2 ;;
        --chrp-transition-elf) CHRP_TRANSITION_ELF="$2"; shift 2 ;;
        --grace)   GRACE="$2"; shift 2 ;;
        --stop-after-ready) STOP_AFTER='[READY] desktop settled'; shift ;;
        --stop-after) # Refused on purpose (#2947 review): the Shut Down path presses Return on
                   # whatever default-button dialog appears, so a request latched at an early
                   # marker could confirm a dialog that is not Shut Down.
                   echo "ss-slot-boot: --stop-after MARK is not supported; use --stop-after-ready" >&2; exit 2 ;;
        --stop-settle) STOP_SETTLE="$2"; shift 2 ;;
        --stop-shutdown-wait) STOP_SHUTDOWN_WAIT="$2"; shift 2 ;;
        --retain-to) RETAIN_TO="$2"; shift 2 ;;
        --require-arming) [[ -n "${2:-}" ]] || { echo "ss-slot-boot: --require-arming needs instrument names" >&2; exit 2; }; REQUIRE_ARMING_RAW="$2"; EXPLICIT_REQUIRE_ARMING=1; shift 2 ;;
        --expect)  EXPECT_RAW="$2"; EXPLICIT_EXPECT=1; shift 2 ;;
        --absent)  ABSENT_RAW="$2"; EXPLICIT_ABSENT=1; shift 2 ;;
        --reached) REACHED_RAW="$2"; EXPLICIT_REACHED=1; shift 2 ;;
        -q|--quiet) QUIET=1; shift ;;
        --print-resolved) PRINT_RESOLVED=1; shift ;;
        --dry-run) DRY_RUN=1; shift ;;
        --dry-run=*) DRY_RUN=1; DRY_RUN_DIR="${1#*=}"; shift ;;
        -h|--help) usage 0 ;;
        --)        shift; EXTRA_ARGS=("$@"); break ;;
        *)         echo "ss-slot-boot: unknown option: $1" >&2; usage 1 ;;
    esac
done

if [[ -n "$CHRP_TRANSITION_PRE_IDENTITY" || -n "$CHRP_TRANSITION_ELF" ]]; then
    if [[ -z "$CHRP_TRANSITION_PRE_IDENTITY" || -z "$CHRP_TRANSITION_ELF" ]]; then
        echo "ss-slot-boot: --chrp-transition-pre-identity and --chrp-transition-elf must be supplied together" >&2
        exit 2
    fi
fi

# --gui-with-vnc is deliberately EXCLUDED from this block: its whole point is that the
# documented measurement recipe still runs, and silently zeroing the timeout or dropping the
# profile's EXPECT/ABSENT/REACHED would make the watched run a different experiment from the
# one the recipe describes. It changes the surface, nothing else.
if [[ $GUI_MODE -eq 1 && $GUI_WITH_VNC -eq 0 ]]; then
    if [[ ${EXPLICIT_TIMEOUT:-0} -eq 0 ]]; then
        TIMEOUT=0
    fi
    # GUI mode is an interactive session; suppress inherited profile test expectations unless explicitly provided on CLI
    if [[ ${EXPLICIT_REQUIRE_ARMING:-0} -eq 0 ]]; then REQUIRE_ARMING_RAW=""; fi
    if [[ ${EXPLICIT_EXPECT:-0} -eq 0 ]]; then EXPECT_RAW=""; fi
    if [[ ${EXPLICIT_ABSENT:-0} -eq 0 ]]; then ABSENT_RAW=""; fi
    if [[ ${EXPLICIT_REACHED:-0} -eq 0 ]]; then REACHED_RAW=""; fi
fi

log() { [[ $QUIET -eq 1 ]] || echo "ss-slot-boot: $*" >&2; }
die() { echo "ss-slot-boot: ERROR: $*" >&2; exit 2; }

# #84: parse and validate any forwarded --nvram-transition-fd immediately after
# CLI options so EVERY helper (including early host-lease holders, preflight scripts,
# and post-launch followers) closes it instead of keeping .storage.lock held.
NVRAM_TRANSITION_FD=""
for ((_nv_i=0; _nv_i<${#EXTRA_ARGS[@]}; _nv_i++)); do
    if [[ "${EXTRA_ARGS[$_nv_i]}" == --nvram-transition-fd ]]; then
        [[ -z "$NVRAM_TRANSITION_FD" && $((_nv_i+1)) -lt ${#EXTRA_ARGS[@]} ]] || die "invalid duplicate NVRAM transition FD"
        NVRAM_TRANSITION_FD="${EXTRA_ARGS[$((_nv_i+1))]}"
        [[ "$NVRAM_TRANSITION_FD" =~ ^[1-9][0-9]{1,9}$ && "$NVRAM_TRANSITION_FD" -ge 64 && "$NVRAM_TRANSITION_FD" -le 2147483647 ]] || die "invalid dedicated NVRAM transition FD"
    fi
done
close_nvram_helper_fd() {
    # Bash 3.2 has no {var} descriptor close syntax. The ONLY interpolated token
    # is the bounded decimal validated above; no caller shell text reaches eval.
    if [[ -n "${NVRAM_TRANSITION_FD:-}" ]]; then
        eval "exec ${NVRAM_TRANSITION_FD}>&-" 2>/dev/null || true
        NVRAM_TRANSITION_FD=""
    fi
}

# External mkdir can report success to a losing non-recursive contender (uutils
# 0.10.0, #2370). Only a successful mkdir syscall grants permission to publish
# an owner. EEXIST is contention; interpreter/setup and other syscall failures
# refuse the claim, without a CLI fallback. This does not strengthen the separate
# stale-reclaim or generation-aware release protocol.
strict_mkdir() {
    local helper_rc
    if (
        if [[ -n "${NVRAM_TRANSITION_FD:-}" ]]; then
            eval "exec ${NVRAM_TRANSITION_FD}>&-" 2>/dev/null || true
        fi
        python3 - "$1" <<'PY_CLAIM'
import os
import sys

try:
    os.mkdir(sys.argv[1])
except FileExistsError:
    # Startup/import failures commonly exit 1: reserve 17 for actual EEXIST.
    sys.exit(17)
except OSError as error:
    print(f"ss-slot-boot: cannot create claim directory {sys.argv[1]}: {error}", file=sys.stderr)
    sys.exit(2)
PY_CLAIM
    )
    then
        return 0
    else
        helper_rc=$?
    fi
    [[ $helper_rc == 17 ]] && return 1
    return 2
}

# Slot-independent half of the emulator's default env. HOME is always appended per slot;
# the JIT diagnostic path is appended unless the resolved profile refuses it. Kept as ONE
# definition so --print-resolved cannot drift from what actually gets launched.
ENV_DEFAULTS_CONST=(NS_TERM_DUMP=1 NS_NW_TRAMPOLINE=1 NS_ROM_LENIENT=1 NS_TIME_SCALE=1)

# --print-resolved is a pure config query (used by `sheep` and by the offline tests, which
# run in CI with no built binary), so it does not require the emulator to exist.
[[ $PRINT_RESOLVED -eq 1 || -x "$BINARY" ]] || die "emulator binary not executable: $BINARY"
[[ "$TIMEOUT" =~ ^[0-9]+$ ]] || die "--timeout must be an integer"
[[ "$STOP_SETTLE" =~ ^[0-9]+$ && "$STOP_SHUTDOWN_WAIT" =~ ^[1-9][0-9]*$ ]] \
    || die "--stop-settle must be an integer >= 0 and --stop-shutdown-wait an integer >= 1"
[[ "$PROFILE_HARNESS_DIAGNOSTICS" =~ ^[01]$ ]] || die "HARNESS_DIAGNOSTICS must be 0 or 1"
[[ -z "$TEMPLATE" || -f "$TEMPLATE" ]] || die "template not found: $TEMPLATE"

# ---------------------------------------------------------------------------
# Wrapper-default filtering (#838). NS_NW_TRAMPOLINE and NS_ROM_LENIENT (in
# ENV_DEFAULTS_CONST above) are NewWorld-only diagnostics that actively harm an
# OldWorld/paravirtual boot: NS_ROM_LENIENT suppresses ROM-patch-abort diagnostics, so a
# paravirtual guest that hits an aborted patch silently branches to PC=0 (SIGSEGV) instead of
# erroring loudly. Before this, only a --profile's UNSET= could drop a wrapper default; a
# bare --prefs caller (no profile) had no equivalent. Detect an OldWorld template directly —
# a `machine paravirtual` line — and auto-drop the two NewWorld-only presets through the SAME
# filter PROFILE_UNSET already uses (now also reachable via the --unset CLI flag).
# NS_TERM_DUMP/NS_TIME_SCALE are machine-agnostic and are never touched by this. An explicit
# --env or profile ENV= for either dropped var still wins: this only removes the WRAPPER'S
# own default, and ENV_EXTRA is always appended after ENV_DEFAULTS at launch (env(1) lets a
# later token override an earlier one of the same name).
#
# Computed once, here, rather than at launch time, so --print-resolved (which exits before
# a slot/rundir exists) reports the SAME effective defaults that actually get launched — the
# existing "ONE definition" discipline this file already applies to ENV_DEFAULTS_CONST itself.
NW_ONLY_AUTODROP=()
if [[ -n "$TEMPLATE" ]] && grep -Eq '^machine[[:space:]]+paravirtual[[:space:]]*$' "$TEMPLATE" 2>/dev/null; then
    NW_ONLY_AUTODROP=(NS_NW_TRAMPOLINE NS_ROM_LENIENT)
fi

ENV_DEFAULTS=()
for kv in "${ENV_DEFAULTS_CONST[@]}"; do
    _drop_reason=""
    if [[ $PROFILE_HARNESS_DIAGNOSTICS == 0 ]]; then
        _drop_reason="profile disables harness diagnostic preset: $kv"
    else
        for _u in "${PROFILE_UNSET[@]:-}"; do
            [[ -n "$_u" && "$kv" == "$_u="* ]] && { _drop_reason="profile UNSET drops wrapper default: $kv"; break; }
        done
    fi
    if [[ -z "$_drop_reason" ]]; then
        for _u in "${NW_ONLY_AUTODROP[@]:-}"; do
            [[ "$kv" == "$_u="* ]] && { _drop_reason="OldWorld/paravirtual template auto-drops NewWorld-only wrapper default: $kv"; break; }
        done
    fi
    if [[ -n "$_drop_reason" ]]; then
        # HARNESS_DIAGNOSTICS=0 is one intentional product policy, not four
        # exceptional removals the user must diagnose. Keep individual UNSET
        # and OldWorld auto-drop notices visible, but keep shipping starts quiet.
        [[ $PROFILE_HARNESS_DIAGNOSTICS != 0 ]] && log "$_drop_reason"
    else
        ENV_DEFAULTS+=("$kv")
    fi
done

# PR B1 (#219): default live guest boots to NS_THREAD_QOS=interactive so the CPU, tick,
# pump, and Mach exception threads run at interactive QoS on macOS (avoiding E-core
# placement and fault priority inversion under concurrent utility-clamped gates).
# Applies to both diagnostic and product profiles, while preserving explicit overrides:
#   - UNSET= / --unset NS_THREAD_QOS
#   - profile ENV= or CLI --env/--setenv NS_THREAD_QOS=... (applied later, last-wins)
#   - inherited ambient NS_THREAD_QOS in the caller's environment (including empty "")
_qos_unset=0
for _u in "${PROFILE_UNSET[@]:-}"; do
    [[ "$_u" == "NS_THREAD_QOS" ]] && { _qos_unset=1; break; }
done
if [[ $_qos_unset -eq 0 ]]; then
    if [[ -n "${NS_THREAD_QOS:-}" ]]; then
        ENV_DEFAULTS+=("NS_THREAD_QOS=$NS_THREAD_QOS")
    elif [[ -z "${NS_THREAD_QOS+x}" ]]; then
        ENV_DEFAULTS+=("NS_THREAD_QOS=interactive")
    fi
fi

# The diagnostic harness normally reserves a unique JIT log even when no
# heartbeat later opens it. Shipping profiles use the same slot isolation but
# should not advertise or force a diagnostic sink. The named profile policy
# supplies the default and UNSET can still refuse it independently; an explicit
# later CLI token remains authoritative when an operator requests a log.
FORCE_JIT_DIAG_LOG=$PROFILE_HARNESS_DIAGNOSTICS
for _u in "${PROFILE_UNSET[@]:-}"; do
    [[ "$_u" == NS_JIT_DIAG_LOG ]] && { FORCE_JIT_DIAG_LOG=0; break; }
done

# ---------------------------------------------------------------------------
# Resolve the final env token list: the profile's tokens with any UNSET= names removed,
# then the CLI's --env tokens appended so they always win.
#
# UNSET= exists because inheritance can only ADD or OVERRIDE a token, never remove one. Before
# it, a child that needed a parent's gate *absent* had to set it to a value that happened to be
# equivalent to unset -- which depends on that gate's own resolver convention (the two in this
# tree disagree), so the argument had to be re-derived by hand and could silently rot if a gate
# was ever normalised onto MachineFrontierGate. UNSET= makes the resolved env byte-identical to
# simply not listing the var. CLI --env is never filtered, so
# `--profile heavy-finder --env 'NS_M18_ATA_ACCEPT=1'` still re-enables a gate the profile drops.
# ---------------------------------------------------------------------------
ENV_EXTRA=()
# Inherited UI observers and the raw-driver switch already reach the engine.
# Include them in the launch record. Profiles and CLI still win.
# UNSET filters profile tokens below, not inherited shell values (existing policy).
for _observer in NS_UI_DUMP_DIR NS_UI_FOREGROUND_SNAPSHOT NS_UI_AUTH NS_INPUT_LOCKOUT NS_ATA_DRIVER_OVERLAY; do
    [[ ${!_observer+x} ]] && ENV_EXTRA+=("$_observer=${!_observer}")
done
for kv in "${ENV_PROFILE[@]:-}"; do
    [[ -z "$kv" ]] && continue
    _drop=0
    for _u in "${PROFILE_UNSET[@]:-}"; do
        [[ -n "$_u" && "$kv" == "$_u="* ]] && { _drop=1; break; }
    done
    [[ $_drop -eq 0 ]] && ENV_EXTRA+=("$kv")
done
for kv in "${ENV_CLI[@]:-}"; do
    [[ -n "$kv" ]] && ENV_EXTRA+=("$kv")
done

# COLLAPSE REPEATED KEYS, LAST ASSIGNMENT WINS. Inheritance is append-and-overlay, so a
# child that flips a parent's gate used to leave BOTH tokens in the resolved env: e.g.
# heavy-finder-v0227-vmon resolved `NS_M18_NW_DISK_AUTOMOUNT=0 ... NS_M18_NW_DISK_AUTOMOUNT=1`
# (parent heavy-ata-aim-addbus holds =0 for its pre-#332 A/B; heavy-finder* select =1). env(1)
# already applied the last one, so the emulator only ever saw =1 -- but the `launch`/lease
# `env=` line and --print-resolved showed both, and a reader grepping for the first match
# read the wrong value. This keeps exactly the value env(1) would have applied, at the
# position of its last occurrence, so CLI --env still wins over the profile.
#
# It does NOT change what runs, BOOT-SIG or instr_env_hash: boot-signature.sh already
# canonicalises with the same last-assignment-wins rule before hashing. A token without
# `=` is kept as-is (it is not an assignment; env(1) would treat it as the command).
# Bash 3.2 (macOS /bin/bash) has no associative arrays, hence the quadratic scan over
# a list of a few dozen tokens.
dedupe_env_last_wins() {  # $1 = name of an array variable, rewritten in place
    local __arr="$1" __i __j __key __later __n
    eval "local __in=(\"\${${__arr}[@]:-}\")"
    local __out=()
    __n=${#__in[@]}
    for ((__i = 0; __i < __n; __i++)); do
        [[ -z "${__in[__i]}" ]] && continue
        if [[ "${__in[__i]}" == *=* ]]; then
            __key="${__in[__i]%%=*}"
            __later=0
            for ((__j = __i + 1; __j < __n; __j++)); do
                [[ "${__in[__j]}" == "$__key="* ]] && { __later=1; break; }
            done
            [[ $__later -eq 1 ]] && continue
        fi
        __out+=("${__in[__i]}")
    done
    eval "${__arr}=(\"\${__out[@]:-}\")"
}
dedupe_env_last_wins ENV_EXTRA

# Resolve a final NS_M18_* value with the same last-token-wins rule env(1) uses at
# launch: seed from the inherited process environment (direct callers have always been
# allowed to export NS_M18_ATA_IMAGE/NS_M18_DEV_ATA etc. ambiently rather than only via
# --env), then overlay ENV_EXTRA (profile defaults + --env), last one wins. One shared
# resolver so the ATA-clone-source lookup, the #1191 disk-guard's gate check, and its
# ATAPI-image lookup can't independently diverge on this rule again (#1191 red-team
# finding: the gate check originally skipped the ambient-env seed that this lookup and
# the ATAPI lookup both had, so an ambient `NS_M18_DEV_ATA=1` with no --env silently
# escaped the guard).
_resolve_ns_env_var() {  # $1 = VAR name -> ambient-env-seeded, ENV_EXTRA-last-wins value
    local __name="$1" v kv
    v="${!__name:-}"
    for kv in "${ENV_EXTRA[@]:-}"; do
        [[ "$kv" == "$__name="* ]] && v="${kv#*=}"
    done
    printf '%s' "$v"
}

ATA_CLONE_SOURCE="$(_resolve_ns_env_var NS_M18_ATA_IMAGE)"

if [[ $TESTBENCH -eq 1 ]]; then
    if [[ -z "$TESTBENCH_NONCE" ]]; then
        TESTBENCH_NONCE="$(_resolve_ns_env_var NS_TESTBENCH_NONCE)"
    fi
    if [[ -z "$TESTBENCH_NONCE" ]]; then
        TESTBENCH_NONCE="$( close_nvram_helper_fd; python3 -c 'import secrets; print(secrets.token_hex(6))' )"
    fi
    [[ "$TESTBENCH_NONCE" =~ ^[A-Za-z0-9_-]{1,64}$ ]] \
        || die "--testbench-nonce must match [A-Za-z0-9_-]{1,64}: $TESTBENCH_NONCE"
    ENV_EXTRA+=("NS_TESTBENCH=1" "NS_TESTBENCH_NONCE=$TESTBENCH_NONCE")
    dedupe_env_last_wins ENV_EXTRA
elif [[ "$(_resolve_ns_env_var NS_TESTBENCH)" == "1" ]]; then
    TESTBENCH=1
    TESTBENCH_NONCE="$(_resolve_ns_env_var NS_TESTBENCH_NONCE)"
fi

# Validate caller env tokens early (K=V form).
# --env accepts repeatable single-assignment K=V tokens. A ';'-joined string is a
# COMMON MISTAKE: it arrives as ONE token like 'A=1;B=1;C=1', passes the *=* check
# (it contains '='), and silently sets only A=1 (to the garbage value '1;B=1;C=1') —
# so you unknowingly run the wrong gate config. Catch it loudly. (See the 2026-06-17
# session: a ';'-joined gate string ran the FORGE config instead of three-gate LLE.)
for kv in "${ENV_EXTRA[@]:-}"; do
    [[ -z "$kv" || "$kv" == *=* ]] || die "--env token is not K=V: $kv"
    # Tell of the mistake: a ';' with another '=' AFTER it = joined vars (A=1;B=1).
    # A legit value that merely CONTAINS ';' (e.g. NS_M18_PAGED_READ=0xA:1;0xB:1) has
    # no '=' after the ';', so it's allowed.
    if [[ "$kv" == *";"*"="* && "${kv#*;}" == *"="* ]]; then
        die "--env token looks like ';'-joined vars: $kv
       --env expects repeatable single-assignment K=V flags, not ';'-separated strings.
       A ';'-joined string sets only the first var (silently running the wrong config).
       Pass one --env flag per assignment:
         --env NS_M18_TRAMPOLINE=1 --env NS_M18_NK_SUPERVISOR=1 --env NS_M18_PAGED_MMU=1
       (A single value that itself needs ';' — e.g. NS_M18_PAGED_READ=0xA:1;0xB:1 —
       is fine as ONE --env token; the emulator parses the internal ';'.)"
    fi
done

# #1187/#1190 (REVERTED, see #1187 comment thread): this guard was added on the premise that
# NS_E2E_SHUTDOWN_PAUSE_AT_MODAL's OP_IDLE_TIME idle-hook never installs on NewWorld boots
# (reasoning: an admitted NewWorld ROM's sealed cutover skips the legacy patch_68k() patcher,
# and an unadmitted ROM's pattern matcher doesn't recognize its JSR-based trap shape). Both of
# those individual facts are true, but the premise built on them was wrong: the sealed-cutover
# plan (rom_compat_plan.hpp) independently installs the SAME OP_IDLE_TIME service seam via its
# own site ("patch68k-idle-time"), so the hook DOES fire on admitted NewWorld ROMs in practice.
# Directly verified live: NS_E2E_SHUTDOWN_PAUSE_AT_MODAL=1 correctly paused at a real Shut Down
# dialog on an admitted v02.27 NewWorld boot (heavy-finder + q314-bootable-ata-locked disk).
# The original #1156-era "3 attempts, never fired" observation this guard cited was very likely
# a bad boot-asset mistake, not a real capability gap — this repo hit that exact same mistake
# class twice more while investigating #1187 before this was caught.

# ---------------------------------------------------------------------------
# Window title (#849): put the --label THIS SCRIPT ALREADY RECORDS on the emulator's window.
# The label reached the lease and RUNDIR/launch but never the screen, so several concurrent
# boots — two slots, an e2e run, the user's own instance — all showed the identical generic
# title and you could not tell which window was which, or why it was booted.
#
# Delivered as env, not as a prefs line, because a caller-supplied --prefs template is copied
# through verbatim: env reaches BOTH the built-in template and a custom one. Suppressed when
# the caller has already spoken, so this default can never overwrite an explicit choice:
#   - an --env/profile NS_WINDOW_TITLE token (those win by env(1) ordering anyway, but
#     suppressing here keeps --print-resolved from advertising a value that loses),
#   - a --unset NS_WINDOW_TITLE (the same escape hatch every wrapper default has),
#   - a template that declares its own `title` line (same rule the cdrom merge below follows).
# The value is per-slot (it names the slot), so it is reported under env_perslot, like
# HOME=<rundir>, rather than in the slot-independent env_defaults.
# ---------------------------------------------------------------------------
# A profile with no LABEL= fell back to the generic "diag", which as a window title says
# nothing. The profile NAME is the best available description of why the boot exists, and it
# is what the operator typed. An explicit --label or a profile LABEL= still wins.
if [[ $LABEL_EXPLICIT -eq 0 && -n "$PROFILE_NAME" ]]; then
    LABEL="$PROFILE_NAME"
fi

WINDOW_TITLE_TEMPLATE=""      # empty = suppressed; '<slot>' is substituted at launch
_wt_suppress=""
for kv in "${ENV_EXTRA[@]:-}"; do
    [[ "$kv" == NS_WINDOW_TITLE=* ]] && { _wt_suppress="caller --env/profile sets it"; break; }
done
if [[ -z "$_wt_suppress" ]]; then
    for _u in "${PROFILE_UNSET[@]:-}"; do
        [[ "$_u" == NS_WINDOW_TITLE ]] && { _wt_suppress="UNSET=/--unset drops it"; break; }
    done
fi
if [[ -z "$_wt_suppress" && -n "$TEMPLATE" ]] && grep -Eq '^[[:space:]]*title[[:space:]]+[^[:space:]]' "$TEMPLATE" 2>/dev/null; then
    _wt_suppress="prefs template declares its own 'title'"
fi
# The label alone was not enough: it is free text, so how much it says depends on the agent that
# typed it, and a screen of `slot 0 · diag`-style windows cannot be traced back to the work that
# launched them. Two facts the wrapper can read without asking anyone are added, BEFORE the label
# because macOS truncates a long title from the end:
#   - the BRANCH currently checked out where the binary lives (`git -C <binary dir>`; `@<sha>`
#     when detached). With ~100 worktrees on the host it is the best "which agent is this" key.
#     It is HEAD at launch, not the branch the binary was built from.
#   - an ISSUE/PR ref. The label counts only when it says so explicitly (`#2043`, `i2043`,
#     `pr2043`): checked-in profile names are full of bare numbers that are NOT issues
#     (`newworld-native-atapi-921` is Mac OS 9.2.1, `copland-753-boot` is System 7.5.3, a
#     `-2026-09-29` date is a year), and a wrong number shown confidently is worse than none.
#     The branch may also use a bare number, but only as the first thing in a path segment
#     (`fix/904-input`, `2104-x`), which is how this repo names issue branches.
#     With no ref the title shows `#?`, so an untraceable boot is visible as one.
# Neither is required: a binary outside a git checkout (a test stub, a packaged app) gets no
# branch field. GIT_DIR/GIT_WORK_TREE are dropped because they override `git -C` and would name
# the caller's repository instead. Display only — the lease and RUNDIR/launch keep recording
# --label exactly as given, and no hash or signature reads the title.
_wt_explicit_ref() {
    local s="$1"
    if [[ "$s" =~ \#([0-9]{3,5})([^0-9]|$) ]]; then echo "#${BASH_REMATCH[1]}"; return; fi
    if [[ "$s" =~ (^|[^0-9A-Za-z])([iI]|[pP][rR])([0-9]{3,5})([^0-9]|$) ]]; then
        echo "#${BASH_REMATCH[3]}"; return
    fi
    return 0
}
_wt_branch_ref() {
    local ref; ref="$(_wt_explicit_ref "$1")"
    if [[ -n "$ref" ]]; then echo "$ref"; return; fi
    if [[ "$1" =~ (^|/)([0-9]{3,5})(-|/|$) ]]; then echo "#${BASH_REMATCH[2]}"; fi
    return 0
}
# #2556: decide whether running `git` for DIR is safe, WITHOUT running git. Prints the reason to
# skip (no-checkout | no-git | no-clt) or nothing when git may run.
# Technical: on a Mac without the Command Line Tools, /usr/bin/git is Apple's xcrun stub, and
# merely executing it can raise the "install command line developer tools" dialog even with
# its output discarded. The release app (#2529) runs this bundled script outside any checkout,
# so its git labels could only ever say "unknown". `xcode-select -p` prints the active developer
# directory, or fails when none is installed, and never prompts. A Homebrew or other non-stub git
# runs whatever xcode-select says.
# Plain: the packaged app must not ask a user to install Xcode tools just to label a boot.
# What this does NOT establish: that the git found works, or that DIR's checkout is healthy;
# those keep failing quietly as before. GIT_DIR set by the caller counts as a checkout, so
# dev labels are unchanged. NS_SLOT_GIT_STUB (default /usr/bin/git) exists for the offline
# test, which cannot uninstall the host's CLT; nothing else should set it.
_ns_git_skip_reason() {
    local d g dev
    # A built app may still sit inside a worktree whose .git points into Documents.
    # Git then asks for the app's macOS folder access, blocking read-only preflight on
    # optional title/provenance work. Bundles are artifacts, not checkout witnesses,
    # even when their development engine was discovered outside the bundle.
    case "${BASH_SOURCE[0]}" in *.app/Contents/*) echo app-bundle; return 0 ;; esac
    if [[ -z "${GIT_DIR:-}" ]]; then
        d="$(cd "$1" 2>/dev/null && pwd -P)" || d=""
        while [[ -n "$d" && ! -e "$d/.git" ]]; do
            [[ "$d" == / ]] && d="" || d="$(dirname "$d")"
        done
        [[ -n "$d" ]] || { echo no-checkout; return 0; }
    fi
    g="$(command -v git 2>/dev/null)" || g=""
    [[ -n "$g" ]] || { echo no-git; return 0; }
    if [[ "$(uname -s)" == Darwin && "$g" == "${NS_SLOT_GIT_STUB:-/usr/bin/git}" ]]; then
        dev="$(xcode-select -p 2>/dev/null)" || dev=""
        [[ -n "$dev" && -d "$dev" ]] || { echo no-clt; return 0; }
    fi
    return 0
}
_wt_git() { env -u GIT_DIR -u GIT_WORK_TREE git -C "$_wt_bindir" "$@" 2>/dev/null || true; }
_wt_branch=""
_wt_bindir="$(dirname "$BINARY")"
# _wt_git drops GIT_DIR, so judge the binary's own directory with it dropped too.
if [[ -d "$_wt_bindir" && -z "$(GIT_DIR= _ns_git_skip_reason "$_wt_bindir")" ]]; then
    _wt_branch="$(_wt_git rev-parse --abbrev-ref HEAD)"
    # Detached HEAD reports the literal "HEAD"; the short SHA is the more useful name.
    [[ "$_wt_branch" == HEAD ]] && _wt_branch="@$(_wt_git rev-parse --short HEAD)"
fi
_wt_ref="$(_wt_explicit_ref "$LABEL")"
[[ -z "$_wt_ref" && -n "$_wt_branch" ]] && _wt_ref="$(_wt_branch_ref "$_wt_branch")"
if [[ -z "$_wt_suppress" ]]; then
    WINDOW_TITLE_TEMPLATE="slot <slot> · ${_wt_ref:-#?}"
    [[ -n "$_wt_branch" && "$_wt_branch" != "$LABEL" ]] && WINDOW_TITLE_TEMPLATE+=" · $_wt_branch"
    WINDOW_TITLE_TEMPLATE+=" · $LABEL"
fi

# ---------------------------------------------------------------------------
# --print-resolved: emit the fully resolved launch config and exit WITHOUT booting.
# This script owns .profile parsing (including INHERIT); `sheep` and the offline tests
# consume this view rather than re-implementing the format — one parser, no drift.
# Only the slot-independent env is shown; per-run values are reported under
# env_perslot. Product profiles may suppress the normally forced JIT diagnostic
# path while retaining isolated HOME and window-title ownership.
# ---------------------------------------------------------------------------
if [[ $PRINT_RESOLVED -eq 1 ]]; then
    echo "profile=${PROFILE_NAME:-<none>}"
    echo "chain=${PROFILE_CHAIN[*]:-}"
    echo "label=$LABEL"
    echo "timeout=$TIMEOUT"
    echo "prefs=${TEMPLATE:-<built-in>}"
    echo "binary=$BINARY"
    echo "require_arming=$REQUIRE_ARMING_RAW"
    echo "expect=$EXPECT_RAW"
    echo "absent=$ABSENT_RAW"
    echo "reached=$REACHED_RAW"
    echo "unset=${PROFILE_UNSET[*]:-}"
    echo "assets=$PROFILE_ASSETS"
    echo "ata_image=$PROFILE_ATA_IMAGE"
    echo "screen_expect=$PROFILE_SCREEN_EXPECT"
    echo "screen_live_rect=$PROFILE_SCREEN_LIVE_RECT"
    echo "clone_ata=$CLONE_ATA"
    echo "clone_ata_source=${ATA_CLONE_SOURCE:-<unset>}"
    echo "harness_diagnostics=$PROFILE_HARNESS_DIAGNOSTICS"
    echo "env_defaults=${ENV_DEFAULTS[*]:-}"
    echo "env=${ENV_EXTRA[*]:-}"
    _env_perslot=("HOME=<rundir>" "NS_JIT_RING_DUMP_PATH=<rundir>/ns_jit_ring.txt")
    [[ $FORCE_JIT_DIAG_LOG -eq 1 ]] && _env_perslot+=("NS_JIT_DIAG_LOG=<rundir>/jit_diag.log")
    [[ -n "$WINDOW_TITLE_TEMPLATE" ]] && _env_perslot+=("NS_WINDOW_TITLE=$WINDOW_TITLE_TEMPLATE")
    echo "env_perslot=${_env_perslot[*]}"
    if [[ -z "$WINDOW_TITLE_TEMPLATE" ]]; then
        echo "window_title_suppressed=$_wt_suppress"
    fi
    exit 0
fi

# (#1191 red-team finding #2) --clone-ata without a resolved source has its own, more
# actionable check further down ("--clone-ata requires a resolved NS_M18_ATA_IMAGE"). Run
# it here, FIRST, so that specific message wins over the generic guard below for the common
# `--profile ... --clone-ata` (no NS_M18_ATA_IMAGE set) case; the downstream check is removed
# so there is exactly one place this is validated.
if [[ $CLONE_ATA -eq 1 && -z "$ATA_CLONE_SOURCE" ]]; then
    die "--clone-ata requires a resolved NS_M18_ATA_IMAGE"
fi

# #1191: NS_M18_DEV_ATA / NS_M18_DEV_ATAPI register a machine-layer ATA/ATAPI device on
# the bus but ship NO default boot medium ("no user-disk default" — dev_ata.h/dev_atapi.h).
# Every committed NewWorld/HEAVY profile that reaches a real boot enables NS_M18_DEV_ATA
# (heavy-ata-aim-addbus and newworld-product-base, plus everything that inherits either —
# heavy-finder/-v0224/-v0227, newworld-e2e*, newworld-native-product and its ATI/e2e
# children, newworld-native-atapi-92x) but none of them set NS_M18_ATA_IMAGE/
# NS_M18_ATAPI_IMAGE themselves — that translation is `sheep boot`'s job (it resolves a
# profile's ATA_IMAGE= logical asset name into NS_M18_ATA_IMAGE) or a direct caller's own
# --env/--clone-ata. A bare `ss-slot-boot.sh --profile heavy-finder` with neither reaches
# the ROM with the device present and NO medium behind it: dev_ata.cpp/dev_atapi.cpp both
# print "device present, no medium (IDENTIFY/READ abort)" and the guest parks at a
# blinking question-mark floppy — visually indistinguishable from an unrelated boot wall
# unless you already know to check for this (confirmed twice in one afternoon during
# #1187 work; verified directly by rendering heavy-finder's resolved prefs: falls to the
# built-in default, which has `cdrom`/`bootdriver -62` but no `disk` line, and no
# NS_M18_ATA_IMAGE anywhere in the resolved env).
#
# Scoped tightly, after the #1190 lesson (a guard built on an unverified "never fires"
# premise had to be reverted): this fires ONLY when the ATA/ATAPI device gate is actually
# enabled in the resolved env, and ONLY when NEITHER a machine-layer backing image
# (NS_M18_ATA_IMAGE / NS_M18_ATAPI_IMAGE) NOR a classic prefs `disk` line is present.
# heavy-baseline / heavy-frontier / light-contingency deliberately enable NEITHER ATA gate
# (they measure a pre-disk NK/68k signature and are legitimately diskless) and are
# unaffected; newworld-native-atapi-92x deliberately ship ATA_IMAGE='' in the profile
# (their own comment: "no prefs cdrom and no ATA boot image") but supply
# NS_M18_ATAPI_IMAGE at boot time, which this guard accepts as an equally valid medium.
#
# Placed AFTER the --print-resolved early exit above: that path is documented as "a pure
# config query" used by `sheep profiles`/offline tests with no binary and no intent to
# boot, and must keep succeeding for a profile that would fail this guard at actual launch.
#
# Escape hatch (#1191 red-team finding #3): a documented, legitimately diskless diagnostic
# use exists — vnc-cursor-probe.py's recipe boots `--profile heavy-finder` purely to
# negotiate the VNC cursor pseudo-encoding against the early boot screen, before any disk
# mount matters. NS_SLOT_ALLOW_NO_DISK=1 (naming follows this script's existing
# wrapper-only, never-passed-to-the-emulator NS_SLOT_* knobs, e.g. NS_SLOT_NO_CDROM) lets
# such a caller opt OUT explicitly. It is deliberately opt-in only — the guard's default
# stays strict so the silent question-mark-floppy failure this PR exists to catch can't
# come back through a broadened default.
if [[ "${NS_SLOT_ALLOW_NO_DISK:-0}" != 1 ]]; then
    _ata_gate_on="$(_resolve_ns_env_var NS_M18_DEV_ATA)"
    _atapi_gate_on="$(_resolve_ns_env_var NS_M18_DEV_ATAPI)"
    if [[ ( -n "$_ata_gate_on" && "$_ata_gate_on" != "0" ) || \
          ( -n "$_atapi_gate_on" && "$_atapi_gate_on" != "0" ) ]]; then
    # ATA_CLONE_SOURCE (resolved earlier, above the --env validation block) already applies
    # the shared _resolve_ns_env_var rule for NS_M18_ATA_IMAGE; reuse it rather than
    # re-deriving it. NS_M18_ATAPI_IMAGE gets the identical treatment for symmetry (a
    # caller may export it ambiently the same way NS_M18_ATA_IMAGE has always been
    # allowed to be).
    _atapi_image="$(_resolve_ns_env_var NS_M18_ATAPI_IMAGE)"
    _has_disk_line=0
    if [[ -n "$TEMPLATE" ]] && grep -Eq '^disk[[:space:]]+[^[:space:]]' "$TEMPLATE" 2>/dev/null; then
        _has_disk_line=1
    fi
    if [[ -z "$ATA_CLONE_SOURCE" && -z "$_atapi_image" && $_has_disk_line -eq 0 ]]; then
        die "no bootable disk configured for this launch (#1191).
       NS_M18_DEV_ATA/NS_M18_DEV_ATAPI is enabled (profile=${PROFILE_NAME:-<none>}) but
       neither NS_M18_ATA_IMAGE nor NS_M18_ATAPI_IMAGE is set, and \
${TEMPLATE:-the built-in default template} has no 'disk' line. Without one, the emulator
       reaches the ROM with an ATA/ATAPI device present but NO medium behind it -- a
       blinking question-mark floppy that looks like an unrelated boot wall.
       Fix: pass --env 'NS_M18_ATA_IMAGE=<path/to.dsk>' (add --clone-ata for a private
       writable copy), or --env 'NS_M18_ATAPI_IMAGE=<path/to.iso>' for CD/install media,
       or launch through 'SheepShaver/tools/sheep boot --profile ...', which resolves a
       profile's ATA_IMAGE= asset into NS_M18_ATA_IMAGE automatically. If you genuinely
       don't need a disk for this launch (e.g. a pre-mount diagnostic probe), set
       NS_SLOT_ALLOW_NO_DISK=1 to opt out of this guard explicitly."
    fi
fi
fi

# Existing writable trees can already contain untrusted children. Closing their root mode
# cannot prove their history safe, so refuse without changing contents or live leases.
# The admission helper validates trusted ancestors and creates only a missing private root.
# Secure existing roots are accepted; this does not authenticate previously imported contents.
secure_slots_root() {
    ( close_nvram_helper_fd; exec python3 "$CORE_DIR/ns_flock.py" check-slots-root "$1" ) >/dev/null 2>&1
}
if [[ $DRY_RUN -ne 1 ]] && ! secure_slots_root "$SLOTS_ROOT"; then
    die "refusing slot root $SLOTS_ROOT: use a new private directory under trusted ancestors via NS_SLOTS_ROOT; existing state was not changed"
fi

# Return a numeric directory mtime, or fail closed. GNU stat accepts -f as its
# filesystem-status option: with the BSD %m operand it can print a filesystem
# stanza to stdout before failing. Do not feed that prose into arithmetic, and
# do not turn an unreadable/published-then-removed lock into an old lease.
lease_lock_mtime() { # $1 = lock directory
    local lock="$1" mtime
    if mtime="$(stat -f %m "$lock" 2>/dev/null)" &&
       [[ "$mtime" =~ ^[0-9]+$ ]]; then
        printf '%s\n' "$mtime"
        return 0
    fi
    if mtime="$(stat -c %Y "$lock" 2>/dev/null)" &&
       [[ "$mtime" =~ ^[0-9]+$ ]]; then
        printf '%s\n' "$mtime"
        return 0
    fi
    return 1
}

# Machine-wide exclusive admission (#39): unified onto /tmp/ns-boot-flock via ns_flock.py.
# Replaces the legacy mkdir /tmp/ss-host-exclusive/lock + ns_lease_reclaim.py layer.
host_emulator_running() {
    pgrep -x "${NS_HOST_EXCLUSIVE_PGREP_NAME:-SheepShaver}" >/dev/null 2>&1 ||
        pgrep -x "${NS_HOST_EXCLUSIVE_PGREP_QEMU:-qemu-system-ppc.*}" >/dev/null 2>&1
}

release_host_exclusive() {
    if [[ -n "${HOST_EXCLUSIVE_STFILE:-}" ]]; then
        rm -f "$HOST_EXCLUSIVE_STFILE" 2>/dev/null || true
        HOST_EXCLUSIVE_STFILE=""
    fi
    if [[ -n "${HOST_EXCLUSIVE_HOLDER_PID:-}" ]]; then
        local _holder_children="" _holder_real_pid="" _pid _wait_i=0
        _holder_children="$(pgrep -P "$HOST_EXCLUSIVE_HOLDER_PID" 2>/dev/null || true)"
        if [[ -n "${BOOT_FLOCK_ROOT:-}" ]]; then
            _holder_real_pid="$(sed -n 's/^holder_pid=//p' "$BOOT_FLOCK_ROOT/holders/$$" 2>/dev/null | head -1 || true)"
        fi
        kill -TERM "$HOST_EXCLUSIVE_HOLDER_PID" 2>/dev/null || true
        # If python3 was wrapped by a non-exec shim, signal its direct child(ren) too
        # so ns_flock.py releases the flock immediately instead of waiting up to 0.5s.
        for _pid in $_holder_children; do
            [[ "$_pid" =~ ^[1-9][0-9]*$ ]] && kill -TERM "$_pid" 2>/dev/null || true
        done
        if [[ "$_holder_real_pid" =~ ^[1-9][0-9]*$ && "$_holder_real_pid" != "$HOST_EXCLUSIVE_HOLDER_PID" ]]; then
            case " $_holder_children " in
                *" $_holder_real_pid "*) ;;
                *)
                    local _ppid
                    _ppid="$(ps -o ppid= -p "$_holder_real_pid" 2>/dev/null | tr -d '[:space:]' || true)"
                    if [[ "$_ppid" == "$$" || "$_ppid" == "$HOST_EXCLUSIVE_HOLDER_PID" ]]; then
                        kill -TERM "$_holder_real_pid" 2>/dev/null || true
                        _holder_children="$_holder_children $_holder_real_pid"
                    fi
                    ;;
            esac
        fi
        wait "$HOST_EXCLUSIVE_HOLDER_PID" 2>/dev/null || true
        for _pid in $_holder_children; do
            [[ "$_pid" =~ ^[1-9][0-9]*$ ]] || continue
            while kill -0 "$_pid" 2>/dev/null && [[ $_wait_i -lt 50 ]]; do
                sleep 0.01
                _wait_i=$((_wait_i + 1))
            done
        done
        HOST_EXCLUSIVE_HOLDER_PID=""
        if [[ "$HOST_EXCLUSIVE_STATE" == "acquired" ]]; then
            HOST_EXCLUSIVE_STATE="released"
        fi
    fi
}

wait_for_host_exclusive() {
    # If already admitted by an ancestor (ns-boot-lock/ns-host-lease/HostExclusiveLease)
    # or explicitly unqueued (end-user SheepStation app), nothing to wait on here.
    [[ -n "${NS_BOOT_ADMITTED:-}" || "${NS_SHEEP_BOOT_NO_TOKEN:-0}" == "1" ]] && return 0
    # #3696: recognize a kernel-verified live ancestor holder even if NS_BOOT_ADMITTED was stripped.
    local anc
    anc="$( close_nvram_helper_fd; python3 -I -S "$CORE_DIR/ns_flock.py" ancestor-mode --root "$BOOT_FLOCK_ROOT" 2>/dev/null || true )"
    if [[ "$anc" == "exclusive" || "$anc" == "shared" ]]; then
        export NS_BOOT_ADMITTED="$anc"
        return 0
    fi
    local wait_s="${NS_HOST_EXCLUSIVE_WAIT_SECONDS:-${NS_HOST_WAIT:-7200}}"
    local legacy_root=""
    if [[ -n "${NS_BOOT_LOCK_ROOT:-}" ]]; then
        legacy_root="$NS_BOOT_LOCK_ROOT"
    elif [[ "$BOOT_FLOCK_ROOT" == "/tmp/ns-boot-flock" ]]; then
        legacy_root="/tmp/ns-boot-lock"
    fi
    local stfile st="" holder_stat=""
    stfile="$(mktemp "${TMPDIR:-/tmp}/ss-boot-wait.XXXXXX")" || die "mktemp failed"
    HOST_EXCLUSIVE_STFILE="$stfile"
    trap 'release_host_exclusive' EXIT
    trap 'release_host_exclusive; exit 130' INT TERM
    (
        close_nvram_helper_fd
        exec python3 -I -S "$CORE_DIR/ns_flock.py" hold-for-parent \
            --root "$BOOT_FLOCK_ROOT" --mode shared --cap "${NS_BOOT_SHARED_MAX:-6}" \
            --parent-pid "$$" --status-file "$stfile" \
            --legacy-boot-root "$legacy_root" \
            --purpose "ss-slot-boot (${LABEL:-diag})" --wait "$wait_s"
    ) &
    HOST_EXCLUSIVE_HOLDER_PID=$!
    while :; do
        if ! kill -0 "$HOST_EXCLUSIVE_HOLDER_PID" 2>/dev/null; then
            local rc=0
            wait "$HOST_EXCLUSIVE_HOLDER_PID" 2>/dev/null || rc=$?
            read -r st < "$stfile" 2>/dev/null || st=""
            HOST_EXCLUSIVE_HOLDER_PID=""
            rm -f "$stfile"
            HOST_EXCLUSIVE_STFILE=""
            [[ $rc -eq 3 ]] && die "timed out waiting for shared boot pool ($BOOT_FLOCK_ROOT)"
            if [[ $rc -eq 0 ]]; then
                if [[ "$st" == "acquired" ]]; then
                    die "boot admission failed: lock holder exited prematurely after acquiring ($BOOT_FLOCK_ROOT, rc=0)"
                fi
                die "boot admission failed: lock holder exited prematurely without acquiring ($BOOT_FLOCK_ROOT, rc=0)"
            fi
            die "boot admission failed (rc=$rc) for $BOOT_FLOCK_ROOT"
        fi
        read -r st < "$stfile" 2>/dev/null || st=""
        if [[ "$st" == "acquired" ]]; then
            # Confirm the holder is genuinely live (not an unreaped zombie: bash
            # builtins read/kill do not reap SIGCHLD, and kill -0 returns 0 on Z).
            holder_stat="$(ps -o stat= -p "$HOST_EXCLUSIVE_HOLDER_PID" 2>/dev/null | tr -d '[:space:]')" || holder_stat=""
            if [[ -n "$holder_stat" && "$holder_stat" != Z* ]] && kill -0 "$HOST_EXCLUSIVE_HOLDER_PID" 2>/dev/null; then
                rm -f "$stfile"
                HOST_EXCLUSIVE_STFILE=""
                export NS_BOOT_ADMITTED="shared"
                return 0
            fi
            local rc=0
            wait "$HOST_EXCLUSIVE_HOLDER_PID" 2>/dev/null || rc=$?
            HOST_EXCLUSIVE_HOLDER_PID=""
            rm -f "$stfile"
            HOST_EXCLUSIVE_STFILE=""
            [[ $rc -eq 3 ]] && die "timed out waiting for shared boot pool ($BOOT_FLOCK_ROOT)"
            if [[ $rc -eq 0 ]]; then
                die "boot admission failed: lock holder exited prematurely after acquiring ($BOOT_FLOCK_ROOT, rc=0)"
            fi
            die "boot admission failed (rc=$rc) for $BOOT_FLOCK_ROOT"
        fi
        sleep 0.05
    done
}

acquire_host_exclusive() {
    if [[ "${NS_BOOT_ADMITTED:-}" == "exclusive" ]]; then
        HOST_EXCLUSIVE_STATE="inherited"
        log "--exclusive: exclusive boot lock already held by parent (NS_BOOT_ADMITTED=exclusive)"
        return 0
    fi
    [[ "${NS_BOOT_ADMITTED:-}" == "shared" ]] &&
        die "--exclusive under a SHARED boot admission (NS_BOOT_ADMITTED=shared); run the parent under 'ns-host-lease exclusive' instead"
    if [[ -z "${NS_BOOT_ADMITTED:-}" ]]; then
        local anc
        anc="$(
            if [[ -n "${NVRAM_TRANSITION_FD:-}" ]]; then
                eval "exec ${NVRAM_TRANSITION_FD}>&-" 2>/dev/null || true
            fi
            python3 -I -S "$CORE_DIR/ns_flock.py" ancestor-mode --root "$BOOT_FLOCK_ROOT" 2>/dev/null || true
        )"
        if [[ "$anc" == "exclusive" ]]; then
            export NS_BOOT_ADMITTED="exclusive"
            HOST_EXCLUSIVE_STATE="inherited"
            log "--exclusive: exclusive boot lock already held by ancestor"
            return 0
        elif [[ "$anc" == "shared" ]]; then
            die "--exclusive under a SHARED ancestor admission; run the parent under 'ns-host-lease exclusive' instead"
        fi
    fi
    local wait_s="${NS_HOST_EXCLUSIVE_WAIT_SECONDS:-${NS_HOST_WAIT:-7200}}"
    local legacy_root=""
    if [[ -n "${NS_BOOT_LOCK_ROOT:-}" ]]; then
        legacy_root="$NS_BOOT_LOCK_ROOT"
    elif [[ "$BOOT_FLOCK_ROOT" == "/tmp/ns-boot-flock" ]]; then
        legacy_root="/tmp/ns-boot-lock"
    fi
    local deadline=$(( $(date +%s) + wait_s ))
    local stfile announced=0 st="" holder_stat=""
    stfile="$(mktemp "${TMPDIR:-/tmp}/ss-boot-ex.XXXXXX")" || die "mktemp failed"
    HOST_EXCLUSIVE_STFILE="$stfile"
    trap 'release_host_exclusive' EXIT
    trap 'release_host_exclusive; exit 130' INT TERM
    (
        if [[ -n "${NVRAM_TRANSITION_FD:-}" ]]; then
            eval "exec ${NVRAM_TRANSITION_FD}>&-" 2>/dev/null || true
        fi
        command -v python3 >/dev/null 2>&1 || { echo "python3: command not found" >&2; exit 127; }
        exec python3 -I -S "$CORE_DIR/ns_flock.py" hold-for-parent \
            --root "$BOOT_FLOCK_ROOT" --mode exclusive --cap 1 \
            --parent-pid "$$" --status-file "$stfile" \
            --legacy-boot-root "$legacy_root" \
            --purpose "ss-slot-boot --exclusive (${LABEL:-diag})" --wait "$wait_s"
    ) &
    HOST_EXCLUSIVE_HOLDER_PID=$!
    while :; do
        if ! kill -0 "$HOST_EXCLUSIVE_HOLDER_PID" 2>/dev/null; then
            local rc=0
            wait "$HOST_EXCLUSIVE_HOLDER_PID" 2>/dev/null || rc=$?
            read -r st < "$stfile" 2>/dev/null || st=""
            HOST_EXCLUSIVE_HOLDER_PID=""
            rm -f "$stfile"
            HOST_EXCLUSIVE_STFILE=""
            [[ $rc -eq 3 ]] && die "--exclusive: timed out acquiring exclusive boot lock ($BOOT_FLOCK_ROOT)"
            if [[ $rc -eq 0 ]]; then
                if [[ "$st" == "acquired" ]]; then
                    die "--exclusive: lock holder exited prematurely after acquiring ($BOOT_FLOCK_ROOT, rc=0)"
                fi
                die "--exclusive: lock holder exited prematurely without acquiring ($BOOT_FLOCK_ROOT, rc=0)"
            fi
            die "--exclusive: failed to acquire exclusive boot lock ($BOOT_FLOCK_ROOT, rc=$rc)"
        fi
        read -r st < "$stfile" 2>/dev/null || st=""
        if [[ "$st" == "acquired" ]]; then
            # Confirm the holder is genuinely live (not an unreaped zombie: bash
            # builtins read/kill do not reap SIGCHLD, and kill -0 returns 0 on Z).
            holder_stat="$(ps -o stat= -p "$HOST_EXCLUSIVE_HOLDER_PID" 2>/dev/null | tr -d '[:space:]')" || holder_stat=""
            if [[ -n "$holder_stat" && "$holder_stat" != Z* ]] && kill -0 "$HOST_EXCLUSIVE_HOLDER_PID" 2>/dev/null; then
                rm -f "$stfile"
                HOST_EXCLUSIVE_STFILE=""
                HOST_EXCLUSIVE_STATE="acquired"
                export NS_BOOT_ADMITTED="exclusive"
                break
            fi
            local rc=0
            wait "$HOST_EXCLUSIVE_HOLDER_PID" 2>/dev/null || rc=$?
            HOST_EXCLUSIVE_HOLDER_PID=""
            rm -f "$stfile"
            HOST_EXCLUSIVE_STFILE=""
            [[ $rc -eq 3 ]] && die "--exclusive: timed out acquiring exclusive boot lock ($BOOT_FLOCK_ROOT)"
            if [[ $rc -eq 0 ]]; then
                die "--exclusive: lock holder exited prematurely after acquiring ($BOOT_FLOCK_ROOT, rc=0)"
            fi
            die "--exclusive: failed to acquire exclusive boot lock ($BOOT_FLOCK_ROOT, rc=$rc)"
        fi
        sleep 0.05
    done
    log "--exclusive: acquired unified exclusive boot lock $BOOT_FLOCK_ROOT (owner=$$)"
    while host_emulator_running; do
        if [[ $announced -eq 0 ]]; then
            log "--exclusive: waiting for running SheepShaver/QEMU processes to exit"
            announced=1
        fi
        if [[ $(date +%s) -ge $deadline ]]; then
            release_host_exclusive
            die "--exclusive: timed out waiting for other emulators to exit (lease released)"
        fi
        sleep 1
    done
    export NS_BOOT_ADMITTED="exclusive"
}

if [[ $DRY_RUN -eq 1 ]]; then
    [[ $EXCLUSIVE -eq 1 ]] && HOST_EXCLUSIVE_STATE="dry-run-not-acquired"
elif [[ $EXCLUSIVE -eq 1 ]]; then
    acquire_host_exclusive
else
    wait_for_host_exclusive
fi

# ---------------------------------------------------------------------------
# Slot acquisition (atomic mkdir lock). We may reclaim a slot whose lease
# processes are BOTH provably dead (lease-aware, never by process name).
# ---------------------------------------------------------------------------
lease_pid_alive() {  # $1 = pid (may be empty)
    [[ -n "${1:-}" ]] && kill -0 "$1" 2>/dev/null
}

lease_get() {  # $1 = lease file, $2 = key
    sed -n "s/^$2=//p" "$1" 2>/dev/null | tail -1
}

try_acquire() {  # $1 = slot number; sets SLOT/SLOTDIR/LOCKDIR on success
    local n="$1" dir="$SLOTS_ROOT/slot$1" lock owner lock_mtime lock_age
    lock="$dir/lock"
    mkdir -p "$dir"
    if strict_mkdir "$lock"; then
        # The successful syscall is the claim. Publish its owner inside the lock,
        # not only in the later lease: an old released lease can still name dead PIDs during
        # this short acquisition window. A contender must never use that stale
        # record to remove a lock another live wrapper just created.
        [[ -z "${NS_SLOT_TEST_CLAIM_DELAY:-}" ]] || sleep "$NS_SLOT_TEST_CLAIM_DELAY"
        # try_acquire is called under ||/&&, which disables Bash errexit inside
        # this function. Refuse explicitly before publishing SLOT: a directory
        # claim without its owner must never admit a payload. An anonymous claim
        # may remain; this does not change generation-aware cleanup or reclaim.
        printf '%s\n' "$$" > "$lock/wrapper_pid" ||
            die "cannot publish slot$n lock owner at $lock/wrapper_pid"
        SLOT="$n"; SLOTDIR="$dir"; LOCKDIR="$lock"
        return 0
    else
        [[ $? == 1 ]] || die "cannot claim slot$n directory $lock"
    fi
    # Prefer the owner carried by this exact lock generation. Missing ownership
    # gets a publication grace period; only legacy/corrupt locks older than that
    # may fall back to the lease's wrapper+emulator liveness.
    owner="$(cat "$lock/wrapper_pid" 2>/dev/null || true)"
    if [[ -n "$owner" ]]; then
        lease_pid_alive "$owner" && return 1
    else
        lock_mtime="$(lease_lock_mtime "$lock" || true)"
        [[ "$lock_mtime" =~ ^[0-9]+$ ]] || return 1
        lock_age=$(( $(date +%s) - lock_mtime ))
        [[ $lock_age -ge 5 ]] || return 1
    fi
    # Locked and its own owner is dead (or this is a legacy ownerless lock):
    # reclaim only if the lease's wrapper AND emulator are both dead.
    local lease="$dir/lease"
    if [[ -f "$lease" ]]; then
        local wpid epid
        wpid="$(lease_get "$lease" wrapper_pid)"
        epid="$(lease_get "$lease" emu_pid)"
        if ! lease_pid_alive "$wpid" && ! lease_pid_alive "$epid"; then
            log "slot$n lock is stale (owner=${owner:-missing} wrapper=$wpid emu=$epid all dead) — reclaiming"
            # The owner above was read several forks ago. Another wrapper that read
            # the same dead owner may have reclaimed the slot since, and removing
            # the lock now would delete ITS claim and admit two guests to one slot.
            # So take the owner record by rename first: rename is atomic, exactly
            # one contender gets the dead owner's file, and a loser either finds
            # nothing to take or finds it took a successor's record and puts it
            # back. Only the holder of the dead owner's own record removes the lock.
            # The claim file sits beside the lock, not inside it, so a wrapper
            # killed here cannot leave a lock that no later rmdir can remove.
            # NOT ESTABLISHED: a legacy ownerless lock has no record to take, so
            # that path only re-reads the owner and keeps a (now much shorter)
            # window; current wrappers always publish an owner.
            [[ -z "${NS_SLOT_TEST_RECLAIM_DELAY:-}" ]] || sleep "$NS_SLOT_TEST_RECLAIM_DELAY"
            if [[ -n "$owner" ]]; then
                local claim="$dir/lock-reclaim.$$" taken
                rm -f "$claim"
                if ! mv "$lock/wrapper_pid" "$claim" 2>/dev/null; then
                    log "slot$n: stale owner record already taken by another wrapper — not reclaiming"
                    return 1
                fi
                taken="$(cat "$claim" 2>/dev/null || true)"
                if [[ "$taken" != "$owner" ]]; then
                    [[ -z "${NS_SLOT_TEST_RESTORE_DELAY:-}" ]] || sleep "$NS_SLOT_TEST_RESTORE_DELAY"
                    # Put it back with ln, not mv: a rename replaces, so if that owner
                    # released and a third wrapper published in between, mv would
                    # overwrite the third wrapper's live record with a dead pid. ln fails
                    # when a record exists (or the lock is gone), and either way nothing
                    # is wrong with the slot: it is simply not ours, so drop the claim
                    # and move on instead of dying.
                    if ln "$claim" "$lock/wrapper_pid" 2>/dev/null; then
                        log "slot$n: lock owner changed from $owner to ${taken:-missing} since it was read — not reclaiming"
                    else
                        log "slot$n: lock owner changed from $owner to ${taken:-missing} and the lock moved on again before its record could be restored — not reclaiming"
                    fi
                    rm -f "$claim"
                    return 1
                fi
                rm -f "$claim"
            elif [[ -n "$(cat "$lock/wrapper_pid" 2>/dev/null || true)" ]]; then
                log "slot$n: ownerless lock gained an owner since it was read — not reclaiming"
                return 1
            fi
            rm -f "$lock/wrapper_pid"
            rmdir "$lock" 2>/dev/null || true
            if strict_mkdir "$lock"; then
                # The conditional caller also suppresses errexit on this path.
                # A stale lock's replacement must publish its owner before it
                # can admit this wrapper; anonymous-claim cleanup is unchanged.
                printf '%s\n' "$$" > "$lock/wrapper_pid" ||
                    die "cannot publish slot$n reclaimed lock owner at $lock/wrapper_pid"
                SLOT="$n"; SLOTDIR="$dir"; LOCKDIR="$lock"
                return 0
            else
                [[ $? == 1 ]] || die "cannot reclaim slot$n directory $lock"
            fi
        fi
    fi
    return 1
}

SLOT="" SLOTDIR="" LOCKDIR=""
if [[ $DRY_RUN -eq 1 ]]; then
    # No lease: a slot lock exists to keep two RUNNING emulators off each other's prefs,
    # NVRAM, VNC port and disk. Nothing runs, so there is nothing to exclude — and holding
    # one of eight shared slots to format a text file is the defect #1362 reports.
    #
    # A slot NUMBER is still needed, because two record fields are slot-derived (the
    # NS_WINDOW_TITLE and, for a VNC template, `vncport 5900+N`) and omitting them would
    # make the dry-run record structurally different from the thing it is meant to test.
    # Use the caller's --slot if given, else 0, and say so: the number is a stand-in, not
    # a claim of ownership, and nothing binds the port.
    SLOT="${WANT_SLOT:-0}"
    [[ "$SLOT" =~ ^([0-9]|1[0-5])$ ]] || die "--slot must be 0..$MAX_SLOT (got '$SLOT')"
    log "dry run: NOT acquiring a slot; rendering the record as if slot$SLOT"
else
    if [[ -n "$WANT_SLOT" ]]; then
        try_acquire "$WANT_SLOT" || die "slot $WANT_SLOT is busy"
    else
        for n in $(seq 0 "$MAX_SLOT"); do
            try_acquire "$n" && break
        done
        [[ -n "$SLOT" ]] || die "no free slot (0..$MAX_SLOT) — try ss-reap.sh, or wait"
    fi
    log "acquired slot$SLOT"
fi

# ---------------------------------------------------------------------------
# Per-run directory + lease
# ---------------------------------------------------------------------------
# RETENTION: prune this slot's OLD run dirs before creating a new one.
#
# Run dirs are ephemeral diagnostic output, but they are not free: a run that falls back
# from an APFS clonefile to a real copy leaves a full-size disk image behind, and slots
# accumulate them silently. During development this filled the volume to 100%, which
# surfaced as a baffling `cp: No space left on device` -- and worse, a boot-disk copy
# truncated by a full disk would present as GUEST CORRUPTION, indistinguishable from a real
# emulation bug.
#
# Deliberately NOT immediate: a run's logs are the evidence for whatever just happened, so
# they must survive long enough to be read. Default retention is 60 minutes; override with
# SS_RUN_RETENTION_MIN (0 disables pruning entirely).
#
# Never touches a run that is still LIVE: the current lease's rundir is skipped explicitly,
# and only dirs older than the window are considered.
#
# SKIPPED under --dry-run: this is the one step in the pre-launch path that DESTROYS
# something (another run's evidence). A dry run owns no slot and creates nothing under
# $SLOTS_ROOT, so it has nothing of its own to prune and no business pruning anyone else's.
SS_RUN_RETENTION_MIN="${SS_RUN_RETENTION_MIN:-60}"
if [[ $DRY_RUN -eq 0 && "$SS_RUN_RETENTION_MIN" =~ ^[0-9]+$ && "$SS_RUN_RETENTION_MIN" -gt 0 && -d "$SLOTDIR/runs" ]]; then
    _live_rundir=""
    [[ -f "$SLOTDIR/lease" ]] && _live_rundir="$(sed -n 's/^rundir=//p' "$SLOTDIR/lease" | head -1)"
    _pruned=0
    while IFS= read -r _old; do
        [[ -z "$_old" || "$_old" == "$_live_rundir" ]] && continue
        rm -rf "$_old" && _pruned=$((_pruned + 1))
    done < <(find "$SLOTDIR/runs" -mindepth 1 -maxdepth 1 -type d -mmin "+$SS_RUN_RETENTION_MIN" 2>/dev/null)
    [[ $_pruned -gt 0 ]] && log "pruned $_pruned run dir(s) older than ${SS_RUN_RETENTION_MIN}m (SS_RUN_RETENTION_MIN)"
fi

# FREE-SPACE PREFLIGHT. Fail LOUDLY and early rather than producing a truncated disk image
# or a half-written log: both look like emulator bugs and cost far more to diagnose than a
# clear message costs to read.
#
# SKIPPED under --dry-run: the 512 MB floor is sized for a full-size disk-image copy plus a
# growing boot log. A dry run writes ~2 KB and copies no image, so applying that floor would
# refuse a launch record on a disk with ample room for it — a refusal that verifies nothing.
_avail_mb=""
# The `df` itself is skipped too, not merely its verdict: a dry run does not create
# $SLOTS_ROOT, and under `set -o pipefail` a df(1) on a missing directory fails the whole
# assignment and aborts the script with a bare exit 1 and no message. (Measured while
# building this: the tests set NS_SLOTS_ROOT to a fresh path so "no slot was taken" is
# checkable, and every one of them died here.)
[[ $DRY_RUN -eq 1 ]] || _avail_mb=$(df -m "$SLOTS_ROOT" 2>/dev/null | awk 'NR==2 {print $4}')
if [[ "$_avail_mb" =~ ^[0-9]+$ && "$_avail_mb" -lt 512 ]]; then
    die "only ${_avail_mb}MB free on $(df -h "$SLOTS_ROOT" 2>/dev/null | awk 'NR==2 {print $6}') -- \
a boot needs room for logs and possibly a full-size disk copy. Free space, or prune old runs with \
SS_RUN_RETENTION_MIN=5 (a truncated disk copy would look like guest corruption, so this refuses \
rather than risking it)."
fi

if [[ $DRY_RUN -eq 1 ]]; then
    # Default OUTSIDE $SLOTS_ROOT on purpose: ss-visual-capture.py finds its own run by
    # globbing slot*/runs/*/launch for a label, so a dry-run record dropped in there could
    # be adopted as a real boot's evidence. An explicit --dry-run=DIR is the caller's call.
    RUNDIR="${DRY_RUN_DIR:-$(mktemp -d "${TMPDIR:-/tmp}/ss-slot-dry-run.XXXXXX")}"
    mkdir -p "$RUNDIR"
    # The lease is per-SLOT state; with no slot held, write it beside the record so its
    # format is still exercised and no shared file is touched.
    LEASE="$RUNDIR/lease"
else
    RUNDIR="$SLOTDIR/runs/$(date +%Y%m%d-%H%M%S).$$"
    mkdir -p "$RUNDIR"
    LEASE="$SLOTDIR/lease"
fi
BOOTLOG="$RUNDIR/boot.log"
DIAGLOG="$RUNDIR/jit_diag.log"
RINGLOG="$RUNDIR/ns_jit_ring.txt"
PREFS="$RUNDIR/prefs"

# GUI clients may expose a stable link inside their VM bundle while the slot protocol
# continues to own the real per-run log. The target is replaced atomically as a symlink;
# the boot log itself remains in the provenance directory.
if [[ -n "${NS_SLOT_BOOTLOG_LINK:-}" ]]; then
    mkdir -p "$(dirname "$NS_SLOT_BOOTLOG_LINK")"
    [[ ! -e "$NS_SLOT_BOOTLOG_LINK" || -L "$NS_SLOT_BOOTLOG_LINK" ]] \
        || die "refusing to replace non-symlink boot-log path: $NS_SLOT_BOOTLOG_LINK"
    ln -sfn "$BOOTLOG" "$NS_SLOT_BOOTLOG_LINK"
fi

# HOST CONDITIONS (#1608). A boot outcome on this laptop is not a function of the arm alone:
# on 2026-09-16 the same arm stalled or advanced depending on thermal and battery throttling,
# and nothing in the run directory said which host state a run had seen, so the two
# outcomes could only be told apart by memory. Snapshot the conditions that change CPU speed
# -- uptime/load, power source + battery, `pmset -g therm` (thermal / performance / CPU
# power warning levels) and Low Power Mode -- once BEFORE launch and once AFTER exit, into
# $RUNDIR/host-conditions, which ss-visual-capture.py retains with the other run records.
#
# What it does NOT establish: two point samples cannot show throttling that started and
# ended mid-run, and `pmset` reports what macOS recorded, not the CPU's actual frequency.
# A missing command is written as `unavailable` rather than skipped, so an absent line
# never reads as "no throttling". Telemetry only: every failure is soft, it never changes
# the exit status, and it runs no longer than the four commands take.
record_host_conditions() {  # $1 = phase label (before|after|after-interrupt)
    local phase="$1" out="$RUNDIR/host-conditions" line
    {
        echo "[$phase]"
        echo "at=$(date +%s)"
        echo "at_human=$(date '+%Y-%m-%d %H:%M:%S %z')"
        if command -v uptime >/dev/null 2>&1; then
            echo "uptime=$(uptime 2>&1 | sed 's/^ *//')"
        else
            echo "uptime=unavailable"
        fi
        if command -v pmset >/dev/null 2>&1; then
            # `pmset -g` lists the ACTIVE power source's settings; lowpowermode is absent on
            # hosts/OS versions without the feature, which is recorded as unavailable.
            line="$(pmset -g 2>/dev/null | awk '$1 == "lowpowermode" {print $2; exit}')"
            echo "low_power_mode=${line:-unavailable}"
            while IFS= read -r line; do
                [[ -n "$line" ]] && echo "batt=$(printf '%s' "$line" | tr '\t' ' ' | sed 's/^ *//')"
            done < <(pmset -g batt 2>&1)
            while IFS= read -r line; do
                [[ -n "$line" ]] && echo "therm=$(printf '%s' "$line" | tr '\t' ' ' | sed 's/^ *//')"
            done < <(pmset -g therm 2>&1)
        else
            echo "low_power_mode=unavailable"
            echo "batt=unavailable"
            echo "therm=unavailable"
        fi
    } >> "$out" 2>/dev/null || true
}

EMU_PID=""
LOG_FOLLOW_PID=""
WATCHDOG_PID=""
RELEASED=0
LEASE_START=""
# The mutable slot lease is evidence only while this lock generation and the
# original PID/start/rundir agree. An early failure before lease publication or
# delayed cleanup must not complete or retain a previous/successor run's record.
# This proves wrapper custody, not that an emulator launched or a guest succeeded.
owns_run_lease() {  # $1 = lease file (live record or private copy)
    [[ -n "$LEASE_START" &&
       "$(cat "$LOCKDIR/wrapper_pid" 2>/dev/null || true)" == "$$" &&
       "$(lease_get "$1" wrapper_pid)" == "$$" &&
       "$(lease_get "$1" start)" == "$LEASE_START" &&
       "$(lease_get "$1" rundir)" == "$RUNDIR" &&
       "$(lease_get "$1" emu_pid)" == "$EMU_PID" ]]
}
release_slot() {  # $1 = exit status to record
    [[ $RELEASED -eq 1 ]] && return 0
    RELEASED=1
    release_host_exclusive
    if owns_run_lease "$LEASE"; then
        # Retain the completed bytes BEFORE unlock: the next claim overwrites
        # LEASE. Publish by rename so readers cannot see a partial snapshot.
        # Retention is telemetry; failure leaves no snapshot and changes no status.
        local snapshot_tmp="$RUNDIR/.lease.snapshot.$$.tmp"
        ( {
            echo "exit_status=${1:-unknown}"
            echo "end=$(date +%s)"
        } >> "$LEASE" ) 2>/dev/null &&
            cp "$LEASE" "$snapshot_tmp" 2>/dev/null &&
            owns_run_lease "$snapshot_tmp" &&
            [[ ! -d "$RUNDIR/lease.snapshot" ]] &&
            mv -f "$snapshot_tmp" "$RUNDIR/lease.snapshot" 2>/dev/null || true
        rm -f "$snapshot_tmp" 2>/dev/null || true
    fi
    # Release only our lock generation. This ownership check prevents a delayed
    # cleanup path from removing a successor's claim after stale reclamation.
    if [[ "$(cat "$LOCKDIR/wrapper_pid" 2>/dev/null || true)" == "$$" ]]; then
        rm -f "$LOCKDIR/wrapper_pid"
        rmdir "$LOCKDIR" 2>/dev/null || true
    fi
}

# Wait for a just-SIGTERMed emulator to exit while its atexit dumps flush. The
# [DUMP-DONE] sentinel proves dump completion, but it does not prove process exit:
# returning early on that line can leave the wrapper waiting forever on a stalled
# child. Returns 0 only when the exact process is gone, or 1 when the window elapsed
# and the caller must SIGKILL that PID. $1 = pid. Only the watchdog supplies $2,
# its child-free timer callback; signal and stop-after callers keep their existing pause.
wait_for_dump_or_exit() {
    local pid="$1" i
    local pause="${2:-sleep}"
    local window="$GRACE"
    [[ "$DUMP_GRACE" -gt "$window" ]] && window="$DUMP_GRACE"
    for ((i = 0; i < window; i++)); do
        kill -0 "$pid" 2>/dev/null || return 0          # exited cleanly
        "$pause" 1
    done
    kill -0 "$pid" 2>/dev/null || return 0
    return 1                                             # still alive after dump window
}

on_signal() {
    # Forward termination to OUR emulator only, then release.
    if [[ -n "$EMU_PID" ]] && kill -0 "$EMU_PID" 2>/dev/null; then
        kill -TERM "$EMU_PID" 2>/dev/null || true
        wait_for_dump_or_exit "$EMU_PID" \
            || kill -KILL "$EMU_PID" 2>/dev/null || true
    fi
    [[ -n "$LOG_FOLLOW_PID" ]] && kill "$LOG_FOLLOW_PID" 2>/dev/null || true
    # The watchdog is ours too (#1894): left running it would outlive this exit and keep
    # the caller's stderr open until its deadline. Its TERM trap reaps its own sleep.
    if [[ -n "$WATCHDOG_PID" ]]; then
        kill "$WATCHDOG_PID" 2>/dev/null || true
        wait "$WATCHDOG_PID" 2>/dev/null || true
    fi
    [[ -n "${STOP_PID:-}" ]] && kill "$STOP_PID" 2>/dev/null || true
    [[ -n "${RUNDIR:-}" && -d "${RUNDIR:-}" ]] && record_host_conditions after-interrupt
    release_slot "interrupted"
    exit 130
}
on_passthrough_signal() {
    local sig="$1"
    if [[ -n "$EMU_PID" ]] && kill -0 "$EMU_PID" 2>/dev/null; then
        kill -"$sig" "$EMU_PID" 2>/dev/null || true
    fi
}
# Not installed under --dry-run: every handler here forwards a signal to an emulator that
# does not exist and releases a lock that was never taken. Left installed, the EXIT trap
# would also stamp `exit_status=wrapper-error` into the dry-run lease on a clean exit.
if [[ $DRY_RUN -eq 0 ]]; then
    trap 'on_passthrough_signal HUP' HUP
    trap 'on_passthrough_signal USR1' USR1
    trap on_signal INT TERM
    trap 'release_slot "wrapper-error"' EXIT
fi

# Optional direct-launcher disk isolation. Slots isolate prefs, logs, NVRAM and
# ports, but not an ATA path supplied through env; two arms against that same file
# can corrupt each other's evidence. Clone only after RUNDIR exists so ownership and
# cleanup follow the ordinary retention/reaper contract. Never fall back to plain cp:
# an unnoticed multi-GB copy can fill the volume and present a truncated guest disk.
ATA_CLONE_PATH=""
ATA_CLONE_METHOD=""
ATA_CLONE_SOURCE_SIZE=""
ATA_CLONE_SOURCE_MTIME=""
ATA_CLONE_SOURCE_FILE_ID=""
if [[ $CLONE_ATA -eq 1 ]]; then
    # ATA_CLONE_SOURCE is non-empty here by construction: the #1191 disk guard above
    # already dies with this exact "--clone-ata requires a resolved NS_M18_ATA_IMAGE"
    # message before this point when it isn't, so this only re-validates the file itself.
    [[ -f "$ATA_CLONE_SOURCE" ]] || die "--clone-ata source is missing or not a regular file: $ATA_CLONE_SOURCE"
    # Record a cheap identity snapshot rather than hashing a multi-GB boot disk on every
    # launch. This is provenance, not a content proof: path + file id + size + mtime makes
    # accidental source drift visible without turning an APFS clone into an O(image-size)
    # operation. BOOT-SIG below deliberately uses the source path, not the per-run clone
    # path, so equivalent parallel arms remain comparable.
    ATA_CLONE_SOURCE_SIZE="$(stat -f %z "$ATA_CLONE_SOURCE" 2>/dev/null || true)"
    [[ "$ATA_CLONE_SOURCE_SIZE" =~ ^[0-9]+$ ]] \
        || ATA_CLONE_SOURCE_SIZE="$(stat -c %s "$ATA_CLONE_SOURCE" 2>/dev/null || true)"
    ATA_CLONE_SOURCE_MTIME="$(stat -f %m "$ATA_CLONE_SOURCE" 2>/dev/null || true)"
    [[ "$ATA_CLONE_SOURCE_MTIME" =~ ^[0-9]+$ ]] \
        || ATA_CLONE_SOURCE_MTIME="$(stat -c %Y "$ATA_CLONE_SOURCE" 2>/dev/null || true)"
    ATA_CLONE_SOURCE_FILE_ID="$(stat -f '%d:%i' "$ATA_CLONE_SOURCE" 2>/dev/null || true)"
    [[ "$ATA_CLONE_SOURCE_FILE_ID" =~ ^[0-9]+:[0-9]+$ ]] \
        || ATA_CLONE_SOURCE_FILE_ID="$(stat -c '%d:%i' "$ATA_CLONE_SOURCE" 2>/dev/null || true)"
    ATA_CLONE_PATH="$RUNDIR/ata-clone-$(basename "$ATA_CLONE_SOURCE")"
    _clone_err="$RUNDIR/ata-clone.error"
    # --dry-run stops here. Everything above is validation and a cheap stat snapshot, and it
    # all still runs: a missing or non-regular source still refuses, and ata_identity in the
    # record is the real source's identity, so BOOT-SIG is the same signature a boot would
    # sign. What is skipped is the CoW clone itself and the chmod/writable verification of
    # it — that copy exists for the emulator to read and write, and there is no emulator.
    # The method field says so in words rather than naming a clone that was never made.
    if [[ $DRY_RUN -eq 1 ]]; then
        ATA_CLONE_METHOD="dry-run-not-cloned"
        ATA_CLONE_MODE="<not created>"
        log "dry run: NOT cloning $ATA_CLONE_SOURCE; record names the would-be clone $ATA_CLONE_PATH"
    elif cp -c -- "$ATA_CLONE_SOURCE" "$ATA_CLONE_PATH" 2>"$_clone_err"; then
        ATA_CLONE_METHOD="cp-c"
    else
        rm -f "$ATA_CLONE_PATH"
        if cp --reflink=always -- "$ATA_CLONE_SOURCE" "$ATA_CLONE_PATH" 2>>"$_clone_err"; then
            ATA_CLONE_METHOD="cp-reflink-always"
        else
            rm -f "$ATA_CLONE_PATH"
            die "--clone-ata could not create a copy-on-write clone of '$ATA_CLONE_SOURCE'.
       Tried macOS 'cp -c' and GNU 'cp --reflink=always'; refusing a full copy.
       Details: $_clone_err"
        fi
    fi
    # A CoW clone INHERITS THE SOURCE'S MODE, and staged media are commonly
    # r--r--r--. The emulator does not fail on a read-only backend -- it opens it
    # read-only and boots a visibly plausible but WRONG guest: measured 2026-09-03,
    # such a run parked ~6,500 hwm early and NEVER LOADED ptch 420, i.e. it was a
    # "VM-on" arm with no VM engine in it at all. That is the most expensive kind of
    # defect this harness can have, because every downstream number looks real.
    #
    # The clone is private to this run's RUNDIR, so forcing it writable is exactly
    # what --clone-ata already promises ("private WRITABLE copy") and affects nothing
    # shared. We then VERIFY rather than trust chmod's exit status, because the whole
    # point is that an unwritable backend fails silently later: an unverified chmod
    # would just move the silent failure one step earlier.
    #
    # There is nothing to chmod or verify under --dry-run: the clone was never created.
    # This check inspects a FILE, not a config, so skipping it withholds no verdict a dry
    # run could have given — the source-mode risk it guards is realised at copy time.
    if [[ $DRY_RUN -eq 0 ]]; then
        chmod u+w -- "$ATA_CLONE_PATH" 2>/dev/null || true
        if [[ ! -w "$ATA_CLONE_PATH" ]]; then
            die "--clone-ata produced a clone that is NOT WRITABLE: $ATA_CLONE_PATH
       Source mode: $(ls -l -- "$ATA_CLONE_SOURCE" 2>/dev/null | awk '{print $1}')
       Refusing to boot. A read-only ATA backend does not error -- the emulator
       opens it read-only and the guest boots WITHOUT loading ptch 420, producing a
       VM-on arm with no VM engine. Fix the source's mode or stage a writable copy."
        fi
        ATA_CLONE_MODE="$(stat -f %Sp -- "$ATA_CLONE_PATH" 2>/dev/null \
            || stat -c %A -- "$ATA_CLONE_PATH" 2>/dev/null || echo '<unknown>')"
    fi

    # env(1) honors the last repeated assignment. Appending rather than replacing
    # preserves the caller's exact resolved config while making the launched path
    # and the provenance record unambiguous.
    ENV_EXTRA+=("NS_M18_ATA_IMAGE=$ATA_CLONE_PATH")
    log "ATA copy-on-write clone ($ATA_CLONE_METHOD, mode $ATA_CLONE_MODE, writable): $ATA_CLONE_SOURCE -> $ATA_CLONE_PATH"
fi

# ---------------------------------------------------------------------------
# Prefs generation
# ---------------------------------------------------------------------------
if [[ -n "$TEMPLATE" ]]; then
    # Copy template, copying any `disk` images into the run dir (isolation —
    # mirrors the e2e harness's pristine-per-run-disk rule). `cdrom`/`rom`
    # are read-only media and are left pointing at the shared originals.
    : > "$PREFS"
    while IFS= read -r line || [[ -n "$line" ]]; do
        # @asset:NAME@ placeholders (#361) resolve through the asset registry, so a template
        # works on any machine instead of hardcoding one person's /Users/Shared/macemu paths.
        # A line WITHOUT a placeholder passes through untouched, so a template that does not use
        # them behaves exactly as before -- that is what keeps this change non-perturbing.
        #
        # COMMENTS ARE SKIPPED: a template's own header documents the @asset:NAME@ syntax, and
        # expanding that would try to resolve an asset literally called "NAME" (it did, first try).
        while [[ "$line" != \#* && "$line" =~ @asset:([a-zA-Z0-9_-]+)@ ]]; do
            _an="${BASH_REMATCH[1]}"
            _ap="$( close_nvram_helper_fd; "$CORE_DIR/sheep" resolve "$_an" 2>/dev/null || true )"
            [[ -n "$_ap" ]] || die "template '$TEMPLATE' needs asset '$_an', which does not resolve.
       Run 'SheepShaver/tools/sheep doctor' - it reports where it looked and how to get it."
            line="${line//@asset:$_an@/$_ap}"
        done
        if [[ "$line" =~ ^disk[[:space:]]+(.+)$ ]]; then
            src="${BASH_REMATCH[1]}"
            if [[ -f "$src" ]]; then
                dst="$RUNDIR/$(basename "$src")"
                # --dry-run rewrites the line but does not copy: the copy exists so the
                # emulator gets a private image, and no emulator runs. The rewritten path
                # is what a real run would use, and boot-signature.sh tokenizes $RUNDIR out
                # of the prefs before hashing, so prefs_md5 is unaffected by the omission.
                if [[ $DRY_RUN -eq 1 ]]; then
                    log "dry run: NOT copying disk image $(basename "$src"); prefs names $dst"
                else
                    log "copying disk image $(basename "$src") into slot run dir"
                    # Try APFS clonefile (macOS) or reflink (Linux) before falling back to a full
                    # byte copy. Staging large classic disk images (e.g. 4.0 GiB macos86.dsk) with
                    # plain cp duplicates multi-gigabyte files on disk per slot boot, rapidly
                    # exhausting host free space. Clean up any partial $dst before each fallback.
                    rm -f "$dst" && cp -c "$src" "$dst" 2>/dev/null \
                        || { rm -f "$dst"; cp --reflink=auto "$src" "$dst" 2>/dev/null; } \
                        || { rm -f "$dst"; cp "$src" "$dst"; }
                fi
                echo "disk $dst" >> "$PREFS"
            else
                log "warning: disk path in template not found, kept as-is: $src"
                echo "$line" >> "$PREFS"
            fi
        else
            echo "$line" >> "$PREFS"
        fi
    done < "$TEMPLATE"
else
    # Built-in default: the standard newworld diagnostic config, ALIGNED to 9.2.1 per #160
    # (2026-07-03). The 9.2.1 installer ISO is attached so HEAVY and the QEMU oracle boot the
    # SAME System (9.0.1 ROM retained on both, the pairing QEMU validates). De-risked
    # 2026-07-02 (Nine21Derisk): attaching this cdrom is INERT at the current #101 park
    # (byte-identical terminal 0x68067ed4). NOTE: the System-RAM only becomes 9.2.1 AFTER
    # HEAVY passes #101 -- HEAVY parks before mounting the CD, so the alignment removes the
    # version variance but does not itself advance the wall. Opt back to the no-System config
    # with --prefs (e.g. a template with no cdrom line) if a boot must exclude the CD.
    # NS_SLOT_ROM / NS_SLOT_CDROM let a caller supply RESOLVED asset paths instead of these
    # hardcoded ones (`sheep boot` does exactly that, from assets.toml). They default to the
    # historical literals, so a direct ss-slot-boot.sh run is byte-identical to before. This is
    # the only way to reach these two settings: they are `rom`/`cdrom` PREFS lines, not
    # emulator env, so --env cannot carry them -- which is why staging a ROM into repo-root
    # assets/ used to have no effect on what actually got opened (#355).
    # NOTE: unquoted heredoc delimiter, so ${...} expands. Keep the body free of other
    # '$', '`' and '\' or they will be interpreted too.
    _slot_cdrom_line="cdrom ${NS_SLOT_CDROM:-/Users/Shared/macemu/Apple Mac OS 9.2.1/macos_921_ppc.iso}"
    if [[ "${NS_SLOT_NO_CDROM:-0}" == 1 ]]; then
        _slot_cdrom_line="nocdrom true"
    fi
    _gui_prefs="nogui true"
    _slot_ramsize="${NS_SLOT_RAMSIZE:-268435456}"
    # --gui-with-vnc deliberately does NOT take this block (#1701): screen/displaycolordepth/
    # nosound/hardcursor are a prefs delta, and the point of that mode is an arm comparable to
    # the plain recipe. It keeps the plain built-in default and adds only `vncserver true`
    # below -- the same one-line delta visual-park-v0227.prefs documents.
    if [[ "$GUI_MODE" -eq 1 && "$GUI_WITH_VNC" -eq 0 ]]; then
        # GUI mode: interactive SDL window prefs, vncserver omitted. (A plain run also opens an SDL
        # window; it is not headless -- #1849.)
        # nogui MUST remain true so SheepShaver bypasses the GTK prefs editor dialog and boots directly.
        # hardcursor delegates cursor rendering to SDL so Mac OS SetCursor calls update the host sprite.
        _gui_prefs="nogui true
hardcursor true
screen win/1024/768
displaycolordepth 32
nosound false"
    fi
    cat > "$PREFS" <<EOF
rom ${NS_SLOT_ROM:-/Users/Shared/macemu/2001-12-19 - Mac OS ROM 9.0.1.rom}
${_slot_cdrom_line}
bootdriver -62
ramsize ${_slot_ramsize}
${_gui_prefs}
machine newworld
EOF
fi

# `sheep boot --media` may be combined with a caller-owned prefs template (SheepStation).
# In that case the built-in NS_SLOT_CDROM line above is bypassed, but ISO media still needs
# its original CD attachment alongside the transient ATA boot wrapper. Never duplicate or
# override an explicit template choice.
if [[ -n "${NS_SLOT_MEDIA_CDROM:-}" ]] && ! grep -q '^cdrom[[:space:]]' "$PREFS"; then
    echo "cdrom $NS_SLOT_MEDIA_CDROM" >> "$PREFS"
fi

# `--gui` is authoritative over a caller's template: leaving either VNC key behind can keep the
# run on the remote surface or preserve a conflicting listener. Strip only those keys so the
# template's guest, display, input, audio, and media choices remain caller-owned.
if [[ "$GUI_MODE" -eq 1 && "$GUI_WITH_VNC" -eq 0 ]]; then
    sed -E '/^vnc(server|port)([[:space:]]|$)/d' "$PREFS" > "$PREFS.tmp"
    mv "$PREFS.tmp" "$PREFS"
else
    # `--gui-with-vnc` is authoritative the other way (#1701): the caller asked for a watchable
    # run whose capture client can still attach, so a template that omits `vncserver` -- or sets
    # it false -- must not silently produce a window with no listener. Rewrite the key rather
    # than trusting the template, then fall through to the ordinary per-slot port assignment.
    if [[ "$GUI_WITH_VNC" -eq 1 ]]; then
        # `|| true`: grep exits 1 when it prints nothing (a template that is nothing but
        # vncserver lines), and under `set -e` an AND-list that fails there would abort the
        # launch instead of writing the prefs.
        grep -v '^vncserver' "$PREFS" > "$PREFS.tmp" || true
        mv "$PREFS.tmp" "$PREFS"
        echo "vncserver true" >> "$PREFS"
    fi
    # If the template enables VNC, force the per-slot port 5900+N so concurrent slots do
    # not collide.
    if grep -q '^vncserver[[:space:]]*true' "$PREFS" && [[ "${NS_SLOT_PRESERVE_VNC_PORT:-0}" != 1 ]]; then
        VNC_PORT=$((5900 + SLOT))
        grep -v '^vncport' "$PREFS" > "$PREFS.tmp" && mv "$PREFS.tmp" "$PREFS"
        echo "vncport $VNC_PORT" >> "$PREFS"
        log "VNC enabled in template — assigned per-slot port $VNC_PORT"
    fi
fi

# NS_E2E_SOUND=1: opt-in guest audio for template-driven runs (maintainer decision
# 2026-09-29). WHY: the e2e and newworld-e2e templates pin `nosound true`, so no e2e
# run exercised the Sound Manager -> SDL path (#2170 needed a sound-on run to measure
# its flat buffer reads). Default stays silent because a sound-on boot plays through
# the host's speakers, and several agents boot this host every day. Only an exact
# "1" arms it, and only the `nosound` key is rewritten; every other template choice
# stays caller-owned. Not established: which host device plays it -- set
# SDL_AUDIODRIVER (e.g. disk or dummy) yourself for a silent sound-on run.
if [[ "${NS_E2E_SOUND:-}" == "1" ]]; then
    grep -v '^nosound' "$PREFS" > "$PREFS.tmp" || true
    mv "$PREFS.tmp" "$PREFS"
    echo "nosound false" >> "$PREFS"
    log "NS_E2E_SOUND=1: guest audio enabled (nosound false; SDL_AUDIODRIVER=${SDL_AUDIODRIVER:-<host default>})"
fi

# #3741 (maintainer decisions 2026-12-04): TEST boots default host clipboard sharing OFF.
# WHY: the macOS general pasteboard is external mutable state shared with the person at the
# Mac and with every other lane and agent on this host (#561: host clipboard contents made
# Photoshop add an EOF warning to launch; #3741: a host copy made a VM-on guest hang inside
# the GetScrap import). The emulator's own default is sharing ON (prefs_items.cpp), so a
# harness template that says nothing about it used to import whatever the host last copied.
# DELIBERATE BOUNDS, so later edits cannot silently widen this:
#   * Only a launch marked --test-boot is touched. Hands-on `sheep boot` / `make boot` keep
#     sharing ON like the app (Ken's scope decision). The marker is an explicit, recorded
#     argv flag (launch record `test_boot=`), not ambient NS_* env: the release baseline
#     refuses unrecorded ambient NS_* controls, and an inherited variable would also leak
#     into hands-on shells.
#   * Only an ABSENT key is filled, matched the way LoadPrefsFromStream reads it (column 0;
#     the emulator ignores an indented line, so it does not count as set). A template's
#     explicit `noclipboard false` and an argv `--noclipboard false` after the prefs separator
#     (the e2e-clipboard-922 lane, on its private NS_CLIPBOARD_PASTEBOARD_NAME pasteboard)
#     still win: SheepShaver applies argv after the prefs file.
#   * SheepStation launches are exempt even when a harness drives them: the app owns its prefs
#     and its product default is sharing ON. The exemption reads the EFFECTIVE value of
#     NS_CONSOLE_MANAGED (the last profile/--env/--setenv assignment, else inherited), falling
#     back to legacy NS_SILICONSHEEP_CONSOLE when NS_CONSOLE_MANAGED is unset/empty; only an
#     exact "1" counts, and an explicit NS_CONSOLE_MANAGED=0 overrides legacy =1 (#3813).
# NOT ESTABLISHED here: that any guest path is safe with sharing on. The clipboard lane
# covers sharing itself.
_ns_console="${NS_SILICONSHEEP_CONSOLE:-}"
_ns_console_managed="${NS_CONSOLE_MANAGED:-}"
for _clip_kv in ${ENV_EXTRA[@]+"${ENV_EXTRA[@]}"}; do
    if [[ "$_clip_kv" == NS_SILICONSHEEP_CONSOLE=* ]]; then _ns_console="${_clip_kv#*=}"; fi
    if [[ "$_clip_kv" == NS_CONSOLE_MANAGED=* ]]; then _ns_console_managed="${_clip_kv#*=}"; fi
done
if [[ -n "$_ns_console_managed" ]]; then
    _ns_managed_effective="$_ns_console_managed"
    _ns_managed_source="NS_CONSOLE_MANAGED=$_ns_console_managed"
else
    _ns_managed_effective="$_ns_console"
    _ns_managed_source="NS_SILICONSHEEP_CONSOLE=$_ns_console"
fi
if [[ $TEST_BOOT -eq 1 ]]; then
    if [[ "$_ns_managed_effective" == "1" ]]; then
        log "--test-boot: SheepStation launch ($_ns_managed_source); its prefs own clipboard sharing"
    elif ! grep -q '^noclipboard[[:space:]]' "$PREFS"; then
        echo "noclipboard true" >> "$PREFS"
        log "--test-boot: host clipboard sharing off (#3741); opt in with argv '--noclipboard false' or a template line"
    fi
fi

# #2642: refuse a 9.2.1-era profile on Mac OS 9.2.2 media.
# WHY (technical): a profile whose own EXPECT= declares `[SYSV] osVersion=0x0921` is a 9.2.1
# recipe -- heavy-ata-aim-addbus and its heavy-finder/newworld-e2e children. Those recipes
# predate the NK-window split (#2090) and the product hybrid VM policy (#2353). On an
# installed 9.2.2 disk they hang before [SYSV] inside the NK window (#2642, R0/R3/R4) or
# boot into the failed-VM state (#1897), and agents kept reusing copied evidence rigs that
# do exactly this. WHY (plain): such a run cannot pass and its failure looks like a real
# guest bug, so it costs an investigation and returns VOID. Refuse it before boot.
# HOW MEDIA IS IDENTIFIED: ss-media-release.py, read-only -- the prefs `rom` file is the
# registered v02.28 ROM, or a disk/ISO's blessed System Folder holds a v02.28 ROM (the
# reader `sheep boot --system` uses). v02.28 is carried only by universal 9.2.2 media.
# DELIBERATE LIMITS: the trigger is the profile's DECLARED System, not its chain, so
# newworld-audio and newworld-e2e-v0228 (which inherit heavy-ata-aim-addbus but declare
# 0x0922) and heavy-finder-v0227-vmon (declares nothing) are untouched; a CLI --expect does
# not move the trigger either way. Media the helper cannot classify (unblessed volume,
# /dev/fd/N, unreadable) is NOT refused -- the guard fails open, so it never blocks a
# launch it does not understand. It does not establish that a launch it lets through is a
# coherent 9.2.2 configuration. Escape: NS_ALLOW_STALE_PROFILE=1 in the caller's own
# environment (wrapper-only; never passed to the emulator) for deliberate research such as
# #2642's single-variable arms.
if [[ "$PROFILE_EXPECT_RAW" == *"[SYSV] osVersion=0x0921"* && "${NS_ALLOW_STALE_PROFILE:-0}" != 1 ]]; then
    _stale_args=()
    while IFS= read -r _sl; do
        if [[ "$_sl" =~ ^rom[[:space:]]+(.+)$ ]]; then
            _stale_args+=(--rom "${BASH_REMATCH[1]}")
        elif [[ "$_sl" =~ ^(disk|cdrom)[[:space:]]+(.+)$ ]]; then
            _stale_args+=(--media "${BASH_REMATCH[2]}")
        fi
    done < "$PREFS"
    [[ -n "${ATA_CLONE_SOURCE:-}" ]] && _stale_args+=(--media "$ATA_CLONE_SOURCE")
    _stale_atapi="$(_resolve_ns_env_var NS_M18_ATAPI_IMAGE)"
    [[ -n "$_stale_atapi" ]] && _stale_args+=(--media "$_stale_atapi")
    _stale_hits=""
    if [[ ${#_stale_args[@]} -gt 0 ]]; then
        # Fail open on a helper failure (missing python, import error): see DELIBERATE LIMITS.
        _stale_hits="$( close_nvram_helper_fd; python3 "$SCRIPT_DIR/diagnostics/ss-media-release.py" "${_stale_args[@]}" 2>/dev/null || true )"
    fi
    if [[ -n "$_stale_hits" ]]; then
        die "profile '${PROFILE_NAME:-<none>}' is a Mac OS 9.2.1 recipe, but this launch boots Mac OS 9.2.2 media (#2642).
       The profile declares [SYSV] osVersion=0x0921 (chain: ${PROFILE_CHAIN[*]:-<none>}). It predates
       the NK-window split and the product VM policy, so an installed 9.2.2 disk hangs before
       [SYSV] or boots into the failed-VM state (#1897): a VOID run that looks like a guest bug.
       9.2.2 media found:
$(printf '%s\n' "$_stale_hits" | awk -F'\t' '{print "         " $2 " " $3 "  (" $4 ")"}')
       Use instead:
         installed 9.2.2 disk:  SheepShaver/tools/sheep boot --system <disk.dsk>
         install from the ISO:  make -C SheepShaver e2e-newworld-native-install  (installer
                                profile newworld-native-atapi-922[-v0228]; see docs/TESTING.md)
       Copied evidence rigs in the dumps root (NS_DUMPS_DIR) carry this profile; do not reuse them.
       Deliberate research on this pairing: rerun with NS_ALLOW_STALE_PROFILE=1 in the environment."
    fi
fi

# ---------------------------------------------------------------------------
# Launch
# ---------------------------------------------------------------------------
# HOME=<rundir>: on macOS the emulator writes NVRAM to $HOME/.sheepshaver_nvram
# regardless of --config (xpram_unix.cpp non-__linux__ branch), and a periodic
# watchdog thread saves it — the ONE remaining shared-write artifact between
# concurrent instances. Redirecting HOME puts it per-slot. Override with
# --env HOME=... if a template needs the real home dir.
# UNSET= must be able to drop the WRAPPER'S OWN presets, not just the profile's ENV=
# (#481). Before this, a profile could not opt out of ENV_DEFAULTS_CONST at all -- and one of
# those presets, NS_ROM_LENIENT=1, is a NewWorld-ROM-PORTING diagnostic that broke the Mac OS
# 8.6 boot (it suppresses patch aborts, and the guest then branched to PC=0). "Every boot gets
# this gate and no profile may refuse it" is not a defensible default. ENV_DEFAULTS itself
# (UNSET= filter + the #838 OldWorld auto-drop) was already computed above, right after the
# template was resolved, so --print-resolved cannot drift from what launches here.
ENV_DEFAULTS+=("HOME=$RUNDIR")
# #3499: direct JIT trace-ring dumps into this run's private RUNDIR when unset so
# concurrent shared-host slot boots cannot clobber each other's /tmp/ns_jit_ring.txt.
# An explicit inherited NS_JIT_RING_DUMP_PATH or later --env token still wins.
if [[ -z "${NS_JIT_RING_DUMP_PATH:-}" ]]; then
    ENV_DEFAULTS+=("NS_JIT_RING_DUMP_PATH=$RINGLOG")
else
    ENV_DEFAULTS+=("NS_JIT_RING_DUMP_PATH=$NS_JIT_RING_DUMP_PATH")
fi
ENV_ALL=("${ENV_DEFAULTS[@]}")
for kv in "${ENV_EXTRA[@]:-}"; do
    [[ -n "$kv" ]] && ENV_ALL+=("$kv")     # later entries override earlier ones in env(1)
done
# Wrapper defaults (NS_TIME_SCALE=1, HOME=...) and a late --clone-ata NS_M18_ATA_IMAGE
# re-introduce repeats after the ENV_EXTRA collapse above; collapse once more so the
# recorded env= is the env that runs, one value per key.
dedupe_env_last_wins ENV_ALL
[[ $FORCE_JIT_DIAG_LOG -eq 1 ]] && ENV_ALL+=("NS_JIT_DIAG_LOG=$DIAGLOG")
# Window title (#849): the slot number is only known here, so the '<slot>' placeholder
# resolved above is filled in now. Appended AFTER ENV_EXTRA purely for locality — the
# suppression check above guarantees no caller token is being overwritten.
if [[ -n "$WINDOW_TITLE_TEMPLATE" ]]; then
    ENV_ALL+=("NS_WINDOW_TITLE=${WINDOW_TITLE_TEMPLATE/<slot>/$SLOT}")
fi

LEASE_START="$(date +%s)"
cat > "$LEASE" <<EOF
dry_run=$DRY_RUN
slot=$SLOT
label=$LABEL
wrapper_pid=$$
start=$LEASE_START
start_human=$(date '+%Y-%m-%d %H:%M:%S')
rundir=$RUNDIR
binary=$BINARY
timeout=$TIMEOUT
ata_clone_source=${ATA_CLONE_SOURCE:-}
ata_clone_path=${ATA_CLONE_PATH:-}
ata_clone_method=${ATA_CLONE_METHOD:-}
ata_clone_source_size=${ATA_CLONE_SOURCE_SIZE:-}
ata_clone_source_mtime=${ATA_CLONE_SOURCE_MTIME:-}
ata_clone_source_file_id=${ATA_CLONE_SOURCE_FILE_ID:-}
host_exclusive=$HOST_EXCLUSIVE_STATE
env=${ENV_ALL[*]}
EOF
if [[ "${NS_SLOT_INSTALL_CLAIM:-}" =~ ^[0-9a-f]{32}$ ]]; then
    # sheep publishes this token only after checking the inherited bundle and
    # writable-disk descriptors. The journey also binds live process ancestry.
    printf 'install_claim=%s\n' "$NS_SLOT_INSTALL_CLAIM" >> "$LEASE"
fi

# Per-run launch record (RUNDIR/launch). The per-SLOT lease gets OVERWRITTEN by the next
# boot that reuses the slot, so the lease's env= is not durable provenance. This file lives
# in the per-run dir alongside boot.log and pins exactly what was launched: the profile
# (if any), the FULL resolved env, timeout, binary, and the source-tree commit. This closes
# the per-run traceability gap (a wrong-config boot used to take hours to reconstruct).
#
# FIRST LINE is `dry_run=0|1` (#1362). A --dry-run record is byte-for-byte the same shape as
# a boot's, which is what makes it a useful test surface — and exactly why it must announce
# itself before anything else: an archived dry-run record read as a boot receipt would be a
# provenance forgery, the failure mode this whole file exists to prevent. `0` is written
# explicitly rather than omitted so a reader gets an ANSWER, not an absence to interpret.
{
    echo "dry_run=$DRY_RUN"
    echo "profile=${PROFILE_NAME:-<none>}"
    echo "label=$LABEL"
    echo "timeout=$TIMEOUT"
    echo "binary=$BINARY"
    echo "prefs=$PREFS"
    echo "test_boot=$TEST_BOOT"
    [[ $TESTBENCH -eq 0 ]] || echo "testbench_nonce=${TESTBENCH_NONCE:-}"
    echo "ata_clone_source=${ATA_CLONE_SOURCE:-}"
    echo "ata_clone_path=${ATA_CLONE_PATH:-}"
    echo "ata_clone_method=${ATA_CLONE_METHOD:-}"
    echo "ata_clone_source_size=${ATA_CLONE_SOURCE_SIZE:-}"
    echo "ata_clone_source_mtime=${ATA_CLONE_SOURCE_MTIME:-}"
    echo "ata_clone_source_file_id=${ATA_CLONE_SOURCE_FILE_ID:-}"
    echo "ata_identity=${ATA_CANONICAL_IDENTITY:-}"
    echo "host_exclusive=$HOST_EXCLUSIVE_STATE"
    # #2556: outside a checkout, or with only the CLT stub git, record why and run no git.
    _git_skip="$(_ns_git_skip_reason "$SCRIPT_DIR")"
    if [[ -n "$_git_skip" ]]; then
        echo "git_head=unknown($_git_skip)"
        echo "git_dirty=unknown($_git_skip)"
    else
        echo "git_head=$(cd "$SCRIPT_DIR" && git rev-parse HEAD 2>/dev/null || echo unknown)"
        # git_head ALONE mis-attributes a run (#1357, from #1351): two of the three boots
        # behind #1340's published census number ran at git_head=fe9035a15 -- the commit
        # BEFORE the patch they were measuring -- with that patch applied and uncommitted.
        # The receipt named a commit that does not contain the code that ran, and nothing
        # said so. These lines say so. `git_dirty_hash` fingerprints the uncommitted delta
        # (tracked diff PLUS the porcelain status, so a new untracked source file counts too),
        # so two dirty runs can be told apart; `src_tree_hash=`, appended below by
        # boot-signature.sh, is the field that identifies the SOURCE that actually ran.
        _dirty_porcelain="$( (cd "$SCRIPT_DIR" && git status --porcelain 2>/dev/null) || true)"
        if [[ -z "$_dirty_porcelain" ]]; then
            echo "git_dirty=no"
        else
            echo "git_dirty=yes"
            echo "git_dirty_files=$(printf '%s\n' "$_dirty_porcelain" | wc -l | tr -d ' ')"
            echo "git_dirty_hash=$(printf '%s\n%s' "$_dirty_porcelain" \
                "$( (cd "$SCRIPT_DIR" && git diff HEAD 2>/dev/null) || true)" \
                | { md5 -q 2>/dev/null || md5sum 2>/dev/null | awk '{print $1}'; } | cut -c1-12)"
        fi
    fi
    echo "env=${ENV_ALL[*]}"
    printf 'args='
    if [[ ${#EXTRA_ARGS[@]} -gt 0 ]]; then
        printf '%q ' "${EXTRA_ARGS[@]}"
    fi
    printf '\n'
} > "$RUNDIR/launch" 2>/dev/null || true

# Boot provenance SIGNATURE (build + rom + behavioral flags + prefs) — the
# "are we booting the same thing?" gate. Excludes read-only diagnostic probes, so two
# boots with the same behavioral config but different NS_M18_REACH/probe args share a SIG.
# A differing SIG between two runs that "should" match is the first thing to check.
if [[ -x "$SCRIPT_DIR/diagnostics/boot-signature.sh" ]]; then
    # A direct --clone-ata has no higher-level asset name, but its resolved source and
    # launch-time stat snapshot are stable. Never identify the clone by its run-local path.
    if [[ -z "$ATA_CANONICAL_IDENTITY" && -n "$ATA_CLONE_SOURCE" ]]; then
        ATA_CANONICAL_IDENTITY="source:$ATA_CLONE_SOURCE:size=${ATA_CLONE_SOURCE_SIZE:-unknown}:mtime=${ATA_CLONE_SOURCE_MTIME:-unknown}:file=${ATA_CLONE_SOURCE_FILE_ID:-unknown}"
        echo "ata_identity=$ATA_CANONICAL_IDENTITY" >> "$RUNDIR/launch"
    fi
    BOOT_SIG_ARGS=(--binary "$BINARY" --prefs "$PREFS" --run-dir "$RUNDIR")
    [[ -n "$ATA_CANONICAL_IDENTITY" ]] && BOOT_SIG_ARGS+=(--ata-identity "$ATA_CANONICAL_IDENTITY")
    for kv in "${ENV_ALL[@]}"; do BOOT_SIG_ARGS+=(--env-item "$kv"); done
    BOOT_SIG_REPORT="$( close_nvram_helper_fd; "$SCRIPT_DIR/diagnostics/boot-signature.sh" "${BOOT_SIG_ARGS[@]}" 2>/dev/null )"
    BOOT_SIG="$(printf '%s\n' "$BOOT_SIG_REPORT" | awk -F= '/^\[BOOT-SIG\]=/{print $2}')"
    if [[ -n "$BOOT_SIG" ]]; then
        while IFS= read -r _component; do
            printf '%s\n' "${_component#\[BOOT-SIG-COMPONENT\] }" >> "$RUNDIR/launch"
        done < <(printf '%s\n' "$BOOT_SIG_REPORT" | grep '^\[BOOT-SIG-COMPONENT\] ' || true)
        echo "boot_sig=$BOOT_SIG" >> "$RUNDIR/launch"
        log "[BOOT-SIG]=$BOOT_SIG (launch-time build+rom+flags+prefs+ATA identity; excludes read-only probes/isolation paths)"
    fi
fi

# Echo the caller-supplied env (esp. the NS_M18_* gate config) so a mis-typed or
# silently-dropped gate is visible at launch — not discovered hours later in a wrong
# measurement. (See the 2026-06-17 ';'-vs-space --env trap.)
if [[ -n "${ENV_EXTRA[*]:-}" ]]; then
    log "caller env: ${ENV_EXTRA[*]}"
fi

# --dry-run terminates HERE (#1362): the record, its prefs and its BOOT-SIG are written,
# and the next statement is the one that would start an emulator. Placed after the
# boot-signature block so a dry run exercises the ENTIRE record-producing path, including
# the src_tree_hash / src_tree_from / instr_env_hash fields #1357 added, rather than a
# shortened imitation of it. No lock was taken, so there is nothing to release.
# Taken here, not at the real launch line, so --dry-run exercises the same record path.
# The gap to the actual exec is the custody/identity checks below (seconds, not minutes).
record_host_conditions before

if [[ $DRY_RUN -eq 1 ]]; then
    echo "DRY_RUN=1 SLOT=$SLOT RUNDIR=$RUNDIR LAUNCH=$RUNDIR/launch PREFS=$PREFS LEASE=$LEASE"
    log "dry run complete — nothing was launched and no slot was held"
    exit 0
fi
# #1516 custody uses a fixed producer, not a caller-provided shell hook.  The wrapper
# alone knows this run's allocated RUNDIR and generated prefs, so it invokes the producer
# only after writing launch/BOOT-SIG and immediately before the child starts.
if [[ -n "$CHRP_TRANSITION_PRE_IDENTITY" ]]; then
    if [[ -z "$CHRP_TRANSITION_ELF" ]]; then
        echo "ss-slot-boot: --chrp-transition-pre-identity requires --chrp-transition-elf" >&2
        release_slot "preexec-identity-refused"
        exit 2
    fi
    CHRP_ROM_SCAN="$(awk '/^[[:space:]]*rom[[:space:]]+/ {sub(/^[[:space:]]*rom[[:space:]]+/, ""); if (++n == 1) first=$0} END {printf "%d:%s", n, first}' "$PREFS")"
    CHRP_ROM_COUNT="${CHRP_ROM_SCAN%%:*}"
    CHRP_ROM="${CHRP_ROM_SCAN#*:}"
    if [[ "$CHRP_ROM_COUNT" != 1 || -z "$CHRP_ROM" ]] || ! ( close_nvram_helper_fd; exec python3 "$SCRIPT_DIR/diagnostics/chrp-transition-custody.py" \
        --run-dir "$RUNDIR" --emit-identity "$CHRP_TRANSITION_PRE_IDENTITY" --phase pre-launch \
        --source-root "$(cd "$SCRIPT_DIR/../.." && pwd)" --binary "$BINARY" --rom "$CHRP_ROM" \
        --elf "$CHRP_TRANSITION_ELF" --prefs "$PREFS" ); then
        echo "ss-slot-boot: CHRP pre-exec identity failed; emulator was not launched" >&2
        release_slot "preexec-identity-failed"
        exit 2
    fi
fi
# These measurement-hygiene reminders belong to diagnostic runs. A product profile that
# refuses the harness's JIT sink is also declaring an ordinary launch, where deep-probe
# advice is noise in the frontend log rather than actionable user guidance.
if [[ $FORCE_JIT_DIAG_LOG -eq 1 ]]; then
    log "tips: 1) confirm '[S2B-FORGE-BYPASS] … NK_SUPERVISOR gate=1' in the log before trusting a three-gate result."
    log "tips: 2) probe silent? NK cold-init runs in PPC_DECODE_CACHE — NS_PROBE_PC + interp hooks are BLIND there."
    log "tips:    use NS_M18_DECODE_TRACE=0xPC (it self-reports LIVE/dead so a silent result can't be misread)."
    log "tips: 3) KDP cell addresses: tools/kdp-layout.py --sdr1 0x… (avoids the HTAB-vs-KDP 0x2000 base error)."
    log "tips:    NS_M18_PAGED_READ len is DECIMAL words. Docs: SheepShaver/docs/DIAGNOSTICS.md 'probe blindness'."
fi

# NVRAM_TRANSITION_FD was validated and close_nvram_helper_fd defined immediately after
# option parsing above so pre-launch helpers cannot inherit the lock descriptor.
# NS_SLOT_STREAM_BOOTLOG follower (#2965, #3085). WHY (technical): the follower used to be
# `tail -f`, killed the instant the emulator exited, which silently lost trailing bytes.
# A later pure-Bash loop (`dd`/`wc`/`sleep` with `trap USR2` + `wait`) hit a native macOS
# `/bin/bash` 3.2.57 bug (#3085): `wait_builtin` increments `interrupt_immediately` before
# `_sigsetjmp(wait_intr_buf, 1)`, so an async `SIGUSR2` entering `trap_handler` invokes
# `siglongjmp(wait_intr_buf, 1)` onto a stale/half-written buffer (`SIGBUS`, RC=138).
# Plain terms: after the emulator exits we let the follower finish copying what the
# emulator wrote, then stop it; we only kill it if a stalled reader blocks output.
# Implementation: `follow_bootlog` execs a self-contained `python3 -I -S` process directly
# in the subshell (so `LOG_FOLLOW_PID` receives `SIGUSR2`/`SIGTERM` directly, with no
# intermediate bash parent and no child copier/sleeper processes to orphan). It holds an
# open FD on `boot.log`, copies raw bytes to fd 1 (caller's stderr), and sleeps on
# `select` over a non-blocking `signal.set_wakeup_fd` self-pipe. `SIGUSR2` wakes `select`
# immediately (and retries any blocked `os.write` via PEP 475 without abandoning the copy);
# `SIGTERM` (and non-ignored `SIGINT`) exits 0 immediately even if blocked on a full pipe;
# owner-PID disappearance exits 0 so a SIGKILLed wrapper never leaves a pipe holder behind.
# Deliberate limits: copy is by byte count (exact for append-only logs); best-effort
# streaming always exits 0 on I/O errors while `boot.log` stays authoritative.
FOLLOW_POLL_S=0.5
follow_bootlog() {  # $1 = log, $2 = stop file (holds the final size once the emulator exited)
    exec python3 -I -S -c '
import errno, os, select, signal, sys, time

def _on_usr2(_signum, _frame):
    pass

def _on_term(_signum, _frame):
    os._exit(0)

def _owner_alive(pid):
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    except OSError:
        return False

def _drain_pipe(fd):
    for _ in range(64):
        try:
            if not os.read(fd, 4096):
                return
        except BlockingIOError:
            return
        except OSError as exc:
            if exc.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
                return
            return

def _write_all(fd, data):
    view = memoryview(data)
    written = 0
    total = len(view)
    while written < total:
        try:
            n = os.write(fd, view[written:])
        except BlockingIOError:
            select.select([], [fd], [])
            continue
        except OSError as exc:
            if exc.errno in (errno.EAGAIN, errno.EWOULDBLOCK):
                select.select([], [fd], [])
                continue
            raise
        if n <= 0:
            raise BrokenPipeError()
        written += n

def _read_stop(path):
    try:
        with open(path, "rb") as sf:
            raw = sf.read(64).strip()
        return True, (int(raw) if raw.isdigit() else None)
    except FileNotFoundError:
        return False, None
    except OSError:
        return os.path.isfile(path), None

def main():
    signal.signal(signal.SIGTERM, _on_term)
    if signal.getsignal(signal.SIGINT) != signal.SIG_IGN:
        signal.signal(signal.SIGINT, _on_term)

    log_path = sys.argv[1]
    stop_path = sys.argv[2]
    try:
        owner_pid = int(sys.argv[3])
    except ValueError:
        owner_pid = 0
    try:
        poll_s = float(sys.argv[4])
    except ValueError:
        poll_s = 0.5
    if not (0.0 < poll_s < 3600.0):
        poll_s = 0.5

    wake_r, wake_w = os.pipe()
    os.set_blocking(wake_r, False)
    os.set_blocking(wake_w, False)
    signal.set_wakeup_fd(wake_w, warn_on_full_buffer=False)
    signal.signal(signal.SIGUSR2, _on_usr2)

    # boot.log is created by the emulator redirection, which may not have happened yet.
    log_fd = None
    open_deadline = time.monotonic() + 2.0
    while True:
        _drain_pipe(wake_r)
        if owner_pid > 0 and not _owner_alive(owner_pid):
            return 0
        try:
            log_fd = os.open(log_path, os.O_RDONLY)
            break
        except OSError:
            pass
        stop_seen, _ = _read_stop(stop_path)
        if stop_seen:
            try:
                log_fd = os.open(log_path, os.O_RDONLY)
                break
            except OSError:
                return 0
        rem = open_deadline - time.monotonic()
        if rem <= 0:
            return 0
        select.select([wake_r], [], [], min(0.05, rem))

    pos = 0
    chunk_max = 65536
    while True:
        _drain_pipe(wake_r)
        if owner_pid > 0 and not _owner_alive(owner_pid):
            return 0
        stop_seen, limit = _read_stop(stop_path)
        if limit is not None:
            size = limit
        else:
            try:
                size = os.fstat(log_fd).st_size
            except OSError:
                size = pos
        if size > pos:
            to_read = min(size - pos, chunk_max)
            try:
                data = os.read(log_fd, to_read)
            except OSError:
                data = b""
            if data:
                _write_all(1, data)
                pos += len(data)
                continue
            if stop_seen:
                return 0
        if stop_seen:
            return 0
        select.select([wake_r], [], [], poll_s)

try:
    os._exit(main())
except (BrokenPipeError, KeyboardInterrupt, OSError):
    os._exit(0)
' "$1" "$2" "$$" "${FOLLOW_POLL_S:-0.5}"
}

# Let the follower catch up to the log's size at emulator exit, then stop it. Bounded by a
# SECONDS deadline, not a tick count, so load cannot stretch it: it waits at most
# FOLLOW_DRAIN_S (2) seconds plus one 0.1 s poll (SECONDS is whole seconds, so the wait
# is between 1 and 2 s when the follower is stuck), then kills the follower exactly as
# before. A follower blocked writing to a stalled reader can therefore delay teardown and
# lease release by no more than that. No-op, with no delay and no process started, when
# streaming is off (no follower exists).
FOLLOW_DRAIN_S=2
drain_log_follower() {
    [[ -n "$LOG_FOLLOW_PID" ]] || return 0
    local final end
    final=$(wc -c < "$BOOTLOG" 2>/dev/null) || final=0
    final=${final//[[:space:]]/}
    [[ "$final" =~ ^[0-9]+$ ]] || final=0
    # Write-then-rename so the follower never reads a half-written number.
    { printf '%s\n' "$final" > "$FOLLOW_STOP.tmp" && mv -f "$FOLLOW_STOP.tmp" "$FOLLOW_STOP"; } 2>/dev/null || true
    kill -USR2 "$LOG_FOLLOW_PID" 2>/dev/null || true
    end=$(( SECONDS + FOLLOW_DRAIN_S ))
    while kill -0 "$LOG_FOLLOW_PID" 2>/dev/null && (( SECONDS < end )); do
        sleep 0.1
    done
    kill "$LOG_FOLLOW_PID" 2>/dev/null || true
    wait "$LOG_FOLLOW_PID" 2>/dev/null || true
}

if [[ $GUI_MODE -eq 1 && $GUI_WITH_VNC -eq 0 ]]; then
    log "GUI mode: SDL window will open; Ctrl+F5 releases mouse. Close window to end session."
elif [[ $GUI_WITH_VNC -eq 1 ]]; then
    log "GUI+VNC mode (#1701): VNC kept on port ${VNC_PORT:-5900+slot} AND an SDL window requested."
    log "GUI+VNC mode: window + VNC client observed together (#1849, one run); report a failure on #1701."
    # #173 removed the engine VNC server; vncserver/vncport are retired prefs the emulator loads
    # and ignores. The flag still selects "window without --gui's interactive prefs", so it is
    # kept, but nothing listens on the port: say so rather than let a capture client wait on it.
    log "WARNING: --gui-with-vnc is deprecated: the engine VNC server was removed (#173); no VNC client can attach. Capture via the native console transport."
fi
log "launching (timeout=${TIMEOUT}s label=$LABEL) → $BOOTLOG"
RUN_START_EPOCH="$(date +%s)"   # lower bound for crash-report matching (below)
# A read/write FIFO keeps timed read open without a writer or a child sleep. Prepare
# it before the emulator starts, so setup failure cannot leave an untimed guest.
WD_TIMER_FD=""
close_watchdog_timer_fd() {
    if [[ -n "$WD_TIMER_FD" ]]; then
        eval "exec $WD_TIMER_FD>&-"
        WD_TIMER_FD=""
    fi
}
if [[ "$TIMEOUT" -gt 0 ]]; then
    # Preserve inherited descriptors, including pipes and unlinked files whose
    # /dev/fd links do not name an existing path. No bytes are read or written.
    # eval receives only a bounded numeric FD; its path expands quoted inside it.
    [[ -d /dev/fd ]] || die "watchdog timer needs /dev/fd descriptor inspection"
    for (( wd_fd = 10; wd_fd < 64; wd_fd++ )); do
        if [[ ! -e "/dev/fd/$wd_fd" && ! -L "/dev/fd/$wd_fd" ]]; then
            WD_TIMER_FD=$wd_fd
            break
        fi
    done
    [[ -n "$WD_TIMER_FD" ]] || die "no unused watchdog timer descriptor"
    mkfifo "$RUNDIR/.watchdog-timer"
    WD_TIMER_PATH="$RUNDIR/.watchdog-timer"
    eval "exec $WD_TIMER_FD<>\"\$WD_TIMER_PATH\""
    rm "$RUNDIR/.watchdog-timer"
fi
(
    close_watchdog_timer_fd
    exec env "${ENV_ALL[@]}" "$BINARY" --config "$PREFS" ${EXTRA_ARGS[@]+"${EXTRA_ARGS[@]}"}
) > "$BOOTLOG" 2>&1 &
EMU_PID=$!
# #84: only the engine subshell holds the inherited NVRAM transition FD across exec;
# drop the wrapper's own copy right after fork so neither ss-slot-boot.sh nor any
# post-launch helper/drain can retain .storage.lock after the engine exits.
close_nvram_helper_fd
echo "emu_pid=$EMU_PID" >> "$LEASE"
# #2246: the emulator's OWN start time, recorded at the fork. A pid alone cannot name a
# process: leases persist, and a stale lease's pid is eventually reused, possibly by
# another SheepShaver (an e2e run, another agent's boot) that passes any name check.
# Readers (ss-reap.sh's kill path, `sheep runs`) reject a live process more than 5 s
# YOUNGER than now - emu_start: a reused pid always started later.
echo "emu_start=$(date +%s)" >> "$LEASE"

# GUI clients already parse child stderr for [SYSV]/[READY]/heartbeat signals. Stream the
# slot-owned boot log there on request while keeping the durable file authoritative.
if [[ "${NS_SLOT_STREAM_BOOTLOG:-0}" == 1 ]]; then
    FOLLOW_STOP="$RUNDIR/.follow-until"
    # Ignored (not default) across the fork, so an early drain's SIGUSR2 cannot kill the
    # subshell before follow_bootlog installs its own handler; restored right after.
    trap '' USR2
    ( close_watchdog_timer_fd; close_nvram_helper_fd; follow_bootlog "$BOOTLOG" "$FOLLOW_STOP" ) >&2 &
    LOG_FOLLOW_PID=$!
    trap - USR2
fi

# ---------------------------------------------------------------------------
# Watchdog: SIGTERM at timeout (NOT SIGKILL — NS_TERM_DUMP's atexit dumps must
# fire), SIGKILL only after the grace period. Pure bash; no GNU timeout needed.
# ---------------------------------------------------------------------------
TIMED_OUT=0
TIMEOUT_SENTINEL="$RUNDIR/.timeout-fired"
# Watchdog teardown (#1894, #3070). A child sleep can outlive the watchdog, hold
# caller stderr, then become a zombie. Timed read is a Bash builtin: deadline and
# grace pauses have no child PID to signal, even just after the pause completes.
# TERM interrupts the read and exits; descriptor close supplies the whole cleanup.
# This changes neither emulator grace/status nor the other grace-loop callers.
# stdout stays /dev/null; stderr keeps sentinel errors visible to the caller.
if [[ "$TIMEOUT" -gt 0 ]]; then
    (
        close_nvram_helper_fd
        watchdog_pause() {
            read -r -t "$1" -u "$WD_TIMER_FD" WD_TICK || true
        }
        trap 'exit 0' TERM
        : > "$RUNDIR/.watchdog-ready"
        watchdog_pause "$TIMEOUT"
        if kill -0 "$EMU_PID" 2>/dev/null; then
            # Record provenance before signalling. The parent must not infer a
            # timeout from watchdog-process liveness: the emulator can wake
            # wait(1) while this subprocess is still draining its TERM dump.
            # Do not signal unless durable provenance was recorded. A failed
            # mkdir exits this watchdog under set -e instead of permitting a
            # false TIMED_OUT=0 verdict.
            mkdir "$TIMEOUT_SENTINEL"
            kill -TERM "$EMU_PID" 2>/dev/null || true
            # Poll exact-PID exit before SIGKILL so the park-time atexit dumps have
            # their configured window to flush without allowing a stalled child
            # to outlive the wrapper indefinitely.
            wait_for_dump_or_exit "$EMU_PID" watchdog_pause \
                || kill -KILL "$EMU_PID" 2>/dev/null || true
        fi
    ) >/dev/null &
    WATCHDOG_PID=$!
    close_watchdog_timer_fd
fi

# ---------------------------------------------------------------------------
# --stop-after-ready (opt-in, default OFF; 2026-11-12). WHY (plain): plain product boots
# reach the Finder in 30-50 s and then idled, holding a slot and boot token, until --timeout;
# on 2026-11-12 two such runs held ~10 min each for nothing, and the product profile has no
# NS_TERM_DUMP, so the watchdog's SIGTERM also lost every atexit report. WHY (technical): a
# guest Shut Down exits through OP_POWEROFF -> main-thread Quit() -> exit(0), which runs the
# whole atexit chain with or without NS_TERM_DUMP. The request is the e2e runners' SIGUSR1
# (the emulator owns the Power key + dialog confirmation) sent by sse2e/shutdown_wait.py's
# CLI, which also records the in-band progress it saw.
# HAZARD, why the guards exist: the emulator's Shut Down path presses Return on whatever
# visible dialog has a default button (emul_op.cpp); it does not check the title. So the
# request is sent ONLY at [READY] (no arbitrary marker) and only while the latest [APP] or
# [READY] state is frontApp='Finder' modal=0; otherwise SHUTDOWN=n/a with STOP_REASON. The
# lifecycle runners also quit Setup Assistant and check modal_alert; this does neither.
# Deliberate limits: one request, a fixed bound (no progress extension), and a timeout falls
# back to the watchdog path verbatim (TIMEOUT_SENTINEL + TERM + grace/KILL), so TIMED_OUT=1
# and EXIT is scored as a watchdog end (one of two measured fallbacks exited 138, unexplained;
# README-slots). It does not establish that the guest is healthy.
STOP_PID=""
STOP_REQUESTED="$RUNDIR/.stop-requested"
STOP_FALLBACK="$RUNDIR/.stop-fallback"
STOP_NA_REASON="$RUNDIR/.stop-na-reason"
if [[ -n "$STOP_AFTER" ]]; then
    (
        close_nvram_helper_fd
        # grep -q exits at the first match and its writers then die of SIGPIPE; under the
        # wrapper's pipefail that would make a FOUND marker read as not found.
        set +o pipefail
        # TERM (the wrapper's kill after exit, or on_signal) must also stop the python
        # waiter: killing this subshell alone leaves it orphaned (ppid 1) until its bound.
        STOP_CHILD=""
        trap '[[ -n "$STOP_CHILD" ]] && kill "$STOP_CHILD" 2>/dev/null; exit 0' TERM
        na() { echo "$1" > "$STOP_NA_REASON"; exit 0; }
        # Scan only bytes appended since the last look (boot logs can be GB-sized); the
        # overlap of one marker length catches a marker split across two reads.
        off=0
        while :; do
            size="$(wc -c < "$BOOTLOG" 2>/dev/null | tr -d ' ')"; size="${size:-0}"
            if (( size > off )); then
                start=$(( off > ${#STOP_AFTER} ? off - ${#STOP_AFTER} : 0 ))
                tail -c +"$((start + 1))" "$BOOTLOG" 2>/dev/null | head -c "$((size - start))" \
                    | grep -qF -- "$STOP_AFTER" && break
                off=$size
            fi
            kill -0 "$EMU_PID" 2>/dev/null || na marker-not-seen
            sleep 1
        done
        for ((i = 0; i < STOP_SETTLE; i++)); do
            kill -0 "$EMU_PID" 2>/dev/null || na exited-during-settle; sleep 1
        done
        kill -0 "$EMU_PID" 2>/dev/null || na exited-during-settle
        front="$(grep -aE "^\[(APP|READY)\] " "$BOOTLOG" 2>/dev/null | tail -1)"
        [[ "$front" == *"frontApp='Finder'"* && "$front" == *" modal=0 "* ]] \
            || na front-not-finder-or-modal
        date +%s > "$STOP_REQUESTED"
        python3 -I "$SCRIPT_DIR/../e2e/sse2e/shutdown_wait.py" --pid "$EMU_PID" \
            --log "$BOOTLOG" --base "$STOP_SHUTDOWN_WAIT" > "$RUNDIR/shutdown-wait.json" 2>&1 &
        STOP_CHILD=$!
        wait "$STOP_CHILD" || true   # exit 1 = still running at the bound; judged by kill -0
        STOP_CHILD=""
        if kill -0 "$EMU_PID" 2>/dev/null; then
            mkdir -p "$STOP_FALLBACK" "$TIMEOUT_SENTINEL"
            kill -TERM "$EMU_PID" 2>/dev/null || true
            wait_for_dump_or_exit "$EMU_PID" || kill -KILL "$EMU_PID" 2>/dev/null || true
        fi
    ) >/dev/null &
    STOP_PID=$!
fi

set +e
# A trapped signal (the HUP/USR1 pass-throughs above) interrupts `wait`, so wait once
# unconditionally -- which also guarantees EXIT_STATUS is assigned even if the emulator
# has already exited and been reaped (`set -u` is on; an unset EXIT_STATUS would abort
# the wrapper before it prints the SLOT=/EXIT=/LOG= line every caller parses) -- then
# resume waiting until the child is really gone.
wait "$EMU_PID"
EXIT_STATUS=$?
while kill -0 "$EMU_PID" 2>/dev/null; do
	wait "$EMU_PID"
	EXIT_STATUS=$?
done
set -e

drain_log_follower

if [[ "$TIMEOUT" -gt 0 ]]; then
    if kill -0 "$WATCHDOG_PID" 2>/dev/null; then
        # Emulator finished before the deadline.
        kill "$WATCHDOG_PID" 2>/dev/null || true
        wait "$WATCHDOG_PID" 2>/dev/null || true
    else
        wait "$WATCHDOG_PID" 2>/dev/null || true
    fi
    [[ -d "$TIMEOUT_SENTINEL" ]] && TIMED_OUT=1
fi
SHUTDOWN=""
STOP_REASON=""
if [[ -n "$STOP_PID" ]]; then
    # The watcher notices the exit itself within ~1 s (each loop polls kill -0) and then
    # writes its reason / the waiter's JSON; killing it at once would race those writes.
    # Bounded at 5 s, then the TERM trap stops it and its python child.
    for ((_i = 0; _i < 50; _i++)); do kill -0 "$STOP_PID" 2>/dev/null || break; sleep 0.1; done
    kill "$STOP_PID" 2>/dev/null || true
    wait "$STOP_PID" 2>/dev/null || true
    [[ -d "$TIMEOUT_SENTINEL" ]] && TIMED_OUT=1   # a stop fallback ends like the watchdog
    # clean = exited inside the bound AND the guest's own power-off receipt is in the log.
    # A watchdog that fired during the stop wait is `timeout`, not `unacknowledged`.
    if [[ ! -f "$STOP_REQUESTED" ]]; then
        SHUTDOWN="n/a"
        STOP_REASON="$(cat "$STOP_NA_REASON" 2>/dev/null || echo marker-not-seen)"
    elif [[ -d "$STOP_FALLBACK" || -d "$TIMEOUT_SENTINEL" ]]; then SHUTDOWN="timeout"
    elif grep -qF 'Shutdown complete.' "$BOOTLOG" 2>/dev/null; then SHUTDOWN="clean"
    else SHUTDOWN="unacknowledged"; fi
    { echo "shutdown=$SHUTDOWN"; [[ -z "$STOP_REASON" ]] || echo "shutdown_reason=$STOP_REASON"; } \
        >> "$RUNDIR/launch" 2>/dev/null || true
    echo "shutdown=$SHUTDOWN" >> "$LEASE" 2>/dev/null || true
fi
# 143 = died raw from our SIGTERM; report 124 (timeout convention) if the
# watchdog fired. With NS_TERM_DUMP=1, the drain first calls exit(1) to run
# atexit handlers, then [DUMP-DONE] deliberately _exit(0)s after those handlers.
# Thus the controlled completed-drain receipt is EXIT=0/TIMED_OUT=1, not 1/1.
if [[ $TIMED_OUT -eq 1 && $EXIT_STATUS -eq 143 ]]; then
    EXIT_STATUS=124
fi

# ---------------------------------------------------------------------------
# macOS crash-report retention (#1608). When the emulator dies by a signal,
# ReportCrash writes SheepShaver-<date>.ips to DiagnosticReports: per-thread
# symbolised backtraces, exception codes and the VM region map. None of that
# reaches boot.log, and when our own SIGSEGV handler never runs (abort(), a
# crash on another thread, a double fault) boot.log holds no fault line at all.
# Copy the report next to the run's evidence as crash-report-<pid>.ips.
#
# Matching is by the report body's `pid` == this run's EMU_PID AND its capture
# time >= this run's launch second -- NEVER by recency: /tmp/ss-slots and the
# reports directory are shared by every agent on the host, so "the newest
# SheepShaver report" is routinely someone else's crash. The launch-time bound
# guards against pid reuse by an older crash. Originals are only read.
#
# Deliberate limits: we wait (poll up to NS_SLOT_CRASH_REPORT_WAIT seconds,
# default 15) after a signal death that was NOT the wrapper's own: any >128 status when
# no watchdog fired, and, since #2958, after a timeout too unless the status is
# 137 (our KILL after the TERM grace; our TERM is already 124). A timed-out run can
# still end in the emulator's own SIGBUS/SIGSEGV/SIGABRT (138/139/134), and the report
# for the 2026-11-12 SIGBUS took 9.2 s to appear, so a single immediate scan lost it.
# The wait is never paid by a clean exit, a plain nonzero exit, or a wrapper-signalled
# timeout (the latter would add 15 s to every timeout and break test_slot_dumpdone_wait).
# Matching is by pid AND process name (the body `procName`, when present, must be
# SheepShaver) AND a capture-time window [launch, now+2s]. The wait is skipped off macOS unless NS_SLOT_CRASH_REPORT_DIRS is set
# (tests). A searched directory that cannot be listed (the 2026-11-12 EPERM that silently
# dropped every report 18:00-06:00) is warned about per directory; the wait is skipped only when
# every existing directory is unreadable. Telemetry only: no
# outcome here changes EXIT_STATUS, and "none found" does not prove the process did not
# crash (reporting can be disabled or slow).
# ---------------------------------------------------------------------------
# bash 3.2 (macOS /bin/bash) misparses a heredoc nested in $(...), so the scanner
# is read into a variable once and passed with -c.
read -r -d '' CRASH_REPORT_PY <<'PY' || true
import datetime, glob, json, os, shutil, sys, time
pid, start, rundir, dirs = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3], sys.argv[4]
def when(text):
    try:
        return datetime.datetime.strptime(text, "%Y-%m-%d %H:%M:%S.%f %z").timestamp()
    except (TypeError, ValueError):
        return None
for d in dirs.split(":"):
    for path in sorted(glob.glob(os.path.join(d, "SheepShaver-*.ips"))):
        try:
            with open(path, encoding="utf-8", errors="replace") as fh:
                header = json.loads(fh.readline())
                body = json.loads(fh.read())
        except (OSError, ValueError):
            continue    # unreadable or still being written: retry next poll
        if not isinstance(header, dict):
            header = {}     # a non-object first line must not abort the scan of later files
        if not isinstance(body, dict) or body.get("pid") != pid:
            continue
        t = when(body.get("captureTime")) or when(header.get("timestamp"))
        if t is None or int(t) < start or t > time.time() + 2:
            continue    # before this launch (pid reuse) or from the future: not ours
        if body.get("procName", "SheepShaver") != "SheepShaver":
            continue    # same pid number, different process
        dst = os.path.join(rundir, "crash-report-%d.ips" % pid)
        if os.path.exists(dst):
            base = dst[:-4]
            dst = next("%s.%d.ips" % (base, n) for n in range(1, 1000)
                       if not os.path.exists("%s.%d.ips" % (base, n)))
        shutil.copyfile(path, dst)
        print(dst)
PY
# Prints `ok|<dir>` or `bad|<dir>|<reason>` for each EXISTING searched directory. `bad` =
# cannot be listed (the 2026-11-12 "Operation not permitted" that silently dropped every report
# is visible to a reader as a failed listdir). Read-only on purpose: the wrapper never writes
# into DiagnosticReports. Each directory is judged alone because they differ in who may read
# them (/Library/Logs/DiagnosticReports is root:_analyticsusers 770, so a user outside that
# group always sees it as bad while ~/Library works). A nonexistent directory is skipped.
read -r -d '' CRASH_DIR_PY <<'PY' || true
import os, sys
for d in sys.argv[1].split(":"):
    if not os.path.isdir(d):
        continue
    try:
        os.listdir(d)
        print("ok|%s" % d)
    except OSError as e:
        print("bad|%s|cannot list (%s)" % (d, e.strerror or e))
PY
CRASH_RETAINED=""
retain_crash_reports() {  # $1 = seconds to poll (0 = one scan)
    local wait_s="$1" dirs found i
    dirs="${NS_SLOT_CRASH_REPORT_DIRS:-$HOME/Library/Logs/DiagnosticReports:/Library/Logs/DiagnosticReports}"
    for ((i = 0; ; i++)); do
        found="$(python3 -c "$CRASH_REPORT_PY" "$EMU_PID" "$RUN_START_EPOCH" "$RUNDIR" "$dirs" 2>/dev/null || true)"
        if [[ -n "$found" ]]; then
            while IFS= read -r f; do
                echo "ss-slot-boot: macOS crash report retained -> $f" >&2
            done <<< "$found"
            CRASH_RETAINED="$found"
            return 0
        fi
        if (( i >= wait_s )); then return 1; fi
        sleep 1
    done
}
# ---------------------------------------------------------------------------
# Crash-signature classification (#2974). Classified from the report's STRUCTURED fields, never
# from its display strings (the termination indicator is ReportCrash's strsignal() text):
#   crash_class=term-race  the crashed thread's exception is EXC_BAD_ACCESS with signal SIGBUS or
#                          SIGSEGV, and termination.namespace is SIGNAL with a code that is NOT
#                          that fault's own signal (10 for SIGBUS, 11 for SIGSEGV): the process
#                          was ended by ANOTHER signal, the sender's. That is the #2958 teardown
#                          race: a default-action stop signal taken by the CPU thread while it
#                          waited on a serviced fault. Measured in the #2974 model for SIGTERM
#                          (15), SIGALRM (14) and SIGUSR1 (30); SIGINT, SIGQUIT and SIGHUP never
#                          raced there. SIGSEGV is included because an invalid-address fault maps
#                          to it, so the race may present as SIGSEGV + "Terminated: 15" (UNSEEN).
#   crash_class=fault      the same exception ended by its own signal ("Bus error: 10",
#                          "Segmentation fault: 11"): a genuine fault.
#   crash_class=unknown    anything else: no exception or termination object, a non-SIGNAL
#                          namespace, SIGABRT or EXC_CRASH, a truncated or non-JSON report, or a
#                          report whose faultingThread is not the thread marked triggered. It is
#                          never filed as `fault` when the report cannot tell (an absent
#                          faultingThread is not a reason to refuse; the rest still decides).
# plus term_signal=<n> (<name>) for the two signal classes, and route=installed|absent|unknown
# from this run's boot.log: `installed` = a "[TERM-ROUTE] installed: <signals> ..." receipt (its
# signal list is kept; today SIGTERM only), `absent` = the log exists without it
# (NS_TERM_ROUTE=0, the NS_TERM_DUMP/native-wire drains, or a binary older than #2971),
# `unknown` = no readable log. A term-race whose terminating signal the receipt lists is printed
# as REFUTING the route, which exists to make exactly that signature impossible; a term-race from
# an unrouted signal (SIGALRM, SIGUSR1: not exposed in the emulator, USR1 has a handler and
# nothing sends ALRM) only says the route did not cover it.
# Deliberate limits: telemetry only, like the retention above (EXIT_STATUS is never changed);
# it reads the retained COPY, never DiagnosticReports. It does not establish that a `fault` was a
# guest-visible bug, nor that a term-race came from the wrapper's own TERM (the report names the
# sender only as byProc).
# ---------------------------------------------------------------------------
read -r -d '' CRASH_CLASS_PY <<'PY' || true
import json, re, signal, sys
report, bootlog = sys.argv[1], sys.argv[2]
route, routed = "unknown", []
try:
    with open(bootlog, encoding="utf-8", errors="replace") as fh:
        log = fh.read()
    m = re.search(r"\[TERM-ROUTE\] installed: ((?:SIG[A-Z0-9]+ ?)+) (?:is|are) taken", log)
    route = "installed" if m else "absent"
    routed = m.group(1).split() if m else []
except OSError:
    pass
OWN = {"SIGBUS": 10, "SIGSEGV": 11}   # the fault's own signal number on macOS
cls, code = "unknown", None
try:
    with open(report, encoding="utf-8", errors="replace") as fh:
        fh.readline()                       # .ips header line
        body = json.loads(fh.read())
    exc = body.get("exception") if isinstance(body, dict) else None
    term = body.get("termination") if isinstance(body, dict) else None
    crashed_ok = True
    ft, threads = body.get("faultingThread"), body.get("threads")
    if isinstance(ft, int) and isinstance(threads, list) and 0 <= ft < len(threads) \
            and isinstance(threads[ft], dict) and "triggered" in threads[ft]:
        crashed_ok = threads[ft]["triggered"] is True
    if isinstance(exc, dict) and isinstance(term, dict) and crashed_ok \
            and exc.get("type") == "EXC_BAD_ACCESS" and exc.get("signal") in OWN \
            and term.get("namespace") == "SIGNAL" and isinstance(term.get("code"), int) \
            and not isinstance(term.get("code"), bool) and term["code"] > 0:
        code = term["code"]
        cls = "fault" if code == OWN[exc["signal"]] else "term-race"
except (OSError, ValueError, AttributeError, TypeError):
    pass
name = ""
if code is not None:
    try:
        name = signal.Signals(code).name
    except ValueError:
        name = "SIG?"
refutes = cls == "term-race" and name in routed
print("%s|%s|%s|%s|%s|%s" % (cls, route, "" if code is None else code, name,
                             " ".join(routed), "1" if refutes else "0"))
PY
classify_crash_reports() {
    local f out cls route num sig routed refutes
    while IFS= read -r f; do
        [[ -n "$f" ]] || continue
        out="$(python3 -c "$CRASH_CLASS_PY" "$f" "$BOOTLOG" 2>/dev/null || echo "unknown|unknown||||0")"
        IFS='|' read -r cls route num sig routed refutes <<< "$out"
        echo "ss-slot-boot: crash_class=$cls route=$route${num:+ term_signal=$num ($sig)} report=$f" >&2
        { echo "crash_class=$cls"; echo "crash_route=$route"
          [[ -z "$num" ]] || echo "crash_term_signal=$num"; } >> "$RUNDIR/launch" 2>/dev/null || true
        if [[ "$refutes" == 1 ]]; then
            echo "ss-slot-boot: WARNING crash_class=term-race on a run whose [TERM-ROUTE] receipt routes $sig ($routed): this REFUTES the #2958 route (emu_pid=$EMU_PID report=$f)" >&2
            echo "crash_route_refuted=1" >> "$RUNDIR/launch" 2>/dev/null || true
        elif [[ "$cls" == term-race ]]; then
            echo "ss-slot-boot: term-race signature (the #2958 teardown race); this run's route did not cover $sig (route=$route)" >&2
        fi
    done <<< "$CRASH_RETAINED"
}
CRASH_WAIT=0
CRASH_ABNORMAL=0
CRASH_DIRS="${NS_SLOT_CRASH_REPORT_DIRS:-$HOME/Library/Logs/DiagnosticReports:/Library/Logs/DiagnosticReports}"
if (( EXIT_STATUS > 128 )) && ! { [[ "${TESTBENCH:-0}" -eq 1 && $TIMED_OUT -eq 0 && $EXIT_STATUS -ge 200 && $EXIT_STATUS -le 249 ]]; }; then
    # After a timeout our own signals are already 124 (TERM, remapped above) or 137 (the
    # KILL after the TERM grace): expected, not crashes. Any other status above 128 is the
    # emulator's own death, with or without a timeout (#2958). WITHOUT a timeout every status
    # above 128 counts, including a third party's TERM (143) or a SIGPIPE (141): the wrapper
    # cannot tell who sent it, so it waits and may print "none" for a death that left no report.
    if [[ $TIMED_OUT -eq 0 ]] || (( EXIT_STATUS != 137 )); then
        CRASH_ABNORMAL=1
        if [[ "$(uname -s)" == Darwin || -n "${NS_SLOT_CRASH_REPORT_DIRS:-}" ]]; then
            CRASH_WAIT="${NS_SLOT_CRASH_REPORT_WAIT:-15}"
            [[ "$CRASH_WAIT" =~ ^[0-9]+$ ]] || CRASH_WAIT=15
        fi
    fi
fi
CRASH_ALL_BAD=0
if [[ $CRASH_ABNORMAL -eq 1 ]]; then
    CRASH_DIR_STATE="$(python3 -c "$CRASH_DIR_PY" "$CRASH_DIRS" 2>/dev/null || true)"
    while IFS='|' read -r kind dir why; do
        [[ "$kind" == bad ]] || continue
        echo "ss-slot-boot: WARNING crash-report directory UNUSABLE: $dir: $why (emu_pid=$EMU_PID exit=$EXIT_STATUS)" >&2
    done <<< "$CRASH_DIR_STATE"
    # Skip the wait only when NOTHING can arrive: at least one directory exists and every
    # existing one is unreadable. One bad directory must not cost us the usable one.
    if [[ -n "$CRASH_DIR_STATE" ]] && ! grep -q '^ok|' <<< "$CRASH_DIR_STATE"; then
        CRASH_ALL_BAD=1
        CRASH_WAIT=0
    fi
fi
if retain_crash_reports "$CRASH_WAIT"; then
    [[ $CRASH_ABNORMAL -eq 0 ]] || echo "crash_report=captured" >> "$RUNDIR/launch" 2>/dev/null || true
    classify_crash_reports
elif [[ $CRASH_ABNORMAL -eq 1 ]]; then
    if [[ $CRASH_ALL_BAD -eq 1 ]]; then
        echo "ss-slot-boot: crash report for emu_pid=$EMU_PID cannot be retained: every reports directory is unreadable (exit=$EXIT_STATUS)" >&2
        echo "crash_report=dir-unreadable" >> "$RUNDIR/launch" 2>/dev/null || true
    else
        echo "ss-slot-boot: no macOS crash report found for emu_pid=$EMU_PID after ${CRASH_WAIT}s \
(exit=$EXIT_STATUS; searched $CRASH_DIRS)" >&2
        echo "crash_report=none-after-${CRASH_WAIT}s" >> "$RUNDIR/launch" 2>/dev/null || true
    fi
fi

# #839: a run that dies before the CPU emulator ever starts (e.g. a ROM patch failure --
# "Unsupported ROM type") can still exit 0, which is indistinguishable from a healthy short
# run unless the log body is read. "PowerPC CPU emulator by ..." (ppc-cpu.cpp) is printed
# unconditionally right before emulation begins, is NOT gated on how long the run then lasts,
# and is reached even by a deliberately-short/killed-early run (e.g. a 20s dirty-disk
# fixture) -- so its absence is a sound discriminator for "never started emulating", not
# "ran briefly". Only override a reported EXIT=0: a nonzero EXIT_STATUS already surfaces the
# failure. Exit 5 was picked because 1-4/124/130 are already owned by this wrapper (unknown
# option / die() / BOOT-VERDICT FAIL / BOOT-VERDICT INCONCLUSIVE / timeout / interrupted --
# see the header comment's Exit status section).
if [[ $EXIT_STATUS -eq 0 ]] && ! grep -q 'PowerPC CPU emulator by' "$BOOTLOG" 2>/dev/null; then
    echo "ss-slot-boot: ERROR: emulator exited 0 but never reached the CPU-emulator banner -- \
it likely failed before emulation started (see $BOOTLOG; check for \"Unsupported ROM type\"). \
The built-in default prefs point at a NewWorld ROM that needs the trampoline gates a \
--profile supplies (e.g. --profile heavy-finder / heavy-baseline) -- a bare invocation with \
no --profile/--prefs is not independently bootable." >&2
    EXIT_STATUS=5
fi

record_host_conditions after
trap - EXIT
STATUS_NOTE="$EXIT_STATUS"
[[ $TIMED_OUT -eq 1 ]] && STATUS_NOTE="$EXIT_STATUS (timed out)"
release_slot "$STATUS_NOTE"

echo "SLOT=$SLOT RUNDIR=$RUNDIR EXIT=$EXIT_STATUS TIMED_OUT=$TIMED_OUT LOG=$BOOTLOG DIAG=$DIAGLOG"
[[ -n "$SHUTDOWN" ]] && echo "SHUTDOWN=$SHUTDOWN STOP_AFTER=[READY]${STOP_REASON:+ STOP_REASON=$STOP_REASON}"

# #2293 run-dir retention. WHY: run dirs are pruned by the next boot on this slot after
# SS_RUN_RETENTION_MIN, and on 2026-10-01 four of eleven sequential runs on one slot lost
# their boot.log before the caller copied it (HOW-WE-WORK requires retaining both arms'
# originals). Runs from an EXIT trap so the verdict file written below is included.
# Deliberately soft and narrow: copies regular files only, skips disk images (a clone can
# be gigabytes and is not evidence), never touches the original, never changes the exit
# status, and prints one stderr line either way.
retain_run_copy() {
    [[ -n "$RETAIN_TO" && -d "$RUNDIR" ]] || return 0
    local dest="$RETAIN_TO/$(basename "$RUNDIR")" f n=0
    if ! mkdir -p "$dest" 2>/dev/null; then
        echo "ss-slot-boot: retain-to: cannot create $dest; run dir not retained" >&2
        return 0
    fi
    for f in "$RUNDIR"/*; do
        [[ -f "$f" ]] || continue
        case "$f" in *.dsk|*.img|*.iso|*.toast|*.dmg) continue ;; esac
        cp -p "$f" "$dest/" 2>/dev/null && n=$((n + 1))
    done
    echo "ss-slot-boot: retained $n file(s) from $RUNDIR -> $dest" >&2
    return 0
}
[[ -n "$RETAIN_TO" && $DRY_RUN -eq 0 ]] && trap 'retain_run_copy' EXIT

# ---------------------------------------------------------------------------
# Verdict retention. The adjudication below has always gone to STDOUT ONLY, so
# a caller who did not capture the terminal could not later prove what the
# wrapper decided -- #1158's evidence had to re-derive both verdicts from
# boot.log by hand and say so, because the stdout lines were simply gone. Keep
# the same lines verbatim in the run directory, next to the log they judge,
# plus a machine-readable trailer.
#
# The contract is deliberately narrow, because this is TELEMETRY and must never
# become a new failure mode:
#   * stdout stays byte-for-byte identical and no exit status changes -- the
#     verdict still governs the exit code exactly as before;
#   * every write failure is soft. An unwritable/removed RUNDIR must not turn a
#     PASS into an error, and must not add stderr noise a caller would parse;
#   * the file is written at most once per run and appears via rename, so a
#     concurrent reader never observes a half-written verdict;
#   * we do NOT tee or capture all stdout: the SLOT=/EXIT= provenance line and
#     any emulator output stay out of it. Only adjudication lines are retained.
#
# Early-exit audit -- routes that legitimately write NO verdict file, because no
# run directory exists to hold one and nothing was adjudicated:
#   usage/--help, "profile not found", unknown option, and die() during argument
#   or asset validation (exit 2), and --print-resolved (exit 0). All of these
#   return before RUNDIR is created, so there is no run to describe.
# --dry-run (exit 0) DOES create a RUNDIR and still writes no verdict, for the same
#   reason: it launches nothing, so there is nothing to adjudicate. A verdict file
#   there would assert an outcome no run produced.
# One route has a RUNDIR yet still writes nothing, deliberately: the on_signal
# handler (exit 130). An interrupted run never reaches adjudication, so a
# verdict there would be an invention rather than a record; the lease's
# "interrupted" note remains its provenance. write_verdict is also guarded on
# RUNDIR existing, so it stays silent rather than guessing if that ever changes.
# ---------------------------------------------------------------------------
verdict_stdout_lines=()
verdict_file_written=0

# Print an adjudication line and retain it verbatim for the verdict file.
verdict_say() {
    echo "$1"
    verdict_stdout_lines+=("$1")
}

# write_verdict <verdict> <exit-code>
# Always returns 0: callers invoke it immediately before `exit N` with a literal
# N, and a telemetry failure must not perturb the status the caller reports.
write_verdict() {
    local verdict="$1" code="$2" tmp pat
    [[ $verdict_file_written -eq 1 ]] && return 0
    [[ -n "${RUNDIR:-}" && -d "${RUNDIR:-}" ]] || return 0
    verdict_file_written=1
    tmp="$RUNDIR/.verdict.$$.tmp"
    # The redirect below is opened by the SHELL, so a failure to create $tmp (an
    # unwritable RUNDIR) is reported by the shell to the *current* stderr before
    # any redirection inside the group takes effect -- a plain `{ ...; } >$tmp
    # 2>/dev/null` still leaks "permission denied". Running it in a subshell
    # whose stderr is redirected first is what actually keeps telemetry silent.
    ( {
        printf 'schema=ss-slot-verdict/1\n'
        # The adjudication exactly as the caller saw it on stdout.
        local l
        for l in ${verdict_stdout_lines[@]+"${verdict_stdout_lines[@]}"}; do
            printf 'line=%s\n' "$l"
        done
        # The patterns actually adjudicated, so a reader can re-derive the
        # verdict from boot.log without guessing what was asked.
        while IFS= read -r pat; do
            [[ -n "$pat" ]] && printf 'expect_pattern=%s\n' "$pat"
        done < <(split_pats "${EXPECT_RAW:-}")
        while IFS= read -r pat; do
            [[ -n "$pat" ]] && printf 'absent_pattern=%s\n' "$pat"
        done < <(split_pats "${ABSENT_RAW:-}")
        while IFS= read -r pat; do
            [[ -n "$pat" ]] && printf 'reached_pattern=%s\n' "$pat"
        done < <(split_pats "${REACHED_RAW:-}")
        printf 'require_arming=%s\n' "$REQUIRE_ARMING_RAW"
        printf 'expect_total=%s\nexpect_hit=%s\n' "${expect_total:-0}" "${expect_hit:-0}"
        printf 'absent_violations=%s\n' "${absent_viol:-0}"
        printf 'reached_total=%s\nreached_hit=%s\n' "${reached_total:-0}" "${reached_hit:-0}"
        printf 'boot_log=%s\n' "$BOOTLOG"
        printf 'verdict=%s\nexit=%s\n' "$verdict" "$code"
    } > "$tmp" ) 2>/dev/null \
        && mv -f "$tmp" "$RUNDIR/verdict" 2>/dev/null || true
    rm -f "$tmp" 2>/dev/null || true
    return 0
}

# split_pats is used by write_verdict above and by the adjudication below, so it
# is defined here rather than inside the assertions block.
split_pats() {  # $1 = raw ';;'-separated string → one pattern per line
    [[ -n "$1" ]] && printf '%s\n' "${1//;;/$'\n'}"
}

# Explicit owner contract: gate the fresh log before ANY marker-based PASS.
# No global registry enumeration is inferred; absent lazy owners fail by name.
if [[ -n "$REQUIRE_ARMING_RAW" ]]; then
    arming_args=()
    while IFS= read -r name; do
        arming_args+=(--require "$name")
    done < <(split_pats "$REQUIRE_ARMING_RAW")
    if arming_report=$(python3 "$SCRIPT_DIR/diagnostics/ss-arming-receipts.py" "$BOOTLOG" "${arming_args[@]}" 2>&1); then
        arming_ok=1
    else
        arming_ok=0
    fi
    while IFS= read -r line; do verdict_say "$line"; done <<<"$arming_report"
    if [[ $arming_ok -ne 1 ]]; then
        verdict_say "BOOT-VERDICT: FAIL"
        write_verdict FAIL 3
        exit 3
    fi
fi

# ---------------------------------------------------------------------------
# [SHEEPSTATION-TESTBENCH] guest-reported verdict adjudication.
# Maps emulator exit 200..249 + matching '[TESTBENCH] rc=N nonce=X' receipt
# in boot.log to GUEST-VERDICT: PASS|FAIL rc=N. Any missing, conflicting, or
# mismatched receipt is UNMEASURED / REFUSE (exit 4), never PASS.
# ---------------------------------------------------------------------------
GUEST_TB_VERDICT=""
GUEST_TB_EXIT=0
if [[ $TESTBENCH -eq 1 ]] || (( EXIT_STATUS >= 200 && EXIT_STATUS <= 249 )); then
    if [[ $TIMED_OUT -ne 0 ]] || (( EXIT_STATUS < 200 || EXIT_STATUS > 249 )); then
        verdict_say "GUEST-VERDICT: UNMEASURED (REFUSE: exit=$EXIT_STATUS timed_out=$TIMED_OUT not in testbench range 200..249)"
        GUEST_TB_VERDICT="UNMEASURED"
        GUEST_TB_EXIT=4
    elif [[ -z "$TESTBENCH_NONCE" ]]; then
        verdict_say "GUEST-VERDICT: UNMEASURED (REFUSE: missing expected testbench nonce for exit=$EXIT_STATUS)"
        GUEST_TB_VERDICT="UNMEASURED"
        GUEST_TB_EXIT=4
    else
        tb_rc=$((EXIT_STATUS - 200))
        tb_check="$(python3 - "$BOOTLOG" "$tb_rc" "$TESTBENCH_NONCE" <<'PY_TB'
import re, sys
log_path, exp_rc, exp_nonce = sys.argv[1], int(sys.argv[2]), sys.argv[3]
pat = re.compile(r"^\[TESTBENCH\] rc=(\d+) nonce=([A-Za-z0-9_-]+)$")
matches = []
try:
    with open(log_path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            m = pat.match(line.rstrip("\r\n"))
            if m:
                matches.append((int(m.group(1)), m.group(2)))
except OSError:
    matches = []
if not matches:
    print("MISSING")
elif any(rc != exp_rc or nonce != exp_nonce for rc, nonce in matches):
    print("MISMATCH")
else:
    print("OK")
PY_TB
)"
        if [[ "$tb_check" == "OK" ]]; then
            if (( tb_rc == 0 )); then
                verdict_say "GUEST-VERDICT: PASS rc=0"
                GUEST_TB_VERDICT="PASS"
                GUEST_TB_EXIT=0
            else
                verdict_say "GUEST-VERDICT: FAIL rc=$tb_rc"
                GUEST_TB_VERDICT="FAIL"
                GUEST_TB_EXIT=3
            fi
        else
            verdict_say "GUEST-VERDICT: UNMEASURED (REFUSE: testbench receipt $tb_check for rc=$tb_rc nonce=$TESTBENCH_NONCE)"
            GUEST_TB_VERDICT="UNMEASURED"
            GUEST_TB_EXIT=4
        fi
    fi
fi

# ---------------------------------------------------------------------------
# Boot-log assertions (--expect / --absent). Fixed-string grep over the boot
# log; ';;'-separated patterns. With assertions present, the VERDICT governs
# the exit status (a timed-out diagnostic boot with the right markers PASSES).
# Without them, behavior is unchanged (backward compatible).
# ---------------------------------------------------------------------------
if [[ -n "$EXPECT_RAW" || -n "$ABSENT_RAW" ]]; then
    set +e
    expect_total=0 expect_hit=0 absent_viol=0
    miss_lines=() viol_lines=()
    while IFS= read -r pat; do
        [[ -n "$pat" ]] || continue
        expect_total=$((expect_total + 1))
        if grep -qF -- "$pat" "$BOOTLOG" 2>/dev/null; then
            expect_hit=$((expect_hit + 1))
        else
            miss_lines+=("EXPECT-MISS: $pat")
        fi
    done < <(split_pats "$EXPECT_RAW")
    while IFS= read -r pat; do
        [[ -n "$pat" ]] || continue
        if grep -qF -- "$pat" "$BOOTLOG" 2>/dev/null; then
            absent_viol=$((absent_viol + 1))
            viol_lines+=("ABSENT-HIT: $pat")
        fi
    done < <(split_pats "$ABSENT_RAW")

    # TRUTH-PROTOCOL Mechanism 1 (docs/TRUTH-PROTOCOL.md): liveness controls for --absent.
    # An absence is NOT a measurement unless the run is proven to have reached where the
    # marker would appear. So an --absent assertion is only admissible when its paired
    # --reached control(s) are all present in the log; otherwise the verdict is INCONCLUSIVE
    # (exit 4) — never a (vacuous) PASS. This would have caught the ECB+0x15c failure: "no
    # PROGRAM#1 trap" is meaningless unless we also prove the first dispatch ran.
    reached_total=0 reached_hit=0 reached_miss=()
    while IFS= read -r pat; do
        [[ -n "$pat" ]] || continue
        reached_total=$((reached_total + 1))
        if grep -qF -- "$pat" "$BOOTLOG" 2>/dev/null; then
            reached_hit=$((reached_hit + 1))
        else
            reached_miss+=("REACHED-MISS: $pat")
        fi
    done < <(split_pats "$REACHED_RAW")

    verdict_say "EXPECT: $expect_hit/$expect_total present, $absent_viol absent-violations, reached $reached_hit/$reached_total"
    for l in ${miss_lines[@]+"${miss_lines[@]}"} ${viol_lines[@]+"${viol_lines[@]}"} ${reached_miss[@]+"${reached_miss[@]}"}; do
        verdict_say "$l"
    done

    # INCONCLUSIVE gate (checked BEFORE PASS/FAIL): absence claims require a satisfied
    # liveness control — but ONLY when we are about to CREDIT an absence (absent_viol==0).
    # If an --absent marker actually appeared (absent_viol>0) the run demonstrably reached
    # it: that is an unambiguous FAIL, and no liveness control is needed (the violation
    # itself proves liveness). Presence (--expect) claims are self-validating, so the gate
    # never applies to them. Backward-compatible for callers that pass only --expect.
    if [[ -n "$ABSENT_RAW" && $absent_viol -eq 0 ]]; then
        if [[ $reached_total -eq 0 ]]; then
            verdict_say "BOOT-VERDICT: INCONCLUSIVE"
            verdict_say "INCONCLUSIVE-CAUSE: --absent given without a --reached liveness control. An absence is not a measurement unless the run is proven to reach where the marker would appear. Re-run with --reached '<durable marker at/after the absent site>'."
            write_verdict INCONCLUSIVE 4
            exit 4
        elif [[ $reached_hit -lt $reached_total ]]; then
            verdict_say "BOOT-VERDICT: INCONCLUSIVE"
            verdict_say "INCONCLUSIVE-CAUSE: liveness control(s) absent — the run did not reach the marker site, so the --absent result is not evidence: ${reached_miss[*]}"
            write_verdict INCONCLUSIVE 4
            exit 4
        fi
    fi

    if [[ $expect_hit -eq $expect_total && $absent_viol -eq 0 ]]; then
        if [[ "$GUEST_TB_VERDICT" == "UNMEASURED" ]]; then
            verdict_say "BOOT-VERDICT: INCONCLUSIVE"
            write_verdict INCONCLUSIVE 4
            exit 4
        elif [[ "$GUEST_TB_VERDICT" == "FAIL" ]]; then
            verdict_say "BOOT-VERDICT: FAIL"
            write_verdict FAIL 3
            exit 3
        fi
        verdict_say "BOOT-VERDICT: PASS"
        write_verdict PASS 0
        exit 0
    else
        if [[ "$GUEST_TB_VERDICT" == "UNMEASURED" ]]; then
            verdict_say "BOOT-VERDICT: INCONCLUSIVE"
            write_verdict INCONCLUSIVE 4
            exit 4
        fi
        verdict_say "BOOT-VERDICT: FAIL"
        write_verdict FAIL 3
        exit 3
    fi
fi

if [[ -n "$GUEST_TB_VERDICT" ]]; then
    write_verdict "$GUEST_TB_VERDICT" "$GUEST_TB_EXIT"
    exit "$GUEST_TB_EXIT"
fi

# No --expect/--absent was given, so the wrapper adjudicated nothing and the
# emulator's own status stands. Retain that explicitly: a reader finding no
# verdict file cannot tell "no assertions were requested" from "the retention
# failed", and verdict=NONE is exactly the distinction #1158 needed.
write_verdict NONE "$EXIT_STATUS"
exit "$EXIT_STATUS"
