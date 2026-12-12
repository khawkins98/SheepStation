#!/bin/bash
# NanoKernel KDP identity vs a foreign SDR1 (nk_kdp_identity.h), both lanes.
#
# Virtual PC 6.1 installs its own HTAB with `mtsdr1` (00bdd510, SDR1=00be0000)
# without moving the NanoKernel's KDP. Before the identity, SheepStation
# re-derived KDP from every SDR1 write and its canonical ISI/DSI routes refused
# any fault taken under that HTAB. Three groups, each on interp and JIT:
#
#   Every SDR1 arm sets NS_M18_NK_KDP_LIVE=1 NS_TEST_MACHINE_CONFIG=1 so the harness honours the live-KDP
#   accessor, and asserts live_kdp= -- what ns_nk_live_kdp_base() returned to the
#   consumers after the write -- not only the identity state, so reverting the
#   accessor to SDR1 derivation fails here.
#
#   sdr1    one vector, plain opcode harness: the kernel installs SDR1 (identity
#           established), loads SPRG0=KDP, a foreign SDR1 is written (foreign:
#           identity kept), the kernel SDR1 returns (kernel-return), SPRG0 and
#           SDR1 move together (relocated: identity follows, gen 2), and a write
#           with SPRG0 naming neither (ambiguous-follow: old behaviour). The JIT
#           arm must show mtsdr1 bridged (FALLBACK for mtsdr1 r3) so the same
#           execute_mtspr handler is what both lanes measured. The escape arm
#           (NS_NK_KDP_FROM_SDR1=1) must instead print the derived KDP for
#           every write; an invalid value must be refused with exit 2.
#   dsi     NS_TEST_DATA_MMU=stw-protection-rfi + NS_TEST_MMU_FOREIGN_SDR1=1:
#           the faulting PTE lives in a foreign HTAB (00e00000) while the kernel
#           identity stays at KDP 00efe000 == SPRG0. The DSI must reach the
#           kernel handler, which repairs the FOREIGN PTE, and rfi must retry
#           through the foreign HTAB (pte*_pa=00e011xx, handler_count=1).
#   isi     the same for NS_TEST_INSTRUCTION_MMU=protection-rfi.
# For dsi/isi the escape arm is the negative control: deriving KDP from the
# foreign SDR1 must reject the route (the pre-identity failure).
#   late    Init.s-order second install: mtsdr1 (SPRG0 still old -> foreign),
#           then SPRG0 follows; the next SDR1 write promotes it (relocated-late,
#           gen 2, live_kdp moves).
#   edp     the same vectors with a published Stage 6 EDP frame
#           (NS_WP3=...,edp-one-page + harness NS_TEST_EDP_LIVE=10dff000): a
#           foreign write must NOT stop; ambiguous-follow, a late relocation and
#           the escape's foreign write MUST stop wp3-edp-live-frame-changed.
#
# Not covered: a real boot, Virtual PC itself, Restart, snapshot restore
# (test_nk_kdp_identity covers the state machine for those), or a foreign
# context that installs its own vectors/SPRGs.
set -uo pipefail
cd "$(dirname "$0")/.."

case "$(uname -m)" in
    arm64|aarch64) ;;
    *) echo "METRIC nk_kdp_identity=skipped reason=requires_native_arm64"; exit 0 ;;
esac

BIN=./src/Unix/SheepShaver
[ -x "$BIN" ] || { echo "METRIC nk_kdp_identity=0 reason=missing_binary"; exit 1; }
TMP="$(mktemp -d -t ss-nk-kdp.XXXXXX)"
trap 'rm -rf "$TMP"' EXIT
printf '%s\n' 'nogui true' 'nosound true' 'nocdrom true' 'noclipconversion true' \
    'ramsize 16777216' > "$TMP/prefs"
pass=0; fail=0

