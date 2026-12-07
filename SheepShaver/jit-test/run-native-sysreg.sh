#!/bin/bash
# #2927 WP5 C2: prove SRR0/SRR1, SPRG0-3, mfmsr, mfsr and mfsrin compile natively,
# and that both escape hatches restore the bridge.
#
# run.sh's differential vectors show the JIT and the interpreter agree on the
# VALUES; they cannot show whether a word went native, because a bridged word
# also agrees. This lane reads the compiler's own decision through
# NS_JIT_DEBUG_PC (one "FALLBACK->inline-interp" line per bridged word in the
# block at the test entry PC) and pins three arms on one vector:
#   native   default            : no word in the block falls back
#   killed   NS_JIT_NATIVE_SYSREG=0 : the first move (mtsrr0 at +0x8) falls back
#   observed NS_M18_2337_SHUTDOWN_HISTORY=1 : mtsrr0 at +0x8 falls back, because
#            the 2337 history hooks mtspr SRR0/SRR1 in the interpreter
#   mixed_mf / mixed_mt  NS_JIT_SKIP_XO=339 / =467 : one direction native, the
#            other bridged, so a self-consistent offset error cannot hide
# and requires every arm's REGDUMP to equal the interpreter's.
#
# A second vector (SHEX) writes six DIFFERENT values to SPRG0-3/SRR0/SRR1 and
# reads them back in another order: its mixed arms and its NS_JIT_VERIFY arm
# (which compares the SPRG/SRR fields themselves) kill an SPRG index swap and an
# SPRG<->SRR offset mix-up, which an all-native round trip would hide.
#   tripwire (#2943) NS_CONTRACT_TRIPWIRE=1 : each native form (mtsrr0, mfsrr0,
#            mfmsr, mfsr, mfsrin, mtsprg0, mfsprg2) must bridge, because the
#            tripwire's priv.* rows count them in the interpreter handlers;
#            unset, the same word compiles. One short vector per form, since the
#            block ends after each bridged word.
#
# Not covered: anything about a real boot.
set -euo pipefail
cd "$(dirname "$0")/.."
BIN=./src/Unix/SheepShaver
PREFS=e2e/config/test.prefs.template
# lis r3,0x1111; ori r3,r3,0x2222; mtsrr0 r3; mfsrr0 r5; mtsrr1 r5; mfsrr1 r6;
# mfmsr r7; mfsr r8,3; lis r9,0x3000; mfsrin r10,r9; add r11,r6,r7;
# mtsprg0 r11; mfsprg0 r12
HEX="3C601111 60632222 7C7A03A6 7CBA02A6 7CBB03A6 7CDB02A6 7CE000A6 7D0304A6 3D203000 7D404D26 7D663A14 7D7043A6 7D9042A6"
CLEAN=(-u NS_TEST_HEX_FILE -u NS_TEST_INIT -u NS_JIT_SKIP_OPC -u NS_JIT_SKIP_XO
       -u NS_JIT_SKIP_SPR -u NS_JIT_INTERP_RANGE -u NS_JIT_MAX_INSNS
       -u NS_JIT_NATIVE_SYSREG -u NS_M18_2337_SHUTDOWN_HISTORY
       -u NS_USE_JIT -u NS_TEST_JIT
       -u NS_JIT_VERIFY -u NS_JIT_NO_CHAIN -u NS_JIT_VERIFY_PC -u NS_JIT_VERIFY_BUDGET
       -u NS_CONTRACT_TRIPWIRE)
TMP="$(mktemp -d -t ss-native-sysreg.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT
fail=0

run_arm() {   # name, extra env...  (ARM_HEX overrides the vector)
    local name="$1"; shift
    env "${CLEAN[@]}" "$@" NS_TEST_HEX="${ARM_HEX:-$HEX}" NS_TEST_DUMP=1 \
        "$BIN" --config "$PREFS" >"$TMP/$name.log" 2>&1 || true
    grep '^REGDUMP:' "$TMP/$name.log" >"$TMP/$name.dump" || true
    if [ "$(wc -l <"$TMP/$name.dump")" -ne 1 ]; then
        echo "  $name: expected exactly one REGDUMP" >&2; fail=1
    fi
}

