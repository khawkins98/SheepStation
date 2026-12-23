#!/bin/bash
# run-exc-ring.sh -- NS_EXC_RING (default-off exception-entry ring) through the real
# binary on the opcode harness. No boot, no assets.
#
# Each arm is its own process (the ring arms once per process from the environment) and
# drives a real delivery through powerpc_cpu::apply_exception_entry or the legacy EXT
# branch, on the interpreter and the JIT:
#   sc       run-exc.sh H5r geometry: sc -> HOST_SC, vector 0xc00
#   dec      run-exc.sh H1 geometry: mtmsr EE edge -> DEC, vector 0x900 (hinted site)
#   ext      run-exc.sh H6 geometry: level-held EXT -> the direct (non-applier) branch
#   isi      run-instruction-mmu.sh guarded-isi fixture: G=1 fetch -> HOST_ISI, 0x400
#   dsi      run-instruction-mmu.sh native-pte-protection-stw: PP denial -> HOST_DSI, 0x300
# and checks the exact [EXC-RING] row. Controls: the same sc vector with NS_EXC_RING
# unset prints no [EXC-RING] text at all; a vector filter that excludes 0xc00 records
# nothing but still counts the delivery as seen; a malformed value is REFUSED.
#
# M1 extension arms (both engines): exact r0/r3-r6 and the r5 OSType on a seeded `sc`;
# three `sc` in one process with t_ns non-decreasing, and with NS_ICOUNT_EXACT=1 an
# icount equal across the engines and strictly increasing; the freeze triggers
# (FREEZE_AFTER_PC with N=1 and N=0, FREEZE_AFTER_NS) stopping admission while seen=
# keeps counting; malformed freeze values REFUSED.
#
# NK-supervisor sc arms (tables built by the vector itself): by default sc enters
# [SPRG3+0x30] with r1 = handler and LR = 0xc24 as the real stub leaves them, and
# SPRG1/SPRG2 holding the ORIGINAL r1/LR (the handler restores and returns through them);
# NS_EXC_SC_VIA_SPRG3=0 restores [KDP+0x390] with the caller's r1/LR; poison/empty SPRG3
# table and IP=1 fall back to [KDP+0x390] with one receipt; a malformed value is REFUSED.
#
# What a PASS does not establish: that the row matches real G4 hardware (that is what
# the ring is for), or coverage of deliveries that never reach these two sites.
set -u

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BIN="$SCRIPT_DIR/../src/Unix/SheepShaver"
RUN_DIR="$(mktemp -d "${TMPDIR:-/tmp}/ss-exc-ring.XXXXXX")"
trap 'rm -rf "$RUN_DIR"' EXIT

case "$(uname -m)" in
    arm64|aarch64) ;;
    *) echo "METRIC exc_ring=skipped reason=requires_direct_aarch64"; exit 0 ;;
esac
if [ ! -x "$BIN" ]; then
    echo "ERROR: $BIN not built -- run 'make build-ss' first" >&2
    echo "METRIC pass=0 fail=0 total=0 score=0"
    exit 1
fi

if command -v timeout >/dev/null 2>&1; then
    ss_timeout() { timeout -k 3s 15s "$@"; }
elif command -v gtimeout >/dev/null 2>&1; then
    ss_timeout() { gtimeout -k 3s 15s "$@"; }
else
    ss_timeout() {
        perl -e '
            my $pid = fork(); die "fork: $!" unless defined $pid;
            if ($pid == 0) { exec @ARGV or die "exec: $!"; }
            my $phase = 0;
            local $SIG{ALRM} = sub {
                if (!$phase) { kill "TERM", $pid; $phase = 1; alarm 3; }
                else { kill "KILL", $pid; }
            };
            alarm 15; waitpid($pid, 0); alarm 0;
            exit(($? & 127) ? 128 + ($? & 127) : $? >> 8);
        ' -- "$@"
    }
fi

PASS=0; FAIL=0; TOTAL=0
report() { # <name> <ok> <detail>
    TOTAL=$((TOTAL + 1))
    if [ "$2" = 1 ]; then
        PASS=$((PASS + 1)); echo "EXC-RING-VECTOR $1 PASS $3"
    else
        FAIL=$((FAIL + 1)); echo "EXC-RING-VECTOR $1 FAIL $3"
        [ -f "$RUN_DIR/$1.log" ] && grep -E "EXC-RING|REGDUMP|FATAL" "$RUN_DIR/$1.log" |
            cut -c1-240 | tail -8 | sed 's/^/    | /'
    fi
}

# Unset every ring variable first so the caller's shell cannot leak a filter into a lane.
RING_UNSET=(-u NS_EXC_RING -u NS_EXC_RING_PC -u NS_EXC_RING_VEC
            -u NS_EXC_RING_FREEZE_AFTER_PC -u NS_EXC_RING_FREEZE_AFTER_NS -u NS_ICOUNT_EXACT)
