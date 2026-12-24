#!/bin/sh
# Process-isolated production-path lane for the default-off canonical
# instruction MMU. The harness owns only an exact lexical v02.27 fixture;
# every fetch still goes through powerpc_cpu::execute and the live facade.
set -eu

case "$(uname -m)" in
    arm64|aarch64) ;;
    *) echo "METRIC instruction_mmu=skipped reason=requires_direct_aarch64"; exit 0 ;;
esac

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
sheep_dir=$(CDPATH= cd -- "$script_dir/.." && pwd)
config_h="$sheep_dir/src/Unix/config.h"
if [ ! -f "$config_h" ] ||
   ! grep -Eq '^[[:space:]]*#define[[:space:]]+NATMEM_OFFSET([[:space:]]|$)' "$config_h"; then
    echo "METRIC instruction_mmu=skipped reason=requires_direct_addressing"
    exit 0
fi
binary="$sheep_dir/src/Unix/SheepShaver"
if [ ! -x "$binary" ]; then
    echo "METRIC instruction_mmu=0 reason=missing_binary"
    exit 1
fi

test_dir=$(mktemp -d "${TMPDIR:-/tmp}/ss-instruction-mmu.XXXXXX")
trap 'rm -rf "$test_dir"' EXIT HUP INT TERM
printf '%s\n' 'nogui true' 'nosound true' 'nocdrom true' \
    'noclipconversion true' 'ramsize 16777216' > "$test_dir/prefs"

if command -v timeout >/dev/null 2>&1; then
    run_timeout() { timeout -k 3s 12s "$@"; }
elif command -v gtimeout >/dev/null 2>&1; then
    run_timeout() { gtimeout -k 3s 12s "$@"; }
else
    run_timeout() {
        perl -e '
            my $pid = fork(); die "fork: $!" unless defined $pid;
            if ($pid == 0) { exec @ARGV or die "exec: $!"; }
            my $phase = 0;
            local $SIG{ALRM} = sub {
                if (!$phase) { kill "TERM", $pid; $phase = 1; alarm 3; }
                else { kill "KILL", $pid; }
            };
            alarm 12; waitpid($pid, 0); alarm 0;
            exit(($? & 127) ? 128 + ($? & 127) : $? >> 8);
        ' -- "$@"
    }
fi

pass=0
fail=0
total=0

report_fail() {
    name=$1 reason=$2
    fail=$((fail + 1)); total=$((total + 1))
    echo "INSTRUCTION-MMU-VECTOR $name FAIL $reason"
    [ ! -f "$test_dir/$name.log" ] || \
        tail -40 "$test_dir/$name.log" | sed 's/^/    | /'
}

report_pass() {
    pass=$((pass + 1)); total=$((total + 1))
    echo "INSTRUCTION-MMU-VECTOR $1 PASS"
}

has_token() { grep -Eq "(^| )$2( |$)" "$1"; }

