#!/bin/bash
# ss-reap.sh — lease-aware reaper for the SheepShaver slot protocol.
#
# Kills ONLY SheepShaver PIDs whose slot lease is stale, and releases their
# slots. NEVER uses pkill-by-name; every kill targets a PID recorded in a
# lease, verified to still be a SheepShaver process (PID-reuse guard).
#
# A leased slot is STALE when:
#   * the lease's wrapper_pid is dead (orphaned emulator), or
#   * --max-age N is given, the lease is older than N seconds, AND the
#     emulator process is dead or a zombie (legacy ownerless locks only; see
#     --max-age below).
#
# Usage:
#   ss-reap.sh [--list] [--max-age N] [--dry-run] [--all]
#
#   --list        READ-ONLY census of every slot: who is running what, whether it
#                 is alive, how old it is, and whether it is yours. Signals
#                 nothing, deletes nothing, releases nothing — safe on a shared
#                 host at any time, and the FIRST thing to run when you arrive
#                 cold and find eight leased slots (#1349).
#                 For each slot it prints the lease's label, the wrapper pid and
#                 its liveness, the wrapper's PARENT (which is what identifies a
#                 run: `ss-visual-capture.py --label …`, `fleet-boot.py`, a shell),
#                 the emulator pid and whether that pid is still the launched
#                 binary, the run directory, and one STATE word:
#                   LIVE            wrapper and emulator both alive — leave alone
#                   ORPHAN-WRAPPER  wrapper alive, emulator GONE. The boot is over
#                                   and the wrapper did not exit. The default
#                                   reaper deliberately will NOT touch this slot
#                                   (a live lock owner is spared), so it stays
#                                   locked until the wrapper dies. See "a wrapper
#                                   that outlived its emulator" below.
#                   ORPHAN-EMU      wrapper dead, emulator alive — plain
#                                   `ss-reap.sh` reaps this one.
#                   FINISHED        both dead; reapable/self-healing.
#                   FREE            no lock, no lease.
#                   LOCK-WITHOUT-LEASE  a lock dir with no lease beside it; plain
#                                   `ss-reap.sh` releases it.
#                 Ownership is EVIDENCE, not an assertion: it prints the process
#                 user, the start time, the binary path (which checkout), and the
#                 parent command line, and says THIS-SESSION only when the running
#                 wrapper is genuinely an ancestor-linked descendant of this very
#                 process. Two agents under one Unix account are NOT distinguishable
#                 by user id, and this tool does not pretend otherwise — it gives
#                 you the four facts you would otherwise hand-walk out of
#                 /tmp/ss-slots/*/lease and `ps`.
#                 It also lists live emulators with NO lease and live
#                 ss-visual-capture.py wrappers, so nothing on the host is invisible.
#
#   A WRAPPER THAT OUTLIVED ITS EMULATOR (ORPHAN-WRAPPER). Seen twice on
#   2026-09-11: an ss-visual-capture.py run 7h36m old that had already printed
#   SCREEN-VERDICT with no emulator left, and pid 19991 (label i1300-fe06-b2)
#   3h39m into a 150s timeout. The non-exit bug behind BOTH was fixed in #1322 (a
#   non-daemon twisted reactor blocked SystemExit), so new ones of that kind should
#   not appear — but nothing enumerated them, and the reaper cannot clear one,
#   because sparing a live lock owner is exactly how it avoids killing a healthy
#   run. The answer is manual and targeted: confirm with `--list` that the
#   emulator is gone and the age is far past the lease's `timeout=`, confirm the
#   run is yours from the parent command line, then `kill <wrapper_pid>` — the
#   EXACT pid from the lease, never a name — and run plain `ss-reap.sh` to release
#   the slot. If it is not yours, leave it: an ORPHAN-WRAPPER holds one slot and
#   nothing else, and the wrapper's own timeout may still be running.
#
#   --max-age N   Also treat leases older than N seconds with a dead-or-zombie
#                 emulator as stale. N must be a whole number of seconds.
#                 EFFECTIVELY DEAD for locks the current ss-slot-boot.sh writes:
#                 it records the same pid as the lock owner and as the lease's
#                 wrapper_pid, a live lock owner is always spared, and a dead
#                 one is already stale without this flag. It can only fire for a
#                 legacy lock with no owner record whose lease wrapper is alive.
#                 It does NOT clear an ORPHAN-WRAPPER slot (see above).
#   --all         End-of-wave cleanup: force-reap every slot that is NOT a live
#                 run — release it and kill any dead/zombie/PID-reused remnant.
#                 SPARE-LIVE GUARD: a slot whose emulator is alive AND still the
#                 binary the lease recorded, or whose wrapper is alive, is a RUNNING
#                 gate and is left completely alone, even under --all. (Before 2026-08 --all
#                 killed EVERY leased slot including live ones, which took out
#                 another agent's in-flight boot.) Still lease-aware — no pkill by
#                 name, and PIDs are verified to be SheepShaver before any signal.
#                 To stop your OWN live boot, target its recorded PID, not --all.
#   --dry-run     Report what would be done without killing/cleaning.
#
# Cleanup keeps logs (boot.log / jit_diag.log / lease records) but deletes
# per-run disk-image copies (*.dsk, *.img, and ata-clone-* regardless of the
# source filename's suffix) to reclaim space.
#
# DO NOT run during a `make e2e` — the e2e harness runs its own isolated
# config OUTSIDE the slot system; its emulator has no lease but must not be
# touched (this script won't touch it, but --all impatience plus a manual
# pkill habit will. No pkill. Ever.)

