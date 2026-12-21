# Standalone inline C/C++ micro-test targets (#98 5B).
# Included from SheepShaver/Makefile after JIT_DIR, JIT_CXX, HEARTBEAT_TEST,
# HEARTBEAT_CXXFLAGS, and HOST_TEST_BIN_DIR are defined.

# hb_tick has no return-value API because its diagnostic text is the product.
# Exercise the real stderr boundary so formatting or rule drift cannot leave a
# print-only demo looking green while its promised warning has disappeared.
$(HEARTBEAT_TEST): tools/hb-test.cpp $(JIT_DIR)/jit-heartbeat.hpp
	@$(JIT_CXX) $(HEARTBEAT_CXXFLAGS) $(JIT_INCLUDES) -o $@ $<

test-heartbeat: $(HEARTBEAT_TEST)
	@./$(HEARTBEAT_TEST)

test-jit-invalidation-profile:
	@profile_test="$$(mktemp -t ss-jit-invalidation-profile.XXXXXX)"; \
	trap 'rm -f "$$profile_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src/include -o "$$profile_test" \
		src/jit_invalidation_profile_test.cpp && "$$profile_test"

# InterruptFlags RMW helpers (src/Unix/interrupt_flag_atomics.h): threads own
# disjoint bits and or/and them; a lost or revived bit is a lost interrupt.
# Built -O2 with the helpers forced out of line so each RMW stays a real call.
# A separate prerequisite line keeps the long test-jit list untouched.
.PHONY: test-interrupt-flag-atomics
test-jit: test-interrupt-flag-atomics
test-interrupt-flag-atomics:
	@ifa_test="$$(mktemp -t ss-interrupt-flag-atomics.XXXXXX)"; \
	trap 'rm -f "$$ifa_test"' EXIT; \
	c++ -std=c++17 -O2 -Wall -Wextra -Werror -pthread -I src -o "$$ifa_test" \
		src/interrupt_flag_atomics_test.cpp && "$$ifa_test"

test-phase-ledger-state:
	@phase_test="$$(mktemp -t ss-phase-ledger-state.XXXXXX)"; \
	trap 'rm -f "$$phase_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src -o "$$phase_test" \
		src/phase_ledger_state_test.cpp && "$$phase_test"

# #3646 D9: header-only FE06 segment digest state (src/Unix/fe06_segment_digest_state.h).
test-fe06-segment-digest-state:
	@fe06_test="$$(mktemp -t ss-fe06-segment-digest.XXXXXX)"; \
	trap 'rm -f "$$fe06_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src -o "$$fe06_test" \
		src/fe06_segment_digest_state_test.cpp && "$$fe06_test"

test-post-makeready-join-state:
	@join_test="$$(mktemp -t ss-post-makeready-join.XXXXXX)"; \
	trap 'rm -f "$$join_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src -o "$$join_test" \
		src/post_makeready_join_state_test.cpp && "$$join_test"
	@tail_test="$$(mktemp -t ss-vm-postinit-tail.XXXXXX)"; \
	trap 'rm -f "$$tail_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src -o "$$tail_test" \
		src/vm_postinit_semantic_tail_test.cpp && "$$tail_test"
	@payload_test="$$(mktemp -t ss-vm-payload-outcome.XXXXXX)"; \
	trap 'rm -f "$$payload_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src -o "$$payload_test" \
		src/vm_payload_outcome_state_test.cpp && "$$payload_test"
	@python3 tools/test_vm_payload_outcome_source.py
	@python3 tools/test_vm_payload_return_receipt.py
	@python3 tools/test_post_makeready_join_source.py
	@python3 tools/test_jit_fast_dispatch_canonical_handoff.py
	@$(MAKE) -C src/machine test_guest_instruction_jit_live >/dev/null
	@src/machine/test_guest_instruction_jit_live

test-boot-ladder-state:
	@ladder_test="$$(mktemp -t ss-boot-ladder-state.XXXXXX)"; \
	trap 'rm -f "$$ladder_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src -o "$$ladder_test" \
		src/boot_ladder_state_test.cpp && "$$ladder_test"
	@python3 tools/test_boot_ladder_source.py

