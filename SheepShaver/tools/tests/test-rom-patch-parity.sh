#!/bin/bash
# #391 Slice 8: compare the pinned ROM's complete private transaction with the
# exact output of the four production PatchROM mutators that transaction models.

set -Eeuo pipefail
trap 'status=$?; echo "test-rom-patch-parity: INCONCLUSIVE: harness command failed (status $status)" >&2; exit 4' ERR

die_status() {
	local status="$1"
	shift
	echo "test-rom-patch-parity: $*" >&2
	exit "$status"
}

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
[[ -d "$SCRIPT_DIR/sheeplib" ]] || SCRIPT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
ROM_PATH="${1:-}"
PINNED_SHA256="281d53dcbb1037e4b0aac7592604877e1553708488c84f3f9f691986a396a9e8"

if [[ -z "$ROM_PATH" ]]; then
	echo "usage: $0 /absolute/path/to/newworld-rom-container" >&2
	exit 2
fi
if [[ "$ROM_PATH" != /* || ! -f "$ROM_PATH" ]]; then
	die_status 5 "REJECT: ROM path must name an existing absolute file: $ROM_PATH"
fi

WORK_DIR="$(mktemp -d /tmp/ss-rom-parity.XXXXXX)"
trap 'rm -rf "$WORK_DIR"' EXIT
ROM_SNAPSHOT="$WORK_DIR/pinned-rom.container"
cp "$ROM_PATH" "$ROM_SNAPSHOT"

if command -v shasum >/dev/null 2>&1; then
	ROM_SHA256="$(shasum -a 256 "$ROM_SNAPSHOT" | awk '{print $1}')"
else
	ROM_SHA256="$(sha256sum "$ROM_SNAPSHOT" | awk '{print $1}')"
fi
if [[ "$ROM_SHA256" != "$PINNED_SHA256" ]]; then
	die_status 5 "REJECT: ROM sha256 is $ROM_SHA256, expected $PINNED_SHA256"
fi
if [[ -e rpc_socket || -L rpc_socket ]]; then
	die_status 5 "REJECT: pre-existing rpc_socket discovery artifact"
fi
run_probe() {
	local loaded_rom="$1" container="$2" output="$3" expected="$4" status
	local assertion_args=(--expect '')
	if [[ -n "$expected" ]]; then
		# The parity diagnostic intentionally exits before the CPU banner. Give
		# the slot wrapper its exact liveness marker so #839's generic pre-CPU
		# refusal cannot mask a successfully completed diagnostic.
		assertion_args=(--expect "$expected")
	fi
	if NS_SLOT_ROM="$loaded_rom" "$SCRIPT_DIR/ss-slot-boot.sh" \
		--profile heavy-finder \
		"${assertion_args[@]}" \
		--absent '' \
		--reached '' \
		--timeout 30 \
		--setenv "NS_ROM_COMPAT_PARITY=$container" >"$output" 2>&1; then
		status=0
	else
		status=$?
	fi
	cat "$output"
	return "$status"
}

result_log() {
	local output="$1" result
	result="$(grep '^SLOT=' "$output" | tail -1 || true)"
	printf '%s\n' "$result" | sed -n 's/.* LOG=\([^ ]*\) DIAG=.*/\1/p'
}

assert_not_timed_out() {
	local output="$1" arm="$2" result
	result="$(grep '^SLOT=' "$output" | tail -1 || true)"
	if ! printf '%s\n' "$result" | grep -Eq '^SLOT=[^ ]+ RUNDIR=[^ ]+ EXIT=[^ ]+ TIMED_OUT=0 LOG=[^ ]+ DIAG=[^ ]+$'; then
		die_status 4 "INCONCLUSIVE: $arm did not prove TIMED_OUT=0"
	fi
}

EXPECTED_FP='CONFIG-FP: gates=TRAMPOLINE,NK_SUPERVISOR,PAGED_MMU,LIVE_KDP,NW_TRAMPOLINE,NW_PIC,NW_HOST_IRQ,NW_IRQ_CONSUME resolved=CUDA_SR_TIMER=1,JIT_MMIO_SITE_BINARY_SEARCH=1,JIT_MMIO_SITE_DIRECT=1,ADB_HLE_BRIDGE=1,CFGINFO_MIRROR=1,DEV_USB=1,DISPLAY_DEVICE=1,DTBASE_PROPAGATE=1,LIVE_KDP=1,LOWMEM_COHERENT=1,MMCB_MAP=1,NK_KDP_LIVE=1,NK_MEM_CARVE=1,NK_SUPERVISOR=1,NW_DISK_AUTOMOUNT=1,NW_NO_CLASSIC_VIAINT=1,OFCI_AAPL_INTERRUPTS=0,OFCI_ADB=1,OFCI_CHOSEN_IHANDLES=1,OFCI_COMPAT=1,OFCI_CPU_PROPS=1,OFCI_IC_CELLS2=1,OFCI_IC_PHANDLE=1,OFCI_INTERRUPTS=1,OFCI_MACHINE_ID=1,OFCI_MACIO_ADDR=1,OFCI_MACIO_CELLS=1,PAGED_MMU=1,POWERMGR_PARCEL=1,TRAMPOLINE=1,USB_HID_MOUSE=1,DEC_PUBLISHED=1,DR_R0_INVARIANT=1,EE_RISER=1,FE1F_SURFACE=1,HOST_IRQ=1,MM_POOL=1,MM_SWITCH=1,SC_SURFACE=1,TM_TRAPS=1 engine=jit kdp=live profile=newworld 68k=heavy network=off timescale=1 host3d=inactive/none/cpu'

assert_exact_once() {
	local log="$1" line="$2" label="$3" status="$4" count verdict
	count="$(grep -Fxc "$line" "$log" || true)"
	if [[ "$count" -ne 1 ]]; then
		case "$status" in
			3) verdict=FAIL ;;
			4) verdict=INCONCLUSIVE ;;
			5) verdict=REJECT ;;
		esac
		die_status "$status" "$verdict: expected exactly one $label marker, found $count"
	fi
}

