#!/bin/bash
# ns-measurement-lease.sh -- hold builds and gates while a SCORED measurement runs.
#
# WHY THIS FILE EXISTS.  /tmp/ns-boot-lock serialises boots, not compiles.  On
# 2026-09-24 (#1938 arm-1 RESULT comment, VERIFIED) a parallel agent's builds and
# gates ran during a pre-registered measurement matrix and pushed its "quiet"
# cells to load5 11-17.5.  load5 cannot witness that inside a loaded cell,
# because the stressor IS the load.  This helper is the cooperative half of the
# fix: a scored runner advertises `measurement=1`, and builds/gates that call
# this helper wait for it to end.  (The other half is ns-load-ab's compiler
# census, which voids an arm that was contaminated anyway.)
#
# WHAT COUNTS AS A MEASUREMENT LEASE.  Either key=value file below whose lines
# include exactly `measurement=1` AND a numeric `pid=` that is still alive:
#   $NS_BOOT_LOCK_ROOT/owner   (default /tmp/ns-boot-lock/owner)  -- one arm
#   $NS_MEASUREMENT_LEASE      (default /tmp/ns-measurement-lease) -- a whole
#                              matrix, including the gaps between arms when
#                              the boot lock is released
# An ordinary boot hold (no `measurement=1`) never blocks a build: functional
# boots are not timing-sensitive (HOW-WE-WORK "Boots").  A marker whose pid is
# dead, or which has no pid at all, is reported and IGNORED -- a crashed runner
# must not stall every build on the host; the boot-lock reclaim rules in
# README-slots still govern the lock directory itself.
#
# WHAT IT DOES NOT ESTABLISH.  It is cooperative.  A build started by hand, from
# an older checkout, or by anything that does not call this helper is not held;
# ns-load-ab's census is the witness for that case.  A clear answer means "no
# live marker at the instant of the check", not "no measurement is running".
#
# USAGE
#   ns-measurement-lease.sh check                      exit 0 clear, 3 held
#   ns-measurement-lease.sh wait [--who TEXT] [--max-wait S] [--poll S] [--quiet]
#                                                      exit 0 clear/overridden,
#                                                      3 still held at max-wait
#   --quiet prints nothing when no lease is held (the override banner included);
#   a held lease is always reported.  src/Unix/ns-measurement-lease.mk uses it so a
#   plain `make` on a clear host looks exactly as it did before #2064.
#
# RECEIPT (#2064).  When NS_GATES_IGNORE_MEASUREMENT=1 proceeds over a lease that IS
# held, one line is appended to $NS_MEASUREMENT_RECEIPTS and echoed to stderr:
#   ts=<epoch> who=<--who> caller_pid=<pid> user=<login> cwd=<dir> lease=<HELD line(s)>
# so the lease owner can attribute a contaminated arm by time and caller rather than
# guess from a census sample.  Nothing is written when no lease is held, and a
# receipt that cannot be written is reported, never fatal.
#
# ENV
#   NS_BOOT_LOCK_ROOT              boot-lock directory     default /tmp/ns-boot-lock
#   NS_MEASUREMENT_LEASE           matrix lease file       default /tmp/ns-measurement-lease
#   NS_MEASUREMENT_WAIT            wait bound, seconds     default NS_HOST_WAIT, else 7200 (one bound, Ken 2026-11-08)
#   NS_MEASUREMENT_POLL            poll interval, seconds  default 15
#   NS_MEASUREMENT_RECEIPTS        override receipts       default /tmp/ns-measurement-lease.receipts
#   NS_GATES_IGNORE_MEASUREMENT=1  proceed anyway, printed LOUDLY on stderr (every time, except --quiet on a clear host).
#                                  Anything built under it may have contaminated the
#                                  measurement; say so to its owner.

set -u

PROG=ns-measurement-lease.sh
BOOT_LOCK_ROOT="${NS_BOOT_LOCK_ROOT:-/tmp/ns-boot-lock}"
MATRIX_LEASE="${NS_MEASUREMENT_LEASE:-/tmp/ns-measurement-lease}"
RECEIPTS="${NS_MEASUREMENT_RECEIPTS:-/tmp/ns-measurement-lease.receipts}"

die() { echo "$PROG: $*" >&2; exit 2; }

kv_get() {  # kv_get <file> <key> -- first value of key=..., empty if absent
    sed -n "s/^$2=//p" "$1" 2>/dev/null | head -1
}

pid_alive() {
    # ps rather than kill -0: kill -0 on another user's process fails with
    # EPERM, which would misread a live foreign holder as dead.
    ps -p "$1" >/dev/null 2>&1
}

