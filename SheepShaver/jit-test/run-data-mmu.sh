#!/bin/sh
# Process-isolated production-path lane for the default-off canonical scalar
# data MMU.  The harness owns only fixture authority; lwz/stw still execute
# through powerpc_cpu::execute and the production interpreter/A64 route.
set -eu

case "$(uname -m)" in
    arm64|aarch64) ;;
    *) echo "METRIC data_mmu=skipped reason=requires_native_arm64"; exit 0 ;;
esac

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
sheep_dir=$(CDPATH= cd -- "$script_dir/.." && pwd)
binary="$sheep_dir/src/Unix/SheepShaver"
if [ ! -x "$binary" ]; then
    echo "METRIC data_mmu=0 reason=missing_binary"
    exit 1
fi

test_dir=$(mktemp -d "${TMPDIR:-/tmp}/ss-data-mmu.XXXXXX")
trap 'rm -rf "$test_dir"' EXIT HUP INT TERM
printf '%s\n' \
    'nogui true' \
    'nosound true' \
    'nocdrom true' \
    'noclipconversion true' \
    'ramsize 16777216' > "$test_dir/prefs"

if command -v timeout >/dev/null 2>&1; then
    run_timeout() { timeout -k 3s 12s "$@"; }
elif command -v gtimeout >/dev/null 2>&1; then
    run_timeout() { gtimeout -k 3s 12s "$@"; }
else
    run_timeout() {
        perl -e '
            my $pid = fork();
            die "fork: $!" unless defined $pid;
            if ($pid == 0) { exec @ARGV or die "exec: $!"; }
            my $phase = 0;
            local $SIG{ALRM} = sub {
                if (!$phase) { kill "TERM", $pid; $phase = 1; alarm 3; }
                else { kill "KILL", $pid; }
            };
            alarm 12;
            waitpid($pid, 0);
            alarm 0;
            exit(($? & 127) ? 128 + ($? & 127) : $? >> 8);
        ' -- "$@"
    }
fi

pass=0
fail=0
total=0

report_fail() {
    name=$1
    reason=$2
    fail=$((fail + 1))
    total=$((total + 1))
    echo "DATA-MMU-VECTOR $name FAIL $reason"
    if [ -f "$test_dir/$name.log" ]; then
        tail -40 "$test_dir/$name.log" | sed 's/^/    | /'
    fi
}

report_pass() {
    pass=$((pass + 1))
    total=$((total + 1))
    echo "DATA-MMU-VECTOR $1 PASS"
}

has_token() {
    grep -Eq "(^| )$2( |$)" "$1"
}

# run_arm <scenario> <mode> <feature> <hex> <scenario-specific tokens...>
run_arm() {
    scenario=$1
    mode=$2
    feature=$3
    hex=$4
    shift 4
    name="$scenario.$mode"
    log="$test_dir/$name.log"
    raw="$test_dir/$name.raw"
    jit=0
    [ "$mode" = jit ] && jit=1

    # Clear every source/register/exception knob rejected by the production
    # fixture. Each arm is a fresh process, so a JIT block compiled while the
    # lexical scope is live cannot be reused by another scenario.
    if ! run_timeout env \
        -u NS_TEST_HEX_FILE -u NS_TEST_INIT -u NS_TEST_MSR \
        -u NS_HARNESS_BATCH \
        -u NS_TEST_DSISR -u NS_TEST_DAR -u NS_TEST_DEC_PENDING \
        -u NS_TEST_EXT_PENDING -u NS_TEST_HOST_IRQ -u NS_TEST_EXC_STUB \
        -u NS_TEST_JIT_CHAIN_INVALIDATION -u NS_SEED_MEM \
        -u NS_JIT_DEBUG_PC -u NS_JIT_INTERP_RANGE -u NS_JIT_SKIP_OPC \
        -u NS_JIT_SKIP_XO -u NS_JIT_SKIP_XO31 -u NS_M18_INTERP_WINDOW \
        NS_TEST_HEX="$hex" NS_TEST_DATA_MMU="$scenario" \
        NS_TEST_DATA_MMU_OUT="$raw" NS_GUEST_DATA_MMU="$feature" \
        NS_TEST_DUMP=1 NS_TEST_JIT="$jit" NS_USE_JIT="$jit" \
        NS_JIT_DEBUG_PC=10004000 \
        SDL_VIDEODRIVER=dummy \
        "$binary" --config "$test_dir/prefs" > "$log" 2>&1; then
        report_fail "$name" "process_or_timeout"
        return
    fi
    if [ ! -f "$raw" ] || [ "$(wc -l < "$raw" | tr -d ' ')" -ne 1 ]; then
        report_fail "$name" "missing_or_nonunique_raw_sidecar"
        return
    fi
    common="v=1 scenario=$scenario engine=$mode scope_entered=1 scope_after=0 romcompat_during=0 romcompat_after=0 ea=10012120 pa=00200120 pte0_pa=00f01100 pte1_pa=00f01104"
    for token in $common "$@"; do
        if ! has_token "$raw" "$token"; then
            report_fail "$name" "raw_token_$token"
            return
        fi
    done
    if [ "$(grep -c '^REGDUMP:' "$log" || true)" -ne 1 ]; then
        report_fail "$name" "regdump_liveness"
        return
    fi
    if [ "$mode" = jit ]; then
        case "$scenario" in
            translated-rw|stw-protection-dsi|stw-protection-rfi)
                if [ "$(grep -Fc 'JIT-DBG 10004000: compile_one FALLBACK->inline-interp at +0 op=90830000 (opc=36 ' "$log" || true)" -ne 1 ]; then
                    report_fail "$name" "missing_exact_opc36_inline_fallback"
                    return
                fi
                ;;
            lwz-miss-dsi)
                if [ "$(grep -Fc 'JIT-DBG 10004000: compile_one FALLBACK->inline-interp at +0 op=80a30000 (opc=32 ' "$log" || true)" -ne 1 ]; then
                    report_fail "$name" "missing_exact_opc32_inline_fallback"
                    return
                fi
                ;;
            gate-off)
                if grep -q 'JIT-DBG 10004000: compile_one FALLBACK->inline-interp' "$log"; then
                    report_fail "$name" "unexpected_gate_off_inline_fallback"
                    return
                fi
                if [ "$(grep -Ec '^JIT-DBG 10004000: compiled n=[1-9][0-9]* complete=1$' "$log" || true)" -ne 1 ]; then
                    report_fail "$name" "missing_gate_off_native_compile"
                    return
                fi
                ;;
        esac
    fi
    report_pass "$name"
}

