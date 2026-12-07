#!/bin/bash
# run-exc.sh — Wave-2 W2-1 deliverability vectors (H1–H5).
#
# The EE/interrupt-delivery chain exercised at harness level: real mtmsr/rfi
# EE edges driving real DEC deliveries (and the sc class) with NO boot — plan
# docs/archive/2026-06/superpowers/plans/2026-06-11-wave2-interrupt-chain.md Task W2-1
# (+ rev 2 F1/F2/F11/F12).
#
# SEPARATE from run.sh's legacy table BY DESIGN: these vectors are
# env-dependent (NS_TEST_DEC_PENDING / NS_TEST_MSR / NS_TEST_EXC_STUB /
# NS_EXC_ENTRY / NS_MACHINE) and MUST NOT enter the 353-table, whose contract
# is env-free determinism. Each vector runs as its own process (no batch):
# the env differs per vector, and H5-unresolved's observable is the FATAL
# capture + exit code, which is only clean process-isolated (rev 2 F12).
#
# Every gating vector runs in BOTH modes (interp + JIT) and the REGDUMPs are
# diffed byte-for-byte, then the interp REGDUMP is checked against the pinned
# expected fields. Honest note: mtmsr/rfi/sc are non-compilable, so the JIT
# runs devolve to the interpreter for the edge instructions themselves — the
# equivalence diff is the containment proof that the JIT dispatch path
# (block-entry polls, fallback handoff) delivers identically, not a codegen
# exercise of mtmsr.
#
# Capture-stub ABI (NS_TEST_EXC_STUB at guest 0x1000C000):
#   mfmsr r20; mfspr r21,srr0; mfspr r22,srr1; blr
# REGDUMP has no MSR/SRR0/SRR1 — the stub lands them in GPRs.
#
# Delivery-point geometry (why the vectors end in `b .` — branch-to-self):
# the interpreter polls spcflags at BLOCK boundaries, and the EE-edge raise is
# TWO polls from delivery (poll 1 converts TRIGGER->HANDLE, poll 2 delivers).
# A `b .` after the edge instruction parks the PC for exactly those two polls,
# so the restart SRR0 is deterministic (H1: 0x1000400C = the b-self after
# mtmsr; H3: the rfi target). Without delivery a b-self would spin — which is
# why H2 (the no-edge control) uses a straight-line tail instead, and why
# every run is under a hard timeout.
#
# Output: EXC-VECTOR <name> PASS/FAIL lines + the standard METRIC line.
# H4 (deferral telemetry) is reported but NON-GATING per the plan — it rides
# the legacy HandleInterrupt fall-through (SDL_PumpEvents etc.), kept out of
# the metric so an SDL environment quirk cannot redden the lane.
#
# Depth-deferral honesty (carried from the plan): EXC_DECIDE_DEFER_DEPTH
# (execute_depth > 1) is NOT harness-reachable — it needs a nested EMUL_OP
# execute. Covered at unit level (test_exc_chain U2) and by live telemetry
# (W2-2 P4). Recorded here, not hidden.

set -u

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
UNIX_DIR="$(cd "$SCRIPT_DIR/../src/Unix" && pwd)"
BIN="$UNIX_DIR/SheepShaver"
RUN_DIR="/tmp/ss-exc-test-$$"
mkdir -p "$RUN_DIR"
trap 'rm -rf "$RUN_DIR"' EXIT

if [ ! -x "$BIN" ]; then
    echo "ERROR: $BIN not built — run 'make build-ss' first" >&2
    echo "METRIC pass=0 fail=0 total=0 score=0"
    exit 1
fi

# Hard per-run timeout (a broken delivery turns the b-self vectors into spins).
if command -v timeout >/dev/null 2>&1; then
    ss_timeout() { timeout -k 5s 15s "$@"; }
elif command -v gtimeout >/dev/null 2>&1; then
    ss_timeout() { gtimeout -k 5s 15s "$@"; }
else
    ss_timeout() {
        perl -e '
            my $kill = 15; my $hard = 5;
            my $pid = fork();
            if ($pid == 0) { exec @ARGV or die "exec: $!"; }
            my $done = 0;
            local $SIG{ALRM} = sub {
                if (!$done) { kill "TERM", $pid; alarm $hard; $done = 1; }
                else { kill "KILL", $pid; }
            };
            alarm $kill;
            waitpid($pid, 0);
            alarm 0;
            exit(($? & 127) ? 128 + ($? & 127) : $? >> 8);
        ' -- "$@"
    }