# #1650: NS_EXTFS_DISK_UNIT62 admission rules and the .Disk call census (header-only logic).
test-extfs-unit62-state:
	@u62_test="$$(mktemp -t ss-extfs-unit62-state.XXXXXX)"; \
	trap 'rm -f "$$u62_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/include -o "$$u62_test" \
		src/extfs_unit62_state_test.cpp && "$$u62_test"

test-boot3-tail-reach:
	@tail_test="$$(mktemp -t ss-boot3-tail-reach.XXXXXX)"; \
	trap 'rm -f "$$tail_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src/kpx_cpu/src/cpu/ppc -o "$$tail_test" \
		src/kpx_cpu/src/cpu/ppc/boot3_tail_reach_test.cpp && "$$tail_test"
	@python3 tools/test_boot3_tail_reach_source.py

test-boot3-transaction-receipt:
	@tx_test="$$(mktemp -t ss-boot3-transaction.XXXXXX)"; \
	trap 'rm -f "$$tx_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$tx_test" \
		src/kpx_cpu/src/cpu/ppc/boot3_transaction_receipt_test.cpp && "$$tx_test"
	@python3 tools/test_boot3_transaction_source.py

test-ijit-68k-owner:
	@owner_test="$$(mktemp -t ss-ijit-68k-owner.XXXXXX)"; \
	trap 'rm -f "$$owner_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$owner_test" \
		src/kpx_cpu/src/cpu/ppc/ijit_68k_owner_test.cpp && "$$owner_test"

test-ijit-68k-owner-runtime:
	@runtime_test="$$(mktemp -t ss-ijit-68k-owner-runtime.XXXXXX)"; \
	trap 'rm -f "$$runtime_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$runtime_test" \
		src/kpx_cpu/src/cpu/ppc/ijit_68k_owner_runtime.cpp \
		src/kpx_cpu/src/cpu/ppc/ijit_68k_owner_runtime_test.cpp && "$$runtime_test"
	@python3 tools/test_ijit_68k_owner_runtime_source.py

test-c5-structural-call-receipt:
	@receipt_test="$$(mktemp -t ss-c5-structural-receipt.XXXXXX)"; \
	trap 'rm -f "$$receipt_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$receipt_test" \
		src/kpx_cpu/src/cpu/ppc/c5_structural_call_receipt_test.cpp && "$$receipt_test"
	@python3 tools/test_c5_ptch_observer.py

test-vm-activation-ledger:
	@ledger_test="$$(mktemp -t ss-vm-activation-ledger.XXXXXX)"; \
	trap 'rm -f "$$ledger_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$ledger_test" \
		src/kpx_cpu/src/cpu/ppc/vm_activation_ledger_test.cpp && "$$ledger_test"
	@python3 tools/test_vm_activation_ledger_source.py
	@python3 tools/test_vm_activation_jit_boundaries.py

test-vm-first-interp-shadow-scalar-load-receipt:
	@receipt_test="$$(mktemp -t ss-vm-first-interp-shadow-scalar-load.XXXXXX)"; \
	trap 'rm -f "$$receipt_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -I src/include -o "$$receipt_test" \
		src/kpx_cpu/src/cpu/ppc/vm_first_interp_shadow_scalar_load_receipt_test.cpp && "$$receipt_test"
	@python3 tools/test_vm_first_interp_shadow_scalar_load_source.py

test-c5-return-trajectory-latch:
	@latch_test="$$(mktemp -t ss-c5-return-latch.XXXXXX)"; \
	trap 'rm -f "$$latch_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$latch_test" \
		src/kpx_cpu/src/cpu/ppc/c5_return_trajectory_latch_test.cpp && "$$latch_test"
	@python3 tools/test_c5_return_trajectory_latch.py

test-vm-selector-census:
	@python3 tools/test_vm_census_arming.py
	@census_test="$$(mktemp -t ss-vm-selector-census.XXXXXX)"; \
	trap 'rm -f "$$census_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$census_test" \
		src/kpx_cpu/src/cpu/ppc/vm_selector_census_test.cpp && "$$census_test"

