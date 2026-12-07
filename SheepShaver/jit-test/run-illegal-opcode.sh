#!/bin/bash
# run-illegal-opcode.sh -- #2927 stage 1: tlbie/tlbia/tlbsync with XLATE unarmed are named
# no-ops, not illegal words.
#
# The opcode harness (NS_TEST_HEX) ends a vector at the first word that reaches
# execute_illegal (its "illegal = clean exit" contract).  Before this change the TLB ops
# reached it while XLATE was unarmed (always, here), so the `li r4,7` after them never ran
# and GPR4 stayed 0.  Now they retire as no-ops and execution continues.  The zero-word
# vector is the control: a genuinely undecoded word still ends the vector, so a PASS on the
# TLB rows cannot come from the harness ignoring illegal words altogether.
# The generic path runs before the harness exit for non-trap words, so the census and the
# NS_ILLEGAL_OPCODE_STOP switch are tested here too: a zero word is counted and skipped
# (exit table generic=1), and with the switch it aborts with the STOP line and the table
# rescued as when=fatal.  Not covered: untaken tw/twi (their harness exit precedes the
# profile-dependent trap classification).
set -u

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BIN="$SCRIPT_DIR/../src/Unix/SheepShaver"
if [ ! -x "$BIN" ]; then
    echo "ERROR: $BIN not built -- run 'make build-ss' first" >&2
    echo "METRIC illegal-opcode pass=0 fail=0 total=0"
    exit 1
fi
PASS=0; FAIL=0

check() { # <name> <hex> <expected GPR4>
    local name="$1" hex="$2" want="$3" mode out
    for mode in interp jit; do
        local jit=""; [ "$mode" = jit ] && jit=1
        out="$(env NS_TEST_DUMP=1 NS_TEST_HEX="$hex" NS_TEST_JIT="$jit" "$BIN" 2>&1 | grep '^REGDUMP:' | head -1)"
        if printf '%s\n' "$out" | grep -q " GPR4=$want "; then
            PASS=$((PASS + 1)); echo "ILLEGAL-VECTOR $name.$mode PASS GPR4=$want"
        else
            FAIL=$((FAIL + 1)); echo "ILLEGAL-VECTOR $name.$mode FAIL want GPR4=$want got: ${out:-<no REGDUMP>}"
        fi
    done
}

check tlbie-unarmed-nop   "38600000 7C001A64 38800007" 00000007
check tlbia-unarmed-nop   "7C0002E4 38800007"          00000007
check tlbsync-unarmed-nop "7C00046C 38800007"          00000007
check zero-word-control   "00000000 38800007"          00000000

# stop_check <name> <env...>: zero word under the given env; asserts on stderr lines.
stop_check() {
    local name="$1" want_rc="$2" want="$3"; shift 3
    local out rc
    out="$(env "$@" NS_TEST_DUMP=1 NS_TEST_HEX="00000000 38800007" "$BIN" 2>&1)"; rc=$?
    if [ "$rc" -eq "$want_rc" ] && printf '%s\n' "$out" | grep -q -- "$want"; then
        PASS=$((PASS + 1)); echo "ILLEGAL-VECTOR $name PASS rc=$rc"
    else
        FAIL=$((FAIL + 1)); echo "ILLEGAL-VECTOR $name FAIL rc=$rc (want $want_rc and '$want')"
    fi
}
stop_check zero-word-counted 0   "\[ILLEGAL-OPCODE\] when=exit generic=1 identities=1 .* stop=off"
stop_check zero-word-stop    134 "\[ILLEGAL-OPCODE\] STOP NS_ILLEGAL_OPCODE_STOP=1: undecoded word pc=10004000 op=00000000" NS_ILLEGAL_OPCODE_STOP=1
stop_check zero-word-stop-rescue 134 "\[ILLEGAL-OPCODE\] when=fatal generic=1" NS_ILLEGAL_OPCODE_STOP=1

echo "METRIC illegal-opcode pass=$PASS fail=$FAIL total=$((PASS + FAIL))"
[ "$FAIL" -eq 0 ]