fi

# Common env for every vector. NS_EXC_BARE=1: skip the KDP register-save shim —
# the harness maps no KDP/ECB guest memory (the shim would abort on ECB=0); the
# BARE transition is the architectural surface under test here.
# NS_NW_DEC_PUBLISHED=0: PIN the published-DEC gate OFF at lane level (M7 Task C
# pre-flip item 1 / W2-4 step-0 review P2). The gate selects the SHIM SHAPE in
# the delivery hook, and the hook is live on the harness path — the lane
# contract must not float with the gate's newworld boot default (default ON
# since the M7 cluster flip). Lanes that TEST the gate (H8) re-set it in
# EXC_ENV; later env assignments win.
# NS_M18_NK_SUPERVISOR=0 is pinned for the SAME reason as NS_NW_DEC_PUBLISHED
# above, and was missed when that reasoning was first written. The gate went
# default-ON for newworld in 6bea54a74 (2026-06-22), ELEVEN DAYS AFTER this lane
# was authored in 46cc92130 (2026-06-11), so the lane has silently run in a
# regime it was never written for ever since. Under the gate the DEC delivery
# path (sheepshaver_glue.cpp) and the sc path (ppc-execute.cpp) resolve their
# vectors from LIVE NK/KDP guest memory and ignore NS_EXC_ENTRY entirely. This
# lane is harness-only and maps no NK/KDP, so delivery cannot happen: vectors
# spin on their `b .` until the hard timeout and report as lane failures. That
# reads as an emulator exception-contract defect and is not one -- it is the
# harness measuring itself. See #1230.
BASE_ENV=(NS_MACHINE=newworld NS_EXC_BARE=1 NS_TEST_DUMP=1 NS_NW_DEC_PUBLISHED=0 NS_M18_NK_SUPERVISOR=0)

# PIN ASSERTION (#1230): a lane whose verdict depends on a frontier gate must
# fail loudly when the pin is removed, not silently change what it certifies.
# This is the positive control for the BASE_ENV comment above: delete the pin
# and the lane aborts here instead of reporting 13 harness failures as if they
# were emulator defects for another six weeks.
case " ${BASE_ENV[*]} " in
    *" NS_M18_NK_SUPERVISOR=0 "*) ;;
    *)
        echo "ERROR: BASE_ENV no longer pins NS_M18_NK_SUPERVISOR=0" >&2
        echo "       (this lane is harness-only and maps no NK/KDP; under a live" >&2
        echo "        NK supervisor the DEC and sc paths ignore NS_EXC_ENTRY and" >&2
        echo "        no delivery can occur -- every vector would time out. #1230)" >&2
        echo "METRIC pass=0 fail=0 total=0 score=0"
        exit 1
        ;;
esac

