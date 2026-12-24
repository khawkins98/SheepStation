#!/bin/bash
# ss-intervene.sh — causal intervention differential (TRUTH-PROTOCOL Mechanism 4)
#
# Proves or refutes a causal claim "effect E is sourced from cell C" by running
# multiple BASELINE arms (no perturbation) and one PERTURBED arm (with an
# NS_SEED_MEM poke) and comparing the observed effect value extracted from each
# arm's boot log.
#
# A causal claim may only be VERIFIED (not merely SUSPECTED) when this tool
# produces a conclusive INTERVENTION: EFFECT or INTERVENTION: NO-EFFECT AND
# --reached liveness controls were satisfied in ALL arms. See
# docs/TRUTH-PROTOCOL.md "Mechanism 4" and the worked ECB+0x15c example.
#
# Usage:
#   ss-intervene.sh --poke 'SPEC' --effect-marker 'REGEX' \
#                   --reached 'CTRL1;;CTRL2' \
#                   [--runs N] [--env 'K=V K=V'] \
#                   [--timeout N] [--label NAME]
#
# Options:
#   --poke SPEC          NS_SEED_MEM value for the perturbed arm. Accepts any
#                        form documented in CLAUDE.md "Guest Memory Seeding":
#                          immediate:    0xADDR=0xVALUE
#                          PC-triggered: 0xPC:0xADDR=0xVALUE
#                        The baseline arms do NOT receive this poke.
#   --effect-marker RE   grep -E regex matching the effect site in the boot log.
#                        Effect-value extraction rule (applied in order):
#                          1. Take the LAST line in the log matching RE.
#                          2. Strip everything up to and including the end of the
#                             RE match on that line, leaving the TRAILING text.
#                          3. Extract the first 0x[0-9a-fA-F]+ or decimal token
#                             from the trailing text (i.e. immediately after the
#                             marker, NOT after the last '=' in the whole line).
#                          4. If no numeric token follows, compare the full
#                             trimmed matched line (noted in output).
#                        If RE is absent in any arm → INTERVENTION: INCONCLUSIVE.
#   --reached 'P1;;P2'   ';;'-separated fixed-string liveness controls. ALL arms
#                        must contain ALL patterns; if any is absent in any arm
#                        → INTERVENTION: INCONCLUSIVE (not evidence either way).
#                        REQUIRED for a conclusive verdict. Without --reached,
#                        ALL outcomes are UNCONTROLLED and exit 4 (INCONCLUSIVE).
#                        Use durable catalog markers: '[DR68K] first instruction',
#                        'EXT delivered #1', etc.
#   --runs N             Number of BASELINE arms (default 2). The baseline is run N
#                        times WITHOUT the poke to check determinism. If the N
#                        baseline arms DISAGREE on the extracted value →
#                        INTERVENTION: INCONCLUSIVE (non-deterministic baseline).
#                        Only if all N arms agree is the poke arm run and compared.
#   --env 'K=V K=V'      Extra env vars for ALL arms (space-separated, same
#                        convention as ss-slot-boot.sh --env). The poke is appended
#                        as a separate token in the perturbed arm only.
#   --timeout N          Boot timeout per arm, seconds (default 45).
#   --label NAME         Label prefix for slot leases (default: "intervene").
#                        Arms are labelled NAME-baseline-N and NAME-perturbed.
#
# Verdict vocabulary (TRUTH-PROTOCOL §contract):
#   INTERVENTION: EFFECT (baseline=<b> perturbed=<p>)   → causal link SUPPORTED  → exit 0
#     (only when --reached satisfied AND baseline is deterministic)
#   INTERVENTION: NO-EFFECT (value=<v>)                 → causal link REFUTED    → exit 3
#     (only when --reached satisfied AND baseline is deterministic)
#   INTERVENTION: INCONCLUSIVE                          → run is not evidence    → exit 4
#     INCONCLUSIVE-CAUSE: <why>                         always accompanies exit 4
#
# Exit 4 (INCONCLUSIVE) occurs when ANY of the following hold:
#   - --reached is absent (UNCONTROLLED)
#   - any --reached pattern absent in any arm
#   - baseline arms disagree (non-deterministic baseline)
#   - effect-marker absent in any arm
#
# Both RUNDIR and LOG paths are always printed for audit.
# Slots are acquired via ss-slot-boot.sh (never directly launching the emulator,
# never pkill-by-name). Clean up stale leases with ss-reap.sh after use.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
[[ -d "$SCRIPT_DIR/sheeplib" ]] || SCRIPT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
SLOT_BOOT="$SCRIPT_DIR/ss-slot-boot.sh"

