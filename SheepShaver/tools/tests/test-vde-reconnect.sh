#!/bin/bash
# Real-libvdeplug lifecycle gate for #891. This is a pre-guest host transport
# probe; it proves production connection ownership, not guest network traffic.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PROBE_DIR="$(mktemp -d /tmp/newsheep-vde-reconnect.XXXXXX)"
SOCKET="$PROBE_DIR/switch"
LABEL="vde-reconnect-$$"
SWITCH_PID=""
BOOT_PID=""
BOOT_LOG=""

cleanup() {
	if [[ -n "$BOOT_PID" ]] && kill -0 "$BOOT_PID" 2>/dev/null; then
		stop_pid_bounded "$BOOT_PID" || true
	fi
	if [[ -n "$SWITCH_PID" ]] && kill -0 "$SWITCH_PID" 2>/dev/null; then
		stop_pid_bounded "$SWITCH_PID" || true
	fi
}

stop_pid_bounded() {
	local pid="$1"
	kill -TERM "$pid" 2>/dev/null || true
	for _ in {1..50}; do
		if ! kill -0 "$pid" 2>/dev/null; then
			wait "$pid" 2>/dev/null || true
			return 0
		fi
		sleep 0.1
	done
	# This is only failed-gate cleanup and targets the exact PID owned above.
	# A second bound prevents cleanup itself from recreating the hang under test.
	kill -KILL "$pid" 2>/dev/null || true
	for _ in {1..50}; do
		if ! kill -0 "$pid" 2>/dev/null; then
			wait "$pid" 2>/dev/null || true
			return 0
		fi
		sleep 0.1
	done
	return 1
}
trap cleanup EXIT INT TERM

start_switch() {
	vde_switch -s "$SOCKET" --nostdin >>"$PROBE_DIR/switch.log" 2>&1 &
	SWITCH_PID=$!
	for _ in {1..100}; do
		[[ -S "$SOCKET/ctl" ]] && return 0
		sleep 0.05
	done
	echo "VDE-RECONNECT-GATE: switch did not publish its control socket" >&2
	return 1
}

command -v vde_switch >/dev/null || {
	echo "VDE-RECONNECT-GATE: vde_switch is required (brew install vde)" >&2
	exit 2
}

start_switch
"$ROOT/tools/sheep" boot --profile vde-reconnect -- \
	--label "$LABEL" -- --ether "vde:$SOCKET" >"$PROBE_DIR/wrapper.log" 2>&1 &
BOOT_PID=$!

# The unique slot label finds only this runner's lease. Waiting for the armed
# send is the positive control that the endpoint was healthy before replacement.
for _ in {1..300}; do
	LEASE="$(rg -l "^label=$LABEL$" /tmp/ss-slots/slot*/lease 2>/dev/null | head -1 || true)"
	if [[ -n "$LEASE" ]]; then
		RUN_DIR="$(sed -n 's/^rundir=//p' "$LEASE" | head -1)"
		BOOT_LOG="$RUN_DIR/boot.log"
		rg -q 'VDE-PROBE phase=armed generation=1' "$BOOT_LOG" 2>/dev/null && break
	fi
	kill -0 "$BOOT_PID" 2>/dev/null || break
	sleep 0.1
done

if [[ -z "$BOOT_LOG" ]] || ! rg -q 'VDE-PROBE phase=armed generation=1' "$BOOT_LOG"; then
	echo "VDE-RECONNECT-GATE: no healthy-path send; evidence in $PROBE_DIR" >&2
	exit 1
fi

# Stop only the switch PID created above. Its stale per-client socket makes the
# next send fail, while a new control socket at the same path models replacement.
stop_pid_bounded "$SWITCH_PID"
SWITCH_PID=""
sleep 1
start_switch

# Require a second independent flap. One successful reopen can still hide a
# stale-owner or one-shot state bug; generation 3 proves the policy rearms.
for _ in {1..200}; do
	rg -q 'VDE-PROBE phase=reconnected generation=2' "$BOOT_LOG" 2>/dev/null && break
	kill -0 "$BOOT_PID" 2>/dev/null || break
	sleep 0.05
done
if ! rg -q 'VDE-PROBE phase=reconnected generation=2' "$BOOT_LOG"; then
	echo "VDE-RECONNECT-GATE: first replacement did not reconnect; evidence in $PROBE_DIR" >&2
	exit 1
fi
stop_pid_bounded "$SWITCH_PID"
SWITCH_PID=""
sleep 1
start_switch

# Never let the acceptance gate inherit the shutdown bug it is intended to
# catch. The profile has its own deadline, but this local bound also covers a
# wrapper that remains alive after its emulator child has stopped producing.
for _ in {1..500}; do
	kill -0 "$BOOT_PID" 2>/dev/null || break
	sleep 0.1
done
if kill -0 "$BOOT_PID" 2>/dev/null; then
	echo "VDE-RECONNECT-GATE: bounded probe exit timed out; evidence in $PROBE_DIR" >&2
	exit 1
fi
set +e
wait "$BOOT_PID"
STATUS=$?
set -e
BOOT_PID=""
stop_pid_bounded "$SWITCH_PID" || true
SWITCH_PID=""

rg 'VDE-NET|VDE-PROBE' "$BOOT_LOG"
if [[ $STATUS -ne 0 ]] ||
	! rg -q 'VDE-PROBE phase=reset generation=4 PASS' "$BOOT_LOG" ||
	! rg -q 'VDE-NET state=stopped opens=4 closes=4 live=0' "$BOOT_LOG"; then
	echo "VDE-RECONNECT-GATE: FAIL status=$STATUS evidence=$PROBE_DIR" >&2
	exit 1
fi
echo "VDE-RECONNECT-GATE: PASS evidence=$PROBE_DIR"