# run-exc.sh's BASE_ENV and its #1230 reasoning: no NK/KDP is mapped on this path.
EXC_BASE=(NS_MACHINE=newworld NS_EXC_BARE=1 NS_TEST_DUMP=1 NS_NW_DEC_PUBLISHED=0
          NS_M18_NK_SUPERVISOR=0)

run_exc() { # <name> <jit:""|1> <hex> <env...>
    local name="$1" jit="$2" hex="$3"; shift 3
    ss_timeout env "${RING_UNSET[@]}" "${EXC_BASE[@]}" "$@" NS_TEST_HEX="$hex" \
        NS_TEST_JIT="$jit" "$BIN" > "$RUN_DIR/$name.log" 2>&1
}

# The instruction-MMU lane's fixture env (run-instruction-mmu.sh run_arm), one scenario.
run_mmu() { # <name> <mode:interp|jit> <scenario> <hex> <data_feature> <env...>
    local name="$1" mode="$2" scenario="$3" hex="$4" data="$5"; shift 5
    local jit=0 debug_pc=10012120
    [ "$mode" = jit ] && jit=1
    printf '%s\n' 'nogui true' 'nosound true' 'nocdrom true' \
        'noclipconversion true' 'ramsize 16777216' > "$RUN_DIR/prefs"
    ss_timeout env "${RING_UNSET[@]}" \
        -u NS_TEST_HEX_FILE -u NS_HARNESS_BATCH -u NS_TEST_DATA_MMU \
        -u NS_TEST_DATA_MMU_OUT -u NS_GUEST_DATA_MMU -u NS_TEST_INIT \
        -u NS_TEST_MSR -u NS_TEST_DSISR -u NS_TEST_DAR \
        -u NS_TEST_DEC_PENDING -u NS_TEST_EXT_PENDING -u NS_TEST_HOST_IRQ \
        -u NS_TEST_EXC_STUB -u NS_SEED_MEM -u NS_JIT_INTERP_RANGE \
        -u NS_M18_INTERP_WINDOW -u NS_M18_PAGED_MMU -u NS_M18_PML_FLAT_PHYS_READER \
        -u NS_MACHINE -u NS_GUEST_INSTRUCTION_A64 -u NS_GUEST_INSTRUCTION_A64_TRACE \
        NS_JIT_ARENA_POSTPUBLISH=0 \
        NS_TEST_HEX="$hex" NS_TEST_INSTRUCTION_MMU="$scenario" \
        NS_TEST_INSTRUCTION_MMU_OUT="$RUN_DIR/$name.raw" \
        NS_GUEST_INSTRUCTION_MMU=1 NS_GUEST_DATA_MMU="$data" \
        NS_GUEST_INSTRUCTION_A64="$jit" NS_TEST_DUMP=1 \
        NS_TEST_JIT="$jit" NS_USE_JIT="$jit" NS_JIT_DEBUG_PC="$debug_pc" \
        SDL_VIDEODRIVER=dummy "$@" "$BIN" --config "$RUN_DIR/prefs" \
        > "$RUN_DIR/$name.log" 2>&1
}

# The appended M1 fields. Every row ends in t_ns/icount; a 0xc00 row, and only such a row,
# then carries the sc registers with r5s last.
TAIL_RE='^ t_ns=[0-9]+ icount=(-|[0-9]+)$'
SC_TAIL_RE='^ t_ns=[0-9]+ icount=(-|[0-9]+) r0=[0-9a-f]{8} r3=[0-9a-f]{8} r4=[0-9a-f]{8} r5=[0-9a-f]{8} r6=[0-9a-f]{8} sprg3=[0-9a-f]{8} slot30=([0-9a-f]{8}|unread) kdp=[0-9a-f]{8} kdp390=([0-9a-f]{8}|unread) slot_differs=[-01] r5s=(-|'"'"'[^'"'"']{4}'"'"')$'

# check_row <name> <expected-row-prefix-after-#1> <summary-tokens...>
# Exactly one ARMED line, exactly one event row whose original fields (through word=)
# equal the expectation and whose appended tail is well formed, and a summary carrying
# each token.
check_row() {
    local name="$1" want="$2"; shift 2
    local log="$RUN_DIR/$name.log"
    if [ "$(grep -c '^\[EXC-RING\] ARMED ' "$log")" -ne 1 ]; then
        report "$name" 0 "(expected exactly one ARMED line)"; return
    fi
    if [ "$(grep -c '^\[EXC-RING\] #' "$log")" -ne 1 ]; then
        report "$name" 0 "(expected exactly one event row)"; return
    fi
    local row; row="$(grep '^\[EXC-RING\] #' "$log")"
    local core="${row%% t_ns=*}"
    local tail="${row#"$core"}"
    if [ "$core" != "[EXC-RING] #1 part=first $want" ]; then
        report "$name" 0 "(row mismatch: got '$row')"; return
    fi
    local re="$TAIL_RE"
    case "$want" in vec=0c00\ *) re="$SC_TAIL_RE" ;; esac
    if ! [[ "$tail" =~ $re ]]; then
        report "$name" 0 "(appended fields malformed: '$tail')"; return
    fi
    local summary; summary="$(grep '^\[EXC-RING\] summary ' "$log")"
    local tok
    for tok in "$@"; do
        case " $summary " in
            *" $tok "*) ;;
            *) report "$name" 0 "(summary missing $tok: '$summary')"; return ;;
        esac
    done
    report "$name" 1 "(row + $# summary fields pinned)"
}