POKE=""
EFFECT_MARKER=""
REACHED_RAW=""
ENV_EXTRA=""
TIMEOUT=45
LABEL="intervene"
RUNS=2

log()  { echo "ss-intervene: $*" >&2; }
warn() { echo "ss-intervene: WARNING: $*" >&2; }
die()  { echo "ss-intervene: ERROR: $*" >&2; exit 2; }

usage() { sed -n '2,55p' "$0" | sed 's/^# \{0,1\}//'; exit "${1:-0}"; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --poke)          POKE="$2";           shift 2 ;;
        --effect-marker) EFFECT_MARKER="$2";  shift 2 ;;
        --reached)       REACHED_RAW="$2";    shift 2 ;;
        --env)           ENV_EXTRA="$2";      shift 2 ;;
        --timeout)       TIMEOUT="$2";        shift 2 ;;
        --label)         LABEL="$2";          shift 2 ;;
        --runs)          RUNS="$2";           shift 2 ;;
        -h|--help)       usage 0 ;;
        *) echo "ss-intervene: unknown option: $1" >&2; usage 1 ;;
    esac
done

[[ -n "$POKE" ]]          || die "--poke is required"
[[ -n "$EFFECT_MARKER" ]] || die "--effect-marker is required"
[[ -x "$SLOT_BOOT" ]]     || die "ss-slot-boot.sh not found/not executable: $SLOT_BOOT"
[[ "$TIMEOUT" =~ ^[0-9]+$ ]] || die "--timeout must be an integer"
[[ "$RUNS" =~ ^[1-9][0-9]*$ ]] || die "--runs must be a positive integer"

# ---------------------------------------------------------------------------
# run_arm: launch one arm via ss-slot-boot.sh and extract LOG/RUNDIR paths.
#   $1 = label suffix ("baseline-N" or "perturbed")
#   $2 = poke token to inject as NS_SEED_MEM (empty string = no poke)
# Sets globals: RESULT_LOG, RESULT_RUNDIR, RESULT_RC
# ---------------------------------------------------------------------------
RESULT_LOG="" RESULT_RUNDIR="" RESULT_RC=0