test-vm-walk-segments:
	@walk_test="$$(mktemp -t ss-vm-walk-segments.XXXXXX)"; \
	trap 'rm -f "$$walk_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$walk_test" \
		src/kpx_cpu/src/cpu/ppc/vm_walk_segments_test.cpp && "$$walk_test"
	@c_test="$$(mktemp -t ss-vm-walk-segments-c.XXXXXX)"; \
	trap 'rm -f "$$c_test" "$$c_test.c"' EXIT; \
	printf '#include "vm_walk_segments.h"\nint main(void){struct NsVmWalkTrace w;ns_vm_walk_init(&w,3);ns_vm_walk_record(&w,3,0,1,0,0);ns_vm_walk_close(&w);return w.runs==1?0:1;}\n' > "$$c_test.c"; \
	cc -std=c99 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$c_test" "$$c_test.c" && "$$c_test"

test-vm-return-values:
	@ret_test="$$(mktemp -t ss-vm-return-values.XXXXXX)"; \
	trap 'rm -f "$$ret_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$ret_test" \
		src/kpx_cpu/src/cpu/ppc/vm_return_values_test.cpp && "$$ret_test"
	@c_test="$$(mktemp -t ss-vm-return-values-c.XXXXXX)"; \
	trap 'rm -f "$$c_test" "$$c_test.c"' EXIT; \
	printf '#include "vm_return_values.h"\nint main(void){struct NsVmRetCensus c;uint32_t s=3;ns_vm_ret_init(&c,&s,1);ns_vm_ret_arrival(&c,3,1,0);ns_vm_ret_return(&c,1);ns_vm_ret_finish(&c);return c.paired==1?0:1;}\n' > "$$c_test.c"; \
	cc -std=c99 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$c_test" "$$c_test.c" && "$$c_test"

# WHY `ulimit -s 8192` (#1354 review, 2026-09-12): GNU make raises RLIMIT_STACK to the
# HARD limit for its recipes (64 MB on this host), so a test whose frame overflows an
# ordinary 8 MB stack passes here and SIGSEGVs for everyone who runs the binary directly
# or from a CI runner with a lower hard cap. That is exactly what this suite did until
# its census fixtures were moved to static storage. Pinning the ordinary limit makes the
# gate measure what a normal caller gets, so the regression cannot hide behind `make`.
test-vm-postret-trail:
	@ulimit -s 8192 2>/dev/null || true; \
	trail_test="$$(mktemp -t ss-vm-postret-trail.XXXXXX)"; \
	trap 'rm -f "$$trail_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$trail_test" \
		src/kpx_cpu/src/cpu/ppc/vm_postret_trail_test.cpp && "$$trail_test"
	@c_test="$$(mktemp -t ss-vm-postret-trail-c.XXXXXX)"; \
	trap 'rm -f "$$c_test" "$$c_test.c"' EXIT; \
	printf '#include "vm_postret_trail.h"\nint main(void){struct NsTrailCensus t;uint32_t s=3,a=0xfffc;uint8_t y=0;ns_trail_init(&t,&s,&a,&y,1);ns_trail_arrival(&t,3,0xfffc,0x2d51b4,0x301000,1,1,0);ns_trail_return(&t,0);ns_trail_step(&t,0x301000);ns_trail_finish(&t);return (t.rts_match==1&&t.pred[0].occ[0].n==1)?0:1;}\n' > "$$c_test.c"; \
	cc -std=c99 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$c_test" "$$c_test.c" && "$$c_test"

test-c5-payload-landmark-census:
	@census_test="$$(mktemp -t ss-c5-payload-landmarks.XXXXXX)"; \
	trap 'rm -f "$$census_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$census_test" \
		src/kpx_cpu/src/cpu/ppc/c5_payload_landmark_census_test.cpp && "$$census_test"
	@python3 tools/test_c5_payload_landmark_census.py