# Assemble each synthetic program from mnemonics. The expected register and
# exception addresses below are independent of these sequences.
${CXX:-c++} -std=c++11 -I"$SCRIPT_DIR/../src/include" -x c++ - -o "$RUN_DIR/programs" <<'CPP' || exit 1
#include "ppc_encode.h"
#include <cstdio>
#include <initializer_list>
using namespace ppc_encode;
static void program(std::initializer_list<unsigned> words) {
    for (unsigned w : words) std::printf("%08x ", w);
    std::putchar('\n');
}
int main() {
    const unsigned sc = primary(17) | 2u, mtmsr3 = primary(31) | rt(3) | xo10(146);
    const unsigned bl_next = b(4) | 1u, emul_return = primary(6) | 1u;
    program({sc});
    program({lis(3,0), ori(3,3,0xf072), mtmsr3, b(0)});
    program({b(0)});
    program({stw(4,0,6), emul_return});
    program({addi(0,0,0x3f), lis(5,0x416c), ori(5,5,0x7452), addi(3,0,1),
             addi(4,0,2), addi(6,0,-1), sc});
    program({mflr(8), bl_next, mflr(7), addi(7,7,16), mtlr(7), sc,
             bl_next, mflr(7), addi(7,7,16), mtlr(7), sc, mtlr(8), sc});

    // Publish SPRG0 as the kernel does to keep these seven words in kernel context.
    program({lis(9,0x1001), mtspr(25,9), lis(10,0x1000), ori(10,10,0xc000),
             addi(11,9,-0x2000), mtsprg(0,11), stw(10,0x390,11)});
    program({lis(12,0x1002), lis(10,0x1003), stw(10,0x30,12), mtsprg(3,12)});
    // The guest program writes its own handler to the address in r13.
    const unsigned handler[] = {mr(23,1), mflr(24), mfspr(21,SPR_SRR0),
                                mfsprg(1,1), mfsprg(25,2), mtlr(25), blr()};
    std::printf("%08x", lis(13,0x1003));
    int offset = 0;
    for (unsigned w : handler) {
        std::printf(" %08x %08x %08x", lis(10,w >> 16), ori(10,10,w), stw(10,offset,13));
        offset += 4;
    }
    std::putchar('\n');
    program({lis(12,0x1003), mtsprg(3,12)});
    program({lis(12,0xdead), ori(12,12,0xbeef), mtsprg(3,12)});
    program({addi(0,0,0x3f), lis(5,0x416c), ori(5,5,0x7452), sc});
}
CPP
"$RUN_DIR/programs" > "$RUN_DIR/words" || exit 1
{
    read -r SC_HEX && read -r EE_HEX && read -r ISI_HEX && read -r DSI_HEX &&
        read -r SCARGS_HEX && read -r MULTI_HEX && read -r NK_PRE && read -r NK_TABLE &&
        read -r NK_HANDLER && read -r NK_EMPTY && read -r NK_POISON && read -r NK_SC
} < "$RUN_DIR/words" || exit 1

# ---- sc: vector 0xc00 through the applier (HOST_SC). SRR0 = sc+4. --------------------
# The harness MSR 0xf072 has IR=1 with zeroed SRs/SDR1, so the architectural walk of
# SRR0 needs a PTEG at physical 0, which is not host-mapped here: the reader refuses it
# (walk=pteg-unreadable, word=noroute) instead of faulting. That is the honest report for
# this register state; the harness itself fetches flat.
SC_ENV=(NS_EXC_ENTRY=0x1000C000,0x1000C000 NS_TEST_EXC_STUB=1)
SC_ROW_TAIL="srr1=0000f072 msr_before=0000f072 msr_after=00001040 handler=1000c000 tgt=ram dar=- dsisr=-"
for mode in interp jit; do
    jit=""; [ "$mode" = jit ] && jit=1
    run_exc "sc.$mode" "$jit" "$SC_HEX" "${SC_ENV[@]}" NS_EXC_RING=4
    check_row "sc.$mode" \
        "vec=0c00 site=HOST_SC/sc_t srr0=10004004 $SC_ROW_TAIL walk=pteg-unreadable pa=- pte1=- word=noroute" \
        seen=1 admitted=1 first=1 last=0 dropped=0 n=4 by_vec: 0c00=1
done

