/*
 *  sheepshaver_glue_internal.h - Internal split header between sheepshaver_glue.cpp
 *                               and sheepshaver_glue_tests.cpp
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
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

#ifndef SHEEPSHAVER_GLUE_INTERNAL_H
#define SHEEPSHAVER_GLUE_INTERNAL_H

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "cpu/ppc/ppc-cpu.hpp"
#include "cpu/ppc/ppc-operations.hpp"
#include "cpu/ppc/ppc-instructions.hpp"
#include "ns_detlog.h"
#include "nk_kdp.h"
#include "emul_op.h"
#include "sigsegv.h"
#include "ramtop_band_guard.h"
#include <fenv.h>
#include <stdint.h>
#include <stdio.h>

const uint32 POWERPC_EXEC_RETURN = POWERPC_EMUL_OP | 1;

extern void ns_seed_mem_apply_immediate(void);
extern void ns_seed_mem_check_pc(uint32_t pc);
extern "C" void ns_ofci_memory_fixture_note(const char *phase, uint32 value);

class sheepshaver_cpu
	: public powerpc_cpu
{
	void init_decoder();
	void execute_sheep(uint32 opcode);
	/* One-shot producer witness for a nested Execute68k lifetime. It is set only
	 * by the exact active 0xfe41 sentinel, never inferred from execute() return.
	 * The token keeps an unrelated 0xfe41 from authenticating a host frame. */
	bool host_reentry_exec_return_witness_;
	uint64_t host_reentry_active_token_;
	/* #2871 Phase B: live 68k DR VBR captured at try_fline_emulop_bridge()
	 * entry (preserve_entry_cr=true).  Never set for native PPC SHEEP ops so
	 * execute_68k() cannot inherit an arbitrary PPC r28 as a 68k VBR. */
	bool emul_op_from_dr_68k_;
	uint32 emul_op_68k_vbr_;