# run_arm <scenario> <mode> <feature> <hex> <expected tokens...>
run_arm() {
    scenario=$1 mode=$2 feature=$3 hex=$4
    shift 4
    name="$scenario.$mode" log="$test_dir/$scenario.$mode.log"
    raw="$test_dir/$scenario.$mode.raw" jit=0 a64=0
    [ "$mode" = jit ] && jit=1
    [ "$mode" = jit ] && [ "$feature" = 1 ] && a64=1
    data_feature=0
    case "$scenario" in native-*|arena-f20-conditional) data_feature=1 ;; esac
    debug_pc=10012120
    ea=10012120 pa_a=00200120
    if [ "$scenario" = page-prefix-protection-isi ]; then
        debug_pc=10012ff8
        ea=10012ff8
        pa_a=00200ff8
    fi

    # Fresh processes make the cached route intent and lexical authority
    # one-vector facts; no compiled A64 block can cross fixture boundaries.
    if ! run_timeout env \
        -u NS_TEST_HEX_FILE -u NS_HARNESS_BATCH -u NS_TEST_DATA_MMU \
        -u NS_TEST_DATA_MMU_OUT -u NS_GUEST_DATA_MMU -u NS_TEST_INIT \
        -u NS_TEST_MSR -u NS_TEST_DSISR -u NS_TEST_DAR \
        -u NS_TEST_DEC_PENDING -u NS_TEST_EXT_PENDING -u NS_TEST_HOST_IRQ \
        -u NS_TEST_EXC_STUB -u NS_TEST_JIT_CHAIN_INVALIDATION -u NS_SEED_MEM \
        -u NS_JIT_INTERP_RANGE -u NS_JIT_SKIP_OPC -u NS_JIT_SKIP_XO \
        -u NS_JIT_SKIP_XO31 -u NS_M18_INTERP_WINDOW -u NS_M18_PAGED_MMU \
        -u NS_M18_PML_FLAT_PHYS_READER -u NS_MACHINE \
        -u NS_GUEST_INSTRUCTION_A64 -u NS_GUEST_INSTRUCTION_A64_TRACE \
        NS_JIT_ARENA_POSTPUBLISH=0 \
        NS_TEST_HEX="$hex" NS_TEST_INSTRUCTION_MMU="$scenario" \
        NS_TEST_INSTRUCTION_MMU_OUT="$raw" \
        NS_GUEST_INSTRUCTION_MMU="$feature" \
		NS_GUEST_DATA_MMU="$data_feature" \
        NS_GUEST_INSTRUCTION_A64="$a64" \
        NS_GUEST_INSTRUCTION_A64_TRACE="$a64" NS_TEST_DUMP=1 \
        NS_TEST_JIT="$jit" NS_USE_JIT="$jit" NS_JIT_DEBUG_PC="$debug_pc" \
        SDL_VIDEODRIVER=dummy "$binary" --config "$test_dir/prefs" \
        > "$log" 2>&1; then
        report_fail "$name" process_or_timeout; return
    fi
    if [ ! -f "$raw" ] || [ "$(wc -l < "$raw" | tr -d ' ')" -ne 1 ]; then
        report_fail "$name" missing_or_nonunique_raw_sidecar; return
    fi
    if ! grep -Eq '^INSTRUCTION-MMU-RAW v=1( |$)' "$raw"; then
        report_fail "$name" invalid_raw_record_prefix; return
    fi
    common="v=1 scenario=$scenario requested_engine=$mode scope_entered=1 scope_after=0 route_authorized=1 route_enabled_after=0 romcompat_during=0 romcompat_after=0 ea=$ea pa_a=$pa_a pa_b=00300120 sprg0=00efe000 sprg3=00efe360"
    [ "$scenario" = native-pte-protection-stw ] || common="$common gpr1=10ffc000"
    for token in $common "$@"; do
        if ! has_token "$raw" "$token"; then
            report_fail "$name" "raw_token_$token"; return
        fi
    done
    if [ "$(grep -c '^REGDUMP:' "$log" || true)" -ne 1 ]; then
        report_fail "$name" regdump_liveness; return
    fi
    if grep -Eq '^\[GUEST-ISI\] (canonical fetch failed|malformed)' "$log"; then
        report_fail "$name" canonical_route_abort; return
    fi
    if grep -Eq '^\[GUEST-IJIT\] FATAL' "$log"; then
        report_fail "$name" canonical_a64_abort; return
    fi
    if [ "$mode" = jit ]; then
        if [ "$scenario" = gate-off ]; then
            if [ "$(grep -Ec '^JIT-DBG 10012120: compiled n=[1-9][0-9]* complete=1$' "$log" || true)" -ne 1 ]; then
                report_fail "$name" missing_gate_off_native_compile; return
            fi
            if grep -q '^\[GUEST-IJIT\]' "$log"; then
                report_fail "$name" gate_off_reached_canonical_a64; return
            fi
        else
            marker_count=$(grep -Ec '^\[GUEST-IJIT\]' "$log" || true)
            if [ "$marker_count" -lt 1 ]; then
                report_fail "$name" missing_canonical_a64_marker; return
            fi
            if grep '^\[GUEST-IJIT\]' "$log" | grep -Ev \
                '^\[GUEST-IJIT\] pc=[0-9a-f]{8} status=(Complete|AuthenticatedPrefix|ArchitecturalFaultAtEntry) n=[0-9]+ end=[0-9a-f]{8} stop=(None|BoundaryResolved|BoundaryNeedsReferenced|BoundaryFault)$' \
                >/dev/null; then
                report_fail "$name" malformed_canonical_a64_marker; return
            fi
            if grep -Eq '^JIT-DBG |PPC-JIT-A64: (GATE|block metadata pool full|code cache full)' "$log"; then
                report_fail "$name" gate_on_reached_legacy_compile_or_cache; return
            fi
			case "$scenario" in
				native-scalar-realms|native-pte-protection-stw)
					# This fixture enters before the ordinary boot initializer.
					# Assert its resolved JIT gate, then keep the shape and
					# architectural assertions below tied to the requested arm.
					expected_join=0
					[ "${NS_IJIT_JOIN_SCALAR:-0}" = "1" ] && expected_join=1
					if ! grep -Fxq \
					  "[IJIT] scalar continuation join armed=$expected_join (NS_IJIT_JOIN_SCALAR)" \
					  "$log"; then
						report_fail "$name" wrong_resolved_scalar_join_gate; return
					fi
					;;
			esac
			case "$scenario" in
                translated-success)
                    if [ "$marker_count" -ne 1 ] ||
                       ! grep -Fxq \
                         '[GUEST-IJIT] pc=10012120 status=Complete n=2 end=10012128 stop=None' \
                         "$log"; then
                        report_fail "$name" wrong_completed_compile_marker; return
                    fi
                    ;;
                miss-isi|protection-isi|noexecute-isi|guarded-isi)
                    first_marker=$(grep '^\[GUEST-IJIT\]' "$log" | sed -n '1p')
                    expected_marker="[GUEST-IJIT] pc=$ea status=ArchitecturalFaultAtEntry n=0 end=$ea stop=None"
                    if [ "$first_marker" != "$expected_marker" ]; then
                        report_fail "$name" wrong_current_fault_marker; return
                    fi
                    ;;
                protection-rfi)
                    first_marker=$(grep '^\[GUEST-IJIT\]' "$log" | sed -n '1p')
                    if [ "$first_marker" != \
                         '[GUEST-IJIT] pc=10012120 status=ArchitecturalFaultAtEntry n=0 end=10012120 stop=None' ]; then
                        report_fail "$name" retry_missing_initial_fault; return
                    fi
                    if ! grep -Fxq \
                         '[GUEST-IJIT] pc=10012120 status=Complete n=2 end=10012128 stop=None' \
                         "$log"; then
                        report_fail "$name" retry_missing_canonical_refetch; return
                    fi
                    ;;
                change-ir|change-sr|change-sdr1|change-ibat|change-pte)
                    if [ "$marker_count" -lt 2 ]; then
                        report_fail "$name" missing_post_barrier_canonical_compile; return
                    fi
                    first_marker=$(grep '^\[GUEST-IJIT\]' "$log" | sed -n '1p')
                    second_marker=$(grep '^\[GUEST-IJIT\]' "$log" | sed -n '2p')
                    if [ "$first_marker" != \
                         '[GUEST-IJIT] pc=10012120 status=Complete n=1 end=10012124 stop=None' ]; then
                        report_fail "$name" mapping_writer_not_forced_barrier; return
                    fi
                    case "$second_marker" in
                        '[GUEST-IJIT] pc=10012124 '*) ;;
                        *) report_fail "$name" post_barrier_wrong_current_pc; return ;;
                    esac
                    ;;
                no-speculative-tail)
                    first_marker=$(grep '^\[GUEST-IJIT\]' "$log" | sed -n '1p')
                    second_marker=$(grep '^\[GUEST-IJIT\]' "$log" | sed -n '2p')
                    if [ "$first_marker" != \
                         '[GUEST-IJIT] pc=10012120 status=Complete n=2 end=10012128 stop=None' ]; then
                        report_fail "$name" state_writer_tail_not_forced_barrier; return
                    fi
                    if [ "$second_marker" != \
                         '[GUEST-IJIT] pc=10012128 status=ArchitecturalFaultAtEntry n=0 end=10012128 stop=None' ]; then
                        report_fail "$name" speculative_tail_not_current_fault; return
                    fi
                    ;;
                page-prefix-protection-isi)
                    first_marker=$(grep '^\[GUEST-IJIT\]' "$log" | sed -n '1p')
                    second_marker=$(grep '^\[GUEST-IJIT\]' "$log" | sed -n '2p')
                    if [ "$first_marker" != \
                         '[GUEST-IJIT] pc=10012ff8 status=AuthenticatedPrefix n=2 end=10013000 stop=BoundaryFault' ]; then
                        report_fail "$name" wrong_page_prefix_marker; return
                    fi
                    if [ "$second_marker" != \
                         '[GUEST-IJIT] pc=10013000 status=ArchitecturalFaultAtEntry n=0 end=10013000 stop=None' ]; then
                        report_fail "$name" wrong_boundary_fault_marker; return
                    fi
                    # Actual dispatch must retain the prepared cause and both
                    # pre-delivery and handler MSR, not just the legacy status.
                    detail=$(grep '^\[GUEST-IJIT-FAULT\]' "$log")
                    if [ "$detail" != \
                         '[GUEST-IJIT-FAULT] pc=10013000 fault=Protection fault_id=2 srr1=08000020 pre_msr=00000020 handler_msr=00000000 handler_pc=00f13940' ]; then
                        report_fail "$name" wrong_boundary_fault_detail; return
                    fi
                    # Retain the actual producer detail in the suite output;
                    # per-arm temporary logs are deleted when this runner exits.
                    printf '%s\n' "$detail"
                    ;;
			native-scalar-realms)
				# Each supported scalar terminates its block. Three distinct
				# compile receipts prove the fixture exercised emitted A64 rather
				# than satisfying the result through interpreter fallback alone.
				#
				# #1166 R1: NS_IJIT_JOIN_SCALAR=1 is a deliberate BLOCK-SHAPE
				# change -- the two FAST arms of the scalar terminator join a
				# continuation, so the five one-word blocks become one n=5 block
				# plus the tail.  The expectation is therefore gate-conditional.
				# The architectural-value tokens and the [GUEST-IJIT] FATAL check
				# above run FIRST and are NOT conditional: this branch relaxes
				# the shape assertion only, never a correctness one.
				if [ "${NS_IJIT_JOIN_SCALAR:-0}" = "1" ]; then
					if [ "$marker_count" -ne 2 ] ||
					   ! grep -Fxq \
					     '[GUEST-IJIT] pc=10012120 status=Complete n=5 end=10012134 stop=None' \
					     "$log"; then
						report_fail "$name" wrong_joined_scalar_compile_shape; return
					fi
				elif [ "$marker_count" -ne 5 ]; then
					report_fail "$name" wrong_native_scalar_compile_count; return
				fi
				;;
			native-mmio-lwz)
				if [ "$marker_count" -ne 2 ]; then
					report_fail "$name" wrong_native_scalar_compile_count; return
				fi
				;;
			native-pte-protection-stw)
				# #1166 R1 gate-conditional shape, same reasoning as
				# native-scalar-realms above: with the join armed two of the
				# handler's one-word blocks merge, 6 -> 5 receipts.  The
				# protection fault itself still takes the CANONICAL_SLOW arm,
				# which is deliberately left terminal by the join.
				if [ "${NS_IJIT_JOIN_SCALAR:-0}" = "1" ]; then
					if [ "$marker_count" -ne 5 ]; then
						report_fail "$name" wrong_joined_fault_compile_shape; return
					fi
				elif [ "$marker_count" -ne 6 ]; then
					report_fail "$name" wrong_fault_and_handler_compile_count; return
				fi
				;;
            esac
        fi
    elif grep -Eq '^\[GUEST-IJIT\]|^JIT-DBG ' "$log"; then
        report_fail "$name" interpreter_reached_native_compile; return
    fi
    report_pass "$name"
}

