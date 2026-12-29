#!/bin/bash
# Real Mac OS 8.6 producer/consumer lifecycle gate for #891.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PROBE_DIR="$(mktemp -d /tmp/newsheep-vde-guest-recovery.XXXXXX)"
SOCKET="$PROBE_DIR/switch"
LABEL="vde-guest-recovery-$$-${PROBE_DIR##*.}"
SWITCH_PID=""
BOOT_PID=""
UI_PID=""
PRE_PID=""
POST_PID=""
RUN_DIR=""
BOOT_LOG=""
LEASE=""
EMU_PID=""
PEER="${1:-$ROOT/build/host-tests/vde_guest_peer}"

# Slot numbers can be reused while a slow UI child is exiting. Never
# adopt the current occupant's PID during cleanup.
owns_guest() {
	local candidate
	[[ -n "$RUN_DIR" && -f "$LEASE" ]] || return 1
	# Pin the first published PID even if the guest never reaches idle.
	# Check all three fields in one lease read, including on early EXIT.
	candidate="$(awk -v label="$LABEL" -v run="$RUN_DIR" '
		/^label=/   {l++; if ($0 != "label=" label) bad=1}
		/^rundir=/  {r++; if ($0 != "rundir=" run) bad=1}
		/^emu_pid=/ {p++; pid=substr($0,9)}
		END {if (!bad && l==1 && r==1 && p==1) print pid}
	' "$LEASE")" || return 1
	[[ "$candidate" =~ ^[1-9][0-9]+$ ]] || return 1
	if [[ -z "$EMU_PID" ]]; then EMU_PID="$candidate"; fi
	[[ "$candidate" == "$EMU_PID" ]]
}

stop_pid_bounded() {
	local pid="$1"
	kill -TERM "$pid" 2>/dev/null || true
	for _ in {1..100}; do
		if ! kill -0 "$pid" 2>/dev/null; then
			wait "$pid" 2>/dev/null || true
			return 0
		fi
		sleep 0.1
	done
	# Cleanup targets only a PID created or resolved from this runner's unique
	# lease. The second bound prevents a failed acceptance gate from hanging CI.
	if [[ "$pid" == "$EMU_PID" ]] && ! owns_guest; then return 1; fi
	kill -KILL "$pid" 2>/dev/null || true
	for _ in {1..50}; do
		kill -0 "$pid" 2>/dev/null || return 0
		sleep 0.1
	done
	return 1
}

cleanup() {
	if [[ -n "$PRE_PID" ]] && kill -0 "$PRE_PID" 2>/dev/null; then
		stop_pid_bounded "$PRE_PID" || true
	fi
	if [[ -n "$POST_PID" ]] && kill -0 "$POST_PID" 2>/dev/null; then
		stop_pid_bounded "$POST_PID" || true
	fi
	if [[ -n "$UI_PID" ]] && kill -0 "$UI_PID" 2>/dev/null; then
		stop_pid_bounded "$UI_PID" || true
	fi
	if owns_guest && kill -0 "$EMU_PID" 2>/dev/null; then
		stop_pid_bounded "$EMU_PID" || true
	fi
	if [[ -n "$BOOT_PID" ]] && kill -0 "$BOOT_PID" 2>/dev/null; then
		stop_pid_bounded "$BOOT_PID" || true
	fi
	if [[ -n "$SWITCH_PID" ]] && kill -0 "$SWITCH_PID" 2>/dev/null; then
		stop_pid_bounded "$SWITCH_PID" || true
	fi
}
trap cleanup EXIT INT TERM

start_switch() {
	vde_switch -s "$SOCKET" --nostdin >>"$PROBE_DIR/switch.log" 2>&1 &
	SWITCH_PID=$!
	for _ in {1..100}; do
		[[ -S "$SOCKET/ctl" ]] && return 0
		sleep 0.05
	done
	echo "VDE-GUEST-RECOVERY: switch did not publish its control socket" >&2
	return 1
}

