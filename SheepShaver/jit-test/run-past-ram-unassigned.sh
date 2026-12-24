#!/bin/bash
# #2620: NS_PAST_RAM_UNASSIGNED end to end through the REAL production SIGSEGV handler, using
# the private opcode harness (no boot, no proprietary assets). Stands in for the natural
# trigger (a wild guest pointer ~31 s into a 9.2.2 VM-off boot, 1 in 11), which cannot be
# reproduced on demand: the same JIT register-offset load form faults on an address with
# no host mapping (0x9421ffd4, outside the harness RAM at 0x10000000+16 MiB).
#
# Each vector follows the access with li r5,7 so a PASS also proves execution RESUMED.
#   lhz-default   lhz r4 past RAM, default on   -> EXIT=0, r4=0 (was 9421ffc0), r5=7, 1 load receipt
#   lbz-default   lbz (the #2620 ldrb form)     -> EXIT=0, r4=0, r5=7, a64=0x38604941
#   stw-default   stw past RAM                  -> EXIT=0, r5=7, 1 store receipt "dropped"
#   lhz-rollback  lhz with =0                   -> EXIT=70, SIGSEGV, NOT CLAIMED reason=off
#   lhz-refused   lhz with =junk                -> REFUSED line, then claimed as default
# HOME is a private temp dir so no teardown writer can reach the maintainer's prefs.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
bin="${SS_BIN:-$here/../src/Unix/SheepShaver}"
if [ ! -x "$bin" ]; then
	echo "UNMEASURED: no emulator binary at $bin (run make build-ss)"
	exit 2
fi
tmp_root="${TMPDIR:-/tmp}"
work="$(mktemp -d "${tmp_root%/}/ns-past-ram.XXXXXX")" || exit 2
trap 'rm -rf "$work"' EXIT
fail=0
# lis/ori r4,0x9421ffc0 then the access at 20(r4) = 0x9421ffd4, then li r5,7.
lhz="3C809421 6084FFC0 A0840014 38A00007"
lbz="3C809421 6084FFC0 88840014 38A00007"
stw="3C809421 6084FFC0 3860002A 90640014 38A00007"

run_case() {   # name hex env expect_exit expect_kind expect_r4
	local name="$1" hex="$2" envv="$3" want_exit="$4" kind="$5" want_r4="$6"
	local log="$work/$name.log" rc verdict=PASS
	env HOME="$work" $envv NS_TEST_FAULT_HANDLER=1 NS_TEST_HEX="$hex" NS_TEST_DUMP=1 NS_TEST_JIT=1 \
		perl -e 'alarm 60; exec { $ARGV[0] } @ARGV or die "exec $ARGV[0]: $!\n"' -- "$bin" >"$log" 2>&1
	rc=$?
	[ "$rc" = "$want_exit" ] || verdict=FAIL
	[ "$(grep -c '^\[FAULT-HANDLER-TEST\] production SIGSEGV handler installed' "$log")" = 1 ] || verdict=FAIL
	if [ "$kind" = fatal ]; then
		[ "$(grep -c '^SIGSEGV$' "$log")" = 1 ] || verdict=FAIL
		[ "$(grep -c '^\[PAST-RAM\] NOT CLAIMED reason=off(NS_PAST_RAM_UNASSIGNED=0) load size=2 ea=0x9421ffd4' "$log")" = 1 ] || verdict=FAIL
		[ "$(grep -c '^\[PAST-RAM\] unassigned' "$log")" = 0 ] || verdict=FAIL
	else
		[ "$(grep -c '^SIGSEGV$' "$log")" = 0 ] || verdict=FAIL
		[ "$(grep -Ec "^\[PAST-RAM\] unassigned $kind ea=0x9421ffd4 -> (read 0|dropped) .* total=1 " "$log")" = 1 ] || verdict=FAIL
		[ "$(grep -c '^REGDUMP: .* GPR5=00000007 ' "$log")" = 1 ] || verdict=FAIL
		if [ -n "$want_r4" ]; then
			[ "$(grep -c "^REGDUMP: .* GPR4=$want_r4 " "$log")" = 1 ] || verdict=FAIL
		fi
	fi
	echo "$verdict $name exit=$rc"
	if [ "$verdict" != PASS ]; then
		grep -E 'PAST-RAM|^SIGSEGV|a64-insn|REGDUMP' "$log" | cut -c1-300 | sed 's/^/    | /'
		fail=1
	fi
}

run_case lhz-default  "$lhz" ""                          0  "load size=2"  00000000
run_case lbz-default  "$lbz" ""                          0  "load size=1"  00000000
run_case stw-default  "$stw" ""                          0  "store size=4" 9421ffc0
run_case lhz-rollback "$lhz" "NS_PAST_RAM_UNASSIGNED=0"  70 fatal          ""
run_case lhz-refused  "$lhz" "NS_PAST_RAM_UNASSIGNED=on" 0  "load size=2"  00000000
if [ "$fail" = 0 ]; then
	[ "$(grep -c '^\[PAST-RAM\] REFUSED NS_PAST_RAM_UNASSIGNED=.on.' "$work/lhz-refused.log")" = 1 ] || { echo "FAIL lhz-refused: no REFUSED receipt"; fail=1; }
	# LDRB Wt, [X10, W0, UXTW] (0x38604940 | rt): W21 (0x55) with NS_JIT_LOAD_DIRECT_DEST=1, W1 (0x41) with =0.
	[ "$(grep -Ec 'a64=0x386049(41|55) ' "$work/lbz-default.log")" = 1 ] || { echo "FAIL lbz-default: not the #2620 ldrb form"; fail=1; }
fi
[ "$fail" = 0 ] || exit 1
echo "past-ram-unassigned live: PASS (5/5 cases)"