# run_one <name> <mode:interp|jit> <hex> <env...>
#   stderr+stdout -> $RUN_DIR/<name>.<mode>.log
#   REGDUMP line  -> $RUN_DIR/<name>.<mode>.regdump
#   returns the emulator exit code
run_one() {
    local name="$1" mode="$2" hex="$3"; shift 3
    # LANE-WIRING GUARD (M7 Task C pre-flip item 1; W2-4 step-0 review P2):
    # NS_NW_DEC_PUBLISHED=<non-0> without an NS_EXC_ENTRY override aims the
    # 2-SPR shim's deliveries at the entry-table default (0x50412b1c legacy /
    # 0x50313200 published) — ROM is NOT mapped on the harness path, so the
    # vector dies as an unmapped-entry crash masquerading as a flaky lane.
    # Mis-wiring is a harness-integrity violation: abort the whole run loudly
    # (the run.sh table-validation precedent), don't fail one vector quietly.
    local a _gate_on=0 _entry_set=0 _nk_on=0
    for a in "$@"; do
        case "$a" in
            NS_NW_DEC_PUBLISHED=0) _gate_on=0 ;;
            NS_NW_DEC_PUBLISHED=*) _gate_on=1 ;;
            NS_EXC_ENTRY=*)        _entry_set=1 ;;
            NS_M18_NK_SUPERVISOR=0) ;;
            NS_M18_NK_SUPERVISOR=*) _nk_on=1 ;;
        esac
    done
    # A per-vector override cannot rescue a live NK supervisor: that path takes
    # its vector from guest NK/KDP memory, so NS_EXC_ENTRY is not consulted at
    # all. Unlike the NS_NW_DEC_PUBLISHED case below there is no wiring that
    # makes it valid on this lane -- abort rather than emit a misattributable
    # verdict. (#1230)
    if [ "$_nk_on" = 1 ]; then
        echo "ERROR: lane '$name' enables NS_M18_NK_SUPERVISOR on a harness-only lane" >&2
        echo "       (the NK path resolves vectors from live guest NK/KDP memory and" >&2
        echo "        ignores NS_EXC_ENTRY; no NK/KDP is mapped here, so the vector" >&2
        echo "        cannot be delivered and would time out. #1230)" >&2
        echo "METRIC pass=0 fail=0 total=0 score=0"
        exit 1
    fi
    if [ "$_gate_on" = 1 ] && [ "$_entry_set" = 0 ]; then
        echo "ERROR: lane '$name' sets NS_NW_DEC_PUBLISHED on without NS_EXC_ENTRY" >&2
        echo "       (the 2-SPR shim would deliver to the unmapped entry-table default;" >&2
        echo "        give the lane an NS_EXC_ENTRY=0x1000C000-class override)" >&2
        echo "METRIC pass=0 fail=0 total=0 score=0"
        exit 1
    fi
    local jit_env=""
    [ "$mode" = "jit" ] && jit_env="1"
    ss_timeout env "${BASE_ENV[@]}" "$@" \
        NS_TEST_HEX="$hex" \
        NS_TEST_JIT="$jit_env" \
        "$BIN" > "$RUN_DIR/$name.$mode.log" 2>&1
    local rc=$?
    grep "^REGDUMP:" "$RUN_DIR/$name.$mode.log" > "$RUN_DIR/$name.$mode.regdump" || true
    return $rc
}

PASS=0
FAIL=0
TOTAL=0

report() { # <name> <ok:0/1> <detail>
    TOTAL=$((TOTAL + 1))
    if [ "$2" = 1 ]; then
        PASS=$((PASS + 1)); echo "EXC-VECTOR $1 PASS $3"
    else
        FAIL=$((FAIL + 1)); echo "EXC-VECTOR $1 FAIL $3"
        sed -e 's/^/    | /' "$RUN_DIR/$1.interp.log" 2>/dev/null | tail -6
    fi
}

# check_vector <name> <hex> <expected-tokens...> — runs both modes, diffs the
# REGDUMPs, asserts each expected token appears in the interp REGDUMP.
# Per-vector env rides the EXC_ENV array (set by the caller).
EXC_ENV=()
check_vector() {
    local name="$1" hex="$2"; shift 2
    run_one "$name" interp "$hex" "${EXC_ENV[@]}"
    run_one "$name" jit    "$hex" "${EXC_ENV[@]}"
    if [ ! -s "$RUN_DIR/$name.interp.regdump" ]; then
        report "$name" 0 "(no interp REGDUMP)"; return
    fi
    if [ ! -s "$RUN_DIR/$name.jit.regdump" ]; then
        report "$name" 0 "(no JIT REGDUMP)"; return
    fi
    if ! diff -q "$RUN_DIR/$name.interp.regdump" "$RUN_DIR/$name.jit.regdump" >/dev/null; then
        report "$name" 0 "(interp vs JIT REGDUMP differ — codegen-bug class, see plan stop-rule)"
        return
    fi
    local tok
    for tok in "$@"; do
        if ! grep -q " $tok" "$RUN_DIR/$name.interp.regdump"; then
            report "$name" 0 "(missing expected $tok)"; return
        fi
    done
    report "$name" 1 "(interp=jit; $# fields pinned)"
}

# The shared delivery env: latch armed, EE off at entry (0x7072), entry table
# -> capture stub, sc entry explicitly unresolved (",0").
DELIVERY_ENV=(NS_TEST_DEC_PENDING=1 NS_TEST_MSR=0x00007072
              NS_EXC_ENTRY=0x1000C000,0 NS_TEST_EXC_STUB=1)