public:

	// S37 instruments: public guest-PC reads (gpr/pc are protected in the base).
	uint32 ns_guest_pc_68k() const { return gpr(24); }
	uint32 ns_guest_pc_ppc() const { return pc(); }
	uint32 ns_guest_msr_ppc() { return msr_reg(); }
	uint32 ns_guest_lr_ppc() const { return lr(); }
	uint32 ns_guest_gpr(unsigned index) const { return index < 32 ? gpr(index) : 0; }
	/* #1953: NS_DETLOG's GPR hash for records made outside the interpreter handlers
	 * (ns_detlog_cpu_here).  Same FNV-1a as the in-handler sites, over the same file. */
	uint32 ns_detlog_reghash_now() const
	{
		uint32_t g[32];
		for (int i = 0; i < 32; i++)
			g[i] = gpr(i);
		return ns_detlog_reghash(g);
	}

	// Constructor
	sheepshaver_cpu();

	// C2.0 RPC: dump registers as JSON for the Inspector
	void dump_regs_json(char *buf, int bufsz) {
		int pos = 0;
		pos += snprintf(buf + pos, bufsz - pos, "{\"pc\":\"0x%08x\"", (unsigned)pc());
		pos += snprintf(buf + pos, bufsz - pos, ",\"lr\":\"0x%08x\"", (unsigned)lr());
		pos += snprintf(buf + pos, bufsz - pos, ",\"ctr\":\"0x%08x\"", (unsigned)ctr());
		pos += snprintf(buf + pos, bufsz - pos, ",\"cr\":\"0x%08x\"", (unsigned)cr().get());
		pos += snprintf(buf + pos, bufsz - pos, ",\"xer\":\"0x%08x\"", (unsigned)xer().get());
		pos += snprintf(buf + pos, bufsz - pos, ",\"gpr\":[");
		for (int i = 0; i < 32; i++) {
			if (i > 0) pos += snprintf(buf + pos, bufsz - pos, ",");
			pos += snprintf(buf + pos, bufsz - pos, "\"0x%08x\"", (unsigned)gpr(i));
		}
		pos += snprintf(buf + pos, bufsz - pos, "]}");
	}

	// Batch opcode-test helper: clear all special CPU flags between vectors so a
	// prior vector's SPCFLAG_*_EXEC_RETURN (set by the exec-return sentinel /
	// illegal handler / invalidate_cache) does not make the next execute() bail at
	// entry. spcflags() is protected on the base; expose a public reset here.
	void reset_spcflags_for_test() { spcflags().init(); }

	// Native device terminal events (Cuda POWERDOWN/RESET) and host quits arrive outside an
	// EmulOp, so expose a nonblocking CPU-loop unwind. Cleanup remains in the normal Unix
	// main-thread path after execute() returns.
	// #2975: this sets SPCFLAG_CPU_TERMINAL_UNWIND, not SPCFLAG_CPU_EXEC_RETURN.
	void request_exec_return() { spcflags().set(SPCFLAG_CPU_TERMINAL_UNWIND); }
	void request_profile_phase() { spcflags().set(SPCFLAG_CPU_PROFILE_PHASE); }
	void request_state_snapshot() { spcflags().set(SPCFLAG_CPU_STATE_SNAPSHOT); }
	void request_sfx_capsule() { spcflags().set(SPCFLAG_CPU_SFX_CAPSULE); }
	void request_clock_checkpoint() { spcflags().set(SPCFLAG_CPU_CLOCK_CHECKPOINT); }
	void request_virt_events() { spcflags().set(SPCFLAG_CPU_VIRT_EVENTS); }

	// Batch opcode-test helper: reset the trailing supervisor block (sprg/sdr1/bat/
	// srr0/srr1/sr/msr/dsisr/dar) between vectors.
	void reset_supervisor_for_test() {
		for (int i = 0; i < 4; i++) sprg_reg(i) = 0;
		sdr1_reg() = 0;
		for (int i = 0; i < 16; i++) bat_reg(i) = 0;
		srr0_reg() = 0;
		srr1_reg() = 0;
		for (int i = 0; i < 16; i++) sr_reg(i) = 0;
		set_msr_architectural(0xf072);
		dsisr_reg() = 0;
		dar_reg() = 0;
		ns_nk_identity_reset_boot(ns_nk_kdp_identity_state());
	}

	// Keep reservation and HID0 reset out of reset_supervisor_for_test():
	// configure_data_mmu_for_test() calls reset_supervisor_for_test() inside
	// xlate-stwcx clear_fault_regs() between split-block lwarx and stwcx., where
	// the lwarx reservation must remain live. Call this only between batch vectors.
	void reset_batch_reservation_hid0_for_test() {
		if (auto *r = static_cast<powerpc_registers *>(regs_for_jit())) {
			r->reserve_valid = 0;
			r->reserve_addr = 0;
			r->hid0 = 0;
		}
	}

	void set_msr_for_test(uint32 v) { set_msr_architectural(v); }
	void set_fault_registers_for_test(uint32 dsisr, uint32 dar) {
		dsisr_reg() = dsisr;
		dar_reg() = dar;
	}

	void configure_data_mmu_for_test(uint32 msr, uint32 sdr1,
	                                 unsigned sr_index, uint32 sr,
	                                 uint32 sprg0, uint32 sprg3) {
		reset_supervisor_for_test();
		sdr1_reg() = sdr1;
		if (sr_index < 16)
			sr_reg(sr_index) = sr;
		sprg_reg(0) = sprg0;
		sprg_reg(3) = sprg3;
		set_msr_architectural(msr);
	}
	void configure_instruction_mmu_for_test(
		uint32 msr, uint32 sdr1, unsigned sr_index, uint32 sr,
		uint32 sprg0, uint32 sprg3, uint32 ibat0u, uint32 ibat0l) {
		reset_supervisor_for_test();
		sdr1_reg() = sdr1;
		if (sr_index < 16)
			sr_reg(sr_index) = sr;
		sprg_reg(0) = sprg0;
		sprg_reg(3) = sprg3;
		bat_reg(0) = ibat0u;
		bat_reg(1) = ibat0l;
		set_msr_architectural(msr);
	}
	uint32 test_msr() { return msr_reg(); }
	uint32 test_dsisr() { return dsisr_reg(); }
	uint32 test_dar() { return dar_reg(); }
	uint32 test_srr0() { return srr0_reg(); }
	uint32 test_srr1() { return srr1_reg(); }
	uint32 test_sprg(unsigned i) { return i < 4 ? sprg_reg(i) : 0; }
	void initialize_native_vector_for_test() {
		for (unsigned b = 0; b < 16; ++b) {
			vr(1).b[b ^ 3u] = (uint8)(0x93u + b * 13u);
			vr(2).b[b ^ 3u] = (uint8)(0x51u + b * 7u);
		}
	}
	uint8 native_vector_byte_for_test(unsigned b, unsigned v = 2) { return vr(v).b[b ^ 3u]; }
	uint32 test_sdr1() { return sdr1_reg(); }
	uint32 test_sr(unsigned i) { return i < 16 ? sr_reg(i) : 0; }
	uint32 test_bat(unsigned i) { return i < 16 ? bat_reg(i) : 0; }

	void reset_fp_vec_for_test() {
		for (int i = 0; i < 32; i++) { fpr_dw(i) = 0; vr(i).j[0] = 0; vr(i).j[1] = 0; }
		fpscr() = 0;
		vscr().set(0);
		vrsave() = 0;
		fesetround(FE_TONEAREST);
		feclearexcept(FE_ALL_EXCEPT);
	}
	void seed_authority_preservation_for_test() {
		gpr(5) = 0x10u;
		gpr(6) = 1u;
		gpr(7) = 2u;
		gpr(8) = 0x89abcdefu;
		cr().set(0x0f123456u);
		fpr_dw(1) = 0x3ff8000000000000ull; /* 1.5 */
		fpr_dw(2) = 0x4002000000000000ull; /* 2.25 */
		for (unsigned b = 0; b < 16; ++b) {
			vr(1).b[b ^ 3u] = 0x11u;
			vr(2).b[b ^ 3u] = 0x22u;
		}
	}

	void *regs_for_jit() {
		char *base = (char *)this;
		uint32 sentinel = 0xDEADF00D;
		uint32 saved = get_register(powerpc_registers::GPR(0)).i;
		set_register(powerpc_registers::GPR(0), any_register(sentinel));
		void *result = NULL;
		for (int off = 0; off < 1024; off += 4) {
			if (*(uint32 *)(base + off) == sentinel) {
				result = base + off;
				break;
			}
		}
		set_register(powerpc_registers::GPR(0), any_register(saved));
		return result;
	}

	// CR & XER accessors
	uint32 get_cr() const		{ return cr().get(); }
	void set_cr(uint32 v)		{ cr().set(v); }
	uint32 get_xer() const		{ return xer().get(); }
	void set_xer(uint32 v)		{ xer().set(v); }

	// Execute NATIVE_OP routine
	void execute_native_op(uint32 native_op);
	static void call_execute_native_op(powerpc_cpu * cpu, uint32 native_op);

	// Execute EMUL_OP routine
	void execute_emul_op(uint32 emul_op, bool preserve_entry_cr = false);
	static void call_execute_emul_op(powerpc_cpu * cpu, uint32 emul_op);

	int try_fline_emulop_bridge();

	// Execute 68k routine
	void execute_68k(uint32 entry, M68kRegisters *r);

	// Execute ppc routine
	void execute_ppc(uint32 entry);

	void post_nested_return_interrupt(const char *site);

	void m18_systask_shim(uint32 sdr1);
	void m18_nrlib_pef_finalize();
	void m18_nrlib_run_deferred_init();
	void m18_v0213_interrupt_attach(uint32 block_pc, uint32 block_end);

	// Execute MacOS/PPC code
	uint32 execute_macos_code(uint32 tvect, int nargs, uint32 const *args);