run_arm() {
    local suffix="$1"
    local poke_token="$2"

    # Build env token array: caller extras first, then the poke (perturbed arm only).
    local env_tokens=()
    if [[ -n "$ENV_EXTRA" ]]; then
        read -r -a env_tokens <<< "$ENV_EXTRA"
    fi
    if [[ -n "$poke_token" ]]; then
        env_tokens+=("NS_SEED_MEM=$poke_token")
    fi

    local args=(--timeout "$TIMEOUT" --label "${LABEL}-${suffix}")
    if [[ ${#env_tokens[@]} -gt 0 ]]; then
        args+=(--env "${env_tokens[*]}")
    fi

    log "=== arm: $suffix (env: ${env_tokens[*]:-<defaults>}) ==="

    # Capture stdout (SLOT=…LOG=… line); ss-slot-boot.sh's stderr (tips, progress)
    # flows through to our stderr so the caller can see it.
    local raw_out
    set +e
    raw_out="$("$SLOT_BOOT" "${args[@]}")"
    RESULT_RC=$?
    set -e

    # Parse LOG= and RUNDIR= from the SLOT= output line.
    # Format: SLOT=N RUNDIR=<path> EXIT=<n> TIMED_OUT=0|1 LOG=<path> DIAG=<path>
    RESULT_LOG="$(echo "$raw_out"   | sed -n 's/.*LOG=\([^ ]*\).*/\1/p'    | head -1)"
    RESULT_RUNDIR="$(echo "$raw_out" | sed -n 's/.*RUNDIR=\([^ ]*\).*/\1/p' | head -1)"

    if [[ -z "$RESULT_LOG" ]]; then
        die "arm '$suffix': could not parse LOG= path from ss-slot-boot.sh output.\n  Raw output: $raw_out"
    fi
    if [[ ! -f "$RESULT_LOG" ]]; then
        die "arm '$suffix': LOG file does not exist: $RESULT_LOG"
    fi

    log "arm '$suffix' log: $RESULT_LOG (exit $RESULT_RC)"
}

# ---------------------------------------------------------------------------
# extract_effect: grep -E EFFECT_MARKER in $1, extract the first numeric token
#   (0x[0-9a-fA-F]+ or decimal) IMMEDIATELY AFTER the marker match on the
#   matched line — not the value after the last '='.
#   Falls back to full trimmed matched line if no numeric token follows.
#   Returns "ABSENT" if the marker is not found in the log.
# ---------------------------------------------------------------------------
extract_effect() {
    local logfile="$1"
    local matched
    matched="$(grep -E -- "$EFFECT_MARKER" "$logfile" 2>/dev/null | tail -1)" || true

    if [[ -z "$matched" ]]; then
        echo "ABSENT"
        return
    fi

    # Strip everything up to and including the FIRST match of the marker regex,
    # leaving just the text that follows it. Use perl for portable non-greedy
    # stripping (macOS BSD grep has no -P).
    local after_marker
    after_marker="$(printf '%s\n' "$matched" \
        | MARKER="$EFFECT_MARKER" perl -pe 's/.*?$ENV{MARKER}//')"

    # Extract the first 0x… hex or decimal token from the trailing text.
    local token
    token="$(printf '%s\n' "$after_marker" \
        | grep -oE '0x[0-9a-fA-F]+|[0-9]+' | head -1)" || true

    if [[ -n "$token" ]]; then
        echo "$token"
    else
        # No numeric token follows the marker — compare the full trimmed line.
        local full_trimmed
        full_trimmed="$(printf '%s\n' "$matched" \
            | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')"
        echo "$full_trimmed"
        warn "extract_effect: no numeric token after marker; using full matched line for comparison."
    fi
}

# ---------------------------------------------------------------------------
# check_reached_missing: for each ';;'-separated pattern in REACHED_RAW,
#   print "REACHED-MISS: <pat>" for each one absent in $1.
#   Prints nothing if all patterns are present.
# ---------------------------------------------------------------------------
check_reached_missing() {
    local logfile="$1"
    [[ -n "$REACHED_RAW" ]] || return 0
    while IFS= read -r pat; do
        [[ -n "$pat" ]] || continue
        if ! grep -qF -- "$pat" "$logfile" 2>/dev/null; then
            echo "REACHED-MISS: $pat"
        fi
    done < <(printf '%s\n' "${REACHED_RAW//;;/$'\n'}")
}

# ---------------------------------------------------------------------------
# MAIN
# ---------------------------------------------------------------------------

# FIX 1: --reached is REQUIRED for any conclusive verdict.
# Without it, all outcomes are UNCONTROLLED and exit 4.
CONTROLLED=1
if [[ -z "$REACHED_RAW" ]]; then
    warn "--reached not specified. ALL results will be [UNCONTROLLED] and exit 4 (INCONCLUSIVE)."
    warn "Provide durable catalog markers to make the differential admissible evidence."
    warn "Preferred: '[DR68K] first instruction', 'EXT delivered #1'"
    CONTROLLED=0
fi

# --- FIX 2: Run N baseline arms to check for non-determinism ---
BASELINE_LOGS=()
BASELINE_RUNDIRS=()
for ((i=1; i<=RUNS; i++)); do
    run_arm "baseline-${i}" ""
    BASELINE_LOGS+=("$RESULT_LOG")
    BASELINE_RUNDIRS+=("$RESULT_RUNDIR")
    echo "BASELINE[$i]: RUNDIR=$RESULT_RUNDIR  LOG=$RESULT_LOG"
done

# --- Run perturbed arm ---
run_arm "perturbed" "$POKE"
PERTURBED_LOG="$RESULT_LOG"
PERTURBED_RUNDIR="$RESULT_RUNDIR"
echo "PERTURBED:   RUNDIR=$PERTURBED_RUNDIR LOG=$PERTURBED_LOG"

# --- Liveness check: ALL arms must satisfy --reached (if provided) ---
INCONCLUSIVE=0
INCONCLUSIVE_CAUSE=""

if [[ -n "$REACHED_RAW" ]]; then
    LIVENESS_FAILED=0
    for ((i=0; i<${#BASELINE_LOGS[@]}; i++)); do
        miss="$(check_reached_missing "${BASELINE_LOGS[$i]}")"
        if [[ -n "$miss" ]]; then
            echo "BASELINE[$((i+1))] $miss"
            LIVENESS_FAILED=1
        fi
    done
    P_MISS="$(check_reached_missing "$PERTURBED_LOG")"
    if [[ -n "$P_MISS" ]]; then
        echo "PERTURBED $P_MISS"
        LIVENESS_FAILED=1
    fi
    if [[ $LIVENESS_FAILED -eq 1 ]]; then
        INCONCLUSIVE=1
        INCONCLUSIVE_CAUSE="liveness control(s) not satisfied in one or more arms — the run did not reach the effect site; the differential is not evidence."
    fi
fi

if [[ $INCONCLUSIVE -eq 1 ]]; then
    echo "INTERVENTION: INCONCLUSIVE"
    echo "INCONCLUSIVE-CAUSE: $INCONCLUSIVE_CAUSE"
    exit 4
fi

# --- Extract effect values from all baseline arms ---
BASELINE_VALS=()
for logfile in "${BASELINE_LOGS[@]}"; do
    val="$(extract_effect "$logfile")"
    BASELINE_VALS+=("$val")
done

# Print baseline effect values
for ((i=0; i<${#BASELINE_VALS[@]}; i++)); do
    echo "BASELINE[$((i+1))] effect: ${BASELINE_VALS[$i]}"
done

# FIX 2: Check determinism — all baseline arms must agree
BASELINE_AGREED="${BASELINE_VALS[0]}"
NONDETERMINISTIC=0
for val in "${BASELINE_VALS[@]}"; do
    if [[ "$val" != "$BASELINE_AGREED" ]]; then
        NONDETERMINISTIC=1
        break
    fi
done

if [[ $NONDETERMINISTIC -eq 1 ]]; then
    echo "INTERVENTION: INCONCLUSIVE"
    echo "INCONCLUSIVE-CAUSE: baseline is non-deterministic (values: ${BASELINE_VALS[*]}) — cannot attribute any change to the intervention."
    exit 4
fi

# --- Extract perturbed effect value ---
P_VAL="$(extract_effect "$PERTURBED_LOG")"
echo "PERTURBED effect: $P_VAL"

# Absent-marker check (either arm)
if [[ "$BASELINE_AGREED" == "ABSENT" || "$P_VAL" == "ABSENT" ]]; then
    echo "INTERVENTION: INCONCLUSIVE"
    echo "INCONCLUSIVE-CAUSE: effect-marker '$EFFECT_MARKER' not observed in one or more arms — effect site not reached or not logged. Consider a longer --timeout or a more durable --effect-marker."
    exit 4
fi

# --- Compare and emit verdict ---
if [[ "$BASELINE_AGREED" != "$P_VAL" ]]; then
    # Poke changed the effect.
    if [[ $CONTROLLED -eq 1 ]]; then
        # Both arms reached liveness controls AND baseline is deterministic → conclusive.
        echo "INTERVENTION: EFFECT (baseline=$BASELINE_AGREED perturbed=$P_VAL)"
        exit 0
    else
        # FIX 1: no --reached → UNCONTROLLED → exit 4, even for EFFECT.
        echo "INTERVENTION: EFFECT (baseline=$BASELINE_AGREED perturbed=$P_VAL) [UNCONTROLLED]"
        echo "INCONCLUSIVE-CAUSE: no --reached liveness control — an intervention result is not evidence without proof both arms reached the effect site."
        exit 4
    fi
else
    # Poke did not change the effect.
    if [[ $CONTROLLED -eq 1 ]]; then
        echo "INTERVENTION: NO-EFFECT (value=$BASELINE_AGREED)"
        exit 3
    else
        # FIX 1: no --reached → UNCONTROLLED → exit 4, even for NO-EFFECT.
        echo "INTERVENTION: NO-EFFECT (value=$BASELINE_AGREED) [UNCONTROLLED]"
        echo "INCONCLUSIVE-CAUSE: no --reached liveness control — an intervention result is not evidence without proof both arms reached the effect site."
        exit 4
    fi
fi
