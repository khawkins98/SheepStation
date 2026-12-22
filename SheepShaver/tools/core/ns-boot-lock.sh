#!/bin/bash
# ns-boot-lock.sh -- shared/exclusive boot admission backed by #3021-hardened kernel flock (#39).
#
# Usage:
#   ns-boot-lock.sh shared    [--purpose TEXT] [--wait SECONDS] [--refuse-rc N] -- COMMAND...
#   ns-boot-lock.sh exclusive [--purpose TEXT] [--wait SECONDS] [--drain-wait SECONDS]
#                             [--refuse-rc N] [--measurement] -- COMMAND...
#   ns-boot-lock.sh status
#
# WHY (#39): replaces the legacy 1,342-line mkdir + 60 s dead-PID reclaim pool with
# kernel flock(2) via ns_flock.py (instant release on crash/SIGKILL, FIFO fairness,
# #3021 O_NOFOLLOW/O_NONBLOCK/trusted-ancestor hardening). Raises default shared boot
# concurrency from 3 to 6 (NS_BOOT_SHARED_MAX=6, empirically validated 6/6 and 8/8
# clean on 10-core Apple Silicon). Uses /tmp/ns-boot-flock ($NS_BOOT_FLOCK_ROOT) with
# a read-only transition check on legacy /tmp/ns-boot-lock/owner so pre-PR worktrees
# are never deadlocked or bypassed during cutover.
set -uo pipefail

_SELF_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [[ -d "$_SELF_DIR/sheeplib" ]]; then
    SCRIPT_DIR="$_SELF_DIR"
    CORE_DIR="$([[ -d "$_SELF_DIR/core" ]] && printf '%s' "$_SELF_DIR/core" || printf '%s' "$_SELF_DIR")"
else
    SCRIPT_DIR="$(cd "$_SELF_DIR/.." && pwd)"
    CORE_DIR="$_SELF_DIR"
fi
NS_FLOCK="$CORE_DIR/ns_flock.py"

die() { printf 'ns-boot-lock: ERROR: %s\n' "$*" >&2; exit 2; }

# Root selection: explicit NS_BOOT_FLOCK_ROOT wins; NS_BOOT_SHARED_ROOT (used by
# isolated test suites) is honored when set, then NS_HOST_EXCLUSIVE_ROOT; otherwise
# the unified /tmp/ns-boot-flock.  #62: the same chain as ss-slot-boot.sh,
# tools/gates.sh and ns_flock.boot_flock_root(), which the e2e admission check uses;
# a holder published elsewhere would be refused there.
FLOCK_ROOT="${NS_BOOT_FLOCK_ROOT:-${NS_BOOT_SHARED_ROOT:-${NS_HOST_EXCLUSIVE_ROOT:-/tmp/ns-boot-flock}}}"
# Only check the host legacy /tmp/ns-boot-lock when operating on the real host
# pool (or when NS_BOOT_LOCK_ROOT is explicitly set), so isolated unit tests
# with private flock roots never stall on another worktree's real host lock.
if [[ -n "${NS_BOOT_LOCK_ROOT:-}" ]]; then
    LEGACY_BOOT_ROOT="$NS_BOOT_LOCK_ROOT"
elif [[ "$FLOCK_ROOT" == "/tmp/ns-boot-flock" ]]; then
    LEGACY_BOOT_ROOT="/tmp/ns-boot-lock"
else
    LEGACY_BOOT_ROOT=""
fi
SHARED_MAX="${NS_BOOT_SHARED_MAX:-6}"
POLL_S="${NS_BOOT_LOCK_POLL_S:-0.5}"

# Internal helper retained for ss-slot-boot.sh slot-root #3021 verification.
if [[ "${1:-}" == "__slots" ]]; then
    target="${2:-}"
    [[ -n "$target" ]] || die "__slots requires a directory path"
    exec python3 -I -S -c '
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import ns_flock
try:
    fd = ns_flock.open_trusted_root(Path(sys.argv[2]), create=True, shared_sticky=False)
    import os; os.close(fd)
except OSError as exc:
    print(f"ns-boot-lock: ERROR: {exc}", file=sys.stderr)
    sys.exit(2)
' "$SCRIPT_DIR" "$target"
fi

mode="${1:-}"; shift || true
purpose="unnamed boot"
wait_s="${NS_HOST_WAIT:-7200}"
drain_s=""
refuse_rc=3
measurement=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --purpose) purpose="${2:?}"; shift 2 ;;
        --wait) wait_s="${2:?}"; shift 2 ;;
        --drain-wait) drain_s="${2:?}"; shift 2 ;;
        --refuse-rc) refuse_rc="${2:?}"; shift 2 ;;
        --measurement) measurement=1; shift ;;
        --) shift; break ;;
        *) die "unknown option $1 (use -- before the command)" ;;
    esac
done

[[ "$SHARED_MAX" =~ ^[1-9][0-9]*$ ]] || die "NS_BOOT_SHARED_MAX must be a positive integer"
[[ "$wait_s" =~ ^[0-9]+$ ]] || die "--wait / NS_HOST_WAIT must be whole seconds"
[[ -z "$drain_s" || "$drain_s" =~ ^[0-9]+$ ]] || die "--drain-wait must be whole seconds"
[[ "$refuse_rc" =~ ^[0-9]+$ && "$refuse_rc" -le 255 ]] || die "--refuse-rc must be 0-255"

command -v python3 >/dev/null 2>&1 || die "Python 3 is required for boot admission"

if [[ "$mode" == "status" ]]; then
    exec python3 -I -S "$NS_FLOCK" status \
        --root "$FLOCK_ROOT" \
        --cap "$SHARED_MAX" \
        --legacy-boot-root "$LEGACY_BOOT_ROOT"
fi

case "$mode" in
    shared|exclusive) ;;
    *) die "usage: ns-boot-lock.sh shared|exclusive [--purpose T] [--wait S] -- CMD... | status" ;;
esac
[[ $# -gt 0 ]] || die "no command given after --"
[[ "$mode" == shared && $measurement == 1 ]] &&
    die "--measurement needs exclusive mode (a timing run cannot share the host)"

# --drain-wait is accepted for backward compatibility; with kernel flock, LOCK_EX
# waits for and drains shared holders in one step bounded by the larger wait window.
effective_wait="$wait_s"
if [[ -n "$drain_s" && "$drain_s" -gt "$effective_wait" ]]; then
    effective_wait="$drain_s"
fi

exec python3 -I -S "$NS_FLOCK" run \
    --root "$FLOCK_ROOT" \
    --mode "$mode" \
    --cap "$SHARED_MAX" \
    --wait "$effective_wait" \
    --poll "$POLL_S" \
    --refuse-rc "$refuse_rc" \
    --purpose "$purpose" \
    --label "ns-boot-lock" \
    --admit-env "NS_BOOT_ADMITTED" \
    --legacy-boot-root "$LEGACY_BOOT_ROOT" \
    -- "$@"
