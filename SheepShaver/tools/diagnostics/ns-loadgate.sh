#!/bin/sh
# ns-loadgate.sh -- the canonical host-load gate for measured boots.  It REFUSES.
#
# WHY THIS FILE EXISTS.  Until 2026-09-18 every agent wrote its own `bootgate.sh`
# into its own evidence directory from a copied recipe.  Each copy read the
# 1-minute load average, waited up to 300 s for it to fall to 6, and then printed
# `LOADGATE=LOAD-HIGH-ACCEPTED` and booted anyway.  Three defects, all of which
# published wrong results:
#
#   (a) it ACCEPTED.  An arm that could not run in a known regime ran in an
#       unknown one and its numbers were published as if comparable.  A
#       "non-reproduction" of a merged fix, a withdrawn outcome-ladder rung and
#       the reopening of #1608 all trace back to that.
#   (b) `load1` is too twitchy to be a regime test.  It is an instantaneous dip
#       in a queue that has not drained.
#   (c) the threshold of 6 admitted hosts this policy intends to exclude.
#
# WHY load5 AND WHY 4.  `load1` can report a momentary dip in a queue that has
# not drained.  `load5` is the precondition field because it makes that
# transient visible for longer while still reacting within a run-admission
# window.
#
# 4 is a standing conservative policy bound, not a fitted boundary.  This
# comment neither validates nor recalibrates it.  Historical guest outcomes,
# including `sel 9 VMMarkCleanUnused`, are not evidence for this threshold;
# that progress rung was retracted.  K2 is not calibration evidence either:
# it was never canonically gated.  Quote the verdict receipt for a run, not
# this rationale.
#
#   WHAT THIS GATE DOES NOT ESTABLISH.  The load average is a PROXY.  Nothing
#   here shows the load average is the mechanism; the mechanism is presumably
#   contention for the emulator's CPU thread, which the load average only
#   correlates with.  A host-side proxy can therefore be fooled (a single
#   pinned spinner barely moves load5; heavy but blocked I/O inflates it).  The
#   instrument that would supersede this one is an IN-BAND guest-rate witness --
#   guest 60 Hz ticks per wall-clock second, measured inside the run -- because
#   that measures the quantity the claims actually depend on.  Until such a
#   witness exists, this gate is the precondition filter, and every sample it
#   takes records all three averages plus CPU idle so a better metric can be
#   derived from the same records retrospectively rather than re-run.
#
# WHAT IT REFUSES TO DO.  The gate never kills a boot.  Requirement, not
# oversight: it is invoked before a run, and its `monitor`/`report` half only
# makes a mid-run invasion LEGIBLE afterwards.  Voiding a run is the caller's
# decision against the caller's pre-registered void rule (HOW-WE-WORK, "Write
# void rules for the failure class").  A gate that killed a boot it did not
# start would destroy the evidence needed to adjudicate it.
#
# USAGE
#   ns-loadgate.sh wait    [--log FILE] [--mode v1|v2|pcore_v2] [--pid PID]
#                                                       gate before/during run; REFUSES (exit 3)
#   ns-loadgate.sh sample  [--log FILE] [--phase NAME] [--mode ...] [--pid PID]
#                                                       append one sample
#   ns-loadgate.sh monitor  --log FILE [--interval S] [--duration S] [--mode ...] [--pid PID]
#                                                       sample during a run (background this)
#   ns-loadgate.sh report   --log FILE [--phase NAME] [--mode ...]
#                                                       summary + verdict, always exit 0
#
# ENV (all overridable; none of these change any arm's behaviour)
#   NS_LOADGATE_MODE         v1 (default) | v2 | pcore_v2
#   NS_LOADGATE_PID          optional emulator PID for v2 RUSAGE_INFO_V4 starvation
#   NS_LOADGATE_MAX          threshold                        default 4 (v1) / 75 (v2)
#   NS_LOADGATE_METRIC       load1 | load5 | load15 (v1)      default load5
#                            pcore_non_self_busy | pcore_busy_pct | pcore_v2 (v2)
#   NS_LOADGATE_WAIT         max seconds to wait for settle   default 300
#   NS_LOADGATE_POLL         seconds between samples          default 30 (v1) / 1 (v2)
#   NS_LOADGATE_CONSEC       consecutive quiet samples        default 3 (v1) / 2 (v2)
#   NS_LOADGATE_V2_INTERVAL  sampling window in seconds (v2)  default 0.25
#   NS_LOADGATE_ACCEPT_HIGH  1 = proceed anyway (opt-out)     default 0
#   NS_LOADGATE_LOG          default --log path               default none (stdout only)
#   NS_LOADGATE_LOADAVG_CMD  command printing a loadavg line  default `sysctl -n vm.loadavg`
#                            TEST HOOK ONLY.  It exists so the offline tests can
#                            drive every branch without a loaded host; using it
#                            to feed a real gate a fabricated load is forging a
#                            measurement (HOW-WE-WORK, "Do not forge values").
#   NS_LOADGATE_CPUIDLE_CMD  command printing a CPU row     default `iostat -c 2`
#                            Side-record only; never gated on.  Same test-hook
#                            caveat as above.
#   NS_LOADGATE_V2_CMD       command printing v2 telemetry    default `host_load.py sample`
#                            TEST HOOK ONLY.  Same no-forging rule as above.
#
# EXIT CODES.  0 PASS or ACCEPTED-HIGH; 2 usage/unreadable load source;
# 3 REFUSED.  `report` and `monitor` always exit 0 -- they describe, they do not
# adjudicate.

