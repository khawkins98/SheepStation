#!/bin/bash
# Foreign-realm physical vector entry (guest_vec_route.h, NS_EXC_GUEST_VECTORS),
# interpreter and JIT lanes. No boot, no assets.
#
# A FOREIGN realm is a supervisor that has replaced both SDR1 and SPRG0 (Virtual PC 6.1:
# SDR1 00be0000, SPRG0 00bdc000, SPRG3 its own table). There every exception enters the
# PHYSICAL vector with ExcEnter's architectural frame only, and the guest's own stub
# (here: the measured stub shapes, planted by the fixtures from ppc_encode mnemonics)
# dispatches through [SPRG3+slot] to the foreign handler, which rfi's back.
#
#   NS_TEST_GUEST_VECTORS=foreign|kernel|badstub|noslot (sheepshaver_glue.cpp fixture):
#     dec/ext/trap/fp/altivec  each vector enters its physical stub; the handler sees
#                  r1/LR exactly as the stub leaves them (full stub: r1 = handler,
#                  LR = vec+0x24; short stub + 0x180 dispatcher: r1 = 0xf20, LR =
#                  handler), SPRG1/SPRG2 = the interrupted r1/LR (saved by the GUEST
#                  stub, not by us), SRR0/SRR1 architectural, handler MSR with
#                  IR=DR=EE=0, and rfi returns to the program's continuation.
#     sc           the physical 0xC00 stub enters [SPRG3+0x30] and saves the return PC.
#     kernel       SPRG0/SDR1 on the identity: today's routes (capture stub), routed=0.
#     escape       foreign + NS_EXC_GUEST_VECTORS=0: today's routes, foreign_escaped=1.
#     badstub/noslot  the stub check refuses: a receipt and a fail-stop, no delivery.
#   NS_TEST_MMU_FOREIGN_VECTORS=1 on the MMU fixtures (with NS_TEST_MMU_FOREIGN_SDR1=1):
#     dsi/isi      a protection fault under a foreign SDR1 AND foreign SPRG0/SPRG3
#                  enters physical 0x300/0x400; the foreign handler repairs the PTE and
#                  the retried access completes; the NanoKernel handler never runs.
#
# Not covered: a boot, Virtual PC's own code, a real NanoKernel's low page (vpc15 M-A
# measured it; the fixtures plant the measured shapes), 0x600 (raised only by the LE
# slice's alignment interrupt; merge hook guest_vector_route), 0xD00 (no measured shape),
# or what a foreign handler does after it is entered.
set -uo pipefail
cd "$(dirname "$0")/.."

case "$(uname -m)" in
    arm64|aarch64) ;;
    *) echo "METRIC guest_vectors=skipped reason=requires_native_arm64"; exit 0 ;;
esac
BIN=./src/Unix/SheepShaver
[ -x "$BIN" ] || { echo "METRIC guest_vectors=0 reason=missing_binary"; exit 1; }
TMP="$(mktemp -d -t ss-guest-vec.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT
printf '%s\n' 'nogui true' 'nosound true' 'nocdrom true' 'noclipconversion true' \
    'ramsize 16777216' > "$TMP/prefs"
pass=0; fail=0
ok()  { pass=$((pass + 1)); echo "GUEST-VEC-VECTOR $1 PASS${2:+ $2}"; }
bad() {
    fail=$((fail + 1)); echo "GUEST-VEC-VECTOR $1 FAIL $2"
    [ -f "$TMP/$1.log" ] && grep -E 'EXC-GUEST-VEC|FATAL|REJECT|GUEST-ISI|GUEST-IJIT|^REGDUMP' \
        "$TMP/$1.log" | cut -c1-300 | tail -8 | sed 's/^/    | /'
}
CLEAN=(-u NS_TEST_HEX_FILE -u NS_HARNESS_BATCH -u NS_TEST_INIT -u NS_TEST_MSR -u NS_TEST_DSISR
       -u NS_TEST_DAR -u NS_TEST_DEC_PENDING -u NS_TEST_EXT_PENDING -u NS_TEST_HOST_IRQ
       -u NS_TEST_EXC_STUB -u NS_SEED_MEM -u NS_JIT_INTERP_RANGE -u NS_EXC_ENTRY
       -u NS_EXC_GUEST_VECTORS -u NS_EXC_SC_VIA_SPRG3 -u NS_NK_KDP_FROM_SDR1
       -u NS_TEST_MMU_FOREIGN_SDR1 -u NS_TEST_MMU_FOREIGN_VECTORS -u NS_TEST_DATA_MMU
       -u NS_TEST_INSTRUCTION_MMU -u NS_TEST_GUEST_VECTORS -u NS_VEC_GATE -u NS_FP_GATE
       -u NS_LAZY_GATE_SPLIT -u NS_M18_PAGED_MMU -u NS_M18_PML_FLAT_PHYS_READER -u NS_MACHINE
       -u NS_M18_NK_SUPERVISOR -u NS_EXC_RING)