assert_canonical_fingerprint() {
	local log="$1" count
	assert_exact_once "$log" "$EXPECTED_FP" CONFIG-FP 5
	count="$(grep -c '^CONFIG-FP:' "$log" || true)"
	if [[ "$count" -ne 1 ]]; then
		die_status 5 "REJECT: expected one total CONFIG-FP line, found $count"
	fi
}

line_number() {
	local log="$1" line="$2"
	grep -nFx "$line" "$log" | cut -d: -f1
}

assert_rpc_clean() {
	local log="$1" socket_path
	socket_path="$(sed -n 's/^\[RPC\] C2\.0 server listening at //p' "$log" | tail -1)"
	[[ -n "$socket_path" ]] || {
		die_status 3 "FAIL: run did not publish its RPC endpoint"
	}
	if [[ -e "$socket_path" || -S "$socket_path" || -e rpc_socket || -L rpc_socket ]]; then
		die_status 3 "FAIL: pre-guest exit left an RPC artifact"
	fi
}

POSITIVE_OUT="$WORK_DIR/positive.out"
if run_probe "$ROM_SNAPSHOT" "$ROM_SNAPSHOT" "$POSITIVE_OUT" \
	'[ROM-COMPAT-PARITY] diagnostic complete; exiting before guest execution'; then
	POSITIVE_STATUS=0
else
	POSITIVE_STATUS=$?
fi
assert_not_timed_out "$POSITIVE_OUT" accepted
if [[ "$POSITIVE_STATUS" -ne 0 ]]; then
	case "$POSITIVE_STATUS" in
		3) die_status 3 "FAIL: accepted probe exited 3" ;;
		4) die_status 4 "INCONCLUSIVE: accepted probe exited 4" ;;
		5) die_status 5 "REJECT: accepted probe exited 5" ;;
		*) die_status 4 "INCONCLUSIVE: accepted probe exited $POSITIVE_STATUS" ;;
	esac