# ---- dec: vector 0x900 through the applier with the call-site hint. -------------------
for mode in interp jit; do
    jit=""; [ "$mode" = jit ] && jit=1
    run_exc "dec.$mode" "$jit" "$EE_HEX" \
        NS_TEST_DEC_PENDING=1 NS_TEST_MSR=0x00007072 NS_EXC_ENTRY=0x1000C000,0 \
        NS_TEST_EXC_STUB=1 NS_EXC_RING=4
    check_row "dec.$mode" \
        "vec=0900 site=-/- srr0=1000400c srr1=0000f072 msr_before=0000f072 msr_after=00001040 handler=1000c000 tgt=ram dar=- dsisr=- walk=pteg-unreadable pa=- pte1=- word=noroute" \
        seen=1 admitted=1 0900=1
done

# ---- ext: the legacy static-table branch that bypasses the applier. ------------------
for mode in interp jit; do
    jit=""; [ "$mode" = jit ] && jit=1
    run_exc "ext.$mode" "$jit" "$EE_HEX" \
        NS_TEST_EXT_PENDING=1 NS_TEST_MSR=0x00007072 NS_EXC_ENTRY=0,0,0x1000C000 \
        NS_TEST_EXC_STUB=1 NS_EXC_RING=4
    check_row "ext.$mode" \
        "vec=0500 site=DIRECT/ext_static srr0=1000400c srr1=0000f072 msr_before=0000f072 msr_after=00001040 handler=1000c000 tgt=ram dar=- dsisr=- walk=pteg-unreadable pa=- pte1=- word=noroute" \
        seen=1 admitted=1 0500=1
done

# ---- isi: guarded fetch (the Virtual PC suspect). The walk re-derives G=1 from the -----
# same PTE (pte1 WIMG=...a: G set), and there is no fetchable word.
for mode in interp jit; do
    run_mmu "isi.$mode" "$mode" guarded-isi "$ISI_HEX" 0 NS_EXC_RING=8
    check_row "isi.$mode" \
        "vec=0400 site=HOST_ISI/guest_isi_apply_plan srr0=10012120 srr1=10000020 msr_before=00000020 msr_after=00000000 handler=00f13940 tgt=ram dar=- dsisr=- walk=guarded pa=- pte1=0020010a word=noroute" \
        seen=1 admitted=1 0400=1
done

# ---- dsi: a PTE protection store fault records DAR/DSISR. JIT-only, as in its lane. ---
# native-pte-protection-stw requires Darwin arm64 NATMEM_EMU layout.
if [ "$(uname -s)" = "Darwin" ] && [ "$(uname -m)" = "arm64" ]; then
    run_mmu dsi.jit jit native-pte-protection-stw "$DSI_HEX" 1 NS_EXC_RING=8
    check_row dsi.jit \
        "vec=0300 site=HOST_DSI_SCALAR/loadstore_fault srr0=10012120 srr1=00000030 msr_before=00000030 msr_after=00000000 handler=00f132c0 tgt=ram dar=1f915120 dsisr=0a000000 walk=pte pa=00200120 pte1=00200102 word=${DSI_HEX%% *}" \
        seen=1 admitted=1 0300=1
else
    echo "EXC-RING-VECTOR dsi.jit SKIP (requires Darwin arm64 NATMEM_EMU layout)"
fi

# ---- M1: sc arguments. r0/r3-r6 are what the guest issued `sc` with; r5 renders as an --
# OSType. li r0,0x3f; lis/ori r5,'AltR'; li r3,1; li r4,2; li r6,-1; sc.
# NK supervisor off here: SPRG3 is 0 and SDR1 0 puts KDP at the forge base, which this
# harness does not map, so both slots read as refused (not as zero) and nothing faults.
SCARGS_TAIL="r0=0000003f r3=00000001 r4=00000002 r5=416c7452 r6=ffffffff sprg3=00000000 slot30=unread kdp=68ffe000 kdp390=unread slot_differs=- r5s='AltR'"
for mode in interp jit; do
    jit=""; [ "$mode" = jit ] && jit=1
    run_exc "scargs.$mode" "$jit" "$SCARGS_HEX" "${SC_ENV[@]}" NS_EXC_RING=4
    row="$(grep '^\[EXC-RING\] #' "$RUN_DIR/scargs.$mode.log")"
    if [ "$(grep -c '^\[EXC-RING\] #' "$RUN_DIR/scargs.$mode.log")" -eq 1 ] &&
       [[ "$row" == "[EXC-RING] #1 part=first vec=0c00 site=HOST_SC/sc_t srr0=1000401c "* ]] &&
       [[ "$row" =~ \ t_ns=[0-9]+\ icount=-\ (r0=.*)$ ]] &&
       [ "${BASH_REMATCH[1]}" = "$SCARGS_TAIL" ]; then
        report "scargs.$mode" 1 "($SCARGS_TAIL)"
    else
        report "scargs.$mode" 0 "(expected sc tail '$SCARGS_TAIL', got '$row')"
    fi
done