run() {  # name env...  (writes $TMP/name.log; returns the exit code)
    local name=$1; shift
    env "${CLEAN[@]}" SDL_VIDEODRIVER=dummy NS_TEST_DUMP=1 "$@" \
        perl -e 'alarm shift; exec @ARGV' 15 "$BIN" --config "$TMP/prefs" > "$TMP/$name.log" 2>&1
}
reg() { grep '^REGDUMP:' "$TMP/$1.log" | tr ' ' '\n' | sed -n "s/^GPR$2=//p"; }
# regs <name> <rN=value ...>: every listed GPR has exactly that value in the one REGDUMP.
regs() {
    local name=$1; shift
    [ "$(grep -c '^REGDUMP:' "$TMP/$name.log")" -eq 1 ] || { echo "no_single_regdump"; return 1; }
    local kv r v got
    for kv in "$@"; do
        r=${kv%%=*}; v=${kv#*=}; got=$(reg "$name" "${r#r}")
        [ "$got" = "$v" ] || { echo "$r=$got(want $v)"; return 1; }
    done
}
line() { grep -Fq -- "$2" "$TMP/$1.log" || { echo "missing<$2>"; return 1; }; }
summary_has() {  # name token...: the one exit summary carries each token
    local s; s="$(grep '^\[EXC-GUEST-VEC\] summary ' "$TMP/$1.log")"
    [ "$(grep -c '^\[EXC-GUEST-VEC\] summary ' "$TMP/$1.log")" -eq 1 ] || { echo "summary_count"; return 1; }
    shift
    local t; for t in "$@"; do case " $s " in *" $t "*) ;; *) echo "summary_missing<$t>"; return 1 ;; esac; done
}
check() {  # name rc_expect detail-producing-commands...: run each, first failure is the reason
    local name=$1 want_rc=$2 rc=$3; shift 3
    if [ "$want_rc" = 0 ] && [ "$rc" -ne 0 ]; then bad "$name" "rc=$rc"; return; fi
    if [ "$want_rc" = stop ] && { [ "$rc" -eq 0 ] || grep -q '^REGDUMP:' "$TMP/$name.log"; }; then
        bad "$name" "expected_fail_stop rc=$rc"; return
    fi
    local why
    for c in "$@"; do why=$(eval "$c") || { bad "$name" "$why"; return; }; done
    ok "$name"
}

# Assemble synthetic programs with the same mnemonic encoder as the fixtures.
# r30 holds the continuation after the faulting word (or after the EE spin).
${CXX:-c++} -std=c++11 -Isrc/include -x c++ - -o "$TMP/programs" <<'CPP' || exit 1
#include "ppc_encode.h"
#include <cstdio>
using namespace ppc_encode;
static void pro(int offset) {
    std::printf("%08X %08X %08X %08X ", b(4) | 1u, mflr(30), addi(30,30,offset), mtlr(30));
}
int main() {
    const unsigned mtmsr3 = primary(31) | rt(3) | xo10(146);
    pro(0x1c);
    std::printf("%08X %08X %08X %08X %08X\n", lis(3,0), ori(3,3,0x9032), mtmsr3, b(0), 0u);
    const unsigned twi = dform(3,31,0,0), lfd = dform(50,1,1,0);
    const unsigned vor = primary(4) | 1156u, sc = primary(17) | 2u;
    const unsigned faults[] = {twi, lfd, vor, sc};
    for (unsigned word : faults) {
        pro(0x10);
        std::printf("%08X %08X\n", word, 0u);
    }
    const unsigned emul_return = primary(6) | 1u;
    std::printf("%08X\n%08X %08X\n", stw(4,0,3), addi(5,5,1), emul_return);
}
CPP
"$TMP/programs" > "$TMP/words" || exit 1
{
    read -r EE_HEX && read -r TRAP_HEX && read -r FP_HEX && read -r VEC_HEX &&
        read -r SC_HEX && read -r DSI_HEX && read -r ISI_HEX
} < "$TMP/words" || exit 1
BASE=(NS_MACHINE=newworld NS_EXC_BARE=1 NS_NW_DEC_PUBLISHED=0 NS_M18_NK_SUPERVISOR=0
      NS_M18_PAGED_MMU=0 NS_TEST_EXC_STUB=1)