#if PPC_ENABLE_JIT
	// Compile one instruction
	virtual int compile1(codegen_context_t & cg_context);
#endif
	// Resource manager thunk
	void get_resource(uint32 old_get_resource, bool indexed=false);
	static void call_get_resource(powerpc_cpu * cpu, uint32 old_get_resource, uint32 indexed);
	static void call_vm_hybrid_thunk_before(powerpc_cpu *cpu, uint32 indexed);
	static void call_vm_hybrid_thunk_after(powerpc_cpu *cpu);

	// Handle MacOS interrupt
	void interrupt(uint32 entry);

	bool deliver_pending_dec_exception();
	bool deliver_ext_injection_nk();

	friend sigsegv_return_t sigsegv_handler(sigsegv_info_t *sip);
};

bool exc_entry_table_apply_env_override(void);
bool exc_dec_published_enabled(void);

static constexpr uint32 wp3_fixture_native_selector = 63;
struct Wp3NestedReturnFixture {
	void (*call)(sheepshaver_cpu &, void *);
	void *context;
	bool suppress;
};
extern Wp3NestedReturnFixture *s_wp3_nested_return_fixture;

sigsegv_return_t sigsegv_handler(sigsegv_info_t *sip);

extern uint32 g_wp4_native_read_guard;
extern uint32 s_guest_vec_test_low_size;