run_arm interp
run_arm native   NS_TEST_JIT=1 NS_JIT_DEBUG_PC=10004000
run_arm killed   NS_TEST_JIT=1 NS_JIT_DEBUG_PC=10004000 NS_JIT_NATIVE_SYSREG=0
run_arm observed NS_TEST_JIT=1 NS_JIT_DEBUG_PC=10004000 NS_M18_2337_SHUTDOWN_HISTORY=1
# Mixed arms (#2942 review): native writes read back through the bridged mfspr,
# and bridged writes read back through the native mfspr. A consistent offset
# error in the native emitters (e.g. SRR0<->SRR1 swapped) agrees with itself in
# the all-native arm but not with the interpreter's field here.
run_arm mixed_mf NS_TEST_JIT=1 NS_JIT_SKIP_XO=339
run_arm mixed_mt NS_TEST_JIT=1 NS_JIT_SKIP_XO=467
# NS_JIT_VERIFY arm: without NS_TEST_JIT, NS_USE_JIT=1 runs the vector through
# execute()'s JIT dispatcher, where the verify oracle replays each block in the
# interpreter and now compares SRR0/1 and SPRG0-3 too. The product boot refuses
# NS_JIT_VERIFY (MMIO bus), so this is the place it runs. [VERIFY-COVERAGE] is
# the in-band count: a clean result with compared_blocks=0 would be vacuous.
# Its vector writes DIFFERENT values to SRR0 and SRR1, so swapped native SRR
# offsets leave the GPRs equal but the SRR fields crossed, which only the
# verify oracle's SRR comparison sees (lis/ori r3, lis/ori r4; mtsrr0 r3;
# mtsrr1 r4; mfsrr0 r5; mfsrr1 r6; mfmsr r7; mfsr r8,3; add r9,r5,r6).
VHEX="3C601111 60632222 3C803333 60844444 7C7A03A6 7C9B03A6 7CBA02A6 7CDB02A6 7CE000A6 7D0304A6 7D253214"
ARM_HEX="$VHEX" run_arm interp_v
ARM_HEX="$VHEX" run_arm verify NS_USE_JIT=1 NS_JIT_VERIFY=1 NS_JIT_NO_CHAIN=1 NS_JIT_VERIFY_PC=10000000:10010000
# SHEX: r3..r8 = 11110001..66660006; mtsprg0..3 r3..r6; mtsrr0 r7; mtsrr1 r8;
# mfsprg3 r9; mfsprg2 r10; mfsprg1 r11; mfsprg0 r12; mfsrr0 r13; mfsrr1 r14;
# add r15,r9,r12.
SHEX="3C601111 60630001 3C802222 60840002 3CA03333 60A50003 3CC04444 60C60004 3CE05555 60E70005 3D006666 61080006 7C7043A6 7C9143A6 7CB243A6 7CD343A6 7CFA03A6 7D1B03A6 7D3342A6 7D5242A6 7D7142A6 7D9042A6 7DBA02A6 7DDB02A6 7DE96214"
ARM_HEX="$SHEX" run_arm interp_s
ARM_HEX="$SHEX" run_arm native_s NS_TEST_JIT=1 NS_JIT_DEBUG_PC=10004000
ARM_HEX="$SHEX" run_arm mixed_mf_s NS_TEST_JIT=1 NS_JIT_SKIP_XO=339
ARM_HEX="$SHEX" run_arm mixed_mt_s NS_TEST_JIT=1 NS_JIT_SKIP_XO=467
ARM_HEX="$SHEX" run_arm verify_s NS_USE_JIT=1 NS_JIT_VERIFY=1 NS_JIT_NO_CHAIN=1 NS_JIT_VERIFY_PC=10000000:10010000

# Positive control for the debug channel itself: the killed arm must print a
# fallback, otherwise "no fallback" in the native arm would be a blind zero.
fb() { grep -c 'FALLBACK->inline-interp' "$TMP/$1.log" || true; }
for arm in native native_s; do
    if [ "$(fb $arm)" -ne 0 ]; then
        echo "  $arm: a word fell back to the bridge:" >&2
        grep 'FALLBACK->inline-interp' "$TMP/$arm.log" >&2; fail=1
    fi
done
grep -q '\[JIT-NATIVE-SYSREG\] on' "$TMP/native.log" || { echo "  native: no on receipt" >&2; fail=1; }
grep -q 'FALLBACK->inline-interp at +0x8 op=7c7a03a6' "$TMP/killed.log" ||
    { echo "  killed: mtsrr0 did not fall back" >&2; fail=1; }
grep -q '\[JIT-NATIVE-SYSREG\] off' "$TMP/killed.log" || { echo "  killed: no off receipt" >&2; fail=1; }
if ! grep -q 'FALLBACK->inline-interp at +0x8 op=7c7a03a6' "$TMP/observed.log"; then
    echo "  observed: expected mtsrr0 bridged" >&2
    grep 'FALLBACK' "$TMP/observed.log" >&2 || true; fail=1