# probe <file>: prints one line describing the file and returns
#   0 = live measurement lease, 1 = no measurement lease here.
probe() {
    local f="$1" pid purpose
    [[ -r "$f" ]] || return 1
    grep -qx 'measurement=1' "$f" 2>/dev/null || return 1
    pid="$(kv_get "$f" pid)"
    purpose="$(kv_get "$f" purpose)"
    if [[ ! "$pid" =~ ^[0-9]+$ ]]; then
        echo "[MEASUREMENT-LEASE] IGNORED source=$f reason=no-pid purpose=${purpose:-?}"
        return 1
    fi
    if ! pid_alive "$pid"; then
        echo "[MEASUREMENT-LEASE] IGNORED source=$f reason=pid-dead pid=$pid purpose=${purpose:-?}"
        return 1
    fi
    echo "[MEASUREMENT-LEASE] HELD source=$f pid=$pid started=$(kv_get "$f" started) expires=$(kv_get "$f" expires) purpose=${purpose:-?}"
    return 0
}

cmd_check() {
    local held=1
    probe "$BOOT_LOCK_ROOT/owner" && held=0
    probe "$MATRIX_LEASE" && held=0
    if [[ $held -eq 0 ]]; then
        return 3
    fi
    echo "[MEASUREMENT-LEASE] CLEAR (no live measurement=1 marker in $BOOT_LOCK_ROOT/owner or $MATRIX_LEASE)"
    return 0
}

override_banner() {
    {
        echo "================================================================================"
        echo " $PROG: NS_GATES_IGNORE_MEASUREMENT=1 -- NOT waiting for a measurement lease."
        echo " who: $1"
        echo " $2"
        echo " Anything this runs while a lease is HELD may contaminate that measurement."
        echo " Tell its owner (purpose= above); their census will void the affected arm."
        echo "================================================================================"
    } >&2
}

# write_receipt <who> <state>: one attributable line per override that ran over a
# HELD lease.  The caller is our parent (make, gates.sh), not this helper.
write_receipt() {
    local line
    line="[MEASUREMENT-LEASE] RECEIPT ts=$(date +%s) who=$1 caller_pid=$PPID user=$(id -un 2>/dev/null) cwd=$PWD lease=$(printf '%s' "$2" | grep ' HELD ' | tr '\n' ' ' | sed 's/ *$//')"
    echo "$line" >&2
    if ! printf '%s\n' "$line" >> "$RECEIPTS" 2>/dev/null; then
        echo "$PROG: could not append the receipt to $RECEIPTS; quote the RECEIPT line above to the lease owner" >&2
    fi
}

cmd_wait() {
    local who="unnamed caller" max="${NS_MEASUREMENT_WAIT:-${NS_HOST_WAIT:-7200}}" poll="${NS_MEASUREMENT_POLL:-15}" quiet=0
    while [[ $# -gt 0 ]]; do
        case "$1" in
            --who) who="${2:-}"; shift 2 ;;
            --max-wait) max="${2:-}"; shift 2 ;;
            --poll) poll="${2:-}"; shift 2 ;;
            --quiet) quiet=1; shift ;;
            *) die "unknown wait argument: $1" ;;
        esac
    done
    [[ "$max" =~ ^[0-9]+$ ]] || die "--max-wait must be whole seconds: $max"
    [[ "$poll" =~ ^[0-9]+$ && "$poll" -gt 0 ]] || die "--poll must be positive whole seconds: $poll"
    local state rc start now
    state="$(cmd_check)"; rc=$?
    if [[ $quiet -eq 1 && $rc -eq 0 ]]; then
        return 0
    fi
    if [[ "${NS_GATES_IGNORE_MEASUREMENT:-0}" == "1" ]]; then
        if [[ $rc -eq 3 ]]; then
            override_banner "$who" "A measurement lease IS held right now:"$'\n'"$state"
            write_receipt "$who" "$state"
        else
            override_banner "$who" "(no measurement lease was held at this check)"
        fi
        printf '%s\n' "$state"
        return 0
    fi
    if [[ $rc -eq 0 ]]; then
        printf '%s\n' "$state"
        return 0
    fi
    start=$(date +%s)
    echo "$PROG: $who is WAITING (up to ${max}s, polling every ${poll}s) for a scored measurement to end:"
    printf '%s\n' "$state"
    echo "$PROG: override (contaminates that measurement): NS_GATES_IGNORE_MEASUREMENT=1"
    while :; do
        now=$(date +%s)
        if (( now - start >= max )); then
            echo "$PROG: $who gave up after $((now - start))s; the measurement lease is still held:"
            cmd_check
            return 3
        fi
        sleep "$poll"
        state="$(cmd_check)"; rc=$?
        if [[ $rc -eq 0 ]]; then
            echo "$PROG: measurement lease released after $(( $(date +%s) - start ))s; $who proceeds"
            printf '%s\n' "$state"
            return 0
        fi
    done
}

CMD="${1:-}"
[[ $# -gt 0 ]] && shift
case "$CMD" in
    check) cmd_check ;;
    wait) cmd_wait "$@" ;;
    -h|--help) sed -n '2,55p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) die "usage: $PROG check | wait [--who TEXT] [--max-wait S] [--poll S] [--quiet]" ;;
esac