test-c5-inner-jsr-latch:
	@inner_test="$$(mktemp -t ss-c5-inner-jsr.XXXXXX)"; \
	trap 'rm -f "$$inner_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$inner_test" \
		src/kpx_cpu/src/cpu/ppc/c5_inner_jsr_latch_test.cpp && "$$inner_test"

test-c5-descriptor-lookup-receipt:
	@receipt_test="$$(mktemp -t ss-c5-descriptor-lookup.XXXXXX)"; \
	trap 'rm -f "$$receipt_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$receipt_test" \
		src/kpx_cpu/src/cpu/ppc/c5_descriptor_lookup_receipt_test.cpp && "$$receipt_test"
	@python3 tools/test_c5_ptch_observer.py

test-jit-phase-work-state:
	@work_test="$$(mktemp -t ss-jit-phase-work.XXXXXX)"; \
	trap 'rm -f "$$work_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I $(JIT_DIR) -o "$$work_test" \
		src/jit_phase_work_state_test.cpp && "$$work_test"

test-jit-phase-span-state:
	@span_test="$$(mktemp -t ss-jit-phase-span.XXXXXX)"; \
	trap 'rm -f "$$span_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I $(JIT_DIR) -o "$$span_test" \
		src/jit_phase_span_state_test.cpp && "$$span_test"

test-jit-phase-requested-state:
	@requested_test="$$(mktemp -t ss-jit-phase-requested.XXXXXX)"; \
	trap 'rm -f "$$requested_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I $(JIT_DIR) -o "$$requested_test" \
		src/jit_phase_requested_state_test.cpp && "$$requested_test"

test-jit-interp-ranges:
	@ranges_test="$$(mktemp -t ss-jit-interp-ranges.XXXXXX)"; \
	trap 'rm -f "$$ranges_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I $(JIT_DIR) -o "$$ranges_test" \
		src/jit_interp_ranges_test.cpp && "$$ranges_test"

test-jit-sfx-queue-probe:
	@probe_test="$$(mktemp -t ss-jit-sfx-queue-probe.XXXXXX)"; \
	trap 'rm -f "$$probe_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I $(JIT_DIR) -o "$$probe_test" \
		src/jit_sfx_queue_probe_test.cpp && "$$probe_test"
	@python3 tools/test_jit_sfx_queue_probe_codegen.py

test-jit-sfx-queue-capsule-state:
	@capsule_test="$$(mktemp -t ss-jit-sfx-queue-capsule.XXXXXX)"; \
	trap 'rm -f "$$capsule_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I src/kpx_cpu/src/cpu/jit -o "$$capsule_test" \
		src/jit_sfx_queue_capsule_state_test.cpp && "$$capsule_test"

# #3105: exact cancellation distinguishes post-round negation from sign-folded FMA.
.PHONY: test-vnmsubfp-fused
test-jit: test-vnmsubfp-fused
test-vnmsubfp-fused: build-ss
	@tmpdir="$$(mktemp -d "$${TMPDIR:-/tmp}/vnmsubfp-fused.XXXXXX")" || exit 2; \
		trap 'rm -rf "$$tmpdir"' EXIT HUP INT TERM; \
		$(CXX) -std=c++11 -O2 -I./src/kpx_cpu/include -I./src/kpx_cpu/src \
		-o "$$tmpdir/test-vnmsubfp-fused" jit-test/test-vnmsubfp-fused.cpp && \
		"$$tmpdir/test-vnmsubfp-fused"
	@python3 jit-test/run-vector-fp-native.py vnmsubfp

.PHONY: test-vrfin-rounding
test-vrfin-rounding:
	@tmpdir="$$(mktemp -d "$${TMPDIR:-/tmp}/vrfin-rounding.XXXXXX")" || exit 2; \
		trap 'rm -rf "$$tmpdir"' EXIT HUP INT TERM; \
		$(CXX) -std=c++11 -I./src/kpx_cpu/include -I./src/kpx_cpu/src \
		-o "$$tmpdir/test-vrfin-rounding" jit-test/test-vrfin-rounding.cpp && \
		"$$tmpdir/test-vrfin-rounding"