FOREIGN_FIX='[EXC-GUEST-VEC] FIXTURE mode=foreign realm=foreign sdr1=00be0000 sprg0=10102000 sprg3=10100000 identity_kdp=10dfe000'
H=1010   # handler page RAMBase+0x101000; handler i at +0x80*i (guest_vec_route.h vec_index)

for mode in interp jit; do
    jit=0; [ $mode = jit ] && jit=1
    J=(NS_TEST_JIT=$jit)

    name=dec.$mode
    run $name "${BASE[@]}" "${J[@]}" NS_TEST_GUEST_VECTORS=foreign NS_TEST_DEC_PENDING=1 NS_NW_DEC_PUBLISHED=1 \
        NS_TEST_MSR=0x00007072 NS_EXC_ENTRY=0x1000C000,0 NS_TEST_HEX="$EE_HEX"; rc=$?
    check $name 0 $rc "line $name '$FOREIGN_FIX'" \
        "line $name '[EXC-GUEST-VEC] vec=0900 realm=foreign pc=1000401c srr0=1000401c msr=00009032 sprg0=10102000 sprg3=10100000 stub=ok shape=full entry=00000900 slot=10100024 handler=10101300 #1'" \
        "regs $name r20=00000001 r25=00000900 r21=1000401c r22=00009032 r23=00001000 r29=10101300 r28=00000924 r27=10ffc000 r26=10004020 r1=10ffc000" \
        "summary_has $name gate=on routed=1 0900=1 refused=0"

    name=ext.$mode
    # The host edge latch (consumed by the delivery), not the level-held PIC source: the
    # handler's rfi re-enables EE and a level nobody retires would re-deliver forever.
    run $name "${BASE[@]}" "${J[@]}" NS_TEST_GUEST_VECTORS=foreign NS_TEST_HOST_IRQ=1 \
        NS_TEST_MSR=0x00007072 NS_EXC_ENTRY=0,0,0x1000C000 NS_TEST_HEX="$EE_HEX"; rc=$?
    check $name 0 $rc \
        "regs $name r20=00000001 r25=00000500 r21=1000401c r22=00009032 r29=10101100 r28=00000524 r27=10ffc000 r26=10004020" \
        "summary_has $name routed=1 0500=1 refused=0"

    # twi 31,r0,0 at 10004010 (always taken); SRR1 carries the trap cause 0x00020000.
    name=trap.$mode
    run $name "${BASE[@]}" "${J[@]}" NS_TEST_GUEST_VECTORS=foreign NS_TEST_MSR=0x00009032 \
        NS_TEST_HEX="$TRAP_HEX"; rc=$?
    check $name 0 $rc \
        "regs $name r20=00000001 r25=00000700 r21=10004010 r22=00029032 r23=00001000 r29=10101200 r28=00000724" \
        "summary_has $name routed=1 0700=1"

    # lfd f1,0(r1) with MSR[FP]=0 and the FP gate armed: 0x800.
    name=fp.$mode
    run $name "${BASE[@]}" "${J[@]}" NS_TEST_GUEST_VECTORS=foreign NS_TEST_MSR=0x00001032 \
        NS_FP_GATE=1 NS_TEST_HEX="$FP_HEX"; rc=$?
    check $name 0 $rc \
        "regs $name r20=00000001 r25=00000800 r21=10004010 r22=00001032 r23=00001000 r29=10101280 r28=00000824 r27=10ffc000 r26=10004014" \
        "summary_has $name routed=1 0800=1"

    # vor v0,v0,v0 with MSR[VEC]=0 and the vector gate armed: 0xF20, the short stub and
    # the 0x180 dispatcher (r1 = 0xf20, LR = the handler on entry).
    name=altivec.$mode
    run $name "${BASE[@]}" "${J[@]}" NS_TEST_GUEST_VECTORS=foreign NS_TEST_MSR=0x00001032 \
        NS_VEC_GATE=1 NS_TEST_HEX="$VEC_HEX"; rc=$?
    check $name 0 $rc \
        "regs $name r20=00000001 r25=00000f20 r21=10004010 r22=00001032 r29=00000f20 r28=10101500 r27=10ffc000 r26=10004014 r2=00000000" \
        "summary_has $name routed=1 0f20=1"

    # The installed stub must establish r1/LR and save the interrupted pair.
    name=sc.$mode
    run $name NS_MACHINE=newworld NS_EXC_BARE=1 NS_NW_DEC_PUBLISHED=0 NS_M18_NK_SUPERVISOR=1 \
        NS_M18_PAGED_MMU=0 NS_TEST_EXC_STUB=1 NS_TEST_MSR=0x00003000 "${J[@]}" \
        NS_TEST_GUEST_VECTORS=foreign NS_TEST_HEX="$SC_HEX"; rc=$?
    check $name 0 $rc \
        "regs $name r20=00000001 r25=00000c00 r21=10004014 r29=10101380 r28=00000c24 r27=10ffc000 r26=10004014" \
        "summary_has $name routed=1 0c00=1 refused=0"

    name=sc-noslot.$mode
    run $name NS_MACHINE=newworld NS_EXC_BARE=1 NS_NW_DEC_PUBLISHED=0 NS_M18_NK_SUPERVISOR=1 \
        NS_M18_PAGED_MMU=0 NS_TEST_EXC_STUB=1 NS_TEST_MSR=0x00003000 "${J[@]}" \
        NS_TEST_GUEST_VECTORS=noslot NS_TEST_HEX="$SC_HEX"; rc=$?
    check $name stop $rc \
        "line $name 'stub=refused reason=slot-invalid at=10100030'"

    name=sc-badstub.$mode
    run $name NS_MACHINE=newworld NS_EXC_BARE=1 NS_NW_DEC_PUBLISHED=0 NS_M18_NK_SUPERVISOR=1 \
        NS_M18_PAGED_MMU=0 NS_TEST_EXC_STUB=1 NS_TEST_MSR=0x00003000 "${J[@]}" \
        NS_TEST_GUEST_VECTORS=badstub NS_TEST_HEX="$SC_HEX"; rc=$?
    check $name stop $rc \
        "line $name 'stub=refused reason=stub-mismatch at=00000c18'"

    # Kernel realm: the capture stub at 1000c000 (mfmsr r20; mfsrr0 r21; mfsrr1 r22; blr),
    # nothing routed, the guest vectors untouched.
    name=dec-kernel.$mode
    run $name "${BASE[@]}" "${J[@]}" NS_TEST_GUEST_VECTORS=kernel NS_TEST_DEC_PENDING=1 NS_NW_DEC_PUBLISHED=1 \
        NS_TEST_MSR=0x00007072 NS_EXC_ENTRY=0x1000C000,0 NS_TEST_HEX="$EE_HEX"; rc=$?
    check $name 0 $rc \
        "line $name '[EXC-GUEST-VEC] FIXTURE mode=kernel realm=kernel'" \
        "regs $name r25=00000000 r21=1000401c r22=00009032" \
        "summary_has $name gate=on routed=0 refused=0 foreign_escaped=0"

    name=dec-escape.$mode
    run $name "${BASE[@]}" "${J[@]}" NS_TEST_GUEST_VECTORS=foreign NS_TEST_DEC_PENDING=1 NS_NW_DEC_PUBLISHED=1 \
        NS_EXC_GUEST_VECTORS=0 NS_TEST_MSR=0x00007072 NS_EXC_ENTRY=0x1000C000,0 \
        NS_TEST_HEX="$EE_HEX"; rc=$?
    check $name 0 $rc \
        "regs $name r25=00000000 r21=1000401c r22=00009032" \
        "summary_has $name gate=off routed=0 foreign_escaped=1"

    name=trap-kernel.$mode   # the harness's own clean exit at the trap, as before
    run $name "${BASE[@]}" "${J[@]}" NS_TEST_GUEST_VECTORS=kernel NS_TEST_MSR=0x00009032 \
        NS_TEST_HEX="$TRAP_HEX"; rc=$?
    check $name 0 $rc "regs $name r20=00000000 r25=00000000" "summary_has $name routed=0"

    name=badstub.$mode
    run $name "${BASE[@]}" "${J[@]}" NS_TEST_GUEST_VECTORS=badstub NS_TEST_DEC_PENDING=1 NS_NW_DEC_PUBLISHED=1 \
        NS_TEST_MSR=0x00007072 NS_EXC_ENTRY=0x1000C000,0 NS_TEST_HEX="$EE_HEX"; rc=$?
    check $name stop $rc \
        "line $name 'vec=0900 realm=foreign pc=1000401c msr=00009032 sprg0=10102000 sprg3=10100000 stub=refused reason=stub-mismatch at=00000918'" \
        "summary_has $name routed=0 refused=1 stub-mismatch=1"

    name=noslot.$mode
    run $name "${BASE[@]}" "${J[@]}" NS_TEST_GUEST_VECTORS=noslot NS_TEST_DEC_PENDING=1 NS_NW_DEC_PUBLISHED=1 \
        NS_TEST_MSR=0x00007072 NS_EXC_ENTRY=0x1000C000,0 NS_TEST_HEX="$EE_HEX"; rc=$?
    check $name stop $rc \
        "line $name 'stub=refused reason=slot-invalid at=10100024 got=00000000'"

    # ---- dsi / isi through the canonical MMU fixtures, foreign SDR1 + SPRG0/SPRG3 ----
    name=dsi.$mode
    run $name NS_TEST_HEX="$DSI_HEX" NS_TEST_DATA_MMU=stw-protection-rfi NS_GUEST_DATA_MMU=1 \
        NS_TEST_JIT=$jit NS_USE_JIT=$jit NS_JIT_DEBUG_PC=10004000 \
        NS_TEST_DATA_MMU_OUT="$TMP/$name.raw" NS_TEST_MMU_FOREIGN_SDR1=1 \
        NS_TEST_MMU_FOREIGN_VECTORS=1; rc=$?
    check $name 0 $rc \
        "line $name '[EXC-GUEST-VEC] FIXTURE data foreign-vectors vec=0300 sprg0=00d02000 sprg3=00d00000 handler=00d01000 pte1=00e01104 realm=foreign'" \
        "line $name '[EXC-GUEST-VEC] vec=0300 realm=foreign pc=10004000 srr0=10004000 msr=00000010 sprg0=00d02000 sprg3=00d00000 stub=ok shape=full entry=00000300 slot=00d0000c handler=00d01000 #1'" \
        "regs $name r15=00000001 r16=00d01000 r17=00000324 r18=10004000 r19=00000010" \
        "grep -Eq '(^| )low_word=a1b2c3d4( |$)' $TMP/$name.raw && grep -Eq '(^| )handler_count=00000000( |$)' $TMP/$name.raw || { echo raw_sidecar; false; }"

    name=isi.$mode
    run $name NS_TEST_HEX="$ISI_HEX" NS_JIT_ARENA_POSTPUBLISH=0 \
        NS_TEST_INSTRUCTION_MMU=protection-rfi NS_GUEST_INSTRUCTION_MMU=1 NS_GUEST_DATA_MMU=0 \
        NS_GUEST_INSTRUCTION_A64=$jit NS_TEST_JIT=$jit NS_USE_JIT=$jit NS_JIT_DEBUG_PC=10012120 \
        NS_TEST_INSTRUCTION_MMU_OUT="$TMP/$name.raw" NS_TEST_MMU_FOREIGN_SDR1=1 \
        NS_TEST_MMU_FOREIGN_VECTORS=1; rc=$?
    check $name 0 $rc \
        "line $name '[EXC-GUEST-VEC] vec=0400 realm=foreign pc=10012120 srr0=10012120 msr=00000020 sprg0=00d02000 sprg3=00d00000 stub=ok shape=full entry=00000400 slot=00d00010 handler=00d01000 #1'" \
        "regs $name r5=00000001 r15=00000001 r16=00d01000 r17=00000424 r18=10012120 r19=08000020" \
        "grep -Eq '(^| )handler_count=00000000( |$)' $TMP/$name.raw || { echo raw_sidecar; false; }"

done
if [ -f "$TMP/dec.interp.log" ] && [ -f "$TMP/dec.jit.log" ] &&
   [ "$(grep '^REGDUMP:' "$TMP/dec.interp.log")" = "$(grep '^REGDUMP:' "$TMP/dec.jit.log")" ]; then
    ok dec.regdump-parity
else
    bad dec.regdump-parity interp_jit_regdump_differs
fi

total=$((pass + fail))
score=0; [ $total -gt 0 ] && score=$((pass * 100 / total))
echo "METRIC guest_vectors pass=$pass fail=$fail total=$total score=$score"
[ $fail -eq 0 ]