# ---- M1: three sc deliveries in one process. The capture stub returns with blr, so each
# group points LR just past its own sc: bl .+4; mflr r7; addi r7,r7,16; mtlr r7; sc.
# The prologue saves the harness LR in r8 and the last sc returns through it.
# SRR0s: 10004018, 1000402c, 10004034.
MULTI_SRR0S="10004018 1000402c 10004034"
# field <log> <name>: that field of every event row, one per line, in print order.
field() { grep '^\[EXC-RING\] #' "$1" | sed -E "s/.* $2=([^ ]+).*/\1/"; }
nondecreasing() { awk 'NR > 1 && $1 < prev { bad = 1 } { prev = $1 } END { exit bad }'; }
increasing() { awk 'NR > 1 && $1 <= prev { bad = 1 } { prev = $1 } END { exit bad }'; }
IC_interp=""; IC_jit=""
for mode in interp jit; do
    jit=""; [ "$mode" = jit ] && jit=1
    run_exc "multi.$mode" "$jit" "$MULTI_HEX" "${SC_ENV[@]}" NS_EXC_RING=8
    log="$RUN_DIR/multi.$mode.log"
    t="$(field "$log" t_ns)"
    if [ "$(field "$log" srr0 | tr '\n' ' ')" = "$MULTI_SRR0S " ] &&
       [ "$(field "$log" icount | sort -u)" = "-" ] &&
       [ "$(printf '%s\n' "$t" | grep -c '^[0-9][0-9]*$')" -eq 3 ] &&
       printf '%s\n' "$t" | nondecreasing &&
       grep -Eq '^\[EXC-RING\] ARMED .* report=exit freeze=off t0_mono_ns=[0-9]+ t0_realtime=[0-9]+\.[0-9]{9} icount=off$' "$log"; then
        report "multi.$mode" 1 "(3 rows in SRR0 order, t_ns non-decreasing: $(echo $t))"
    else
        report "multi.$mode" 0 "(expected SRR0s $MULTI_SRR0S, icount=-, numeric non-decreasing t_ns)"
    fi

    run_exc "multi-icount.$mode" "$jit" "$MULTI_HEX" "${SC_ENV[@]}" NS_EXC_RING=8 NS_ICOUNT_EXACT=1
    log="$RUN_DIR/multi-icount.$mode.log"
    ic="$(field "$log" icount)"
    if [ "$mode" = interp ]; then IC_interp="$(echo $ic)"; else IC_jit="$(echo $ic)"; fi
    if [ "$(printf '%s\n' "$ic" | grep -c '^[0-9][0-9]*$')" -eq 3 ] &&
       printf '%s\n' "$ic" | increasing &&
       grep -q '^\[EXC-RING\] ARMED .* icount=NS_ICOUNT_EXACT$' "$log"; then
        report "multi-icount.$mode" 1 "(icount strictly increasing: $(echo $ic))"
    else
        report "multi-icount.$mode" 0 "(expected 3 strictly increasing icounts, got '$(echo $ic)')"
    fi
done
# Both engines charge NS_ICOUNT_EXACT per block, so a row's icount lags the instructions
# of its own block (measured 2/11/19 where an instruction-exact count is 5/15/21). On this
# straight program the engines' block partitions agree, so their icount rows must too; a
# PASS pins that agreement here, not instruction exactness.
if [ -n "$IC_interp" ] && [ "$IC_interp" = "$IC_jit" ]; then
    report multi-icount.cross 1 "(interp == jit: $IC_interp)"
else
    report multi-icount.cross 0 "(interp '$IC_interp' != jit '$IC_jit')"
fi

# ---- M1: freeze triggers. --------------------------------------------------------------
# freeze_check <name> <expected srr0 list> <summary prefix> <freeze line>
freeze_check() {
    local name="$1" srr0s="$2" summary="$3" fline="$4" log="$RUN_DIR/$1.log"
    if [ "$(field "$log" srr0 | tr '\n' ' ')" = "$srr0s" ] &&
       grep -q "^\[EXC-RING\] summary $summary" "$log" &&
       grep -Eq "^\[EXC-RING\] freeze $fline\$" "$log"; then
        report "$name" 1 "(rows: ${srr0s:-none}; $summary)"
    else
        report "$name" 0 "(expected rows '${srr0s}', summary '$summary', freeze '$fline')"
    fi
}
for mode in interp jit; do
    jit=""; [ "$mode" = jit ] && jit=1
    # Trigger on the 1st sc, N=1: the trigger and one more are kept; the 3rd is only seen.
    run_exc "freeze-pc.$mode" "$jit" "$MULTI_HEX" "${SC_ENV[@]}" NS_EXC_RING=8 \
        NS_EXC_RING_FREEZE_AFTER_PC=0x10004018,1
    freeze_check "freeze-pc.$mode" "10004018 1000402c " \
        "seen=3 admitted=2 first=2 last=0 dropped=0 " \
        "trigger=pc:10004018\+1 state=frozen by=pc trigger_seen=1 trigger_seq=1 trigger_t_ns=[0-9]+ frozen_after_seq=2 frozen_t_ns=[0-9]+ seen_after_freeze=1"
    # Trigger on the 1st sc, N=0: only the trigger is kept; two later deliveries are seen.
    run_exc "freeze-pc0.$mode" "$jit" "$MULTI_HEX" "${SC_ENV[@]}" NS_EXC_RING=8 \
        NS_EXC_RING_FREEZE_AFTER_PC=10004018,0
    freeze_check "freeze-pc0.$mode" "10004018 " \
        "seen=3 admitted=1 first=1 last=0 dropped=0 " \
        "trigger=pc:10004018\+0 state=frozen by=pc trigger_seen=1 trigger_seq=1 trigger_t_ns=[0-9]+ frozen_after_seq=1 frozen_t_ns=[0-9]+ seen_after_freeze=2"
