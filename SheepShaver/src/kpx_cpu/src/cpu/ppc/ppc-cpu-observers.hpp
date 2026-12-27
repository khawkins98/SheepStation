/*
 *  ppc-cpu-observers.hpp - Shared observer declarations split from ppc-cpu.cpp
 *
 *  Copyright (C) 2026 SheepStation contributors
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef PPC_CPU_OBSERVERS_HPP
#define PPC_CPU_OBSERVERS_HPP

#include "cpu/ppc/ppc-cpu.hpp"
#include "cpu/ppc/cpu_boot_state.hpp"
#include "cpu/jit/aarch64/ppc-jit.h"
#include "cpu/jit/aarch64/jit-heartbeat.hpp"
#include "ns_tick_live.h"
#include "ijit_68k_owner_runtime.h"
#include "ns_interp_emulop_depth1.h"
#include "ns_memretry_token.h"
#include <algorithm>
#include <atomic>
#include <stdint.h>
#include <stddef.h>

#ifndef NS_ENABLE_DIAGNOSTICS
#define NS_ENABLE_DIAGNOSTICS 1
#endif

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)

extern volatile powerpc_registers *s_active_regs;
double jit_elapsed_s(void);
unsigned long long ns_jit_c_dispatches_completed(void);
uint64_t ns_dispatch_observe_settle(void);
bool ns_m18_block_observers_armed(void);

extern "C" void SheepTickLiveSample(uint32_t *ticks, uint64_t *wakes, uint64_t *bumps,
                                    int *owner_guest, int *inhibited);
extern "C" size_t SheepAtaHbFormat(char *buf, size_t buflen);

void hb_append_mmio_suffix(char *buf, size_t buflen);
void hb_append_tick_live(ns_tick_live::Monitor *m, uint64_t blocks,
                         char *buf, size_t buflen);

enum { JIT_PHASE_INLINE_SLOTS = 8192, JIT_PHASE_INTERP_SLOTS = 32768,
	JIT_PHASE_UNCACHED_SLOTS = 65536, JIT_PHASE_INVALIDATION_SLOTS = 8192,
	JIT_PHASE_CAPTURE_WORDS = 16 };
struct jit_phase_interp_slot {
	uint32_t pc, words_captured;
	bool words_truncated, occupied;
	uint64_t count;
	uint32_t words[JIT_PHASE_CAPTURE_WORDS];
};

extern bool jit_phase_cpu_active;
extern jit_phase_interp_slot jit_phase_interpreter[JIT_PHASE_INTERP_SLOTS];
extern uint64_t jit_phase_inline_total, jit_phase_interpreter_total;
extern uint64_t jit_phase_uncached_total, jit_phase_jit_to_interpreter;
extern uint64_t jit_phase_interpreter_to_jit, jit_phase_inline_overflow;
extern uint64_t jit_phase_interpreter_overflow, jit_phase_uncached_overflow;

static inline uint32_t jit_phase_hash(uint64_t key)
{
	key ^= key >> 33; key *= 0xff51afd7ed558ccdULL;
	key ^= key >> 33; key *= 0xc4ceb9fe1a85ec53ULL;
	return (uint32_t)(key ^ (key >> 33));
}

void jit_phase_record_inline(uint32_t pc, uint32_t opcode);
void jit_phase_record_uncached(uint32_t pc, uint32_t opcode, uint32_t depth);
void jit_phase_record_invalidation(uint32_t source_pc, uint32_t source_kind,
                                   uintptr start_value, uintptr end_value,
                                   const ppc_jit_invalidation_effect &effect);

extern uint32_t s_interp_emulop_raise_pc;
extern uint32_t s_interp_emulop_loop_top_pc;
bool ns_m18_interp_emulop_bridge_enabled(void);
bool ns_m18_interp_emulop_admit(int depth, uint32_t r24);

extern bool s_ns_guest_mem_gone;
extern uint64_t s_ns_diag_refused;
uint32_t ns_m18_diag_read32(uint32_t ea);
void ns_m18_diag_refusal_note(const char *tag, uint64_t before);
void ns_m18_zone_dump(void);
void ns_m18_pc_sample_arm(void);
void ns_m18_free_tree_probe(const char *label, uint32_t target);
void ns_m18_prof_arm(void);
void ns_m18_zone_dump_arm(void);
void ns_m18_rd_dump_arm(void);
void ns_m18_mem_scan_arm(void);
uint32_t ns_m18_zone_rdword(uint32_t ea);
const char *ns_m18_symbolize_value(uint32_t v);

enum probe_field_type { PROBE_GPR, PROBE_MEM, PROBE_MEM_REG, PROBE_CR, PROBE_XER, PROBE_LR, PROBE_BT };
struct probe_field {
	probe_field_type type;
	uint32_t value;
	uint32_t size;
};
struct probe_entry {
	uint32_t pc;
	bool dump_all;
	int n_fields;
	probe_field fields[16];
	uint64_t visits;
	int      gate_reg;
	bool     gate_lr;
	bool     gate_always;
	uint32_t gate_val;
	uint32_t gate_hits;
	uint32_t gate_skip;
	uint32_t gate_cap;
};
#define PROBE_MAX 8
extern probe_entry s_probes[PROBE_MAX];
extern int s_probe_count;
extern uint64_t s_probe_lane_obs;
void ns_m18_probe_emit_field(const probe_field &f, powerpc_cpu *cpu);
bool probe_should_log(uint64_t v);
void ns_probe_pc_arm(void);

bool ns_m18_ati_mode_read16(uint32_t ea, uint16_t *out);
bool ns_m18_ati_mode_read32(uint32_t ea, uint32_t *out);

extern int s_r24stream_state;
void r24stream_emit(uint32_t r24, uint32_t opcode, uint32_t block_pc);
void r24ring_record(uint32_t r24, uint32_t opcode, uint32_t block_pc);
// Canonical genuine-68k-fetch discriminator (shared by the r24-deref probes).
// A running PPC block inside the DR emulator-code arena means r24 is a live 68k
// PC; outside it, r24 is stale and must never drive a memory deref. Kept inline
// here to avoid cross-TU call overhead on both dev and release dispatch paths.
#define NS_DR_ARENA_LO 0x68060000u
#define NS_DR_ARENA_HI 0x68070000u
static inline __attribute__((always_inline)) bool ns_dr_r24_live(uint32_t bpc) {
	return bpc >= NS_DR_ARENA_LO && bpc < NS_DR_ARENA_HI;
}
bool ns_r24_plausible_68k(uint32_t r24);
extern "C" int ppc_jit_aarch64_code_contains(const void *p);
extern "C" int ns_m18_emulop_fline_bridge(void);
extern "C" void ns_m18_v0213_interrupt_attach(uint32_t block_pc, uint32_t block_end);
extern "C" void ns_m18_nrlib_pef_finalize(uint32_t block_pc);
extern "C" NsMrtToken ns_mrt_token;
extern "C" uint8_t ns_mrt_track_flag;
extern "C" void ns_mrt_arena_resume(uint32_t pc);
extern "C" void ns_mrt_vec_dispatch(const powerpc_registers *r);

void ns_dr_r24_alloc_snapshot(uint32_t r24, powerpc_registers *r, uint32_t bpc);

extern int s_psc_state, s_psc_reported;
extern int s_sel12_state, s_sel12_reported;
extern int s_dw_state;
extern int s_vh_state;
extern int s_vmcs_state;
extern int s_jsrl_state;
extern int s_fw_state;
extern int s_dr_arena_hook_armed;
void psc_record(uint32_t r24, powerpc_registers *r);
void sel12_record(uint32_t r24, powerpc_registers *r);
void dw_record(uint32_t r24);
void vh_record(uint32_t r24);
void vmcs_record(uint32_t r24, uint32_t a7);
void jsrl_record(uint32_t r24, uint32_t a7, uint32_t bpc);
void fw_record(uint32_t r24, uint32_t a7, uint32_t bpc);

#define s_probe68k_state g_cpu_boot_state.probe68k_state
#define s_dr68k_first_seen g_cpu_boot_state.dr68k_first_seen
#define s_probe68k_hits g_cpu_boot_state.probe68k_hits
#define s_probe68k_prev g_cpu_boot_state.probe68k_prev
static bool &g_dr_past_early_init = g_cpu_boot_state.dr_past_early_init;
static bool &s_fw_handoff_done = g_cpu_boot_state.fw_handoff_done;
static int &g_gate3_log_budget = g_cpu_boot_state.gate3_log_budget;

void ns_m18_seed_fw_handoff_block(void);
void ns_m18_cfmreg_dump_arm(void);
void ns_m18_reach_arm(void);
void ns_m18_s40_branch_arm(void);
void ns_m18_t68k_arm(void);
void a7trace_record(uint32_t r24, uint32_t a7, uint32_t bpc);
void reach_latch_record(uint32_t r24, powerpc_registers *regs, uint32_t bpc);
void t68k_trace(uint32_t r24, uint32_t bpc);
void ns_vm_postpublish_continuation_tuple(powerpc_registers *regs,
                                          uint32_t r24, uint32_t bpc);
void ns_m18_gsl_census(uint32_t block_pc, powerpc_registers *r);
void ns_m18_gsl_census_arm(void);
void ns_m18_driver_irq_census(uint32_t block_pc, powerpc_registers *r);
void ns_m18_driver_irq_census_arm(void);
void snap68k_check(uint32_t r24, uint32_t bpc);
void ns_ui_auth_service(powerpc_registers *r, uint32_t bpc);
void ns_ui_auth_observe(powerpc_registers *r);

extern int s_runtime_pc_enabled_state;
enum RuntimePCLane { RPC_NATIVE, RPC_CACHED_EXACT, RPC_UNCACHED, RPC_LANES };
void ns_runtime_pc_observe(const powerpc_registers *regs, uint32_t pc,
                           RuntimePCLane lane);

extern uint8_t s_ijit_fc_first_dispatch_seen;
void ns_ijit_fault_clock_arm(void);
void ns_ijit_fault_clock_dispatch(void);
void ns_ijit_fault_clock_fault(uint32_t fault_pc);

extern int s_ijit_owner_runtime_state;
extern NsIjit68kOwnerRuntime s_ijit_owner_runtime;
bool ns_m18_ijit_owner_armed(void);
void ns_m18_ijit_owner_pre(powerpc_registers *r, uint32_t pc, uint32_t opcode);
void ns_m18_ijit_owner_post(powerpc_registers *r, uint32_t prior, uint32_t successor);

void ns_m18_wildtrap(powerpc_registers *r);
void ns_m18_excentry(powerpc_registers *r, uint32_t ppc_pc = 0);
void ns_m18_nr_dump(powerpc_registers *r);
void ns_m18_nulltarget(powerpc_registers *r, uint32_t ppc_pc = 0);
void ns_m18_ndrv_walk_trace(powerpc_registers *r);
void ns_m18_nr_trap(powerpc_registers *r);
void ns_m18_cfm_pascal(uint32_t p, char *buf, int cap);
void ns_m18_cfm_connect(powerpc_registers *r);
void ns_m18_nr_demand_check(uint32_t r24, powerpc_registers *r, uint32_t bpc);
void ns_vm_selector_census_arm(void);
void ns_vm_selector_census_observe(powerpc_registers *r, uint32_t bpc);

extern int s_systraj_armed;
void ns_systraj_record(uint32_t r24);
uint64_t ns_loader_read_host_addr(uint32_t ea);

extern int s_nm_trace_state;
void ns_nm_trace_check(powerpc_registers *r, uint32_t bpc);
void __attribute__((noinline)) ns_dr68k_first_check(powerpc_registers *r, uint32_t bpc);
void probe68k_check(powerpc_registers *r, uint32_t bpc);
void probe68k_state(powerpc_registers *r, uint32_t bpc);

extern int s_boot_phase_68k_state;
bool ns_boot_phase_68k_armed(void);
void ns_boot_phase_68k_check(powerpc_registers *r, uint32_t bpc);

extern int s_iring_enabled;
void __attribute__((noinline)) iring_init_once(void);
static inline __attribute__((always_inline)) int iring_check_enabled(void) {
	if (__builtin_expect(s_iring_enabled < 0, false))
		iring_init_once();
	return s_iring_enabled;
}
void iring_record(powerpc_cpu *cpu, uint32_t ipc, uint32_t op);
void iring_jit_block(powerpc_cpu *cpu, uint32_t bpc, uint32_t lrval);

extern int s_seed_count;
extern int s_boot_ladder_state;
extern int s_bombpc_state;
void ns_bombpc_record(uint32_t r24, uint32_t bpc, powerpc_registers *r);
bool ns_boot_ladder_enabled(void);
void ns_boot_ladder_check_periodic(double elapsed_s);
void ns_seed_mem_check_periodic(double elapsed_s);
void ns_seed_mem_check_pc(uint32_t pc);

#endif /* __aarch64__ && USE_AARCH64_JIT */

#endif /* PPC_CPU_OBSERVERS_HPP */