# #3098: UBSan catches a full-width host shift even if optimized outputs agree.
.PHONY: test-vector-rotate-shift
test-jit: test-vector-rotate-shift
test-vector-rotate-shift:
	@tmpdir="$$(mktemp -d "$${TMPDIR:-/tmp}/vector-rotate-shift.XXXXXX")" || exit 2; \
		trap 'rm -rf "$$tmpdir"' EXIT HUP INT TERM; \
		$(CXX) -std=c++11 -O2 -fsanitize=shift -fno-sanitize-recover=shift \
		-I./src/kpx_cpu/include -I./src/kpx_cpu/src \
		-o "$$tmpdir/test-vector-rotate-shift" jit-test/test-vector-rotate-shift.cpp && \
		"$$tmpdir/test-vector-rotate-shift"

# #3101: opcode outputs can agree even when the intermediate host cast overflows.
.PHONY: test-vector-fixed-cast
test-jit: test-vector-fixed-cast
test-vector-fixed-cast:
	@tmpdir="$$(mktemp -d "$${TMPDIR:-/tmp}/vector-fixed-cast.XXXXXX")" || exit 2; \
		trap 'rm -rf "$$tmpdir"' EXIT HUP INT TERM; \
		$(CXX) -std=c++11 -O2 -fsanitize=float-cast-overflow -fno-sanitize-recover=float-cast-overflow \
		-I./src/kpx_cpu/include -I./src/kpx_cpu/src \
		-o "$$tmpdir/test-vector-fixed-cast" jit-test/test-vector-fixed-cast.cpp && \
		"$$tmpdir/test-vector-fixed-cast"

# test-illegal-opcode (#2927): the generic illegal-opcode census table (unit) and the TLB
# no-op contract in both engines, with an undecoded-word control (jit-test/run-illegal-opcode.sh).
test-jit: test-illegal-opcode

.PHONY: test-illegal-opcode
test-illegal-opcode: build-ss
	@echo ""
	@echo "=== Illegal-opcode census and TLB no-op lane (#2927) ==="
	@census_test="$$(mktemp -t ss-illegal-census.XXXXXX)"; \
	trap 'rm -f "$$census_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$census_test" \
		src/kpx_cpu/src/cpu/ppc/ns_illegal_opcode_census_test.cpp && "$$census_test"
	@c_test="$$(mktemp -t ss-illegal-census-c.XXXXXX)"; \
	trap 'rm -f "$$c_test" "$$c_test.c"' EXIT; \
	printf '#include "ns_illegal_opcode_census.h"\nint main(void){static struct NsIllegalCensus c;ns_illegal_census_note(&c,4,0);return (c.nrows==1&&c.total_hits==1)?0:1;}\n' > "$$c_test.c"; \
	cc -std=c99 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -o "$$c_test" "$$c_test.c" && "$$c_test"
	@bash jit-test/run-illegal-opcode.sh

# test-decode-cache-span (#3008): the decode cache drops every block whose words overlap an
# invalidated range.  A unit test of block_cache::clear_range (wrap, unaligned host range, page,
# >128 KiB, work bound) and guest programs on the interpreter lane (icbi+isync, discontiguous
# icbi, multi-line/page/>128 KiB icbi ranges, blocks at both edges, the length cap, the census).
test-jit: test-decode-cache-span

.PHONY: test-decode-cache-span
test-decode-cache-span: build-ss
	@echo ""
	@echo "=== Decode-cache span invalidation (#3008) ==="
	@unit_test="$$(mktemp -t ss-dcache-span.XXXXXX)"; \
	trap 'rm -f "$$unit_test"' EXIT; \
	c++ -std=c++11 -Wall -Werror -Wno-deprecated-declarations -I src/kpx_cpu/include \
		-I src/kpx_cpu/src -o "$$unit_test" jit-test/test-decode-cache-span.cpp && "$$unit_test"
	@python3 jit-test/run-decode-cache-span.py --binary src/Unix/SheepShaver