set -u

PROG=ns-loadgate.sh
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
HOST_LOAD_PY="$SCRIPT_DIR/../sheeplib/host_load.py"

die() { echo "$PROG: $*" >&2; exit 2; }

[ $# -ge 1 ] || die "usage: $PROG {wait|sample|monitor|report} [--log FILE] [--phase NAME] [--interval S] [--duration S] [--mode v1|v2|pcore_v2] [--pid PID]"
CMD=$1; shift
PHASE=""
LOG=${NS_LOADGATE_LOG:-}
GATE_MODE=""
GATE_PID=${NS_LOADGATE_PID:-}
POLL_ARG=""
MONITOR_DURATION=""
while [ $# -gt 0 ]; do
    case "$1" in
      --log) [ $# -ge 2 ] || die "--log needs a value"; LOG=$2; shift 2 ;;
      --phase) [ $# -ge 2 ] || die "--phase needs a value"; PHASE=$2; shift 2 ;;
      --interval) [ $# -ge 2 ] || die "--interval needs a value"; POLL_ARG=$2; shift 2 ;;
      --duration) [ $# -ge 2 ] || die "--duration needs a value"; MONITOR_DURATION=$2; shift 2 ;;
      --mode) [ $# -ge 2 ] || die "--mode needs a value"; GATE_MODE=$2; shift 2 ;;
      --pid) [ $# -ge 2 ] || die "--pid needs a value"; GATE_PID=$2; shift 2 ;;
      *) die "unknown option '$1'" ;;
    esac
done

MODE=${GATE_MODE:-${NS_LOADGATE_MODE:-v1}}
case "$MODE" in
  v1|v2|pcore_v2) ;;
  *) die "NS_LOADGATE_MODE must be v1, v2 or pcore_v2 (got '$MODE')" ;;
esac

ACCEPT_HIGH=${NS_LOADGATE_ACCEPT_HIGH:-0}
WAIT_CAP=${NS_LOADGATE_WAIT:-300}
LOADAVG_CMD=${NS_LOADGATE_LOADAVG_CMD:-"sysctl -n vm.loadavg"}
CPUIDLE_CMD=${NS_LOADGATE_CPUIDLE_CMD:-"iostat -c 2"}
V2_CMD=${NS_LOADGATE_V2_CMD:-}
V2_INTERVAL=${NS_LOADGATE_V2_INTERVAL:-0.25}

if [ "$MODE" = "v1" ]; then
    MAX=${NS_LOADGATE_MAX:-4}
    METRIC=${NS_LOADGATE_METRIC:-load5}
    POLL=${POLL_ARG:-${NS_LOADGATE_POLL:-30}}
    CONSEC=${NS_LOADGATE_CONSEC:-3}
    case "$METRIC" in
      load1|load5|load15) ;;
      *) die "NS_LOADGATE_METRIC must be load1, load5 or load15 (got '$METRIC')" ;;
    esac
