#!/bin/bash
# #2107: production SIGSEGV handler + compiled JIT source/native interval receipt.
# The PPC halfword load faults through generated A64; its source must come from
# the compiler's saved word, not a late disassembly of guest RAM.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
bin="${SS_BIN:-$here/../src/Unix/SheepShaver}"
if [ ! -x "$bin" ]; then
	echo "UNMEASURED: no emulator binary at $bin (run make build-ss)"
	exit 2
fi
tmp_root="${TMPDIR:-/tmp}"
work="$(mktemp -d "${tmp_root%/}/ns-jit-fatal-map.XXXXXX")" || exit 2
trap 'rm -rf "$work"' EXIT

# lis/ori r4,0x9421ffc0; lhz r4,20(r4). 0x9421ffd4 is outside
# the private opcode harness RAM and forces the real fatal JIT path.
# #2620: NS_PAST_RAM_UNASSIGNED (default on) now services exactly this unbacked
# past-RAM load as an unassigned read, so this test pins its =0 rollback to keep
# exercising the fatal report it owns (run-past-ram-unassigned.sh owns the default).
vector="3C809421 6084FFC0 A0840014"
run_case() {
	local name="$1" armed="$2" log="$work/$1.log" rc
	HOME="$work" NS_TEST_FAULT_HANDLER=1 NS_TEST_HEX="$vector" \
		NS_TEST_DUMP=1 NS_TEST_JIT=1 NS_JIT_FATAL_MAP="$armed" NS_PAST_RAM_UNASSIGNED=0 \
		perl -e 'alarm 60; exec { $ARGV[0] } @ARGV or die "exec $ARGV[0]: $!\n"' -- "$bin" >"$log" 2>&1
	rc=$?
	local verdict=PASS
	[ "$rc" = 70 ] || verdict=FAIL
	[ "$(grep -c '^SIGSEGV$' "$log")" = 1 ] || verdict=FAIL
	# LDRH Wt, [X10, W0, UXTW] (0x78604940 | rt): W21 (0x55) with NS_JIT_LOAD_DIRECT_DEST=1, W1 (0x41) with =0.
	[ "$(grep -Ec '^  a64-insn 0x786049(41|55)$' "$log")" = 1 ] || verdict=FAIL
	if [ "$armed" = 1 ]; then
		[ "$(grep -c '^\[JIT-FATAL-MAP\] ARMED ' "$log")" = 1 ] || verdict=FAIL
		[ "$(grep -Ec '^\[JIT-FATAL-MAP\] MAPPED block=[0-9a-f]+ native=\+0x[0-9a-f]+ source=[0-9a-f]+ op=a0840014 interval=' "$log")" = 1 ] || verdict=FAIL
		[ "$(grep -c '^\[JIT-FATAL-MAP\] UNMEASURED ' "$log")" = 0 ] || verdict=FAIL
	else
		[ "$(grep -c '^\[JIT-FATAL-MAP\]' "$log")" = 0 ] || verdict=FAIL
	fi
	echo "$verdict $name exit=$rc"
	if [ "$verdict" != PASS ]; then
		sed -n '1,65p' "$log" | sed 's/^/    | /'
		return 1
	fi
}

run_case enabled 1 || exit 1
run_case disabled 0 || exit 1
echo "jit-fatal-map live: PASS (2/2 cases)"