fi
POSITIVE_LOG="$(result_log "$POSITIVE_OUT")"
[[ -f "$POSITIVE_LOG" ]] || {
	die_status 4 "INCONCLUSIVE: accepted probe log was not recorded"
}
ARMED='[ROM-COMPAT-PARITY] ARMED: sealed plan 88/88, private writes=1637, runtime publications=9, source/container/profile exact'
PASS='[ROM-COMPAT-PARITY] PASS: production/private byte+runtime parity bytes=5242880 mismatches=0 writes=1637 publications=9'
COMPLETE='[ROM-COMPAT-PARITY] diagnostic complete; exiting before guest execution'
assert_exact_once "$POSITIVE_LOG" "$ARMED" ARMED 3
assert_exact_once "$POSITIVE_LOG" "$PASS" PASS 3
assert_canonical_fingerprint "$POSITIVE_LOG"
assert_exact_once "$POSITIVE_LOG" "$COMPLETE" complete 3
ARMED_LINE="$(line_number "$POSITIVE_LOG" "$ARMED")"
PASS_LINE="$(line_number "$POSITIVE_LOG" "$PASS")"
FP_LINE="$(line_number "$POSITIVE_LOG" "$EXPECTED_FP")"
COMPLETE_LINE="$(line_number "$POSITIVE_LOG" "$COMPLETE")"
if ! (( ARMED_LINE < PASS_LINE && PASS_LINE < FP_LINE && FP_LINE < COMPLETE_LINE )); then
	die_status 3 "FAIL: accepted markers were out of order"
fi
if [[ "$(grep -c '^\[ROM-COMPAT-PARITY\]' "$POSITIVE_LOG" || true)" -ne 3 ]]; then
	die_status 3 "FAIL: accepted probe emitted an extra parity state"
fi
assert_rpc_clean "$POSITIVE_LOG"

# Fail-closed control: a container path different from the configured ROM must
# reach a live REFUSED marker, return REJECT status 5, and emit no other state.
NEGATIVE_OUT="$WORK_DIR/negative.out"
UNBOUND_CONTAINER="$WORK_DIR/intentionally-unbound.rom"
if run_probe "$ROM_SNAPSHOT" "$UNBOUND_CONTAINER" "$NEGATIVE_OUT" ''; then
	NEGATIVE_STATUS=0
else
	NEGATIVE_STATUS=$?
fi
assert_not_timed_out "$NEGATIVE_OUT" refusal-control
if [[ "$NEGATIVE_STATUS" -ne 5 ]]; then
	case "$NEGATIVE_STATUS" in
		3) die_status 3 "FAIL: refusal control exited 3, expected 5" ;;
		4) die_status 4 "INCONCLUSIVE: refusal control exited 4, expected 5" ;;
		*) die_status 3 "FAIL: refusal control exited $NEGATIVE_STATUS, expected 5" ;;
	esac
fi
NEGATIVE_LOG="$(result_log "$NEGATIVE_OUT")"
[[ -f "$NEGATIVE_LOG" ]] || {
	die_status 4 "INCONCLUSIVE: refusal-control log was not recorded"
}
REFUSED='[ROM-COMPAT-PARITY] REFUSED: configured ROM path does not match the oracle container'
REJECTED='[ROM-COMPAT-PARITY] diagnostic rejected; exiting before guest execution'
assert_exact_once "$NEGATIVE_LOG" "$REFUSED" REFUSED 3
assert_canonical_fingerprint "$NEGATIVE_LOG"
assert_exact_once "$NEGATIVE_LOG" "$REJECTED" rejected 3
REFUSED_LINE="$(line_number "$NEGATIVE_LOG" "$REFUSED")"
FP_LINE="$(line_number "$NEGATIVE_LOG" "$EXPECTED_FP")"
REJECTED_LINE="$(line_number "$NEGATIVE_LOG" "$REJECTED")"
if ! (( REFUSED_LINE < FP_LINE && FP_LINE < REJECTED_LINE )); then
	die_status 3 "FAIL: refusal markers were out of order"
fi
if [[ "$(grep -c '^\[ROM-COMPAT-PARITY\]' "$NEGATIVE_LOG" || true)" -ne 2 ]]; then
	die_status 3 "FAIL: refusal control emitted an extra parity state"
fi
assert_rpc_clean "$NEGATIVE_LOG"

echo "test-rom-patch-parity: PASS (exact 5 MiB ROM+mirror and runtime-publication equality at the four-modeled-mutator boundary; refusal exits 5)"