set -euo pipefail

SLOTS_ROOT="${NS_SLOTS_ROOT:-/tmp/ss-slots}"
MAX_SLOT=15
GRACE=10
MAX_AGE=""
DRY_RUN=0
ALL=0
LIST=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --max-age)
            # Inside [[ -gt ]] a non-numeric word is evaluated as a variable name and
            # silently becomes 0, which would make every lease "older than" it.
            [[ "${2:-}" =~ ^[0-9]+$ ]] || {
                echo "ss-reap: --max-age needs a whole number of seconds, got '${2:-}'" >&2
                exit 2
            }
            MAX_AGE="$2"; shift 2 ;;
        --all)     ALL=1; shift ;;
        --list)    LIST=1; shift ;;
        --dry-run) DRY_RUN=1; shift ;;
        -h|--help) sed -n '2,/^set -euo pipefail$/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "ss-reap: unknown option: $1" >&2; exit 2 ;;
    esac
done

if [[ $LIST -eq 1 && ( $ALL -eq 1 || $DRY_RUN -eq 1 || -n "$MAX_AGE" ) ]]; then
    # --list is a census, not a reap plan. Combining it with a reaping flag would
    # invite reading its output as "what --all would do", which it is not.
    echo "ss-reap: --list is read-only and takes no other flags" >&2
    exit 2
fi

[[ -d "$SLOTS_ROOT" ]] || { echo "ss-reap: no slots root at $SLOTS_ROOT — nothing to do"; exit 0; }

# `|| true`: under pipefail a lease that vanishes between the caller's -f test and
# this read would otherwise end the whole reaper silently, with later slots unexamined.
lease_get() { sed -n "s/^$2=//p" "$1" 2>/dev/null | tail -1 || true; }

# Has slot lock $1 changed hands since its owner ($2, possibly empty) and directory
# identity ($3, from lock_ident) were read? The reaper can spend GRACE seconds in
# kill_emu between that read and the release; in that time a new wrapper may find the
# old wrapper and emulator dead, reclaim the slot and start a run. Releasing then
# would remove the NEW owner's lock and delete its run's disk copies. Re-read both
# immediately before each destructive step and skip when either differs.
# NOT ESTABLISHED: the few syscalls between this re-read and the rm are not atomic.
# GNU form first: on Linux `stat -f` means "file system status", prints free-block
# counts that change between two reads and still exits nonzero, so trying the BSD
# form first made every lock look as if it had changed hands. BSD stat rejects -c
# without printing, so the fallback is clean on macOS.
lock_ident() { stat -c '%i:%Y' "$1" 2>/dev/null || stat -f '%i:%m' "$1" 2>/dev/null || true; }
lock_changed_hands() {
    [[ "$(cat "$1/wrapper_pid" 2>/dev/null || true)" != "$2" ]] && return 0
    [[ "$(lock_ident "$1")" != "$3" ]]
}