# ---- H1: mtmsr EE 0->1 edge => real DEC delivery -----------------------------
# lis r3,0; ori r3,r3,0xf072; mtmsr r3; b .
# Delivery parks at the b-self: SRR0(r21)=0x1000400C (the plan's pinned value),
# SRR1(r22)=0xf072 (pre-exception MSR), handler MSR(r20)=0x1040 (PEM clear mask).
EXC_ENV=("${DELIVERY_ENV[@]}")
check_vector H1_mtmsr_edge "3C600000 6063F072 7C600124 48000000" \
    GPR3=0000f072 GPR20=00001040 GPR21=1000400c GPR22=0000f072 LR=10008000

# ---- H2: no-edge control (anti-vacuous) --------------------------------------
# Same shape, mtmsr 0x7072 (EE stays 0): no trigger, stub never runs,
# r20/r21/r22 stay 0. Straight-line tail (a b-self would spin undelivered).
EXC_ENV=("${DELIVERY_ENV[@]}")
check_vector H2_no_edge_control "3C600000 60637072 7C600124" \
    GPR3=00007072 GPR20=00000000 GPR21=00000000 GPR22=00000000

# ---- H3: rfi EE 0->1 edge => delivery at the rfi target ----------------------
# srr0 := 0x1000401C (the b-self), srr1 := 0xf072, rfi from MSR 0x7072.
# rfi restores EE=1 with the latch pending => delivery at the rfi target:
# r21=0x1000401C, r22=0xf072, r20=0x1040.
EXC_ENV=("${DELIVERY_ENV[@]}")
check_vector H3_rfi_edge "3C801000 6084401C 7C9A03A6 3CA00000 60A5F072 7CBB03A6 4C000064 48000000" \
    GPR4=1000401c GPR5=0000f072 GPR20=00001040 GPR21=1000401c GPR22=0000f072

# ---- H6 (W2-3): EXT delivery via the mtmsr edge -------------------------------
# The level-held EXT source (NS_TEST_EXT_PENDING — the PIC-output flag seam)
# with NO DEC pending; same H1 geometry. ENTRY DISCRIMINATION is the gating
# trick: interrupt_entry=0 (an EXT delivery wrongly routed to the shared
# entry FATALs unresolved => no REGDUMP => FAIL), external_entry=stub.
# r22=0xf072 also pins SRR1.EE=1 (the NK EXT body's punch-through guard).
EXC_ENV=(NS_TEST_EXT_PENDING=1 NS_TEST_MSR=0x00007072
         NS_EXC_ENTRY=0,0,0x1000C000 NS_TEST_EXC_STUB=1 NS_TEST_EXC_STATS=1)
check_vector H6_ext_mtmsr_edge "3C600000 6063F072 7C600124 48000000" \
    GPR20=00001040 GPR21=1000400c GPR22=0000f072 LR=10008000
if grep -q "^EXCSTAT: delivered_dec=0 .* delivered_ext=1$" \
        "$RUN_DIR/H6_ext_mtmsr_edge.interp.log" 2>/dev/null; then
    report H6_ext_stats 1 "(delivered_ext=1, delivered_dec=0 — EXT branch + external_entry consumed)"
else
    report H6_ext_stats 0 "(EXCSTAT delivered_ext=1 not observed)"
fi

# ---- H7 (W2-3): dual-pending priority — DEC before EXT (U13 live analogue) ----
# DEC latch armed AND EXT level held; one edge => exactly ONE delivery, and it
# must be the DEC (one-shot-vs-level-held justification at the hook). The
# EXCSTAT tuple is the discriminator (the REGDUMP alone cannot tell the source
# when both entries resolve to the same stub).
EXC_ENV=(NS_TEST_DEC_PENDING=1 NS_TEST_EXT_PENDING=1 NS_TEST_MSR=0x00007072
         NS_EXC_ENTRY=0x1000C000,0,0x1000C000 NS_TEST_EXC_STUB=1 NS_TEST_EXC_STATS=1)
check_vector H7_dual_pending_dec_first "3C600000 6063F072 7C600124 48000000" \
    GPR20=00001040 GPR21=1000400c GPR22=0000f072
if grep -q "^EXCSTAT: delivered_dec=1 .* delivered_ext=0$" \
        "$RUN_DIR/H7_dual_pending_dec_first.interp.log" 2>/dev/null; then
    report H7_dual_stats 1 "(delivered_dec=1, delivered_ext=0 — DEC-before-EXT order held)"