else
    MAX=${NS_LOADGATE_MAX:-75}
    METRIC=${NS_LOADGATE_METRIC:-pcore_non_self_busy}
    POLL=${POLL_ARG:-${NS_LOADGATE_POLL:-1}}
    CONSEC=${NS_LOADGATE_CONSEC:-2}
    case "$METRIC" in
      pcore_non_self_busy|pcore_busy_pct|pcore_v2) ;;
      *) die "NS_LOADGATE_METRIC for mode=$MODE must be pcore_non_self_busy, pcore_busy_pct or pcore_v2 (got '$METRIC')" ;;
    esac
    if [ -n "$GATE_PID" ]; then
        case "$GATE_PID" in
          ''|*[!0-9]*) die "--pid / NS_LOADGATE_PID must be a positive integer (got '$GATE_PID')" ;;
        esac
        [ "$GATE_PID" -gt 0 ] || die "--pid / NS_LOADGATE_PID must be > 0 (got '$GATE_PID')"
    fi
fi

case "$MAX" in
  ''|*[!0-9.]*) die "NS_LOADGATE_MAX must be a number (got '$MAX')" ;;
esac

# Both source hooks are run through `sh -c` so they are COMMAND LINES, not
# word-split token lists: an unquoted `$CMD` expansion left the shell quotes in
# `echo '... 2.85'` as literal characters, so the final average stopped looking
# numeric and the reader silently shifted one field left.
#
# `sysctl -n vm.loadavg` prints `{ 45.88 84.46 74.05 }`.  Accept that, a bare
# triple, or an `uptime`-style tail, so the same reader works if the source is
# swapped.  Prints "l1 l5 l15", or nothing if no triple could be found.
#
# Take the LAST three numeric tokens, not the first three: `uptime` prefixes the
# averages with "up 35 days, 13 users", and a first-three reader silently
# returned `load1=35 load5=13` -- a fabricated pair that would have passed or
# failed the gate for no reason.  Caught by test_parses_an_uptime_style_tail.
read_loadavg() {
    sh -c "$LOADAVG_CMD" 2>/dev/null | awk '
        {
            gsub(/[{},]/, " ")
            n = 0
            for (i = 1; i <= NF; i++)
                if ($i ~ /^[0-9]+(\.[0-9]+)?$/) v[++n] = $i
            if (n >= 3) { print v[n-2], v[n-1], v[n]; exit }
        }'
}

# Percent of CPU idle, best effort.  Recorded, never gated on: it is here so a
# future analysis can test a better metric against these same samples without
# re-running anything.  Prints "na" when unavailable rather than failing, because
# an unavailable side-record must not refuse a boot the load average would allow.
#
# macOS `iostat -c 2` ends each row with `us sy id  1m 5m 15m`; the load columns
# are always printed with two decimals, so the LAST INTEGER field is `id`.  The
# second sample is the one with a meaningful interval, hence `-c 2` and END.
read_cpu_idle() {
    sh -c "$CPUIDLE_CMD" 2>/dev/null | awk 'END { for (i = NF; i >= 1; i--) if ($i ~ /^[0-9]+$/) { print $i; exit } print "na" }' \
        || echo na
}

read_v2_telemetry() {
    if [ -n "$V2_CMD" ]; then
        sh -c "$V2_CMD" 2>/dev/null
    elif [ -n "$GATE_PID" ]; then
        python3 -I "$HOST_LOAD_PY" sample --interval "$V2_INTERVAL" --pid "$GATE_PID" 2>/dev/null
    else
        python3 -I "$HOST_LOAD_PY" sample --interval "$V2_INTERVAL" 2>/dev/null
    fi
}

v2_field() {  # $1 line  $2 key
    echo "$1" | awk -v k="$2" '{
        for (i = 1; i <= NF; i++) {
            split($i, kv, "=")
            if (kv[1] == k) { print kv[2]; exit }
        }
    }'
}

metric_value() {  # $1 l1  $2 l5  $3 l15
    case "$METRIC" in
      load1) echo "$1" ;; load5) echo "$2" ;; load15) echo "$3" ;;
    esac
}