pid_state()  { ps -p "${1:-0}" -o state= 2>/dev/null | tr -d ' ' ; }
# `kill -0` also succeeds for an unreaped zombie. A zombie cannot own a live run or respond to a
# signal, so treating it as alive strands the slot forever (and defeats --all's spare-live test).
pid_alive()  {
    [[ -n "${1:-}" ]] && kill -0 "$1" 2>/dev/null && [[ "$(pid_state "$1")" != Z* ]]
}
# Is $1 the emulator this slot actually launched? The identity is derived from the
# lease's recorded `binary=` basename ($2), NOT hardcoded "SheepShaver": NewSheep is
# a fork and a custom --binary (or a fork rename) would otherwise make the check a
# silent no-op, and --all would then delete a LIVE disk. Falls back to SheepShaver
# when a lease predates the binary= field. Matched as a substring so `comm`'s full
# path form still hits.
pid_is_emu() { [[ "$(ps -p "${1:-0}" -o comm= 2>/dev/null)" == *"${2:-SheepShaver}"* ]]; }

# Seconds a process has been running, from `ps -o etime=` ([[dd-]hh:]mm:ss); empty if unknown.
pid_age_s() {
    local e d=0 h=0 m=0 s=0
    e="$(ps -p "${1:-0}" -o etime= 2>/dev/null | tr -d ' ' || true)"
    [[ "$e" =~ ^(([0-9]+)-)?(([0-9]+):)?([0-9]+):([0-9]+)$ ]] || return 0
    d="${BASH_REMATCH[2]:-0}"; h="${BASH_REMATCH[4]:-0}"; m="${BASH_REMATCH[5]}"; s="${BASH_REMATCH[6]}"
    echo $(( ((10#$d * 24 + 10#$h) * 60 + 10#$m) * 60 + 10#$s ))
}

# Is $1 THIS LEASE's emulator? pid_is_emu, plus (#2246) the process must not have started
# LATER than the lease says its emulator did: $3 = the lease's `emu_start=` (epoch seconds,
# written by ss-slot-boot.sh right after the fork; etime counts from the fork too). A stale
# lease's pid is eventually handed to a LATER process -- possibly another SheepShaver that
# passes the name check -- and a reused pid is always YOUNGER than that, by more than the
# 5 s slack. One-sided on purpose: "older than recorded" cannot be reuse, only a clock step
# or a stalled wrapper, and treating it as foreign would leak a real orphan.
# A lease without emu_start (written before #2246) falls back to the name check alone, as
# before; so does an unreadable age.
# NOT ESTABLISHED: a forward wall-clock step of more than 5 s (Linux etime is boot-relative)
# can still make a real orphan look younger; it is then spared, and the reaper keeps its
# disk copies (see the kill path below).
pid_is_lease_emu() {
    pid_is_emu "$1" "$2" || return 1
    [[ "${3:-}" =~ ^[0-9]+$ ]] || return 0
    local age; age="$(pid_age_s "$1")"
    [[ -n "$age" ]] || return 0
    (( age >= $(date +%s) - 10#$3 - 5 ))
}

kill_emu() {  # $1 = pid; SIGTERM → grace → SIGKILL. PID identity verified by caller.
    local pid="$1"
    kill -TERM "$pid" 2>/dev/null || true
    for _ in $(seq 1 "$GRACE"); do
        pid_alive "$pid" || return 0
        sleep 1
    done
    kill -KILL "$pid" 2>/dev/null || true
}

# ---------------------------------------------------------------------------
# --list: read-only census. Nothing below this comment signals, deletes, or
# releases anything; the whole point is that it is safe to run on a shared host
# while other agents are measuring.
# `|| true` is load-bearing under `set -o pipefail`: `ps -p <dead pid>` exits 1,
# and an unguarded pipeline in a command substitution then aborts the whole census
# at the first finished slot -- which is most of them.
ps_field() { ps -p "${1:-0}" -o "$2=" 2>/dev/null | sed 's/^ *//;s/ *$//' || true; }

fmt_age() {  # seconds -> 3h39m / 12m04s / 45s ; "?" passes through
    local s="${1:-?}"
    [[ "$s" =~ ^[0-9]+$ ]] || { printf '?'; return; }
    if   [[ "$s" -ge 3600 ]]; then printf '%dh%02dm' $(( s / 3600 )) $(( (s % 3600) / 60 ))
    elif [[ "$s" -ge 60   ]]; then printf '%dm%02ds' $(( s / 60 )) $(( s % 60 ))
    else printf '%ds' "$s"; fi
}

# Is $1 a descendant of THIS process? Walking the ppid chain is the only
# mechanical ownership fact available: a Unix user id cannot separate two agents
# running as the same account, so "yours" is asserted ONLY for a process this one
# actually launched, and everything else is reported as evidence for the human.
is_my_descendant() {
    local pid="${1:-}" depth=0
    while [[ -n "$pid" && "$pid" != "0" && "$pid" != "1" && $depth -lt 24 ]]; do
        [[ "$pid" == "$$" ]] && return 0
        pid="$(ps -p "$pid" -o ppid= 2>/dev/null | tr -d ' ' || true)"
        depth=$(( depth + 1 ))
    done
    return 1
}

describe_pid() {  # $1 = pid, $2 = role label. Prints one indented line.
    local pid="$1" role="$2" state user args
    if [[ -z "$pid" ]]; then
        printf '    %-8s pid=<none>\n' "$role"
        return
    fi
    if pid_alive "$pid"; then
        state="LIVE"
    elif [[ -n "$(pid_state "$pid")" ]]; then
        state="ZOMBIE"
    else
        state="GONE"
    fi
    user="$(ps_field "$pid" user)"
    args="$(ps_field "$pid" args)"
    # Drop a leading interpreter path: a 90-column
    # ".../Python.framework/.../Python" prefix pushes the SCRIPT AND ITS --label --
    # the only part that identifies the run -- past the display width, which is
    # exactly the information this census exists to surface.
    case "$args" in
        */[Pp]ython[!\ ]*\ *) args="${args#* }" ;;
    esac
    printf '    %-8s pid=%-7s %-6s user=%-10s %s\n' \
        "$role" "$pid" "$state" "${user:-?}" "${args:0:110}"
}

# The checkout this ss-reap.sh lives in (…/SheepShaver/tools/ss-reap.sh -> repo root).
_REAP_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
[[ -d "$_REAP_DIR/sheeplib" ]] || _REAP_DIR="$(cd "$_REAP_DIR/.." && pwd)"
MY_CHECKOUT="$(cd "$_REAP_DIR/../.." && pwd -P)"

list_slots() {
    local now; now="$(date +%s)"
    echo "ss-reap --list · root=$SLOTS_ROOT · $(date '+%Y-%m-%d %H:%M:%S') · me=$(whoami) pid=$$"
    echo "READ-ONLY census. Nothing here was signalled, released or deleted."
    echo ""
    local leased_emus=""
    local n dir lock lease lock_owner wpid epid emu_start label start rundir emu_bin emu_name timeout_s
    local age state owner ppid exit_st
    for n in $(seq 0 "$MAX_SLOT"); do
        dir="$SLOTS_ROOT/slot$n"; lock="$dir/lock"; lease="$dir/lease"
        if [[ ! -d "$lock" && ! -f "$lease" ]]; then
            printf 'slot%s  FREE (no lock, no lease)\n\n' "$n"
            continue
        fi
        lock_owner="$(cat "$lock/wrapper_pid" 2>/dev/null || true)"
        wpid=""; epid=""; emu_start=""; label=""; start=""; rundir=""; emu_bin=""; timeout_s=""; exit_st=""
        if [[ -f "$lease" ]]; then
            wpid="$(lease_get "$lease" wrapper_pid)"
            epid="$(lease_get "$lease" emu_pid)"
            emu_start="$(lease_get "$lease" emu_start)"
            label="$(lease_get "$lease" label)"
            start="$(lease_get "$lease" start)"
            rundir="$(lease_get "$lease" rundir)"
            emu_bin="$(lease_get "$lease" binary)"
            timeout_s="$(lease_get "$lease" timeout)"
            exit_st="$(lease_get "$lease" exit_status)"
        fi
        emu_name="SheepShaver"
        [[ -n "$emu_bin" ]] && emu_name="$(basename "$emu_bin")"
        age="?"
        [[ -n "$start" ]] && age=$(( now - start ))
        [[ -n "$epid" ]] && leased_emus="$leased_emus $epid"

        # STATE is about the PAIR. "wrapper alive, emulator gone" is the case the
        # docs never covered and the reaper deliberately cannot clear.
        if pid_alive "$wpid" && pid_alive "$epid" && pid_is_lease_emu "$epid" "$emu_name" "$emu_start"; then
            state="LIVE"
        elif pid_alive "$wpid"; then
            state="ORPHAN-WRAPPER"
        elif pid_alive "$epid" && pid_is_lease_emu "$epid" "$emu_name" "$emu_start"; then
            state="ORPHAN-EMU"
        elif [[ -f "$lease" ]]; then
            state="FINISHED"
        else
            state="LOCK-WITHOUT-LEASE"
        fi

        # Ownership evidence, strongest first. A Unix user id separates nothing
        # here (every agent runs as the maintainer), but this project gives each
        # agent its own worktree, so the lease's recorded binary path is the
        # discriminator that actually works in practice -- and it is a FACT about
        # the launch, not a guess about who typed it.
        owner="unknown (same-user agents are not distinguishable — read binary/parent above)"
        if pid_alive "$wpid" && is_my_descendant "$wpid"; then
            owner="THIS-SESSION (wrapper is a descendant of pid $$)"
        elif [[ -n "$emu_bin" && "$emu_bin" == "$MY_CHECKOUT"/* ]]; then
            owner="SAME CHECKOUT as this ss-reap.sh ($MY_CHECKOUT) — probably yours"
        elif ! pid_alive "$wpid"; then
            owner="n/a (wrapper not running)"
        fi

        printf 'slot%s  %-18s label=%-24s age=%s\n' \
            "$n" "$state" "${label:-<none>}" "$(fmt_age "$age")"
        describe_pid "$wpid" "wrapper"
        ppid=""
        pid_alive "$wpid" && ppid="$(ps -p "$wpid" -o ppid= 2>/dev/null | tr -d ' ' || true)"
        [[ -n "$ppid" ]] && describe_pid "$ppid" "parent"
        describe_pid "$epid" "emu"
        # A live pid that is NOT the launched binary is PID reuse, not a running
        # emulator -- and the reaper treats it as dead ownership. Say so, or the
        # `LIVE` on the row above reads as a running boot.
        if pid_alive "$epid" && ! pid_is_lease_emu "$epid" "$emu_name" "$emu_start"; then
            printf '    %-8s ⚠ pid is alive but is NOT %s, or started after this lease'"'"'s emulator — PID REUSE (almost certainly not this run'"'"'s emulator)\n' \
                "" "$emu_name"
        fi
        printf '    %-8s %s\n' "binary" "${emu_bin:-<not recorded>}"
        printf '    %-8s %s\n' "rundir" "${rundir:-<not recorded>}"
        printf '    %-8s %s\n' "owner" "$owner"
        [[ -n "$timeout_s" ]] && printf '    %-8s %ss requested\n' "timeout" "$timeout_s"
        # exit_status is appended by the wrapper's own release path, so its
        # PRESENCE is the proof the wrapper finished cleanly rather than vanished.
        [[ -n "$exit_st" ]] && printf '    %-8s %s (wrapper recorded its own release)\n' \
            "exit" "$exit_st"
        if [[ -d "$lock" ]]; then
            printf '    %-8s HELD (lock owner pid=%s%s)\n' "lock" "${lock_owner:-<none>}" \
                "$(pid_alive "$lock_owner" && echo ", live" || echo ", dead")"
        else
            printf '    %-8s released\n' "lock"
        fi
        if [[ "$state" == "ORPHAN-WRAPPER" ]]; then
            echo "    ⚠ the wrapper OUTLIVED its emulator: the boot is over, the slot stays"
            echo "      locked, and plain ss-reap.sh will NOT clear it (it spares a live lock"
            echo "      owner). If this run is yours and the age is far past its timeout:"
            echo "      kill $wpid   # the exact lease pid, never a name; then run ss-reap.sh"
        fi
        echo ""
    done

    # Anything on this host the slot tree does not account for. README-slots tells
    # you to correlate `pgrep -lx SheepShaver` against the leases by hand; this is
    # that correlation, done.
    echo "=== live emulator processes with NO slot lease ==="
    local found=0 p
    while read -r p _rest; do
        [[ -n "$p" ]] || continue
        case " $leased_emus " in *" $p "*) continue ;; esac
        found=1
        printf '    pid=%-7s %s\n' "$p" "$(ps_field "$p" args)"
    done < <(ps -eo pid=,comm= 2>/dev/null | grep -i 'sheepshaver' || true)
    [[ $found -eq 1 ]] || echo "    (none)"
    echo "    NOTE: a \`make e2e\` emulator runs OUTSIDE the slot system and legitimately"
    echo "    holds no lease. Never kill an unleased pid on that basis alone."
    echo ""

    # The capture wrapper is the process that outlived its boot in BOTH recorded
    # incidents, and it is not the lease's wrapper_pid (that is ss-slot-boot.sh) --
    # so a slot census alone cannot show it. `etime` is what makes an orphan
    # obvious: 7h36m against a 150s timeout. The command is printed from the
    # SCRIPT NAME onward because the leading interpreter path is 90 useless
    # columns and the `--label` that identifies the run comes after it.
    echo "=== live ss-visual-capture.py wrappers (etime = resident time) ==="
    found=0
    while read -r p etime rest; do
        [[ -n "$p" ]] || continue
        found=1
        printf '    pid=%-7s %-12s %s%s\n' "$p" "$etime" \
            "$(is_my_descendant "$p" && echo '[THIS-SESSION] ' || echo '')" \
            "ss-visual-capture.py${rest#*ss-visual-capture.py}"
    done < <(ps -eo pid=,etime=,args= 2>/dev/null | grep 'ss-visual-capture\.py' | grep -v grep || true)
    [[ $found -eq 1 ]] || echo "    (none)"
    echo "    A wrapper whose etime is far past its own --timeout, with its slot showing"
    echo "    ORPHAN-WRAPPER or no slot at all, is the #1349 orphan shape. #1322 fixed the"
    echo "    known cause; kill it by its EXACT pid, never by name, and only if it is yours."
}

if [[ $LIST -eq 1 ]]; then
    list_slots
    exit 0
fi

DID_ANYTHING=0
for n in $(seq 0 "$MAX_SLOT"); do
    dir="$SLOTS_ROOT/slot$n"
    lock="$dir/lock"
    lease="$dir/lease"
    [[ -d "$lock" ]] || continue            # not leased — nothing to reap

    # The lock-local owner describes this exact mkdir generation; the sibling
    # lease is deliberately retained after release and may still name a dead
    # previous wrapper. Never let that historical record authorize removal of
    # a newly acquired live lock.
    lock_id="$(lock_ident "$lock")"
    lock_owner="$(cat "$lock/wrapper_pid" 2>/dev/null || true)"
    if pid_alive "$lock_owner"; then
        echo "slot$n: lock owner $lock_owner live; leaving alone"
        continue
    fi

    if [[ ! -f "$lease" ]]; then
        lock_mtime="$(stat -f %m "$lock" 2>/dev/null || stat -c %Y "$lock" 2>/dev/null || echo 0)"
        lock_age=$(( $(date +%s) - lock_mtime ))
        if [[ -z "$lock_owner" && $lock_age -lt 5 ]]; then
            echo "slot$n: ownerless lock age ${lock_age}s; publication may be pending — leaving alone"
            continue
        fi
        echo "slot$n: LOCK WITHOUT LEASE (dead owner=${lock_owner:-missing}) — releasing lock"
        if [[ $DRY_RUN -ne 1 ]]; then
            if lock_changed_hands "$lock" "$lock_owner" "$lock_id"; then
                echo "slot$n:   lock changed hands since it was read (owner was ${lock_owner:-missing}) — NOT releasing"
                continue
            fi
            rm -f "$lock/wrapper_pid"
            rmdir "$lock" 2>/dev/null || true
        fi
        DID_ANYTHING=1
        continue
    fi

    wpid="$(lease_get "$lease" wrapper_pid)"
    epid="$(lease_get "$lease" emu_pid)"
    emu_start="$(lease_get "$lease" emu_start)"
    label="$(lease_get "$lease" label)"
    start="$(lease_get "$lease" start)"
    # The name this slot's emulator ACTUALLY runs as, from the lease's recorded
    # binary path (ss-slot-boot.sh writes `binary=$BINARY`). A fork rename or a
    # custom --binary must not silently defeat the identity check below.
    emu_bin="$(lease_get "$lease" binary)"
    emu_name="SheepShaver"
    [[ -n "$emu_bin" ]] && emu_name="$(basename "$emu_bin")"
    age="?"
    [[ -n "$start" ]] && age=$(( $(date +%s) - start ))

    stale_reason=""
    if [[ $ALL -eq 1 ]]; then
        # SPARE-LIVE GUARD (2026-08 incident). --all used to mark EVERY leased slot
        # stale and then SIGTERM/SIGKILL its emulator — which killed another agent's
        # in-flight boot when someone ran `ss-reap.sh --all` to tidy up. A running
        # gate is a live emulator; never kill one. So under --all, leave a slot alone
        # when its emulator is alive AND still the launched binary, OR its wrapper
        # is alive. --all now force-reaps ONLY slots that are provably not live (the
        # wave has finished / the run is orphaned: emulator gone, a zombie, or
        # PID-reused). The lock-owner check above already spares a live wrapper via
        # the lock; this closes the case where the wrapper has exited but the
        # emulator is still up.
        if { pid_alive "$epid" && pid_is_emu "$epid" "$emu_name"; } || pid_alive "$wpid"; then
            echo "slot$n: --all: LIVE run left alone (wrapper=$wpid emu=$epid name=$emu_name) — spare-live guard"
            continue
        fi
        stale_reason="--all requested (slot not live: wrapper ${wpid:-<none>} dead, emulator ${epid:-<none>} gone/zombie/not-$emu_name)"
    elif ! pid_alive "$wpid"; then
        stale_reason="wrapper pid $wpid dead"
    elif [[ -n "$MAX_AGE" && "$age" != "?" && "$age" -gt "$MAX_AGE" ]]; then
        st="$(pid_state "$epid")"
        if ! pid_alive "$epid" || [[ "$st" == Z* ]]; then
            stale_reason="lease age ${age}s > ${MAX_AGE}s and emulator dead-or-zombie (state=${st:-gone})"
        fi
    fi

    if [[ -z "$stale_reason" ]]; then
        echo "slot$n: leased and healthy (label=$label wrapper=$wpid emu=$epid age=${age}s) — leaving alone"
        continue
    fi

    DID_ANYTHING=1
    echo "slot$n: STALE (label=$label wrapper=$wpid emu=$epid age=${age}s): $stale_reason"

    # Kill the emulator only if the recorded PID is alive AND still the launched binary.
    keep_disks=0
    if pid_alive "$epid"; then
        if pid_is_lease_emu "$epid" "$emu_name" "$emu_start"; then
            if [[ $DRY_RUN -eq 1 ]]; then
                echo "slot$n:   would kill $emu_name pid $epid (TERM, then KILL after ${GRACE}s)"
            else
                echo "slot$n:   killing $emu_name pid $epid (TERM, then KILL after ${GRACE}s)"
                kill_emu "$epid"
            fi
        else
            echo "slot$n:   pid $epid is alive but NOT $emu_name (PID reuse) — another binary, or started after this lease's emulator; not killing"
            # Same name but too young: almost certainly a reused pid, but a forward clock
            # step can make a real orphan look the same. Release the slot (it is provably
            # not ours to hold), but keep the run's disk copies so a still-running orphan
            # never loses its disk under it (#2246 red team).
            pid_is_emu "$epid" "$emu_name" && keep_disks=1
        fi
    else
        echo "slot$n:   emulator pid ${epid:-<none>} already dead"
    fi

    if [[ $DRY_RUN -eq 1 ]]; then
        if [[ $keep_disks -eq 1 ]]; then
            echo "slot$n:   would release slot, KEEPING per-run disk copies (same-name pid may still use them)"
        else
            echo "slot$n:   would release slot + delete per-run disk copies (logs kept)"
        fi
        continue
    fi

    # Record the reap in the lease, release the lock, drop bulky disk copies.
    [[ -z "${NS_REAP_TEST_RELEASE_DELAY:-}" ]] || sleep "$NS_REAP_TEST_RELEASE_DELAY"
    if lock_changed_hands "$lock" "$lock_owner" "$lock_id"; then
        # Nothing below may run: the lease, the lock and everything under runs/
        # now belong to whoever took the slot.
        echo "slot$n:   lock changed hands since it was read (owner was ${lock_owner:-missing}) — NOT releasing, per-run disk copies untouched"
        continue
    fi
    {
        echo "reaped_by=$$ ($(whoami))"
        echo "reaped_at=$(date '+%Y-%m-%d %H:%M:%S')"
        echo "reaped_reason=$stale_reason"
    } >> "$lease" 2>/dev/null || true
    rm -f "$lock/wrapper_pid"
    rmdir "$lock" 2>/dev/null || true
    if [[ $keep_disks -eq 1 ]]; then
        echo "slot$n:   released; per-run disk copies KEPT (pid $epid has this lease's binary name, so it could still be using them)"
    else
        find "$dir/runs" \( -name '*.dsk' -o -name '*.img' -o -name 'ata-clone-*' \) -type f -delete 2>/dev/null || true
        echo "slot$n:   released (logs kept under $dir/runs)"
    fi
done

[[ $DID_ANYTHING -eq 1 ]] || echo "ss-reap: nothing stale; all slots free or healthy"