ok()  { pass=$((pass + 1)); echo "NK-KDP-VECTOR $1 PASS"; }
bad() {
    fail=$((fail + 1)); echo "NK-KDP-VECTOR $1 FAIL $2"
    [ -f "$TMP/$1.log" ] && grep -E 'NK-KDP|GUEST-|REJECT|FATAL' "$TMP/$1.log" | head -20 | sed 's/^/    | /'
}
need() {  # name file fixed-string...
    local name=$1 file=$2; shift 2
    for s in "$@"; do
        grep -Fq -- "$s" "$file" || { bad "$name" "missing<$s>"; return 1; }
    done
}

CLEAN=(-u NS_TEST_HEX_FILE -u NS_HARNESS_BATCH -u NS_TEST_INIT -u NS_TEST_MSR
       -u NS_TEST_DSISR -u NS_TEST_DAR -u NS_TEST_DEC_PENDING -u NS_TEST_EXT_PENDING
       -u NS_TEST_HOST_IRQ -u NS_TEST_EXC_STUB -u NS_TEST_JIT_CHAIN_INVALIDATION
       -u NS_SEED_MEM -u NS_JIT_INTERP_RANGE -u NS_JIT_SKIP_OPC -u NS_JIT_SKIP_XO
       -u NS_JIT_SKIP_XO31 -u NS_M18_INTERP_WINDOW -u NS_NK_KDP_FROM_SDR1
       -u NS_TEST_MMU_FOREIGN_SDR1 -u NS_TEST_DATA_MMU -u NS_TEST_INSTRUCTION_MMU
       -u NS_M18_PAGED_MMU -u NS_M18_PML_FLAT_PHYS_READER -u NS_MACHINE)

run() {  # name timeout-s env...  (writes $TMP/name.log, returns the exit code)
    local name=$1 secs=$2; shift 2
    env "${CLEAN[@]}" SDL_VIDEODRIVER=dummy NS_TEST_DUMP=1 "$@" \
        perl -e 'alarm shift; exec @ARGV' "$secs" "$BIN" --config "$TMP/prefs" \
        > "$TMP/$name.log" 2>&1
}