# test-ppc-le-mode: the MSR[LE]=1 interpreter model (docs/PPC-LE-MODE.md). Unit tests of the
# munge math (PEM Table 3-2) and the alignment exception core, then the harness lane: LE
# fetch, every data class, alignment interrupts with DAR/DSISR, interp == JIT driver.
test-jit: test-ppc-le-mode
.PHONY: test-ppc-le-mode
test-ppc-le-mode: build-ss
	@echo ""
	@echo "=== PowerPC little-endian (MSR[LE]) model ==="
	@le_test="$$(mktemp -t ss-ppc-le-mode.XXXXXX)"; \
	trap 'rm -f "$$le_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src -o "$$le_test" \
		src/ppc_le_mode_test.cpp && "$$le_test"
	@$(MAKE) -C src/machine test_exc_core >/dev/null && src/machine/test_exc_core
	@log="$$(mktemp -t ss-ppc-le-lane.XXXXXX)"; status=0; \
	python3 jit-test/run-le-mode.py --binary src/Unix/SheepShaver >"$$log" 2>&1 || status=$$?; \
	grep -E "FAIL|METRIC|Traceback" "$$log" || true; rm -f "$$log"; exit "$$status"

# NS_EXC_RING (default-off exception-entry ring): the pure core's unit contract, then
# real deliveries (sc, DEC, EXT direct branch, guarded ISI, PTE-protection DSI) on the
# interpreter and the JIT, with unset/filter/refusal controls; then the sc-argument,
# t_ns/icount and freeze-trigger arms (with freeze refusals). Harness only; no boot.
.PHONY: test-exc-ring
test-exc-ring: build-ss
	@echo ""
	@echo "=== NS_EXC_RING exception-entry ring ==="
	@ring_test="$$(mktemp -t ss-exc-ring-unit.XXXXXX)"; \
	trap 'rm -f "$$ring_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -Werror -I src/kpx_cpu/src/cpu/ppc -I src/include -o "$$ring_test" \
		src/kpx_cpu/src/cpu/ppc/ns_exc_ring_test.cpp && "$$ring_test"
	@bash jit-test/run-exc-ring.sh

ui-introspect-test: ui-introspect-serialize-test
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -o $(HOST_TEST_BIN_DIR)/ui_introspect_test src/ui_introspect_test.cpp
	$(HOST_TEST_BIN_DIR)/ui_introspect_test

disk-repair-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -o $(HOST_TEST_BIN_DIR)/disk_repair_test src/disk_repair_test.cpp
	$(HOST_TEST_BIN_DIR)/disk_repair_test
	python3 tools/test_disk_repair_debug_source.py
	python3 tools/test_disk_repair_memory.py

guest-ptr-bounds-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -o $(HOST_TEST_BIN_DIR)/guest_ptr_bounds_test src/guest_ptr_bounds_test.cpp
	$(HOST_TEST_BIN_DIR)/guest_ptr_bounds_test

# #1897: pure matchers for the NewWorld VM-off regime's ptch 420 StartVM handling
# (the #1198 stub and the NS_M18_VM_OFF_VMOFFERR route). Offline, no assets.
ptch420-vm-off-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -Werror -o $(HOST_TEST_BIN_DIR)/ptch420_vm_off_test src/ptch420_vm_off_test.cpp
	$(HOST_TEST_BIN_DIR)/ptch420_vm_off_test

# #1897: the 'thng' audio-sifter patch on host bytes (never Host2MacAddr). Offline, no assets.
rsrc-thng-patch-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -Werror -I src/include -o $(HOST_TEST_BIN_DIR)/rsrc_thng_patch_test src/rsrc_thng_patch_test.cpp
	$(HOST_TEST_BIN_DIR)/rsrc_thng_patch_test

# #1884: the SIGSEGV handler's "this fatal fault IS the interpreter fetch of pc" predicate,
# including one real host fault through a private PROT_NONE page (no emulator, no boot).
past-ram-unassigned-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -Werror -I src/include -o $(HOST_TEST_BIN_DIR)/past_ram_unassigned_test src/past_ram_unassigned_test.cpp src/machine/a64_mmio_decode.cpp
	$(HOST_TEST_BIN_DIR)/past_ram_unassigned_test