extern RtbPlan g_rtbg_plan;
extern volatile uint32 g_rtbg_armed;
extern uint32 g_rtbg_first_trap_ea;
extern uint64 g_rtbg_traps;
void *ns_rtbg_natmem(uint32 ea);
int ns_rtbg_protect(uintptr host, size_t len, int prot);
bool ns_rtbg_arm_plan(const RtbPlan &plan);
void ns_rtbg_disarm(const char *why);

enum {
	NS_CPU_TEARDOWN_UNPUBLISHED = 1,
	NS_CPU_TEARDOWN_AFTER_DELETE = 2,
	NS_CPU_TEARDOWN_LEAKED = 3
};

void ns_cpu_install(sheepshaver_cpu *cpu);
sheepshaver_cpu *ns_cpu_create_and_install(void);
void ns_cpu_retire_and_delete(sheepshaver_cpu *cpu);
void ns_cpu_clear_plain_for_test(void);
bool ns_cpu_both_views_null_for_test(void);
bool ns_cpu_is_published_for_test(sheepshaver_cpu *expected);
bool ns_cpu_plain_is_null_for_test(void);
sheepshaver_cpu *ns_cpu_fault_snapshot_for_test(void);
bool ns_cpu_thread_is_owner_for_test(void);
unsigned long ns_cpu_thread_violations_for_test(void);
void ns_cpu_set_teardown_test_hook(void (*hook)(int point));
void ns_cpu_set_quiesce_bound_ms_for_test(unsigned ms);
unsigned ns_cpu_leaked_total_for_test(void);
unsigned ns_cpu_quiesce_last_iters_for_test(void);
unsigned ns_cpu_quiesce_last_sleeps_for_test(void);
uint64_t ns_cpu_monotonic_ms_for_test(void);

/* Test-only scope callback backed by NsCpuRefT in sheepshaver_glue.cpp so
 * ppc_cpu and s_cpu_shared stay file-static inside sheepshaver_glue.cpp. */
void ns_cpu_set_ordering_pause_hook(void (*hook)(void));
void ns_cpu_test_with_ref(bool paused_ordering,
                          void (*fn)(sheepshaver_cpu *cpu, void *ctx), void *ctx);

bool ns_run_opcode_test(void);

#endif /* SHEEPSHAVER_GLUE_INTERNAL_H */
