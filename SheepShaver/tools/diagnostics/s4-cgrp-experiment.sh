#!/usr/bin/env bash
# s4-cgrp-experiment.sh — S4 interrupt-delivery 2-way experiment (Track A TESTER).
#
# Empirically answers: is the S4 NK->68k-level-1 break ONLY the CGRP+0x20<2 gate,
# or is the plumbing broken independent of it? Runs two slot boots with an
# IDENTICAL instrument set (discipline: only the LEVER changes), then diffs:
#
#   A baseline        — frontier config, no lever              (gate blocks, expect OP_IRQ=0)
#   B force-CGRP       — NS_TEST_FORCE_CGRP=1 (test scaffold)   (does forcing the gate help?)
#
# REQUIRES a binary built WITH the NS_TEST_FORCE_CGRP scaffold (Track A worktree).
# Point at it with --binary or NS_SLOT_BINARY; else the wrapper's default is used.
#
# Usage:  s4-cgrp-experiment.sh [--timeout N] [--binary PATH]
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
[[ -d "$HERE/sheeplib" ]] || HERE="$(cd "$HERE/.." && pwd)"
TIMEOUT=60
BINARG=()
while [[ $# -gt 0 ]]; do
  case "$1" in
    --timeout) TIMEOUT="$2"; shift 2 ;;
    --binary)  BINARG=(--binary "$2"); shift 2 ;;
    *) echo "unknown arg: $1" >&2; exit 2 ;;
  esac
done

GATES="NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1 NS_M18_LIVE_KDP=1 \
NS_NW_PIC=1 NS_NW_HOST_IRQ=1 NS_NW_IRQ_CONSUME=1 NS_M18_HEAVY_68K=1 \
NS_M18_UI_USB_FEATURE=1 NS_M18_DTBASE_PROPAGATE=1 NS_M18_EXT_VECTOR_GATE=1"
# Constant instrument set across both arms (positive-control discipline).
INSTR="NS_CR2_TRACE=1 NS_EMULOP_COUNTS=1 NS_IRQ_TRACE=1 NS_PROBE_PC=0x503148e0:r22,[r22:0x80]"

"$HERE/ss-reap.sh" >/dev/null 2>&1 || true

run() {  # $1=label  $2=extra-env
  local meta; meta="$(mktemp)"
  "$HERE/ss-slot-boot.sh" --label "$1" --timeout "$TIMEOUT" "${BINARG[@]}" \
      --env "$GATES $INSTR $2" > "$meta" 2>&1 || true
  grep -oE "LOG=[^ ]+" "$meta" | cut -d= -f2
}

echo ">> S4 2-way experiment (timeout=${TIMEOUT}s) — booting A/B concurrently ..." >&2
run s4-A-baseline  ''                     >/dev/null &
run s4-B-forcecgrp 'NS_TEST_FORCE_CGRP=1' >/dev/null &
wait
# (subshell captures don't propagate; re-derive the newest 2 logs deterministically)
mapfile -t LOGS < <(ls -1t /tmp/ss-slots/slot*/runs/*/boot.log 2>/dev/null | head -2 | sort)
echo >&2
python3 "$HERE/diagnostics/s4-chain-probe.py" --compare "${LOGS[@]}"
echo >&2
echo ">> logs:" >&2; printf '   %s\n' "${LOGS[@]}" >&2