done
# 1 ns after process start has always passed by the first delivery: nothing is stored.
run_exc freeze-ns "" "$MULTI_HEX" "${SC_ENV[@]}" NS_EXC_RING=8 NS_EXC_RING_FREEZE_AFTER_NS=1
freeze_check freeze-ns "" "seen=3 admitted=0 " \
    "trigger=ns:1 state=frozen by=ns trigger_seen=- trigger_seq=- trigger_t_ns=- frozen_after_seq=0 frozen_t_ns=[0-9]+ seen_after_freeze=3"
# A trigger that never fires says so (the ring then holds the end of the run).
run_exc freeze-unfired "" "$MULTI_HEX" "${SC_ENV[@]}" NS_EXC_RING=8 \
    NS_EXC_RING_FREEZE_AFTER_PC=deadbeef
freeze_check freeze-unfired "10004018 1000402c 10004034 " "seen=3 admitted=3 " \
    "trigger=pc:deadbeef\+64 state=armed by=- trigger_seen=- trigger_seq=- trigger_t_ns=- frozen_after_seq=- frozen_t_ns=- seen_after_freeze=0"

for bad in "PC=zz" "PC=1000402c," "PC=1000402c,x" "PC=1000402c;4" "NS=0" "NS=5s"; do
    var="NS_EXC_RING_FREEZE_AFTER_${bad%%=*}"; val="${bad#*=}"
    name="freeze-refused.${bad%%=*}.$(printf '%s' "$val" | tr -c 'A-Za-z0-9' '_')"
    run_exc "$name" "" "$SC_HEX" "${SC_ENV[@]}" NS_EXC_RING=4 "$var=$val"
    if grep -qF "[EXC-RING] REFUSED: $var=$val " "$RUN_DIR/$name.log" &&
       ! grep -Eq '^\[EXC-RING\] (ARMED|summary|freeze|#)' "$RUN_DIR/$name.log" &&
       grep -q "^REGDUMP:" "$RUN_DIR/$name.log"; then
        report "$name" 1 "($var=$val refused; delivery unaffected)"
    else
        report "$name" 0 "(expected REFUSED for $var=$val and no ARMED/summary/row)"
    fi
done