else
    report H7_dual_stats 0 "(EXCSTAT delivered_dec=1/delivered_ext=0 not observed)"
fi

# ---- H8 (W2-4 step 0): published-DEC gate — the 2-SPR shim end-to-end --------
# NS_NW_DEC_PUBLISHED=1 switches the DEC shim from the KDP register-save shim
# to the sc/program/EXT 2-SPR shim (SPRG1:=caller r1, SPRG2:=caller LR). Three
# discriminators in one vector:
#   1. NS_EXC_BARE=0 (overriding BASE_ENV): the KDP shim would FAULT here (the
#      harness maps no KDP/ECB guest memory) => a regression to the KDP shim
#      means no clean REGDUMP => FAIL. The delivery itself proves the swap.
#   2. The extended stub (NS_TEST_EXC_STUB=2) lands SPRG1/SPRG2 in r23/r24:
#      GPR23 = caller r1 (0x10ffc000, the harness reset r1), GPR24 = caller LR
#      (0x10008000, the return trampoline) — the 2-SPR rows conform exactly.
#   3. EXCSTAT delivered_dec=1 + the "(2-SPR)" delivery tag (vs H1's untagged
#      BARE line) pin which shim path ran.
# HONEST SCOPE: the entry VALUE here is the NS_EXC_ENTRY override (the capture
# stub) — the harness has no NK, so 0x50313200 itself cannot be executed in
# this lane. The published value is live-verified by probe ([KDP+0x384] =
# 0x50313200, [PROBE✓] W2-4 step 0 boot 1) and the gate's entry re-point is a
# boot-path log observable ([NW-DEC] line); end-to-end execution through
# 0x50313200 waits for W2-4 step 1's EE riser (delivered_dec=0 on today's
# boot path — no riser exists, W2L-3).
EXC_ENV=(NS_NW_DEC_PUBLISHED=1 NS_EXC_BARE=0
         NS_TEST_DEC_PENDING=1 NS_TEST_MSR=0x00007072
         NS_EXC_ENTRY=0x1000C000,0 NS_TEST_EXC_STUB=2 NS_TEST_EXC_STATS=1)
check_vector H8_dec_published_2spr "3C600000 6063F072 7C600124 48000000" \
    GPR20=00001040 GPR21=1000400c GPR22=0000f072 GPR23=10ffc000 GPR24=10008000 LR=10008000
if grep -q "DEC delivered #1: .* (2-SPR)$" \
        "$RUN_DIR/H8_dec_published_2spr.interp.log" 2>/dev/null &&
   grep -q "^EXCSTAT: delivered_dec=1 " \
        "$RUN_DIR/H8_dec_published_2spr.interp.log" 2>/dev/null; then
    report H8_dec_published_tag 1 "(delivered_dec=1 via the 2-SPR shim path; KDP shim not taken)"
else
    report H8_dec_published_tag 0 "((2-SPR) delivery tag / delivered_dec=1 not observed)"
fi
# Anti-vacuous control: H1 (gate off, BARE) must NOT carry the 2-SPR tag —
# proves the tag discriminates the shim path rather than decorating every
# delivery. (H1 ran above; its log is still in RUN_DIR.)
if grep -q "DEC delivered #1: " "$RUN_DIR/H1_mtmsr_edge.interp.log" 2>/dev/null &&
   ! grep -q "DEC delivered #1: .* (2-SPR)$" "$RUN_DIR/H1_mtmsr_edge.interp.log"; then
    report H8_tag_control 1 "(H1 gate-off delivery untagged — tag discriminates)"
else
    report H8_tag_control 0 "(H1 delivery line missing or wrongly tagged 2-SPR)"
fi

# ---- H9 (M7 Task A): the HOST once-per-assert-edge latch ---------------------
# NS_TEST_HOST_IRQ=1 arms the dedicated host-irq latch (ONE assert edge), with
# NO PIC level and NO DEC pending — H6's geometry, the latch as the sole
# source. Entry discrimination as in H6 (interrupt_entry=0: a wrongly-routed
# delivery FATALs unresolved => no REGDUMP => FAIL). The latch-specific
# observable is the EXCSTAT host_irq[...] block: edges=1 consumed=1 pending=0
# — the delivery CONSUMED the latch (deliver-once-per-edge), unlike the
# level-held PIC seam (H6) which stays asserted after delivery.
EXC_ENV=(NS_TEST_HOST_IRQ=1 NS_TEST_MSR=0x00007072
         NS_EXC_ENTRY=0,0,0x1000C000 NS_TEST_EXC_STUB=1 NS_TEST_EXC_STATS=1)
