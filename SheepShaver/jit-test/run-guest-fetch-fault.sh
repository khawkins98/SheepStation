#!/bin/bash
# #1884: end-to-end check of the SIGSEGV handler's [GUEST-FETCH-FAULT] attribution in the
# REAL binary, through the opcode harness (no boot, no proprietary assets).
#
# NS_TEST_FAULT_HANDLER=1 installs the production handler for one vector. Four cases:
#   wild-interp  branch to unbacked 0x291928f8 on the interpreter      -> EXIT=70, 1 named line
#   wild-jit     same vector with NS_TEST_JIT=1 (the #1882 lane: the JIT refuses the unbacked
#                PC and the interpreter fetches it)                     -> EXIT=70, 1 named line
#   data-fault   lwz from the SAME unbacked address, pc inside RAM      -> EXIT=70, SIGSEGV, 0 lines
#                (same ea and same host accessor as the wild fetch: proves the match is on
#                 ea == pc, not on the address or the accessor)
#   benign       li r3,1 with the handler armed                         -> EXIT=0, REGDUMP, 0 lines
# Every case requires the arming receipt, so a harness that silently skipped the install
# cannot pass as "no fault attributed".
#
# HOME is a private temp dir: the handler ends the process through QuitEmulator(), and no
# teardown writer may reach the maintainer's ~/.sheepshaver_* files from a test.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
bin="${SS_BIN:-$here/../src/Unix/SheepShaver}"
if [ ! -x "$bin" ]; then
	echo "UNMEASURED: no emulator binary at $bin (run make build-ss)"
	exit 2
fi
tmp_root="${TMPDIR:-/tmp}"
work="$(mktemp -d "${tmp_root%/}/ns-guest-fetch-fault.XXXXXX")" || exit 2
trap 'rm -rf "$work"' EXIT
fail=0
wild="3C602919 606328F8 7C6903A6 4E800420"   # lis r3,0x2919; ori r3,r3,0x28f8; mtctr r3; bctr
data="3C802919 806428F8"                     # lis r4,0x2919; lwz r3,0x28f8(r4)
benign="38600001"                            # li r3,1

run_case() {   # name hex jit expect_exit expect_named expect_sigsegv
	local name="$1" hex="$2" jit="$3" want_exit="$4" want_named="$5" want_segv="$6"
	local log="$work/$name.log" rc
	HOME="$work" NS_TEST_FAULT_HANDLER=1 NS_TEST_HEX="$hex" NS_TEST_DUMP=1 NS_TEST_JIT="$jit" \
		perl -e 'alarm 60; exec { $ARGV[0] } @ARGV or die "exec $ARGV[0]: $!\n"' -- "$bin" >"$log" 2>&1
	rc=$?
	local armed named any segv regdump
	armed=$(grep -c '^\[FAULT-HANDLER-TEST\] production SIGSEGV handler installed' "$log")
	named=$(grep -c '^\[GUEST-FETCH-FAULT\] FATAL interpreter instruction fetch of guest pc=0x291928f8 hit an unreadable host page: region=outside-RAM-DRcache-arena .* vm_shadow=0 ' "$log")
	# Any attribution line at all, whatever pc it names: a data fault or a benign vector must
	# print none, so a predicate widened to match another address cannot hide behind the
	# exact-pc pattern above.
	any=$(grep -c '^\[GUEST-FETCH-FAULT\]' "$log")
	segv=$(grep -c '^SIGSEGV$' "$log")
	regdump=$(grep -c '^REGDUMP:' "$log")
	local verdict=PASS
	[ "$armed" = 1 ] || verdict=FAIL
	[ "$rc" = "$want_exit" ] || verdict=FAIL
	[ "$named" = "$want_named" ] || verdict=FAIL
	[ "$any" = "$want_named" ] || verdict=FAIL
	[ "$segv" = "$want_segv" ] || verdict=FAIL
	if [ "$want_exit" = 0 ] && [ "$regdump" != 1 ]; then verdict=FAIL; fi
	echo "$verdict $name exit=$rc armed=$armed named=$named any=$any sigsegv=$segv regdump=$regdump"
	if [ "$verdict" != PASS ]; then
		fail=1
		sed -n '1,40p' "$log" | sed 's/^/    | /'
	fi
}

run_case wild-interp "$wild"   0 70 1 1
run_case wild-jit    "$wild"   1 70 1 1
run_case data-fault  "$data"   0 70 0 1
run_case benign      "$benign" 0 0  0 0

if [ "$fail" != 0 ]; then
	echo "guest-fetch-fault live: FAIL"
	exit 1
fi
echo "guest-fetch-fault live: PASS (4/4 cases)"