compare_pair() {
    scenario=$1
    sed 's/requested_engine=interp/requested_engine=MODE/' \
        "$test_dir/$scenario.interp.raw" > "$test_dir/$scenario.interp.norm"
    sed 's/requested_engine=jit/requested_engine=MODE/' \
        "$test_dir/$scenario.jit.raw" > "$test_dir/$scenario.jit.norm"
    if cmp -s "$test_dir/$scenario.interp.norm" \
        "$test_dir/$scenario.jit.norm"; then
        report_pass "$scenario.engine-parity"
    else
        report_fail "$scenario.engine-parity" raw_sidecar_difference
        diff -u "$test_dir/$scenario.interp.norm" \
            "$test_dir/$scenario.jit.norm" || true
    fi
}

run_matrix() {
    mode=$1

    # Gate-off sees flat EA bytes (r5=0x2222); the dormant PTE names a
    # distinct physical opcode (addi r5,1) and retains R=0.
    run_arm gate-off "$mode" 0 '38a02222 18000001' \
        route_requested=0 route_enabled=0 \
        direct0=38a02222 direct1=18000001 \
        physical_a0=38a50001 physical_a1=18000001 \
        pte_a0_pa=00f01100 pte_a1_pa=00f01104 \
        pte_a0=891a2b00 pte_a1=00200002 \
        handler_count=00000000 gpr5=00002222 pc=10012124 \
        msr=00000020 sdr1=00f00000 sr1=00123456

    # Gate-on resolves the nonidentity PTE and sets only PTE R.
    run_arm translated-success "$mode" 1 '38a50001 18000001' \
        route_requested=1 route_enabled=1 \
        direct0=48000000 direct1=48000000 \
        physical_a0=38a50001 physical_a1=18000001 \
        pte_a0_pa=00f01100 pte_a1_pa=00f01104 \
        pte_a0=891a2b00 pte_a1=00200102 \
        handler_count=00000000 gpr5=00000001 pc=10012124 \
        msr=00000020 sdr1=00f00000 sr1=00123456

    run_arm miss-isi "$mode" 1 '48000000' \
        route_requested=1 route_enabled=1 \
        direct0=48000000 physical_a0=48000000 \
        pte_a0_pa=00000000 pte_a1_pa=00000000 \
        handler_count=00000001 gpr5=00000000 pc=00f1395c \
        lr=00f13944 msr=00000000 srr0=10012120 srr1=40000020 \
        sprg1=10ffc000 sprg2=10008000

    # Both selected-PTE fault classes prove R-before-fault without C.
    run_arm protection-isi "$mode" 1 '48000000' \
        route_requested=1 route_enabled=1 \
        pte_a0_pa=00f01100 pte_a1_pa=00f01104 \
        pte_a0=891a2b00 pte_a1=00200100 \
        handler_count=00000001 pc=00f1395c lr=00f13944 \
        msr=00000000 sr1=40123456 srr0=10012120 srr1=08000020 \
        sprg1=10ffc000 sprg2=10008000

    run_arm noexecute-isi "$mode" 1 '48000000' \
        route_requested=1 route_enabled=1 \
        pte_a0_pa=00000000 pte_a1_pa=00000000 \
        handler_count=00000001 pc=00f1395c lr=00f13944 \
        msr=00000000 sr1=10123456 srr0=10012120 srr1=10000020 \
        sprg1=10ffc000 sprg2=10008000

    run_arm guarded-isi "$mode" 1 '48000000' \
        route_requested=1 route_enabled=1 \
        pte_a0_pa=00f01100 pte_a1_pa=00f01104 \
        pte_a0=891a2b00 pte_a1=0020010a \
        handler_count=00000001 pc=00f1395c lr=00f13944 \
        msr=00000000 sr1=00123456 srr0=10012120 srr1=10000020 \
        sprg1=10ffc000 sprg2=10008000

    # The exact-prefix-authenticated harness tail increments one counter,
    # repairs PP, restores r1 and executes rfi. The retried fetch then
    # completes from the original EA.
    run_arm protection-rfi "$mode" 1 '38a50001 18000001' \
        route_requested=1 route_enabled=1 \
        physical_a0=38a50001 physical_a1=18000001 \
        pte_a0=891a2b00 pte_a1=00200102 \
        handler_count=00000001 gpr5=00000001 pc=10012124 \
        lr=00f13944 msr=00000020 sr1=40123456 \
        srr0=10012120 srr1=08000020 \
        sprg1=10ffc000 sprg2=10008000

    # Rewalk after each architectural address-space mutation. The next opcode
    # exists only in the newly selected namespace.
    run_arm change-ir "$mode" 1 '7c600124 38a50001 18000001' \
        route_requested=1 route_enabled=1 \
        direct0=7c600124 physical_a1=38a50001 \
        pte_a1=00200102 handler_count=00000000 \
        gpr3=00000020 gpr5=00000001 pc=10012128 \
        msr=00000020 sr1=00123456

    run_arm change-sr "$mode" 1 '7c6101a4 38a50001 18000001' \
        route_requested=1 route_enabled=1 \
        physical_a0=7c6101a4 physical_b1=38a50001 \
        pte_a1=00200102 pte_b0_pa=00f01140 pte_b1_pa=00f01144 \
        pte_b0=891a2b80 pte_b1=00300102 \
        handler_count=00000000 gpr3=00123457 gpr5=00000001 \
        pc=10012128 sr1=00123457

    run_arm change-sdr1 "$mode" 1 '7c7903a6 38a50001 18000001' \
        route_requested=1 route_enabled=1 \
        physical_a0=7c7903a6 physical_b1=38a50001 \
        pte_a0_pa=00f01100 pte_a1=00200102 \
        pte_b0_pa=00f11100 pte_b1_pa=00f11104 \
        pte_b0=891a2b00 pte_b1=00300102 \
        handler_count=00000000 gpr3=00f00001 gpr5=00000001 \
        pc=10012128 sdr1=00f00001

    run_arm change-ibat "$mode" 1 '7c7083a6 38a50001 18000001' \
        route_requested=1 route_enabled=1 \
        physical_a0=7c7083a6 ibat1=38a50001 pte_a1=00200102 \
        handler_count=00000000 gpr3=10000002 gpr5=00000001 \
        pc=10012128 ibat0u=10000002 ibat0l=00400002

    run_arm change-pte "$mode" 1 '90830000 38a50001 18000001' \
        route_requested=1 route_enabled=1 \
        physical_a0=90830000 physical_b1=38a50001 \
        pte_a0_pa=00f01100 pte_a1_pa=00f01104 \
        pte_a0=891a2b00 pte_a1=00300102 \
        handler_count=00000000 gpr3=00f01104 gpr4=00300002 \
        gpr5=00000001 pc=10012128

    # The second instruction commits SR[N]; only the subsequent EA+8 fetch
    # faults. gpr5=1 and SRR0=EA+8 reject speculative interior predecode.
    run_arm no-speculative-tail "$mode" 1 \
        '38a50001 7c6101a4 48000000' \
        route_requested=1 route_enabled=1 \
        physical_a0=38a50001 physical_a1=7c6101a4 \
        pte_a1=00200102 handler_count=00000001 \
        gpr3=10123456 gpr5=00000001 pc=00f1395c \
        msr=00000000 sr1=10123456 srr0=10012128 srr1=10000020 \
        sprg1=10ffc000 sprg2=10008000

    # The current entry fetch sets the first-page R bit. Canonical A64 may
    # execute only the two authenticated integer ops before returning at the
    # page boundary. Its read-only boundary probe cannot set the second PTE R;
    # the next, now-current fetch does so before delivering protection ISI.
    run_arm page-prefix-protection-isi "$mode" 1 \
        '38a50001 38c60001 38e70001' \
        route_requested=1 route_enabled=1 \
        direct0=48000000 direct1=48000000 \
        physical_a0=38a50001 physical_a1=38c60001 \
        physical_boundary0=38e70001 \
        pte_a0_pa=00f01100 pte_a1_pa=00f01104 \
        pte_a0=891a2b00 pte_a1=00200102 \
        pte_boundary0_pa=00f01140 pte_boundary1_pa=00f01144 \
        pte_boundary0=891a2b00 pte_boundary1=00201100 \
        handler_count=00000001 gpr5=00000001 gpr6=00000001 gpr7=00000000 \
        pc=00f1395c lr=00f13944 msr=00000000 sr1=40123456 \
        srr0=10013000 srr1=08000020 \
        sprg1=10ffc000 sprg2=10008000
}