command -v vde_switch >/dev/null || {
	echo "VDE-GUEST-RECOVERY: vde_switch is required (brew install vde)" >&2
	exit 2
}
VDE_VERSION="$(vde_switch --version 2>&1 | head -1)"
[[ -x "$ROOT/e2e/.venv/bin/python" ]] || {
	echo "VDE-GUEST-RECOVERY: run 'make e2e-setup' first" >&2
	exit 2
}

[[ -x "$PEER" ]] || { echo "Build the VDE guest peer first" >&2; exit 2; }
start_switch
NS_E2E_CONSOLE_TRANSPORT=shm PYTHONPATH="$ROOT/e2e" "$ROOT/e2e/.venv/bin/python" "$ROOT/e2e/vde_guest_ui.py" \
	--dump-dir "$PROBE_DIR/uidump" --boot-info "$PROBE_DIR/boot.info" \
	--ready-file "$PROBE_DIR/guest-ready" \
	--first-trigger "$PROBE_DIR/first-trigger" \
	--post-trigger "$PROBE_DIR/post-trigger" >"$PROBE_DIR/ui.log" 2>&1 &
UI_PID=$!

"$ROOT/tools/sheep" boot --profile oracle-86-cfm-watch -- \
	--timeout 300 --label "$LABEL" \
	--env "NS_UI_DUMP_DIR=$PROBE_DIR/uidump" \
	--env NS_ETHER_DLPI_TRACE=1 --env NS_ETHER_RX_TRACE=1 \
	--env NS_CONSOLE_MANAGED=1 --env "NS_CONSOLE_OWNER_PID=$UI_PID" \
	-- --noclipboard true --extfs false --vncserver false --ether "vde:$SOCKET" >"$PROBE_DIR/wrapper.log" 2>&1 &
BOOT_PID=$!

# Resolve only the unique lease created above. The guest disk, prefs, VNC port,
# and emulator PID all come from that lease; no user preference or disk is used.
for _ in {1..300}; do
	LEASE="$(rg -l "^label=$LABEL$" /tmp/ss-slots/slot*/lease 2>/dev/null | head -1 || true)"
	if [[ -n "$LEASE" ]]; then
		RUN_DIR="$(sed -n 's/^rundir=//p' "$LEASE" | head -1)"
		BOOT_LOG="$RUN_DIR/boot.log"
		[[ -f "$RUN_DIR/prefs" ]] && break
	fi
	kill -0 "$BOOT_PID" 2>/dev/null || break
	sleep 0.1
done
if [[ -z "$RUN_DIR" || ! -f "$RUN_DIR/prefs" ]]; then
	echo "VDE-GUEST-RECOVERY: slot launch failed; evidence=$PROBE_DIR" >&2
	exit 1
fi
VNC_PORT="$(sed -n 's/^vncport //p' "$RUN_DIR/prefs" | head -1)"
# The wrapper publishes prefs before the emulator PID. Mac OS 8.6
# sometimes omits READY until after Finder accepts input. Wait for
# first idle here and require live desktop samples in the UI client.
idle=false
for _ in {1..1000}; do
	if owns_guest && rg -q '^\[BOOT\] idle ' "$BOOT_LOG" 2>/dev/null; then
		idle=true
		break
	fi
	kill -0 "$BOOT_PID" 2>/dev/null || break
	sleep 0.1
done
if [[ "$idle" != true ]] || ! owns_guest; then
	echo "VDE-GUEST-RECOVERY: no owned idle guest; evidence=$PROBE_DIR" >&2
	exit 1
fi

printf 'boot_log=%s\nvnc_port=%s\nemu_pid=%s\n' \
	"$BOOT_LOG" "${VNC_PORT:-0}" "${EMU_PID:-}" >"$PROBE_DIR/boot.info.tmp"
