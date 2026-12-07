#!/bin/bash
# run-hid0.sh -- #2927: HID0 (SPR 1008) is stored state, read back as written.
#
# Why a separate lane: run.sh's table certifies JIT == interpreter, and both engines take
# mfspr/mtspr HID0 through the same interpreter handler (ppc-jit.cpp returns false for any
# SPR other than LR/CTR/XER/VRSAVE), so an equivalence vector passes with or without the
# model. This lane asserts VALUES, in both modes, with a negative control:
#   roundtrip      mtspr HID0,r3 (r3=a5a55a5a); mfspr r4,HID0 -> r4=a5a55a5a
#   cold-read      mfspr r4,HID0 with no prior write            -> r4=00000000 (reset 0)
#   legacy-control NS_HID0_MODEL=0 roundtrip                    -> r4=00000000 (old stub)
# Not covered: any HID0 side effect (there is none by design) or a booted guest; the boot
# pair for the side-effect question is in the PR body.
set -u

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BIN="$SCRIPT_DIR/../src/Unix/SheepShaver"
if [ ! -x "$BIN" ]; then
    echo "ERROR: $BIN not built -- run 'make build-ss' first" >&2
    echo "METRIC hid0 pass=0 fail=0 total=0"
    exit 1
fi

ROUNDTRIP="3C60A5A5 60635A5A 7C70FBA6 38800000 7C90FAA6"
COLD="38800001 7C90FAA6"
PASS=0; FAIL=0

check() { # <name> <hex> <expected GPR4> [env...]
    local name="$1" hex="$2" want="$3"; shift 3
    local mode out
    for mode in interp jit; do
        local jit=""; [ "$mode" = jit ] && jit=1
        out="$(env "$@" NS_TEST_DUMP=1 NS_TEST_HEX="$hex" NS_TEST_JIT="$jit" "$BIN" 2>&1 | grep '^REGDUMP:' | head -1)"
        if printf '%s\n' "$out" | grep -q " GPR4=$want "; then
            PASS=$((PASS + 1)); echo "HID0-VECTOR $name.$mode PASS GPR4=$want"
        else
            FAIL=$((FAIL + 1)); echo "HID0-VECTOR $name.$mode FAIL want GPR4=$want got: ${out:-<no REGDUMP>}"
        fi
    done
}

check roundtrip      "$ROUNDTRIP" a5a55a5a
check cold-read      "$COLD"      00000000
check legacy-control "$ROUNDTRIP" 00000000 NS_HID0_MODEL=0

echo "METRIC hid0 pass=$PASS fail=$FAIL total=$((PASS + FAIL))"
[ "$FAIL" -eq 0 ]