run_matrix interp
run_matrix jit

# P2 production-emitter arm. It is intentionally JIT-only: interpreter/JIT
# semantic parity remains covered above, while the counters below name which
# emitted A64 branch actually owned each transaction.
# These four scenarios require A64 macOS Mach-VM / NATMEM_EMU layout
# (sheepshaver_glue_tests.cpp guards them under #if defined(__APPLE__) && defined(__aarch64__)).
expected_total=42
if [ "$(uname -s)" = "Darwin" ]; then
    expected_total=46
    run_arm native-scalar-realms jit 1 \
        '80a00100 90830000 a9060000 a9270000 18000001' \
        route_requested=1 route_enabled=1 \
        physical_a0=80a00100 physical_a1=90830000 \
        pte_a0_pa=00f01100 pte_a1_pa=00f01104 \
        pte_a0=891a2b00 pte_a1=00200102 \
        handler_count=00000000 gpr3=10000500 gpr4=a1b2c3d4 \
        gpr5=11223344 gpr6=1f915120 gpr7=00002fff gpr8=ffff80f1 \
        gpr9=ffff8123 pc=10012130 \
        native_emu=11223344 native_natmem=a1b2c3d4 \
        realm_mmio=0 realm_emu=1 realm_natmem=2 realm_canonical=1 realm_fatal=0

    # #2162: every arm pins NS_JIT_ARENA_POSTPUBLISH=0 (see run_arm). These vectors
    # test the interpreter's arena data classification, which predates the arena JIT
    # route. With the route on (the default since 2026-09-30) an arena PC is compiled
    # by the legacy JIT instead, which this no-ROM fixture cannot host. Route-on
    # coverage is therefore NOT part of this lane.
    # #1277: arena PC alone is not a claim that the scalar reaches NATMEM_EMU.
    # This no-ROM arm records the observed physical backing and keeps the distinct
    # arena/EMU sentinels as negative controls.
    run_arm arena-f20-conditional jit 1 '90910000 18000001' \
        route_requested=1 route_enabled=1 \
        arena_producer_executed=1 arena_emu_after=11223344 \
        arena_physical_after=5002d808 physical_span_status=0 \
        physical_span_current=1 physical_span_read=1 \
        physical_span_value=5002d808 ordinary_dr0_physical_after=5002d808 \
        ordinary_emu_after=3c4d5e6f ordinary_test_ram_after=00000000 native3000_physical_after=c001d00d \
        s3_emu_after=99aabbcc s3_physical_after=0badf00d \
        realm_emu=1 realm_natmem=1

    run_arm native-mmio-lwz jit 1 '80a30000 18000001' \
        route_requested=1 route_enabled=1 physical_a0=80a30000 \
        gpr3=e0001000 gpr5=5aa5c33c mmio_reads=1 \
        realm_mmio=1 realm_emu=0 realm_natmem=0 realm_canonical=0 realm_fatal=0

    run_arm native-pte-protection-stw jit 1 '90860000 18000001' \
        route_requested=1 route_enabled=1 physical_a0=90860000 \
        gpr4=2468ace0 gpr6=1f915120 native_data_word=13579bdf \
        pte_b1=00305100 gpr1=00efe000 pc=00f132d0 srr0=10012120 \
        srr1=00000030 realm_mmio=0 realm_emu=0 realm_natmem=1 \
        realm_canonical=1 realm_fatal=0
else
    echo "INSTRUCTION-MMU-VECTOR native-scalar-4 SKIP (requires Darwin arm64)"
fi

for scenario in \
    gate-off translated-success miss-isi protection-isi noexecute-isi \
    guarded-isi protection-rfi change-ir change-sr change-sdr1 change-ibat \
    change-pte no-speculative-tail page-prefix-protection-isi
do
    compare_pair "$scenario"
done

score=0
[ "$total" -gt 0 ] && score=$((pass * 100 / total))
echo "METRIC pass=$pass fail=$fail total=$total score=$score"
[ "$fail" -eq 0 ] && [ "$total" -eq "$expected_total" ] && [ "$score" -eq 100 ]
