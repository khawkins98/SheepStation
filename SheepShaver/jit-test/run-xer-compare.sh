#!/bin/bash
# run-xer-compare.sh -- #3249: XER[16-23] (the lscbx compare byte) is stored and read back,
# as the MPC7400 implements it (MPC7400 UM section 2.1 implementation note).
#
# Why a separate lane: run.sh's table certifies JIT == interpreter, so a vector passes
# when both engines drop the byte the same way, which main did. This lane asserts VALUES
# in both modes:
#   roundtrip  mtxer 0xe00fff7f; mfxer -> 0xe000ff7f
#              SO/OV/CA kept, bits 12-15 dropped, compare byte ff kept, bit 24 dropped,
#              byte count 7f kept.
#   cold       mfxer with no prior write -> 00000000 (reset value)
#   mcrxr      the same write, then mcrxr cr1 -> XER 0000ff7f and CR1 = e
#              (mcrxr clears XER[0-3] only; the compare byte and byte count survive)
#   nk100      mtxer 0x100 (the v02.28 NanoKernel's EXT-return write) -> 00000100
# The dropped reserved bits (3-15, 24) are a choice, not a 7400 measurement: PEM 2.1
# allows a reserved bit written as 1 to read back as 0, and the 7400 manual names only
# XER[16-23] as implemented. Bare-metal QEMU 11.0.2 (mac99, -cpu 7400) agrees on every
# field this lane pins except reserved bits 14-15: it reads roundtrip as 0xe003ff7f
# (it keeps 0x00030000 and drops its OV32/CA32 positions 0x000c0000). That is QEMU's
# model, not a 7400 statement, so those bits are not asserted to match it.
set -u

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BIN="${1:-$SCRIPT_DIR/../src/Unix/SheepShaver}"
if [ ! -x "$BIN" ]; then
    echo "ERROR: $BIN not built -- run 'make build-ss' first" >&2
    echo "METRIC xer-compare pass=0 fail=0 total=0"
    exit 1
fi

PASS=0; FAIL=0

check() { # <name> <hex> <field=value>...
    local name="$1" hex="$2"; shift 2
    local mode out want ok
    for mode in interp jit; do
        local jit=""; [ "$mode" = jit ] && jit=1
        out="$(env NS_TEST_DUMP=1 NS_TEST_HEX="$hex" NS_TEST_JIT="$jit" "$BIN" 2>&1 | grep '^REGDUMP:' | head -1)"
        ok=1
        for want in "$@"; do
            printf '%s\n' "$out" | grep -q " $want " || ok=0
        done
        if [ "$ok" -eq 1 ] && [ -n "$out" ]; then
            PASS=$((PASS + 1)); echo "XER-VECTOR $name.$mode PASS $*"
        else
            FAIL=$((FAIL + 1))
            echo "XER-VECTOR $name.$mode FAIL want $* got: $(printf '%s\n' "$out" | grep -o ' GPR4=[0-9a-f]* \| CR=[0-9a-f]* \| XER=[0-9a-f]* ' | tr -d '\n')"
        fi
    done
}

check roundtrip "3C60E00F 6063FF7F 7C6103A6 38800001 7C8102A6" GPR4=e000ff7f XER=e000ff7f
check cold      "38800001 7C8102A6"                            GPR4=00000000
check mcrxr     "3C60E00F 6063FF7F 7C6103A6 7C800400 7C8102A6" GPR4=0000ff7f XER=0000ff7f CR=0e000000
check nk100     "38600100 7C6103A6 38800001 7C8102A6"          GPR4=00000100 XER=00000100

echo "METRIC xer-compare pass=$PASS fail=$FAIL total=$((PASS + FAIL))"
[ "$FAIL" -eq 0 ]