for mode in interp jit; do
    run_arm translated-rw "$mode" 1 '90830000 80a30000' \
        pte0=891a2b00 pte1=00200182 low_word=a1b2c3d4 \
        direct_word=55667788 gpr1=10ffc000 gpr5=a1b2c3d4 \
        msr=00000010 dsisr=00000000 dar=00000000 \
        handler_save=feedface handler_count=00000000

    # Same authenticated synthetic v02.27 scope and fixture, but the separate
    # feature gate is off. The old flat route must touch only the Effective
    # backing and must not update PTE R/C.
    run_arm gate-off "$mode" 0 '90830000 80a30000' \
        pte0=891a2b00 pte1=00200002 low_word=11223344 \
        direct_word=a1b2c3d4 gpr1=10ffc000 gpr5=a1b2c3d4 \
        msr=00000010 dsisr=00000000 dar=00000000 \
        handler_save=feedface handler_count=00000000

    run_arm lwz-miss-dsi "$mode" 1 '80a30000 48000000' \
        pte0=00000000 pte1=00000000 low_word=11223344 \
        direct_word=55667788 gpr1=00efe000 gpr5=00000000 \
        pc=00f132d0 msr=00000000 dsisr=40000000 dar=10012120 \
        srr0=10004000 srr1=00000010 sprg0=00efe000 \
        sprg1=10ffc000 sprg2=10008000 sprg3=00efe360 \
        handler_save=00000000 handler_count=00000000

    run_arm stw-protection-dsi "$mode" 1 '90830000 48000000' \
        pte0=891a2b00 pte1=00200100 low_word=11223344 \
        direct_word=55667788 gpr1=00efe000 gpr5=00000000 \
        pc=00f132d0 msr=00000000 dsisr=0a000000 dar=10012120 \
        srr0=10004000 srr1=00000010 sprg0=00efe000 \
        sprg1=10ffc000 sprg2=10008000 sprg3=00efe360 \
        handler_save=00000000 handler_count=00000000

    # The first stw faults with PP0 after setting R. The exact handler prefix
    # reaches a disassembled harness tail that changes only PP to 2, restores
    # r1, and executes rfi. The source is deliberately one stw: the harness-
    # appended BLR is its block/termination seam and LR points at EXEC_RETURN.
    # A literal adjacent sentinel can unwind the interpreter's already-decoded
    # source block before the handler dispatches. handler_count=1 rejects a
    # second exception cycle; same SRR0, final sentinel PC, data and R|C close
    # the successful retry without weakening the separate poison-tail arms.
    run_arm stw-protection-rfi "$mode" 1 '90830000' \
        pte0=891a2b00 pte1=00200182 low_word=a1b2c3d4 \
        direct_word=55667788 gpr1=10ffc000 gpr5=00000000 \
        gpr13=00200102 gpr14=00000001 pc=10008000 \
        msr=00000010 dsisr=0a000000 dar=10012120 \
        srr0=10004000 srr1=00000010 sprg0=00efe000 \
        sprg1=10ffc000 sprg2=10008000 sprg3=00efe360 \
        handler_save=00000000 handler_count=00000001
done

score=0
[ "$total" -gt 0 ] && score=$((pass * 100 / total))
echo "METRIC pass=$pass fail=$fail total=$total score=$score"
[ "$fail" -eq 0 ] && [ "$total" -eq 10 ]