# ---- sdr1: classification on the shared execute_mtspr seam ----------------
# Harness RAM is [0x10000000,+16 MiB), so every KDP below lies inside it.
#  lis r3,0x10e0; ori r3,r3,0x1f; lis r5,0x10df; ori r5,r5,0xe000
#  mtsdr1 r3            -> established kdp=10dfe000 (SPRG0 still 0, Init.s order)
#  mtsprg0 r5           (kernel publishes its pointer)
#  lis r4,0x10be; mtsdr1 r4 -> foreign, identity kept
#  mtsdr1 r3            -> kernel-return
#  lis r6,0x1070; lis r7,0x106f; ori r7,r7,0xe000; mtsprg0 r7; mtsdr1 r6
#                       -> relocated kdp=106fe000 gen=2
#  li r8,0; mtsprg0 r8; mtsdr1 r4 -> ambiguous-follow kdp=10bde000
${CXX:-c++} -std=c++11 -Isrc/include -x c++ - -o "$TMP/programs" <<'CPP' || exit 1
#include "ppc_encode.h"
#include <cstdio>
#include <initializer_list>
using namespace ppc_encode;
static void program(std::initializer_list<unsigned> words) {
    for (unsigned w : words) std::printf("%08x ", w);
    std::putchar('\n');
}
int main() {
    const unsigned sdr1 = 25, emul_return = primary(6) | 1u;
    program({lis(3,0x10e0), ori(3,3,0x1f), lis(5,0x10df), ori(5,5,0xe000),
             mtspr(sdr1,3), mtsprg(0,5)});
    program({lis(4,0x10be), mtspr(sdr1,4), mtspr(sdr1,3)});
    program({lis(6,0x1070), lis(7,0x106f), ori(7,7,0xe000)});
    program({mtsprg(0,7), mtspr(sdr1,6)});
    program({addi(8,0,0), mtsprg(0,8), mtspr(sdr1,4)});
    program({mtspr(sdr1,6)});
    program({mtspr(sdr1,3)});
    program({stw(4,0,3)});
    program({addi(5,5,1), emul_return});
}
CPP
"$TMP/programs" > "$TMP/words" || exit 1
{
    read -r ESTABLISH && read -r SWITCH_BACK && read -r NEW_PAIR && read -r RELOCATE &&
        read -r CLEAR_FOLLOW && read -r EARLY_SDR1 && read -r MTSDR1_R3 &&
        read -r DSI_HEX && read -r ISI_HEX
} < "$TMP/words" || exit 1
FOREIGN="$ESTABLISH $SWITCH_BACK"
AMBIG="$FOREIGN $CLEAR_FOLLOW"
HEX="$FOREIGN $NEW_PAIR $RELOCATE $CLEAR_FOLLOW"
LATE="$ESTABLISH $NEW_PAIR $EARLY_SDR1 $RELOCATE"
for mode in interp jit; do
    jit=0; [ "$mode" = jit ] && jit=1
    name=sdr1.$mode
    run "$name" 15 NS_TEST_HEX="$HEX" NS_TEST_JIT=$jit NS_JIT_DEBUG_PC=10004000 NS_M18_NK_KDP_LIVE=1 NS_TEST_MACHINE_CONFIG=1
    if [ "$(grep -c '^REGDUMP:' "$TMP/$name.log")" -ne 1 ]; then bad "$name" regdump_liveness
    elif [ $jit = 1 ] && ! grep -Fq "FALLBACK->inline-interp at +0x10 op=$MTSDR1_R3" "$TMP/$name.log"; then
        bad "$name" mtsdr1_not_bridged_in_jit_lane
    elif [ "$(grep -c '^\[NK-KDP\] SDR1 class=' "$TMP/$name.log")" -ne 5 ]; then
        bad "$name" expected_exactly_5_receipts
    else
        need "$name" "$TMP/$name.log" \
          'class=established #1 pc=10004010 before=00000000 sdr1=10e0001f derived=10dfe000 sprg0=00000000 identity_kdp=10dfe000 kernel_sdr1=10e0001f gen=1 source=first-sdr1 corroborated=0 geometry=ram live_kdp=10dfe000' \
          'class=foreign #1 pc=1000401c before=10e0001f sdr1=10be0000 derived=10bde000 sprg0=10dfe000 identity_kdp=10dfe000 kernel_sdr1=10e0001f gen=1 source=first-sdr1 corroborated=1 geometry=ram live_kdp=10dfe000' \
          'class=kernel-return #1 pc=10004020 before=10be0000 sdr1=10e0001f derived=10dfe000 sprg0=10dfe000 identity_kdp=10dfe000 kernel_sdr1=10e0001f gen=1 source=first-sdr1 corroborated=1 geometry=ram live_kdp=10dfe000' \
          'class=relocated #1 pc=10004034 before=10e0001f sdr1=10700000 derived=106fe000 sprg0=106fe000 identity_kdp=106fe000 kernel_sdr1=10700000 gen=2 source=relocation corroborated=1 geometry=ram live_kdp=106fe000' \
          'class=ambiguous-follow #1 pc=10004040 before=10700000 sdr1=10be0000 derived=10bde000 sprg0=00000000 identity_kdp=10bde000 kernel_sdr1=10be0000 gen=3 source=follow corroborated=0 geometry=ram live_kdp=10bde000' \
          && ok "$name"
    fi
    name=sdr1-escape.$mode
    run "$name" 15 NS_TEST_HEX="$HEX" NS_TEST_JIT=$jit NS_JIT_DEBUG_PC=10004000 NS_NK_KDP_FROM_SDR1=1 \
        NS_M18_NK_KDP_LIVE=1 NS_TEST_MACHINE_CONFIG=1
    if [ "$(grep -c '^REGDUMP:' "$TMP/$name.log")" -ne 1 ]; then bad "$name" regdump_liveness
    elif grep -q 'class=foreign\|class=established' "$TMP/$name.log"; then bad "$name" identity_ran_under_escape
    else
        need "$name" "$TMP/$name.log" 'ESCAPE NS_NK_KDP_FROM_SDR1=1' \
          'class=escape #2 pc=1000401c sdr1=10be0000 kdp=10bde000 (derived) live_kdp=10bde000' \
          'class=escape #5 pc=10004040 sdr1=10be0000 kdp=10bde000 (derived) live_kdp=10bde000' && ok "$name"
    fi

    # Init.s-order second install promoted at the next SDR1 write.
    #  lis/ori r3, lis/ori r5; mtsdr1 r3; mtsprg0 r5; lis r6,0x1070; lis/ori r7=106fe000
    #  mtsdr1 r6 (foreign: SPRG0 still 10dfe000); mtsprg0 r7; mtsdr1 r6 (promotes)
    name=late.$mode
    run "$name" 15 NS_TEST_HEX="$LATE" NS_TEST_JIT=$jit NS_M18_NK_KDP_LIVE=1 NS_TEST_MACHINE_CONFIG=1
    if [ "$(grep -c '^REGDUMP:' "$TMP/$name.log")" -ne 1 ]; then bad "$name" regdump_liveness
    elif [ "$(grep -c '^\[NK-KDP\] SDR1 class=' "$TMP/$name.log")" -ne 3 ]; then
        bad "$name" expected_exactly_3_receipts
    else
        need "$name" "$TMP/$name.log" \
          'class=foreign #1 pc=10004024 before=10e0001f sdr1=10700000 derived=106fe000 sprg0=10dfe000 identity_kdp=10dfe000 kernel_sdr1=10e0001f gen=1 source=first-sdr1 corroborated=1 geometry=ram live_kdp=10dfe000' \
          'class=relocated-late #1 pc=1000402c before=10700000 sdr1=10700000 derived=106fe000 sprg0=106fe000 identity_kdp=106fe000 kernel_sdr1=10700000 gen=2 source=relocation corroborated=1 geometry=ram live_kdp=106fe000' \
          && ok "$name"
    fi

    # Stage 6 EDP frame published at the identity's EDP (10dfe000+0x1000).
    for arm in foreign ambiguous late escape; do
        name=edp-$arm.$mode
        case $arm in
            foreign|escape) hex=$FOREIGN ;; ambiguous) hex=$AMBIG ;; late) hex=$LATE ;;
        esac
        extra=(); [ $arm = escape ] && extra=(NS_NK_KDP_FROM_SDR1=1)
        run "$name" 15 NS_TEST_HEX="$hex" NS_TEST_JIT=$jit NS_M18_NK_KDP_LIVE=1 NS_TEST_MACHINE_CONFIG=1 \
            NS_WP3=line,apply,edp-one-page NS_TEST_EDP_LIVE=10dff000 ${extra[@]+"${extra[@]}"}
        rc=$?
        if ! grep -Fq '[NK-KDP] FIXTURE edp_live=10dff000 edp_one_page=1' "$TMP/$name.log"; then
            bad "$name" edp_fixture_not_armed
        elif [ $arm = foreign ]; then
            if [ $rc -eq 0 ] && ! grep -q 'FAIL-STOP' "$TMP/$name.log" &&
               [ "$(grep -c '^REGDUMP:' "$TMP/$name.log")" -eq 1 ] &&
               grep -Fq 'class=foreign #1' "$TMP/$name.log" &&
               grep -Fq 'class=kernel-return #1' "$TMP/$name.log"; then
                ok "$name"
            else
                bad "$name" "foreign_write_must_not_stop rc=$rc"
            fi
        else
            want='class=ambiguous-follow #1'
            [ $arm = late ] && want='class=relocated-late #1'
            [ $arm = escape ] && want='class=escape #2 pc=1000401c sdr1=10be0000 kdp=10bde000 (derived) live_kdp=10bde000'
            if [ $rc -ne 0 ] && grep -Fq "$want" "$TMP/$name.log" &&
               grep -Fq '[XLATE] FAIL-STOP reason=wp3-edp-live-frame-changed' "$TMP/$name.log" &&
               ! grep -q '^REGDUMP:' "$TMP/$name.log"; then
                ok "$name"
            else
                bad "$name" "expected_edp_frame_stop rc=$rc"
            fi
        fi
    done