mv "$PROBE_DIR/boot.info.tmp" "$PROBE_DIR/boot.info"
for _ in {1..1200}; do
	[[ -f "$PROBE_DIR/guest-ready" ]] && break
	kill -0 "$UI_PID" 2>/dev/null || break
	sleep 0.1
done
if [[ ! -f "$PROBE_DIR/guest-ready" ]]; then
	echo "VDE-GUEST-RECOVERY: guest producer setup failed; evidence=$PROBE_DIR" >&2
	exit 1
fi

"$PEER" "$SOCKET" 45 --first >"$PROBE_DIR/pre.log" 2>&1 &
PRE_PID=$!
touch "$PROBE_DIR/first-trigger"
if ! wait "$PRE_PID"; then
	echo "VDE-GUEST-RECOVERY: no pre-loss guest frame; evidence=$PROBE_DIR" >&2
	exit 1
fi
PRE_PID=""

# Replace only this runner's switch. A successful host reconnect is necessary
# but not sufficient; the same guest UI producer must emit through generation 2.
stop_pid_bounded "$SWITCH_PID"
SWITCH_PID=""
sleep 1
start_switch
for _ in {1..300}; do
	rg -q 'VDE-NET state=connected recovered_after_attempt=' "$BOOT_LOG" && break
	sleep 0.1
done
if ! rg -q 'VDE-NET state=connected recovered_after_attempt=' "$BOOT_LOG"; then
	echo "VDE-GUEST-RECOVERY: backend did not reconnect; evidence=$PROBE_DIR" >&2
	exit 1
fi

"$PEER" "$SOCKET" 45 --echo-first >"$PROBE_DIR/post.log" 2>&1 &
POST_PID=$!
touch "$PROBE_DIR/post-trigger"
if ! wait "$POST_PID"; then
	echo "VDE-GUEST-RECOVERY: no post-loss guest frame; evidence=$PROBE_DIR" >&2
	exit 1
fi
POST_PID=""
if ! wait "$UI_PID"; then
	echo "VDE-GUEST-RECOVERY: guest UI completion failed; evidence=$PROBE_DIR" >&2
	exit 1
fi
UI_PID=""

for _ in {1..100}; do
	rg -q '\[ETHER-RX\].*source=52:54:00:12:34:57 result=guest-driver-returned' \
		"$BOOT_LOG" && break
	sleep 0.1
done
if ! rg -q '\[ETHER-RX\].*source=52:54:00:12:34:57 result=guest-driver-returned' \
	"$BOOT_LOG"; then
	echo "VDE-GUEST-RECOVERY: peer frame did not cross guest-driver boundary; evidence=$PROBE_DIR" >&2
	exit 1
fi

owns_guest || { echo "VDE guest lease changed" >&2; exit 1; }
# Chooser owns the guest event loop for the whole unsuccessful NBP search, so a
# Power-key shutdown request cannot be used as this gate's cleanup. Stop only the
# emulator PID from our unique lease. This SIGTERM is explicitly not lifecycle
# evidence: the target's `test-vde-reconnect` prerequisite independently proves
# repeated flaps, explicit reset, and balanced opens/closes on the production path.
kill -TERM "$EMU_PID"
for _ in {1..300}; do
	kill -0 "$BOOT_PID" 2>/dev/null || break
	sleep 0.1
done
if kill -0 "$BOOT_PID" 2>/dev/null; then
	echo "VDE-GUEST-RECOVERY: guest shutdown did not finish; evidence=$PROBE_DIR" >&2
	exit 1
fi
set +e
wait "$BOOT_PID"
set -e
BOOT_PID=""
stop_pid_bounded "$SWITCH_PID" || true
SWITCH_PID=""

cat "$PROBE_DIR/pre.log"
cat "$PROBE_DIR/post.log"
rg 'VDE-NET|ETHER-RX' "$BOOT_LOG"
echo "VDE-GUEST-RECOVERY: endpoint=$VDE_VERSION"
echo "VDE-GUEST-RECOVERY: PASS evidence=$PROBE_DIR"