# ---- NK-supervisor sc entry: [SPRG3+0x30] by default, NS_EXC_SC_VIA_SPRG3=0 escapes ----
# This lane maps no NanoKernel, so the vector builds the tables itself:
#   lis r9,0x1001; mtsdr1 r9        -> live KDP = (SDR1 & ffff0000) - 0x2000 = 1000e000
#   [KDP+0x390] = 1000c000          (the KDP route: the harness capture stub, which
#                                    returns through the caller's LR)
#   SPRG3 = 10020000, [SPRG3+0x30] = 10030000, and at 10030000 a handler written by
#   the vector: mr r23,r1; mflr r24; mfsrr0 r21; mfsprg1 r1; mfsprg2 r25; mtlr r25; blr
#   so r23/r24 show the r1/LR it was entered with and it returns like the real NK
#   (through SPRG2). Then li r0,0x3f; r5='AltR'; sc.
# NS_M18_PAGED_MMU=0 and an untranslated supervisor MSR (0x3000) keep the SDR1 write
# inert for fetches. The JIT never compiles sc (ppc-jit.cpp case 17 returns false), so
# the jit arms exercise the JIT -> interpreter hand-off, not a native sc.
# What a PASS does not establish: anything about a real NanoKernel's tables, or that a
# routed handler behaves; only which address the delivery entered and with which r1/LR.
run_nk() { # <name> <jit:""|1> <table words> <env...>
    local name="$1" jit="$2" tbl="$3"; shift 3
    ss_timeout env "${RING_UNSET[@]}" -u NS_EXC_SC_VIA_SPRG3 -u NS_EXC_ENTRY \
        NS_MACHINE=newworld NS_EXC_BARE=1 NS_TEST_DUMP=1 NS_NW_DEC_PUBLISHED=0 \
        NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=0 NS_TEST_EXC_STUB=1 NS_TEST_MSR=0x00003000 \
        NS_EXC_RING=4 "$@" NS_TEST_HEX="$NK_PRE $tbl $NK_SC" NS_TEST_JIT="$jit" "$BIN" \
        > "$RUN_DIR/$name.log" 2>&1
}
# nk_check <name> <handler> <slot fields> <REGDUMP r21 r23 r24 r1 r25> <grep -E receipt or ""> <forbid ROUTED-DIFFERS 0|1>
# r21 = SRR0 as the handler saw it; r23/r24 = r1/LR on entry (SPRG3 handler only);
# r1/r25 = what the SPRG3 handler restored from SPRG1/SPRG2, i.e. the ORIGINAL caller
# r1/LR (harness r1 10ffc000, LR 10008000); the capture stub leaves r1 and writes no r25.
nk_check() {
    local name="$1" handler="$2" slots="$3" regs="$4" want="$5" forbid="$6" log="$RUN_DIR/$1.log"
    local row; row="$(grep '^\[EXC-RING\] #1 ' "$log")"
    local r21 r23 r24 r1 r25; read -r r21 r23 r24 r1 r25 <<< "$regs"
    local dump; dump="$(grep '^REGDUMP:' "$log")"
    if [[ "$row" == *" site=HOST_SC/sc_tnk "*" handler=$handler "* ]] &&
       [[ "$row" == *" r0=0000003f "*" $slots r5s='AltR'" ]] &&
       [[ " $dump " == *" GPR21=$r21 "* ]] && [[ " $dump " == *" GPR23=$r23 "* ]] &&
       [[ " $dump " == *" GPR24=$r24 "* ]] && [[ " $dump " == *" GPR1=$r1 "* ]] &&
       [[ " $dump " == *" GPR25=$r25 "* ]] &&
       { [ -z "$want" ] || grep -Eq "$want" "$log"; } &&
       { [ "$forbid" = 0 ] || ! grep -q 'ROUTED-DIFFERS' "$log"; }; then
        report "$name" 1 "(handler=$handler r1@entry=$r23 lr@entry=$r24; $slots)"
    else
        report "$name" 0 "(expected handler=$handler, '$slots', r21/r23/r24=$regs, receipt '${want:-none}')"
    fi
}
ROUTE_SLOTS="sprg3=10020000 slot30=10030000 kdp=1000e000 kdp390=1000c000 slot_differs=1"
NK_T="$NK_TABLE $NK_HANDLER"
# The handler's sc sits after 7 + 4 + 22 + 3 words: SRR0 = 10004094.
for mode in interp jit; do
    jit=""; [ "$mode" = jit ] && jit=1
    # Default (unset): [SPRG3+0x30], entered with r1 = handler and LR = 0xc24.
    run_nk "sprg3-default.$mode" "$jit" "$NK_T"
    nk_check "sprg3-default.$mode" 10030000 "$ROUTE_SLOTS" "10004094 10030000 00000c24 10ffc000 10008000" \
        '^\[EXC-SC-SPRG3\] ROUTED-DIFFERS #1 sc_pc=10004090 r0=0000003f sprg3=10020000 handler=10030000 kdp_route=resolved kdp_handler=1000c000$' 0
    # Escape: the KDP+0x390 route, caller r1/LR untouched (the stub does not write r23/r24).
    run_nk "sprg3-escape.$mode" "$jit" "$NK_T" NS_EXC_SC_VIA_SPRG3=0
    nk_check "sprg3-escape.$mode" 1000c000 "$ROUTE_SLOTS" "10004094 00000000 00000000 10ffc000 00000000" \
        '^\[EXC-SC-SPRG3\] ESCAPED: NS_EXC_SC_VIA_SPRG3=0' 1
    # Poison SPRG3: fallback to KDP+0x390 with the old register contract, one receipt.
    run_nk "sprg3-poison.$mode" "$jit" "$NK_POISON"
    nk_check "sprg3-poison.$mode" 1000c000 \
        "sprg3=deadbeef slot30=unread kdp=1000e000 kdp390=1000c000 slot_differs=-" \
        "10004038 00000000 00000000 10ffc000 00000000" \
        '^\[EXC-SC-SPRG3\] FALLBACK #1 reason=no-table sc_pc=10004034 r0=0000003f msr=00003000 sprg3=deadbeef slot=- kdp_route=resolved kdp_handler=1000c000$' 1
done
run_nk sprg3-explicit "" "$NK_T" NS_EXC_SC_VIA_SPRG3=1
nk_check sprg3-explicit 10030000 "$ROUTE_SLOTS" "10004094 10030000 00000c24 10ffc000 10008000" \
    '^\[EXC-SC-SPRG3\] route=sprg3\+0x30 r1=handler lr=00000c24 lr_source=derived-harness template=[0-9a-f]{8} \(default;' 0