done
if [ -f "$TMP/sdr1.interp.log" ] && [ -f "$TMP/sdr1.jit.log" ] &&
   [ "$(grep '^REGDUMP:' "$TMP/sdr1.interp.log")" = "$(grep '^REGDUMP:' "$TMP/sdr1.jit.log")" ]; then
    ok sdr1.regdump-parity
else
    bad sdr1.regdump-parity interp_jit_regdump_differs
fi
run sdr1-refused 15 NS_TEST_HEX="$HEX" NS_NK_KDP_FROM_SDR1=yes
rc=$?
if [ $rc -eq 2 ] && grep -Fq '[NK-KDP] REFUSED NS_NK_KDP_FROM_SDR1=yes (accepted: 0, 1)' "$TMP/sdr1-refused.log" &&
   ! grep -q '^REGDUMP:' "$TMP/sdr1-refused.log"; then
    ok sdr1-refused
else
    bad sdr1-refused "rc=$rc"
fi

# ---- dsi / isi: foreign-SDR1 fault round trips -----------------------------
dsi_env() {  # jit
    echo NS_TEST_HEX="$DSI_HEX" NS_TEST_DATA_MMU=stw-protection-rfi NS_GUEST_DATA_MMU=1 \
         NS_TEST_JIT=$1 NS_USE_JIT=$1 NS_JIT_DEBUG_PC=10004000
}
isi_env() {  # jit
    echo NS_JIT_ARENA_POSTPUBLISH=0 NS_TEST_INSTRUCTION_MMU=protection-rfi \
         NS_GUEST_INSTRUCTION_MMU=1 NS_GUEST_DATA_MMU=0 NS_GUEST_INSTRUCTION_A64=$1 \
         NS_GUEST_INSTRUCTION_A64_TRACE=$1 NS_TEST_JIT=$1 NS_USE_JIT=$1 NS_JIT_DEBUG_PC=10012120
}
has_tokens() {  # name raw token...
    local name=$1 raw=$2; shift 2
    [ -f "$raw" ] && [ "$(wc -l < "$raw" | tr -d ' ')" -eq 1 ] || { bad "$name" missing_raw_sidecar; return 1; }
    for t in "$@"; do
        grep -Eq "(^| )$t( |$)" "$raw" || { bad "$name" "raw_token_$t"; return 1; }
    done
}
FIXTURE_LINE='foreign-sdr1 current_sdr1=00e00000 kernel_sdr1=00f00000 identity_kdp=00efe000 sprg0=00efe000 kernel_context=0 mode=identity'
for mode in interp jit; do
    jit=0; [ "$mode" = jit ] && jit=1
    # shellcheck disable=SC2046
    name=dsi.$mode
    run "$name" 15 $(dsi_env $jit) NS_TEST_DATA_MMU_OUT="$TMP/$name.raw" NS_TEST_MMU_FOREIGN_SDR1=1
    rc=$?
    if [ $rc -ne 0 ]; then bad "$name" "rc=$rc"
    elif [ "$(grep -c '^REGDUMP:' "$TMP/$name.log")" -ne 1 ]; then bad "$name" regdump_liveness
    else
        need "$name" "$TMP/$name.log" "[NK-KDP] FIXTURE data $FIXTURE_LINE" &&
        has_tokens "$name" "$TMP/$name.raw" scenario=stw-protection-rfi engine=$mode \
            pte0_pa=00e01100 pte1_pa=00e01104 pte0=891a2b00 pte1=00200182 \
            low_word=a1b2c3d4 gpr13=00200102 gpr14=00000001 pc=10008000 \
            msr=00000010 dsisr=0a000000 dar=10012120 srr0=10004000 srr1=00000010 \
            sprg0=00efe000 sprg3=00efe360 handler_count=00000001 && ok "$name"
    fi
    name=dsi-escape.$mode
    run "$name" 15 $(dsi_env $jit) NS_TEST_DATA_MMU_OUT="$TMP/$name.raw" NS_TEST_MMU_FOREIGN_SDR1=1 \
        NS_NK_KDP_FROM_SDR1=1
    rc=$?
    if [ $rc -ne 0 ] && grep -Eq '^\[GUEST-DATA-MMU\] FATAL pc=10004000 op='"$DSI_HEX"' .*status=1 reject=4 ' "$TMP/$name.log" &&
       grep -Fq "mode=from-sdr1" "$TMP/$name.log"; then
        ok "$name"
    else
        bad "$name" "expected_preidentity_route_reject rc=$rc"
    fi

    name=isi.$mode
    run "$name" 15 NS_TEST_HEX="$ISI_HEX" $(isi_env $jit) \
        NS_TEST_INSTRUCTION_MMU_OUT="$TMP/$name.raw" NS_TEST_MMU_FOREIGN_SDR1=1
    rc=$?
    if [ $rc -ne 0 ]; then bad "$name" "rc=$rc"
    elif [ "$(grep -c '^REGDUMP:' "$TMP/$name.log")" -ne 1 ]; then bad "$name" regdump_liveness
    elif grep -Eq '^\[GUEST-ISI\] (canonical fetch failed|malformed)|^\[GUEST-IJIT\] FATAL' "$TMP/$name.log"; then
        bad "$name" canonical_route_abort
    elif [ $jit = 1 ] && ! grep -Fxq '[GUEST-IJIT] pc=10012120 status=ArchitecturalFaultAtEntry n=0 end=10012120 stop=None' "$TMP/$name.log"; then
        bad "$name" jit_lane_missing_initial_fault
    else
        need "$name" "$TMP/$name.log" "[NK-KDP] FIXTURE instruction $FIXTURE_LINE" &&
        has_tokens "$name" "$TMP/$name.raw" scenario=protection-rfi requested_engine=$mode \
            pte_a0_pa=00e01100 pte_a1_pa=00e01104 pte_a0=891a2b00 pte_a1=00200102 \
            handler_count=00000001 gpr5=00000001 pc=10012124 srr0=10012120 \
            srr1=08000020 sprg0=00efe000 sprg3=00efe360 && ok "$name"
    fi
    name=isi-escape.$mode
    run "$name" 15 NS_TEST_HEX="$ISI_HEX" $(isi_env $jit) \
        NS_TEST_INSTRUCTION_MMU_OUT="$TMP/$name.raw" NS_TEST_MMU_FOREIGN_SDR1=1 NS_NK_KDP_FROM_SDR1=1
    rc=$?
    if [ $rc -ne 0 ] && grep -Fq "mode=from-sdr1" "$TMP/$name.log" &&
       grep -Eq '^\[GUEST-ISI\] canonical fetch failed pc=10012120 .* reject=4 |^\[GUEST-IJIT\] FATAL begin pc=10012120 status=4$' "$TMP/$name.log"; then
        ok "$name"
    else
        bad "$name" "expected_preidentity_route_reject rc=$rc"
    fi
done

total=$((pass + fail))
score=0; [ $total -gt 0 ] && score=$((pass * 100 / total))
echo "METRIC nk_kdp_identity pass=$pass fail=$fail total=$total score=$score"
[ $fail -eq 0 ] && [ $total -eq 24 ]