le_threshold() { awk -v a="$1" -v b="$MAX" 'BEGIN { exit !(a <= b) }'; }

emit() {  # append to the log if we have one, always echo
    echo "$1"
    [ -n "$LOG" ] && echo "$1" >> "$LOG"
    return 0
}

now_iso() { date -u '+%Y-%m-%dT%H:%M:%SZ'; }

take_sample() {  # $1 phase -> emits a sample line, sets SAMPLE_METRIC/SAMPLE_L1/SAMPLE_L5/SAMPLE_CONFOUNDED
    SAMPLE_CONFOUNDED=0
    _tri=$(read_loadavg)
    if [ "$MODE" = "v1" ]; then
        [ -n "$_tri" ] || die "could not read a load average from: $LOADAVG_CMD"
        _l1=$(echo "$_tri" | awk '{print $1}')
        _l5=$(echo "$_tri" | awk '{print $2}')
        _l15=$(echo "$_tri" | awk '{print $3}')
        SAMPLE_METRIC=$(metric_value "$_l1" "$_l5" "$_l15")
        SAMPLE_L1=$_l1
        SAMPLE_L5=$_l5
        emit "[LOADGATE-SAMPLE] t=$(now_iso) phase=$1 load1=$_l1 load5=$_l5 load15=$_l15 cpu_idle=$(read_cpu_idle)"
        return 0
    fi

    if [ -n "$_tri" ]; then
        _l1=$(echo "$_tri" | awk '{print $1}')
        _l5=$(echo "$_tri" | awk '{print $2}')
        _l15=$(echo "$_tri" | awk '{print $3}')
    else
        _l1="0.00"; _l5="0.00"; _l15="0.00"
    fi
    _v2=$(read_v2_telemetry)
    [ -n "$_v2" ] || die "could not read v2 P-core/rusage telemetry"
    _pcore_busy=$(v2_field "$_v2" "pcore_busy_pct")
    _pcore_nonself=$(v2_field "$_v2" "pcore_non_self_busy")
    _pcore_cores=$(v2_field "$_v2" "pcore_cores")
    _overall_idle=$(v2_field "$_v2" "overall_idle_pct")
    case "$_pcore_busy" in ''|*[!0-9.]*) die "v2 telemetry invalid pcore_busy_pct='$_pcore_busy'" ;; esac
    case "$_pcore_nonself" in ''|*[!0-9.]*) die "v2 telemetry invalid pcore_non_self_busy='$_pcore_nonself'" ;; esac
    if [ "$METRIC" = "pcore_busy_pct" ]; then
        SAMPLE_METRIC=$_pcore_busy
    else
        SAMPLE_METRIC=$_pcore_nonself
    fi
    SAMPLE_L1=$_l1
    SAMPLE_L5=$_l5
    _idle="na"
    if [ -n "$_overall_idle" ]; then
        _idle=$(awk -v v="$_overall_idle" 'BEGIN { printf "%d", v + 0.5 }')
    elif [ -n "${NS_LOADGATE_CPUIDLE_CMD:-}" ]; then
        _idle=$(read_cpu_idle)
    fi
    _extra="mode=$MODE pcore_busy_pct=$_pcore_busy pcore_non_self_busy=$_pcore_nonself"
    [ -n "$_pcore_cores" ] && _extra="$_extra pcore_cores=$_pcore_cores"
    if [ -n "$GATE_PID" ]; then
        _cpu_share=$(v2_field "$_v2" "cpu_share")
        _starvation=$(v2_field "$_v2" "starvation")
        _d_insn=$(v2_field "$_v2" "d_instructions")
        _conf=$(v2_field "$_v2" "confounded")
        [ -n "$_cpu_share" ] && [ -n "$_starvation" ] || die "v2 telemetry missing RUSAGE_INFO_V4 fields for pid=$GATE_PID"
        case "$_conf" in 0|1) ;; *) die "v2 telemetry invalid confounded='$_conf' for pid=$GATE_PID" ;; esac
        SAMPLE_CONFOUNDED=$_conf
        _extra="$_extra emu_pid=$GATE_PID cpu_share=$_cpu_share starvation=$_starvation confounded=$_conf"
        [ -n "$_d_insn" ] && _extra="$_extra d_instructions=$_d_insn"
    fi
    emit "[LOADGATE-SAMPLE] t=$(now_iso) phase=$1 load1=$_l1 load5=$_l5 load15=$_l15 cpu_idle=$_idle $_extra"
}

