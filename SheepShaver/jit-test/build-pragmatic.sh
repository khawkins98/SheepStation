#!/bin/bash
# Fresh local build receipt for the opt-in differential; never bypass host locks.
set -euo pipefail
cd "$(dirname "$0")/../.."
[[ $# == 1 && "$1" == /* && ! -e "$1" ]] || { echo 'usage: build-pragmatic.sh NEW_ABSOLUTE_OUTPUT_DIR' >&2; exit 2; }
mkdir -p "$1"
ppc_build_output=$(cd "$1" && pwd)
GATES_LIB_ONLY=1 source tools/gates.sh
TIER=ppc-differential-build
REASON='fresh opt-in PPC differential executable'
python3 tools/gate_receipt.py start "$ppc_build_output/invocation.json" --tier "$TIER" --reason "$REASON"
ppc_build_status=UNMEASURED
ppc_build_rc=2
finish() {
    local receipt_rc=0
    if python3 tools/gate_receipt.py finish "$ppc_build_output/invocation.json" --exit "$ppc_build_rc" --status "$ppc_build_status"; then
        :
    else
        receipt_rc=$?
    fi
    # Release must run even when receipt finalization fails or its helper died.
    gates_host_lock_release || true
    if [[ $ppc_build_rc == 0 && $receipt_rc != 0 ]]; then exit "$receipt_rc"; fi
}
trap finish EXIT
trap 'ppc_build_status=INTERRUPTED; ppc_build_rc=130; exit 130' INT
trap 'ppc_build_status=INTERRUPTED; ppc_build_rc=143; exit 143' TERM
trap 'ppc_build_status=INTERRUPTED; ppc_build_rc=129; exit 129' HUP
# The owner file may disappear during lock handoff. The acquire helper handles
# that absence; conditional invocation prevents shell errexit/pipefail from
# aborting its internal observation pipeline before it can finish acquiring.
if gates_host_lock_acquire; then
    :
else
    ppc_build_rc=$?
    exit "$ppc_build_rc"
fi
started=$(date -u +%Y-%m-%dT%H:%M:%SZ)
python3 tools/gate_receipt.py gate-start "$ppc_build_output/invocation.json" --name build-ss --extractor none --start "$started" --log "$ppc_build_output/build.log" --kind external-argv -- make -C SheepShaver build-ss
set +e
make -C SheepShaver build-ss > "$ppc_build_output/build.log" 2>&1
ppc_build_rc=$?
set -e
ppc_build_status=FAIL
[[ $ppc_build_rc != 0 ]] || ppc_build_status=PASS
python3 tools/gate_receipt.py binary "$ppc_build_output/invocation.json" --stage after-build:build-ss SheepShaver/src/Unix/SheepShaver
python3 tools/gate_receipt.py gate "$ppc_build_output/invocation.json" --name build-ss --extractor none --start "$started" --end "$(date -u +%Y-%m-%dT%H:%M:%SZ)" --exit "$ppc_build_rc" --status "$ppc_build_status" --log "$ppc_build_output/build.log" --kind external-argv -- make -C SheepShaver build-ss
exit "$ppc_build_rc"