run_nk sprg3-empty "" "$NK_EMPTY"
nk_check sprg3-empty 1000c000 \
    "sprg3=10030000 slot30=00000000 kdp=1000e000 kdp390=1000c000 slot_differs=1" \
    "10004034 00000000 00000000 10ffc000 00000000" \
    '^\[EXC-SC-SPRG3\] FALLBACK #1 reason=no-handler sc_pc=10004030 r0=0000003f msr=00003000 sprg3=10030000 slot=00000000 kdp_route=resolved kdp_handler=1000c000$' 1
run_nk sprg3-ip "" "$NK_T" NS_TEST_MSR=0x00003040
nk_check sprg3-ip 1000c000 "$ROUTE_SLOTS" "10004094 00000000 00000000 10ffc000 00000000" \
    '^\[EXC-SC-SPRG3\] FALLBACK #1 reason=unsupported-msr sc_pc=10004090 r0=0000003f msr=00003040 sprg3=10020000 slot=- ' 1
run_nk sprg3-refused "" "$NK_T" NS_EXC_SC_VIA_SPRG3=off
nk_check sprg3-refused 10030000 "$ROUTE_SLOTS" "10004094 10030000 00000c24 10ffc000 10008000" \
    '^\[EXC-SC-SPRG3\] REFUSED: NS_EXC_SC_VIA_SPRG3=off is not 0 or 1; keeping the default' 0
if grep -q '^\[EXC-SC-SPRG3\] summary routed=0 routed_differs=0 fallback_unsupported_msr=0 fallback_no_table=1 fallback_no_handler=0 fallback_stub_mismatch=0 lr_source=derived-harness$' \
        "$RUN_DIR/sprg3-poison.interp.log" &&
   grep -q '^\[EXC-SC-SPRG3\] summary routed=1 routed_differs=1 ' "$RUN_DIR/sprg3-default.interp.log" &&
   ! grep -q '^\[EXC-SC-SPRG3\] summary' "$RUN_DIR/sprg3-escape.interp.log"; then
    report sprg3-summary 1 "(exit summary counts routed and fallback deliveries; none when escaped)"
else
    report sprg3-summary 0 "(expected [EXC-SC-SPRG3] summary counts, and none when escaped)"
fi

# ---- controls ----------------------------------------------------------------------
run_exc sc.unset "" "$SC_HEX" "${SC_ENV[@]}"
if grep -q "^REGDUMP:" "$RUN_DIR/sc.unset.log" && ! grep -q "EXC-RING" "$RUN_DIR/sc.unset.log"; then
    report sc.unset 1 "(delivery ran; no [EXC-RING] text with NS_EXC_RING unset)"
else
    report sc.unset 0 "(expected a REGDUMP and no [EXC-RING] text)"
fi

run_exc sc.filtered "" "$SC_HEX" "${SC_ENV[@]}" NS_EXC_RING=4 NS_EXC_RING_VEC=0x300,0x400
if grep -q '^\[EXC-RING\] ARMED n=4 pc=all vec=0300,0400 ' "$RUN_DIR/sc.filtered.log" &&
   grep -q '^\[EXC-RING\] summary seen=1 admitted=0 first=0 last=0 dropped=0 n=4 by_vec:$' \
        "$RUN_DIR/sc.filtered.log" &&
   ! grep -q '^\[EXC-RING\] #' "$RUN_DIR/sc.filtered.log"; then
    report sc.filtered 1 "(vector filter: seen=1 admitted=0, no row)"
else
    report sc.filtered 0 "(vector filter did not exclude the sc delivery)"
fi

run_exc sc.pcfilter "" "$SC_HEX" "${SC_ENV[@]}" NS_EXC_RING=4 NS_EXC_RING_PC=10004000-10004004
if grep -q '^\[EXC-RING\] #1 part=first vec=0c00 ' "$RUN_DIR/sc.pcfilter.log"; then
    report sc.pcfilter 1 "(inclusive SRR0 range admits 10004004)"
else
    report sc.pcfilter 0 "(inclusive SRR0 range did not admit the delivery)"
fi

run_exc sc.refused "" "$SC_HEX" "${SC_ENV[@]}" NS_EXC_RING=lots
if grep -q '^\[EXC-RING\] REFUSED: NS_EXC_RING=lots ' "$RUN_DIR/sc.refused.log" &&
   ! grep -Eq '^\[EXC-RING\] (ARMED|summary|#)' "$RUN_DIR/sc.refused.log" &&
   grep -q "^REGDUMP:" "$RUN_DIR/sc.refused.log"; then
    report sc.refused 1 "(malformed count refused; delivery unaffected)"
else
    report sc.refused 0 "(expected REFUSED and no ARMED/summary/row)"
fi

SCORE=0
[ "$TOTAL" -gt 0 ] && SCORE=$((PASS * 100 / TOTAL))
echo "METRIC pass=$PASS fail=$FAIL total=$TOTAL score=$SCORE"
[ "$FAIL" -eq 0 ]