# Summarise the metric column of a sample log.  Sets STAT_N/MIN/MEAN/MAX/LAST/CONFOUNDED_N.
# A gate that reports only PASS repeats the failure this project keeps hitting,
# so the denominator (n) is part of every verdict line, including n=0.
summarise() {  # $1 logfile  $2 phase filter ('' = any)
    _sum_key=$METRIC
    [ "$_sum_key" = "pcore_v2" ] && _sum_key="pcore_non_self_busy"
    _out=$(awk -v metric="$_sum_key" -v want="$2" '
        /^\[LOADGATE-SAMPLE\]/ {
            phase = ""; val = ""; conf = 0
            for (i = 1; i <= NF; i++) {
                split($i, kv, "=")
                if (kv[1] == "phase") phase = kv[2]
                if (kv[1] == metric) val = kv[2]
                if (kv[1] == "confounded") conf = kv[2] + 0
            }
            if (want != "" && phase != want) next
            if (val == "") next
            # Force numeric: split() elements are strings in some awks, and a
            # string compare would rank "9.0" above "10.0" -- i.e. would hide
            # exactly the invasion this report exists to surface.
            v = val + 0
            n++; s += v; last = v
            if (conf > 0) conf_n++
            if (n == 1 || v < min) min = v
            if (n == 1 || v > max) max = v
        }
        END {
            if (n == 0) { print "0 na na na na 0"; exit }
            printf "%d %.2f %.2f %.2f %.2f %d\n", n, min, s / n, max, last, conf_n + 0
        }' "$1" 2>/dev/null)
    [ -n "$_out" ] || _out="0 na na na na 0"
    STAT_N=$(echo "$_out" | awk '{print $1}')
    STAT_MIN=$(echo "$_out" | awk '{print $2}')
    STAT_MEAN=$(echo "$_out" | awk '{print $3}')
    STAT_MAX=$(echo "$_out" | awk '{print $4}')
    STAT_LAST=$(echo "$_out" | awk '{print $5}')
    STAT_CONFOUNDED_N=$(echo "$_out" | awk '{print $6}')
}

cmd_wait() {
    _t0=$(date +%s)
    _n=0; _sum=0; _min=""; _max=""; _last=""
    while :; do
        take_sample pre
        _n=$((_n + 1))
        _last=$SAMPLE_METRIC
        _sum=$(awk -v a="$_sum" -v b="$SAMPLE_METRIC" 'BEGIN { printf "%.4f", a + b }')
        [ -z "$_min" ] && _min=$SAMPLE_METRIC
        [ -z "$_max" ] && _max=$SAMPLE_METRIC
        _min=$(awk -v a="$_min" -v b="$SAMPLE_METRIC" 'BEGIN { print (b < a) ? b : a }')
        _max=$(awk -v a="$_max" -v b="$SAMPLE_METRIC" 'BEGIN { print (b > a) ? b : a }')
        # #1653: a SINGLE sub-threshold sample is not a quiet host. A 5-minute
        # average decaying through the threshold reads "quiet" while instantaneous
        # load is already turning back up -- measured 2026-09-18: wait PASSed on
        # one sample at exactly 4.00, then load1 went 3.04 -> 34.15 in under four
        # minutes and invaded the boot. Two independent guards:
        # Guard: N CONSECUTIVE sub-threshold samples (NS_LOADGATE_CONSEC, default 3),
        # so a pass costs sustained quiet rather than one lucky reading.
        # ⚠ REJECTED alternative, recorded so it is not re-proposed: also refusing
        # while load1 > load5 ("load is rising"). The reference QUIET run that first
        # reached a settled Finder read `2.83 2.68 2.85` -- load1 ABOVE load5 -- so
        # that rule would have refused the very run we want. load1 > load5 is normal
        # on a recovering host and does not predict invasion.
        # What this does NOT establish: that the host stays quiet after we pass --
        # only `monitor`/`report` can say that, and an INVADED verdict still voids
        # the arm after the fact.
        if le_threshold "$SAMPLE_METRIC" && [ "${SAMPLE_CONFOUNDED:-0}" = "0" ]; then
            _consec=$(( ${_consec:-0} + 1 ))
            if [ "$_consec" -ge "$CONSEC" ]; then
                _verdict=PASS
                break
            fi
        else
            _consec=0
        fi
        _elapsed=$(( $(date +%s) - _t0 ))
        if [ "$_elapsed" -ge "$WAIT_CAP" ]; then
            if [ "$ACCEPT_HIGH" = 1 ]; then
                _verdict=ACCEPTED-HIGH
            else
                _verdict=REFUSED
            fi
            break
        fi
        sleep "$POLL"
    done

    _mean=$(awk -v s="$_sum" -v n="$_n" 'BEGIN { printf "%.2f", s / n }')
    _waited=$(( $(date +%s) - _t0 ))
    emit "[LOADGATE] verdict=$_verdict phase=pre metric=$METRIC threshold=$MAX observed=$_last samples=$_n min=$_min mean=$_mean max=$_max waited_s=$_waited wait_cap_s=$WAIT_CAP poll_s=$POLL accept_high=$ACCEPT_HIGH"

    case "$_verdict" in
      PASS) return 0 ;;
      ACCEPTED-HIGH)
        emit "[LOADGATE] NOTE host did not settle; NS_LOADGATE_ACCEPT_HIGH=1 so this run proceeds in an UNKNOWN regime. Do not compare its numbers with gated runs."
        return 0 ;;
      *)
        emit "[LOADGATE] REFUSING: $METRIC did not fall to $MAX within ${WAIT_CAP}s (last $_last over $_n samples). Re-run on a quiet host, or set NS_LOADGATE_ACCEPT_HIGH=1 if this arm genuinely does not depend on host load and say so in the claim."
        return 3 ;;
    esac
}