fi
# Tripwire arms: lis r3,0x1111; lis r9,0x3000; <form at +0x8>.
for form in mtsrr0:7C7A03A6 mfsrr0:7CBA02A6 mfmsr:7CE000A6 mfsr:7D0304A6 mfsrin:7D404D26 \
            mtsprg0:7C7043A6 mfsprg2:7D5242A6; do
    name="${form%%:*}"; word="${form#*:}"; low="$(printf '%s' "$word" | tr 'A-F' 'a-f')"
    ARM_HEX="3C601111 3D203000 $word" run_arm "ct_${name}_interp"
    ARM_HEX="3C601111 3D203000 $word" run_arm "ct_${name}_on" NS_TEST_JIT=1 \
        NS_JIT_DEBUG_PC=10004000 NS_CONTRACT_TRIPWIRE=1
    ARM_HEX="3C601111 3D203000 $word" run_arm "ct_${name}_off" NS_TEST_JIT=1 \
        NS_JIT_DEBUG_PC=10004000
    grep -q "FALLBACK->inline-interp at +0x8 op=$low" "$TMP/ct_${name}_on.log" ||
        { echo "  tripwire: $name compiled natively with NS_CONTRACT_TRIPWIRE=1" >&2; fail=1; }
    if grep -q "FALLBACK->inline-interp at +0x8 " "$TMP/ct_${name}_off.log"; then
        echo "  tripwire: $name bridged with NS_CONTRACT_TRIPWIRE unset" >&2; fail=1
    fi
    for arm in on off; do
        cmp -s "$TMP/ct_${name}_interp.dump" "$TMP/ct_${name}_${arm}.dump" ||
            { echo "  tripwire: $name/$arm REGDUMP differs from the interpreter" >&2; fail=1; }
    done
done

cov="$(grep -o '\[VERIFY-COVERAGE\].*' "$TMP/verify.log" | tail -1)"
num() { printf '%s\n' "$cov" | sed -n "s/.* $1=\([0-9]*\).*/\1/p"; }
if [ -z "$cov" ] || [ "$(num compared_blocks)" -lt 1 ] || [ "$(num diverged)" -ne 0 ] ||
   [ "$(num srr_moves)" -lt 1 ] || [ "$(num mfmsr_mfsr)" -lt 1 ] ||
   grep -q 'DIVERGENCE' "$TMP/verify.log"; then
    echo "  verify: expected compared blocks with SRR/MSR/SR words and no divergence: ${cov:-no coverage line}" >&2
    grep 'VERIFY' "$TMP/verify.log" >&2 || true; fail=1
fi
cmp -s "$TMP/interp_v.dump" "$TMP/verify.dump" ||
    { echo "  verify: REGDUMP differs from the interpreter" >&2; fail=1; }
cov="$(grep -o '\[VERIFY-COVERAGE\].*' "$TMP/verify_s.log" | tail -1)"
if [ -z "$cov" ] || [ "$(num compared_blocks)" -lt 1 ] || [ "$(num diverged)" -ne 0 ] ||
   [ "$(num sprg_moves)" -lt 8 ] || [ "$(num srr_moves)" -lt 4 ] ||
   grep -q 'DIVERGENCE' "$TMP/verify_s.log"; then
    echo "  verify_s: expected compared SPRG/SRR words and no divergence: ${cov:-no coverage line}" >&2
    grep 'VERIFY' "$TMP/verify_s.log" >&2 || true; fail=1
fi
for arm in native_s mixed_mf_s mixed_mt_s verify_s; do
    cmp -s "$TMP/interp_s.dump" "$TMP/$arm.dump" ||
        { echo "  $arm: REGDUMP differs from the interpreter" >&2; diff "$TMP/interp_s.dump" "$TMP/$arm.dump" >&2 || true; fail=1; }
done
# Independent value oracle for SHEX: SPRG3/0 and SRR0/1 read back as written.
for want in GPR9=44440004 GPR12=11110001 GPR13=55550005 GPR14=66660006; do
    grep -q " $want " "$TMP/interp_s.dump" || { echo "  interp_s: $want missing" >&2; fail=1; }
done
for arm in native killed observed mixed_mf mixed_mt; do
    if ! cmp -s "$TMP/interp.dump" "$TMP/$arm.dump"; then
        echo "  $arm: REGDUMP differs from the interpreter" >&2
        diff "$TMP/interp.dump" "$TMP/$arm.dump" >&2 || true; fail=1
    fi
done
# Independent value oracle: r11 = SRR1 readback (0x11112222) + MSR.
grep -q ' GPR6=11112222 ' "$TMP/interp.dump" || { echo "  interp: SRR chain value wrong" >&2; fail=1; }

if [ "$fail" -eq 0 ]; then
    echo "METRIC native_sysreg=1"
else
    echo "METRIC native_sysreg=0"; exit 1
fi
