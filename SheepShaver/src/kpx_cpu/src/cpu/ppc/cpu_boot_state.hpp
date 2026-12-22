/*
 *  cpu_boot_state.hpp - Per-boot CPU/DR execution state reset on same-PID Restart
 */

#ifndef KPX_PPC_CPU_BOOT_STATE_HPP
#define KPX_PPC_CPU_BOOT_STATE_HPP

#include <cstdint>
#include <type_traits>

enum class IjitUseJitAction {
	AllowJit,
	StartupRefusal,
	FallbackToInterpret,
};

constexpr IjitUseJitAction classify_ijit_when_jit_disabled(
	bool jit_enabled, bool vm_shadow_active) noexcept
{
	return jit_enabled ? IjitUseJitAction::AllowJit
	     : (vm_shadow_active ? IjitUseJitAction::FallbackToInterpret
	                         : IjitUseJitAction::StartupRefusal);
}

/* Trivially-resettable per-boot CPU/DR latches cleared by
 * SheepResetDRBootLatches() on same-PID warm Restart. Process-lifetime
 * backing allocations (e.g. JIT code cache mmap init) intentionally stay
 * outside this struct. */
struct CpuBootState {
	/* DR / boot-generation latches */
	int probe68k_state = -1;
	bool dr68k_first_seen = false;
	uint32_t probe68k_prev = 0;
	uint32_t probe68k_hits = 0;
	bool dr_past_early_init = false;
	bool fw_handoff_done = false;
	int gate3_log_budget = 10;

	/* powerpc_cpu::execute() per-boot latches */
	int restore_pending = -1;
	bool high_ifetch_logged = false;
	uint32_t dispatch_ring[8] = {};
	int dispatch_ring_idx = 0;
	int chain_log_budget = 20;

	int verify_divergence_budget = -1;
	uint32_t verify_pc_lo = 0;
	uint32_t verify_pc_hi = 0;
	int verify_pc_checked = 0;
	int verify_suppress_blocks = 0;
	uint64_t verify_cov[6] = {};

	uint32_t reported_pcs[1024] = {};
	int reported_n = 0;

	uint64_t jit_block_count = 0;
	double last_t = 0.0;
	uint32_t last_pc = 0;
	int stuck_count = 0;
	uint64_t prev_block_count = 0;
	uint32_t stall_last_compiled = 0;
	int stall_count = 0;
	uint32_t last_r24_page = 0;
	int r24_stuck = 0;

	uint64_t interp_block_count = 0;
	double interp_last_t = 0.0;

	uint64_t canonical_dispatch_count = 0;
	bool ijit_disabled_logged = false;

	void reset() noexcept { *this = CpuBootState{}; }
};

static_assert(std::is_trivially_copy_assignable<CpuBootState>::value,
              "CpuBootState must stay trivially resettable");

#endif /* KPX_PPC_CPU_BOOT_STATE_HPP */