cmd_monitor() {
    [ -n "$LOG" ] || die "monitor needs --log FILE (or NS_LOADGATE_LOG)"
    _t0=$(date +%s)
    while :; do
        take_sample during >/dev/null
        [ -n "${MONITOR_DURATION:-}" ] && \
            [ $(( $(date +%s) - _t0 )) -ge "$MONITOR_DURATION" ] && break
        sleep "$POLL"
    done
    return 0
}

cmd_report() {
    [ -n "$LOG" ] || die "report needs --log FILE (or NS_LOADGATE_LOG)"
    summarise "$LOG" "${PHASE:-}"
    _verdict=UNMEASURED
    if [ "$STAT_N" -gt 0 ]; then
        if le_threshold "$STAT_MAX" && [ "${STAT_CONFOUNDED_N:-0}" = "0" ]; then
            _verdict=QUIET
        else
            _verdict=INVADED
        fi
    fi
    emit "[LOADGATE] verdict=$_verdict phase=${PHASE:-any} metric=$METRIC threshold=$MAX samples=$STAT_N min=$STAT_MIN mean=$STAT_MEAN max=$STAT_MAX last=$STAT_LAST accept_high=$ACCEPT_HIGH"
    if [ "$STAT_N" = 0 ]; then
        emit "[LOADGATE] NOTE no samples for phase=${PHASE:-any}: UNMEASURED, which is NOT a report of a quiet host."
    elif [ "$_verdict" = INVADED ]; then
        emit "[LOADGATE] NOTE the host exceeded $METRIC $MAX DURING the run (max $STAT_MAX over $STAT_N samples). Whether that voids the run is the caller's pre-registered decision; this gate does not void it."
    fi
    return 0
}

[ -n "$LOG" ] && { mkdir -p "$(dirname "$LOG")" 2>/dev/null; : ; }

case "$CMD" in
  wait)    cmd_wait ;;
  sample)  take_sample "${PHASE:-pre}" ;;
  monitor) cmd_monitor ;;
  report)  cmd_report ;;
  *) die "unknown command '$CMD'" ;;
esac