check_vector H9_host_irq_latch "3C600000 6063F072 7C600124 48000000" \
    GPR20=00001040 GPR21=1000400c GPR22=0000f072 LR=10008000
if grep -q "^EXCSTAT: delivered_dec=0 .* delivered_ext=1 host_irq\[edges=1 consumed=1 host_only=1 with_pic=0 deasserts=0 pending=0\]$" \
        "$RUN_DIR/H9_host_irq_latch.interp.log" 2>/dev/null; then
    report H9_host_irq_stats 1 "(delivered_ext=1; latch edges=1 consumed=1 host_only=1 with_pic=0 pending=0 — once-per-edge consume, no PIC level)"
else
    report H9_host_irq_stats 0 "(EXCSTAT host_irq edges=1/consumed=1/pending=0 not observed)"
fi

# ---- H5: sc-class regression (rev 2 F12: process-isolated) -------------------
# H5r resolved-to-stub: sc delivers; SRR0 ownership = sc+4 (r21=0x10004004).
EXC_ENV=(NS_EXC_ENTRY=0x1000C000,0x1000C000 NS_TEST_EXC_STUB=1)
check_vector H5_sc_resolved "44000002" \
    GPR20=00001040 GPR21=10004004 GPR22=0000f072

# H5u unresolved: the observable is the FATAL capture + nonzero exit code
# (SIGABRT), per mode. Never batched, never REGDUMP-based.
h5u_one() { # <mode>
    local mode="$1" rc
    run_one H5_sc_unresolved "$mode" "44000002" \
        NS_EXC_ENTRY=0x1000C000,0 NS_TEST_EXC_STUB=1
    rc=$?
    [ "$rc" -ne 0 ] && [ "$rc" -ne 124 ] && [ "$rc" -ne 137 ] &&
        grep -q "\[EXC\] FATAL: sc at pc=10004000 with unresolved syscall entry" \
            "$RUN_DIR/H5_sc_unresolved.$mode.log" &&
        grep -q "\[EXC\] FATAL: sc capture:" "$RUN_DIR/H5_sc_unresolved.$mode.log" &&
        ! grep -q "^REGDUMP:" "$RUN_DIR/H5_sc_unresolved.$mode.log"
}
if h5u_one interp && h5u_one jit; then
    report H5_sc_unresolved 1 "(FATAL+capture+abort in both modes, no REGDUMP)"
else
    report H5_sc_unresolved 0 "(expected FATAL+nonzero exit in both modes)"
fi

# ---- H4: deferral telemetry (NON-GATING per the plan) ------------------------
# EE raised then dropped before the poll: the hook runs with EE=0 =>
# EXC_DECIDE_DEFER_EE => deferred_ee=1 in the EXCSTAT 6-tuple; stub untouched.
EXC_ENV=("${DELIVERY_ENV[@]}" NS_TEST_EXC_STATS=1)
run_one H4_deferral_telemetry interp \
    "3C600000 6063F072 3C800000 60847072 7C600124 7C800124 48000004" \
    "${EXC_ENV[@]}"
if grep -q "^EXCSTAT: delivered_dec=0 deferred_ee=1 " \
        "$RUN_DIR/H4_deferral_telemetry.interp.log" &&
   grep -q " GPR20=00000000" "$RUN_DIR/H4_deferral_telemetry.interp.regdump"; then
    echo "EXC-VECTOR H4_deferral_telemetry PASS (non-gating: deferred_ee=1 observed)"
else
    echo "EXC-VECTOR H4_deferral_telemetry WARN (non-gating: telemetry not observed)"
fi

echo "NOTE: depth-deferral (execute_depth>1) is NOT harness-reachable — unit U2 + live W2-2 P4 cover it."

SCORE=0
[ "$TOTAL" -gt 0 ] && SCORE=$((PASS * 100 / TOTAL))
echo "METRIC pass=$PASS fail=$FAIL total=$TOTAL score=$SCORE"
[ "$FAIL" -eq 0 ]