guest-fetch-fault-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -Werror -I src/include -o $(HOST_TEST_BIN_DIR)/guest_fetch_fault_test src/guest_fetch_fault_test.cpp
	$(HOST_TEST_BIN_DIR)/guest_fetch_fault_test

audio-dispatch-locator-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -I src/include -o $(HOST_TEST_BIN_DIR)/audio_dispatch_locator_test src/audio_dispatch_locator_test.cpp
	$(HOST_TEST_BIN_DIR)/audio_dispatch_locator_test

audio-awacs-dispatch-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -Werror -I src/include -o $(HOST_TEST_BIN_DIR)/audio_awacs_dispatch_test src/audio_awacs_dispatch_test.cpp
	$(HOST_TEST_BIN_DIR)/audio_awacs_dispatch_test

# #1170 Task-1.0: pure-logic micro-test for the read-only DSISR-at-fault
# diagnostic (site table, branch classification, wire format). No CPU/boot
# needed -- see ns_nk_copy_dsisr_trace_test.cpp.
test-nk-copy-dsisr-trace:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -Werror -I src/include -o $(HOST_TEST_BIN_DIR)/ns_nk_copy_dsisr_trace_test \
		src/ns_nk_copy_dsisr_trace_test.cpp
	$(HOST_TEST_BIN_DIR)/ns_nk_copy_dsisr_trace_test

# #1170 Task-1: pure-logic micro-test for the fault-chain classifier (site
# admission, table-selector classification, outer-completion/nested-retry
# closure classification, retry-without-mapping-production decision). No
# CPU/boot needed -- see ns_nk_copy_access_test.cpp and ns_nk_copy_access.h.
test-nk-copy-access:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -Wextra -Werror -I src/include -o $(HOST_TEST_BIN_DIR)/ns_nk_copy_access_test \
		src/ns_nk_copy_access_test.cpp
	$(HOST_TEST_BIN_DIR)/ns_nk_copy_access_test

# Offline unit test of the memory-walking serializers (ui_introspect.cpp) against a mock big-endian
# RAM via the stub headers in src/uitest/ (selected by -I order, real build untouched).
ui-introspect-serialize-test:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall -I src/uitest -o $(HOST_TEST_BIN_DIR)/ui_introspect_serialize_test src/ui_introspect_serialize_test.cpp
	$(HOST_TEST_BIN_DIR)/ui_introspect_serialize_test

# #1129 regression test: mechanically reproduces the Cocoa "NSWindow geometry should only be
# modified on the main thread!" hazard by calling a VERBATIM copy of video_sdl3.cpp's
# create/destroy-window-on-main marshaling mechanism from a background thread against a real
# SDL3 video subsystem, and asserts the process survives and the callbacks actually ran on the
# main thread. NOT a live --gui boot test -- see the file header for exactly what it does and
# does not prove. Real (brief, hidden) window creation/teardown, so this needs a display; it is
# NOT part of test-all-offline.
test-sdl-mainthread:
	@mkdir -p $(HOST_TEST_BIN_DIR)
	$(CXX) -std=c++17 -Wall $$(pkg-config --cflags sdl3) -o $(HOST_TEST_BIN_DIR)/video_sdl3_mainthread_test ../shared/SDL/video_sdl3_mainthread_test.cpp $$(pkg-config --libs sdl3)
	$(HOST_TEST_BIN_DIR)/video_sdl3_mainthread_test

# Copied endpoint ownership, overflow and last-phase reset semantics.
.PHONY: test-jit-native-phase-map
test-jit-native-phase-map:
	@map_test="$$(mktemp -t ss-jit-native-map.XXXXXX)"; \
	trap 'rm -f "$$map_test"' EXIT; \
	c++ -std=c++17 -Wall -Wextra -I $(JIT_DIR) -o "$$map_test" \
		src/jit_native_phase_map_test.cpp && "$$map_test"
