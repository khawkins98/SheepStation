/*
 *  ppc-cpu.hpp - PowerPC CPU definition
 *
 *  Kheperix (C) 2003-2005 Gwenole Beauchesne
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

#ifndef PPC_CPU_H
#define PPC_CPU_H

#include "basic-cpu.hpp"
#include "nvmemfun.hpp"
#include "cpu/vm.hpp"
#include "cpu/block-cache.hpp"
#include "cpu/ppc/ppc-config.hpp"
#include "cpu/ppc/ppc-bitfields.hpp"
#include "cpu/ppc/ppc-blockinfo.hpp"
#include "cpu/ppc/ppc-registers.hpp"
#if PPC_ENABLE_JIT 
#include "cpu/ppc/ppc-jit.hpp"
#endif
#include "cpu/ppc/ppc-instructions.hpp"
#include <fenv.h>
#include <vector>
#ifdef SHEEPSHAVER
#include "paged_mmu_live.h" // canonical PagedMmuEnabled declaration
#include "vector_unavailable.h"   /* #2211 pinned-site list only (exact_instruction) */
#include "vec_unavailable_nk.h"

struct ExcEntryPlan;
struct SsPpcCpuSnapshot;
#endif

class powerpc_cpu
#ifndef SHEEPSHAVER
	: public basic_cpu
#endif
{
	// NOTE: PowerPC registers structure shall be aligned on 16-byte
	// boundaries for the AltiVec registers to be used in native code
	// with aligned load/stores.
	//
	// We can't assume (offsetof(powerpc_cpu, regs) % 16) == 0 since
	// extra data could be inserted prior regs, e.g. pointer to vtable
	struct {
		powerpc_registers regs;
		uint8 pad[16];
	} _regs;

	// Make sure the calculation of the current offset makes use of
	// 'this' as this could make it simplified at compile-time
	powerpc_registers *regs_ptr() const			{ return (powerpc_registers *)((char *)&_regs.regs + (16 - (((char *)&_regs.regs - (char *)this) % 16))); }
	powerpc_registers const & regs() const		{ return *regs_ptr(); }
	powerpc_registers & regs()					{ return *regs_ptr(); }

#if PPC_PROFILE_REGS_USE
	// Registers use statistics
	// NOTE: the emulator is designed to access registers only through
	// the gpr() accessors. The number of calls to gpr() matches exactly
	// the number of register operands for an instruction.
public:
	struct register_info {
		int id;
		uint64 count;
	};
private:
	register_info *reginfo;
	void log_reg(int r) const { reginfo[r].count++; }
#else
	void log_reg(int r) const { }
#endif

protected:

	powerpc_spcflags & spcflags() { return regs().spcflags; }
	powerpc_spcflags const & spcflags() const { return regs().spcflags; }
	powerpc_cr_register & cr() { return regs().cr; }
	powerpc_cr_register const & cr() const { return regs().cr; }
	powerpc_xer_register & xer() { return regs().xer; }
	powerpc_xer_register const & xer() const { return regs().xer; }
	powerpc_vscr & vscr() { return regs().vscr; }
	powerpc_vscr const & vscr() const { return regs().vscr; }

	uint32 vrsave() const		{ return regs().vrsave; }
	uint32 & vrsave()			{ return regs().vrsave; }

	uint32 & fpscr()			{ return regs().fpscr; }
	uint32 fpscr() const		{ return regs().fpscr; }
	uint32 & lr()				{ return regs().lr; }
	uint32 lr() const			{ return regs().lr; }
	uint32 & ctr()				{ return regs().ctr; }
	uint32 ctr() const			{ return regs().ctr; }
	uint32 & pc()				{ return regs().pc; }
	uint32 pc() const			{ return regs().pc; }
	void increment_pc(int o)	{ pc() += o; }

	friend class pc_operand;
	friend class lr_operand;
	friend class ctr_operand;
	friend class cr_operand;
	template< class field > friend class xer_operand;
	template< class field > friend class fpscr_operand;

public:

	uint32 & gpr(int i)			{ log_reg(i); return regs().gpr[i]; }
	uint32 gpr(int i) const		{ log_reg(i); return regs().gpr[i]; }
	double & fpr(int i)			{ return regs().fpr[i].d; }
	double fpr(int i) const		{ return regs().fpr[i].d; }
	uint64 & fpr_dw(int i)		{ return regs().fpr[i].j; }
	uint64 fpr_dw(int i) const	{ return regs().fpr[i].j; }
	powerpc_vr & vr(int i)		{ return regs().vr[i]; }
	powerpc_vr const & vr(int i) const { return regs().vr[i]; }

protected:

	// Condition codes management
	void record_cr(int crfd, int32 value)
		{ cr().compute(crfd, value); cr().set_so(crfd, xer().get_so()); }
	void record_cr0(int32 value)
		{ record_cr(0, value); }
	void record_cr1()
		{ cr().set((cr().get() & ~CR_field<1>::mask()) | ((fpscr() >> 4) & 0x0f000000)); }
	void record_fpscr(int exceptions);
	void record_cr6(powerpc_vr const & vS, bool check_one) {
		if (check_one && (vS.j[0] == UVAL64(0xffffffffffffffff) &&
						  vS.j[1] == UVAL64(0xffffffffffffffff)))
			cr().set(6, 8);
		else if (vS.j[0] == UVAL64(0) && vS.j[1] == UVAL64(0))
			cr().set(6, 2);
		else
			cr().set(6, 0);
	}

	template< class FP >
	void fp_classify(FP x);

protected:

	// Flight recorder
	struct rec_step {
#if PPC_FLIGHT_RECORDER >= 2
		uint32 r[32];
		double fr[32];
		uint32 lr, ctr;
		uint32 cr, xer;
		uint32 fpscr;
#endif
		uint32 pc;
		uint32 opcode;
#ifdef SHEEPSHAVER
		uint32 sp;
		uint32 r24;
#endif
	};

	// Instruction formats
	enum instr_format_t {
		INVALID_form = 0,
		A_form,
		B_form,
		D_form, DS_form,
		I_form,
		M_form,
		MD_form, MDS_form,
		SC_form,
		X_form,
		XFL_form, XFX_form, XL_form, XO_form, XS_form,
		VX_form, VXR_form, VA_form,
	};

	// Control flow types
	enum control_flow_t {
		CFLOW_NORMAL		= 0,
		CFLOW_BRANCH		= 1,
		CFLOW_JUMP			= 2,
		CFLOW_TRAP			= 4,
		CFLOW_CONST_JUMP	= 8,
		CFLOW_END_BLOCK		= CFLOW_BRANCH | CFLOW_JUMP | CFLOW_TRAP
	};

	// Callbacks associated with each instruction
	typedef void (powerpc_cpu::*execute_pmf)(uint32 opcode);
	typedef nv_mem_fun1_t< void, powerpc_cpu, uint32 > execute_fn;

	// Instruction information structure
	struct instr_info_t {
		char			name[12];		// Instruction name
		execute_fn		execute;		// Semantic routine for this instruction
		uint16			mnemo;			// Mnemonic
		uint16			format;			// Instruction format (XO-form, D-form, etc.)
		uint16			opcode;			// Primary opcode
		uint16			xo;				// Extended opcode
		uint16			cflow;			// Mask of control flow information
	};

private:

	// Compile time statistics
#if PPC_PROFILE_COMPILE_TIME
	uint32 compile_count;
	clock_t compile_time;
	clock_t emul_start_time;
#endif

	// Compile blocks statistics
#if PPC_PROFILE_GENERIC_CALLS
	friend int generic_calls_compare(const void *, const void *);
	static uint32 generic_calls_count[];
#endif

	// Flight recorder data
	static const int LOG_SIZE = 32768;
#if PPC_FLIGHT_RECORDER
	rec_step log[LOG_SIZE];
	bool logging;
	int log_ptr;
	bool log_ptr_wrapped;
#else
	static const bool logging = false;
#endif
	void do_record_step(uint32 pc, uint32 opcode);
	void record_step(uint32 opcode) { do_record_step(pc(), opcode); }

	// Syscall callback must return TRUE if no error occurred
	typedef bool (*syscall_fn)(powerpc_cpu *cpu);
	syscall_fn execute_do_syscall;

	static const instr_info_t powerpc_ii_table[];
	std::vector<instr_info_t> ii_table;
	typedef uint16 ii_index_t;
	static const int II_INDEX_TABLE_SIZE = 0x20000;
	ii_index_t ii_index_table[II_INDEX_TABLE_SIZE];

	// Pack/unpack index into decode table
	uint32 make_ii_index(uint32 opcode, uint32 xo) { return opcode | (xo << 6); }
	uint32 get_ii_index(uint32 opcode) { return (opcode >> 26) | ((opcode & 0x7ff) << 6); }

	// Convert 8-bit field mask (e.g. mtcrf) to bit mask
	uint32 field2mask[256];

	// Check special CPU flags
	bool check_spcflags();
	inline bool spcflags_needs_check() const;

	// Current execute() nested level
	int execute_depth;

public:

	// M3a Task 4: execute() nesting-depth accessor for the deliverability gate
	// (depth == 1 means check_spcflags is running inside the outermost execute()).
	// Trivial public getter only — no powerpc_registers change (no JIT offset impact).
	int current_execute_depth() const { return execute_depth; }
#ifdef SHEEPSHAVER
	// Whole-machine VM snapshot capture/restore of architectural CPU registers.
	// Capture requires execute_depth == 1 and no unwind flags; restore syncs
	// architectural MSR/MMU shadows and flushes decode/JIT caches.
	bool ss_snapshot_capture_cpu(SsPpcCpuSnapshot *out) const;
	bool ss_snapshot_restore_cpu(const SsPpcCpuSnapshot *in);
	static void ss_snapshot_set_preexec_resave(bool active);
	/* #334 (two CPUs taking turns on one host thread), opcode harness only for now.
	 * swap_register_bank() exchanges the live registers with `bank`; the hook runs at the end
	 * of a turn. Contract and limits: ppc-execute.cpp. */
	typedef void (*bank_turn_hook_t)(powerpc_cpu *cpu);
	static void set_bank_turn_hook(bank_turn_hook_t hook);
	bool swap_register_bank(powerpc_registers *bank, bool flush_translations = true);
#endif
	// #2967 fixture hook (NS_TEST_JIT_FLUSH_WAKE only): run the real check_spcflags() as if at
	// execute depth `depth`, so the offline fixture can drive the wake-bit clear rule.  No
	// production caller; the depth is restored before returning.
	bool test_check_spcflags_at_depth(int depth) {
		const int saved = execute_depth; execute_depth = depth;
		const bool r = check_spcflags();
		execute_depth = saved; return r;
	}
	// #2975 fixture hook (NS_TEST_HOST_QUIT_DEPTH only): run `fn` as if `depth` execute()
	// scopes were already open, so a nested entry it makes (execute_macos_code, execute_ppc)
	// runs through the real execute() one level deeper and returns through its real depth
	// decrement.  The offline harness cannot run an EmulOp that calls back into the guest,
	// so this stands in for the outer level.  No production caller; the depth is restored.
	template <class F> void test_run_at_depth(int depth, F fn) {
		const int saved = execute_depth; execute_depth = depth;
		fn();
		execute_depth = saved;
	}
	/* #334 fixture hook (NS_TEST_BANK_SWAP only): stand in for present_exact_msr_irq(). */
	void test_set_exact_msr_poll_pending(bool pending) { wp3_exact_msr_poll_pending = pending; }

	static inline int ppc_to_native_rounding_mode(int round) {
		switch (round) {
		case 0: return FE_TONEAREST;
		case 1: return FE_TOWARDZERO;
		case 2: return FE_UPWARD;
		case 3: return FE_DOWNWARD;
		}
		return FE_TONEAREST;
	}

	// RAII host/guest FP rounding boundary guard (informed by Bill Cavalieri's
	// `sheepforce` ppc-fp-environment.hpp). Keeps host C++ (EmulOps, native ops,
	// spcflags handlers, and host return paths) in FE_TONEAREST while preserving
	// guest FPSCR[RN] across guest execution; skips fesetround when already in sync.
	struct ScopedHostFpRoundingGuard {
		struct GuestEntry {};
		const powerpc_cpu &cpu;
		const bool restore_saved;
		const int saved_host_round;

		explicit ScopedHostFpRoundingGuard(const powerpc_cpu &c)
			: cpu(c), restore_saved(false), saved_host_round(FE_TONEAREST) {
			if (fegetround() != FE_TONEAREST)
				fesetround(FE_TONEAREST);
		}

		ScopedHostFpRoundingGuard(const powerpc_cpu &c, GuestEntry)
			: cpu(c), restore_saved(true), saved_host_round(fegetround()) {
			const int guest_round = ppc_to_native_rounding_mode(FPSCR_RN_field::extract(cpu.fpscr()));
			if (saved_host_round != guest_round)
				fesetround(guest_round);
		}

		~ScopedHostFpRoundingGuard() {
			const int target = restore_saved
				? saved_host_round
				: ppc_to_native_rounding_mode(FPSCR_RN_field::extract(cpu.fpscr()));
			if (fegetround() != target)
				fesetround(target);
		}
	};

	// ALTIVECPEM Rev. 3 s3.2.3 requires AltiVec FP instructions to always use
	// round-to-nearest-even regardless of FPSCR[RN] (informed by ibraud/SheepRazor
	// by Isaac Braud, c6634928 / 0d9adb67, Tier 2 GPL-2.0-or-later, and
	// alollini/ShapeShiftShaver vec_round Tier 1/2 oracle confirmation).
	// Local adaptation: skip fegetround/fesetround when FPSCR[RN] == 0 so the
	// common round-to-nearest path has zero fenv overhead, and restore the
	// saved rounding mode on exit so subsequent scalar FP ops see FPSCR[RN].
	struct ScopedAltiVecRoundingGuard {
		const int saved_round;
		const bool changed;

		explicit ScopedAltiVecRoundingGuard(const powerpc_cpu &c)
			: saved_round(FPSCR_RN_field::extract(c.fpscr()) != 0 ? fegetround() : FE_TONEAREST),
			  changed(saved_round != FE_TONEAREST) {
			if (changed)
				fesetround(FE_TONEAREST);
		}

		~ScopedAltiVecRoundingGuard() {
			if (changed)
				fesetround(saved_round);
		}
	};

	// Initialization & finalization
	void initialize();
#ifdef SHEEPSHAVER
	powerpc_cpu();
#else
	powerpc_cpu(task_struct *parent_task);
#endif
	~powerpc_cpu();

	// Specialised memory allocation (needs to be 16-byte aligned)
	void *operator new(size_t size);
	void operator delete(void *p);

	// Handle flight recorder
#if PPC_FLIGHT_RECORDER
	bool is_logging() const { return logging; }
	void start_log();
	void stop_log();
	void dump_log(const char *filename = NULL);
#else
	bool is_logging() const { return false; }
	void start_log() { }
	void stop_log() { }
	void dump_log(const char *filename = NULL) { }
#endif

	// Dump registers
	void dump_registers();
	void dump_instruction(uint32 opcode);
	void fake_dump_registers(uint32);

	// Start emulation loop
	void execute(uint32 entry);
	void execute();
#ifdef SHEEPSHAVER
	// Fixture observation only: avoids the legacy sentinel-writing register scan.
	const powerpc_registers *ns_test_native_ab_registers() const { return &regs(); }

	// #1286 prototype, NS_VEC_GATE=1 (default off; vec_unavailable_nk.h).
	// When armed, init_decoder_entry() points every gated AltiVec decode entry
	// here and keeps the real handler in vec_gate_real[ii_index]. This one
	// wrapper is the whole MSR[VEC] check: the decode-cache and do_interpret
	// lanes call it through ii_table. Both A64 compile_one() callers compile
	// gated words natively behind one MSR test per block; when the unit is off
	// that test sends the word here through the inline interpreter bridge.
	void execute_vec_gated(uint32 opcode);
	bool vec_gate_decoder_ready() const {
		return !vec_gate_real.empty() &&
		       (!ns_vec_gate::enabled() || vec_gate_decoder_vec) &&
		       (!ns_vec_gate::fp_enabled() || vec_gate_decoder_fp);
	}
	// MSR[LE]=1 interpreter model (NS_PPC_LE_MODEL=munge; ppc-le-mode.inc,
	// docs/PPC-LE-MODE.md). do_interpret offers every LE-fetched instruction to
	// execute_le_memory() before its decoded handler; true = retired or excepted here.
	bool execute_le_memory(uint32 opcode, unsigned mnemo);
	// True when an armed FP/AltiVec unavailable gate would own this word (MSR enable
	// bit clear): the LE model then defers to the decoded (gated) handler.
	bool le_unavailable_gate_owns(uint32 opcode);
private:
	bool le_access(uint32 opcode, uint32 arch_ea, uint32 aea, unsigned width,
	               bool store, uint64 &value, bool atomic = false);
	bool le_scalar(uint32 opcode, uint32 ea, unsigned size, bool store,
	               uint64 &value, bool atomic = false);
	void deliver_alignment_interrupt(uint32 opcode, uint32 ea, const char *site);
	void le_alignment_interrupt(uint32 opcode, uint32 ea, const char *why);
	// Aligned with ii_table (one entry per decode entry) and empty unless armed.
	std::vector<execute_fn> vec_gate_real;
	bool vec_gate_decoder_vec = false;
	bool vec_gate_decoder_fp = false;
public:
#endif

#ifdef SHEEPSHAVER
	// NS_M18_COLDINIT_KDP_TRACE (default-OFF): interp-path cold-init KDP tracer.
	// Spec docs/archive/2026-06/newsheep-dr68k/2026-06-17-m1-live-kdp-task0.md §7 sub-step 1.
	void cikdp_trace_check(uint32 cur_pc);
	// NS_M18_DECODE_TRACE (default-OFF): GENERAL decode-cache PC tracer with
	// built-in always-on LIVENESS anchors (fail-loud). The NK cold-init runs in
	// the PPC_DECODE_CACHE interpreter loop (bi->di[k].execute()), invisible to
	// BOTH NS_PROBE_PC (JIT block-entry) AND the do_interpret cikdp hook — this
	// is the only probe that sees it. See ppc-cpu.cpp for the full lesson +
	// DIAGNOSTICS.md "probe blindness".
	//   dtrace_block_has_target(): cheap per-block gate for the slow per-insn loop.
	//   dtrace_probe_instr(): logs target fields / counts anchor hits at exact PC.
	bool dtrace_block_has_target(uint32 start, int size);
	void dtrace_probe_instr(uint32 cur_pc, bool isi_attempt = false);
    void dtrace_exact_observation(uint32 cur_pc, unsigned unit, uint32 opcode);
	// JIT block-entry containment hook: most NK code runs JIT-compiled, so the
	// liveness anchors fire here, not via the decode-cache path. Without this the
	// fail-loud summary would falsely warn DEAD when the instrument is fine.
	void dtrace_block_entry_check(uint32 block_start_pc);
	void dtrace_log_target(int idx, uint32 cur_pc, unsigned unit, uint32 fetched_opcode);
	void dtrace_count_anchor(uint32 cur_pc, unsigned unit);
#endif

#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	// Inline interpreter-call bridge for the AArch64 JIT: decode+execute one
	// PPC instruction via the interpreter handler (dyngen do_generic analogue).
	// Public so the extern "C" shim in ppc-cpu.cpp can reach private decode().
	void jit_interp_one(uint32 opcode, uint32 pc_val);
    // Opt-in fixture observer, including interpreter bridges inside native code.
    // A native return alone cannot prove that its PPC semantics stayed native.
    uint64_t *pragmatic_bridge_counter_for_test = nullptr;
    void set_pragmatic_bridge_counter_for_test(uint64_t *counter) {
        pragmatic_bridge_counter_for_test = counter;
    }
	// Register this cpu as the target of the inline-interpreter-call bridge.
	// execute() does this automatically; the NS_TEST_JIT harness drives the JIT
	// without going through execute() and must call this first.
	void jit_set_active();
	const void *cache_range_addr() const {
		static_assert(sizeof(uintptr) == 8 && sizeof(cache_range) == 16,
		              "cache_range LDP size");
		return &cache_range;
	}
#endif

	/* #1151 NS_M18_ATA_CALLER (read-only diagnostic).  Copies the architectural
	 * GPR file plus LR/CTR/PC out for a host-side observer.  Changes no state;
	 * public so the extern "C" shim below can reach the protected lr()/ctr(). */
	void ns_m18_arch_snapshot(uint32 *gprs_out, uint32 *lr_out,
	                          uint32 *ctr_out, uint32 *pc_out) const;

	// Interrupts handling
	uint32 trigger_interrupt();
	
	// Set VALUE to register ID
	void set_register(int id, any_register const & value);

	// Get register ID
	any_register get_register(int id);

	// SPRG0-3 direct accessor (public: host-side supervisor-environment setup, e.g. Trampoline
	// emulation in init_emul_ppc). i in [0,3].
	uint32 & sprg_reg(int i) { return regs().sprg[i]; }
	uint32 & sdr1_reg() { return regs().sdr1; }
	uint32 & bat_reg(int i) { return regs().bat[i]; }
	uint32 & srr0_reg() { return regs().srr0; }
	uint32 & srr1_reg() { return regs().srr1; }
	uint32 & sr_reg(int i) { return regs().sr[i]; }   // Wave 0
	uint32 & msr_reg() { return regs().msr; }          // Wave 0
	/* Architectural MSR writes must also update the live MMU shadow. Keeping
	 * that invariant here prevents exception entry from leaving later address
	 * translation with stale IR/DR state. */
	void set_msr_architectural(uint32 value, const char *caller = __builtin_FUNCTION());
#ifdef SHEEPSHAVER
	void apply_exception_entry(const ExcEntryPlan &plan, const char *srr_kind = nullptr,
	                           const char *srr_site = nullptr);
	/* #3117 WP4 step 4 (NS_WP4_PROGRAM_EXC, default off): enter the live NanoKernel
	 * program vector for an illegal or privileged cause. False = not delivered; the
	 * caller then runs its old lenient behaviour. See ns_wp4_program_exc.h. */
	bool wp4_program_exception(uint32 opcode, int cause);
	/* #3599: G3/750 has no AltiVec unit; AltiVec opcodes deliver 0x700 PROGRAM
	 * illegal-instruction via the live NK vector without logging generic illegals. */
	bool deliver_g3_altivec_program_exception(uint32 opcode);
	/* Foreign supervisor realm (guest_vec_route.h, NS_EXC_GUEST_VECTORS): true when SPRG0
	 * differs from the established KDP outside relocation and the gate is on. Then the caller
	 * delivers with guest_vector_enter() instead of any NanoKernel route. */
	bool guest_vector_foreign();
	/* Enter physical `vec` with the caller's ExcEnter transition `arch` (pc ignored) after
	 * the stub check (a refusal fail-stops). No SPRG1/2, r1 or LR writes. */
	void guest_vector_enter(uint32 vec, const ExcTransition &arch, const char *site);
	/* The same stub check, returning `arch` re-pointed at the physical vector without
	 * applying it, for a caller that applies its own plan (DAR/DSISR). */
	ExcTransition guest_vector_route(uint32 vec, const ExcTransition &arch, const char *site);

	// #323 MPC7400 Thermal Assist Unit (TAU, default-off via MachineConfig).
	void tau_reset();
	void tau_update();
	uint32 tau_read_thrm(int idx);
	void tau_write_thrm(int idx, uint32 val);
	void tau_write_thrm3(uint32 val);
	bool tau_async_pending();
	void deliver_thermal_interrupt();
#endif
	uint32 & dsisr_reg() { return regs().dsisr; }
	uint32 & dar_reg() { return regs().dar; }

	// Set syscall callback
	void set_syscall_callback(syscall_fn fn) { execute_do_syscall = fn; }

	// Caches invalidation
	void invalidate_cache();
	void invalidate_cache_range(uintptr start, uintptr end);
	void invalidate_cache_range(uintptr start, uintptr end,
	                           uint32 source_pc, uint32 source_kind);
private:
#ifdef SHEEPSHAVER
	bool wp3_line_exact_irq_boundary() const;
	enum class MsrIrqSite { mtmsr, rfi };
	bool represent_msr_irq(uint32 old_msr, uint32 new_msr, MsrIrqSite site);
	void present_exact_msr_irq();
	bool wp3_exact_msr_poll_pending = false;
#endif
	struct { uintptr start, end; } cache_range;

protected:

	// Init decoder with one instruction info
	void init_decoder_entry(const instr_info_t * ii);

#if PPC_ENABLE_JIT
	// Dynamic translation engine
	struct codegen_context_t {
		powerpc_dyngen &	codegen;
		uint32				entry_point;
		uint32				pc;
		uint32				opcode;
		const instr_info_t *instr_info;
		bool				done_compile;

		codegen_context_t(powerpc_dyngen & codegen_init)
			: codegen(codegen_init)
			{ }
	};

	// Compile one opcode, returns any of the following status
	enum {
		COMPILE_FAILURE,		// no translation available, call interpreter
		COMPILE_CODE_OK,		// generated code, control flow fall through
		COMPILE_EPILOGUE_OK		// generated code, including basic block epilogue
	};
	virtual int compile1(codegen_context_t & cg_context) { return COMPILE_FAILURE; }

	bool use_jit;
public:
	void enable_jit(uint32 cache_size = 0);
#endif

private:

	// Initializers & destructors
	void init_flight_recorder();
	void init_registers();
	void init_decoder();
	void init_decode_cache();
	void kill_decode_cache();

	// Get instruction info for opcode
	const instr_info_t *decode(uint32 opcode) {
		return &ii_table[ii_index_table[get_ii_index(opcode)]];
	}

	// Block lookup table
	typedef powerpc_block_info block_info;
	block_cache< block_info, lazy_allocator > my_block_cache;
#ifdef SHEEPSHAVER
	/* #1621 S3 (NS_M18_XLATE): the decode cache's translation check (ppc-cpu.cpp). */
	int ns_xlate_dcache_gate(block_info *bi, uint8 *mode, uint32 *pa);
#endif

#if PPC_DECODE_CACHE
	// Decode Cache
	static const uint32 DECODE_CACHE_MAX_ENTRIES = 32768;
	static const uint32 DECODE_CACHE_SIZE = DECODE_CACHE_MAX_ENTRIES * sizeof(block_info::decode_info);
	block_info::decode_info * decode_cache;
	block_info::decode_info * decode_cache_p;
	block_info::decode_info * decode_cache_end_p;
#endif

#if PPC_ENABLE_JIT
	// Dynamic translation engine
	friend class powerpc_dyngen_helper;
	friend class powerpc_dyngen;
	friend class powerpc_jit;
	powerpc_jit codegen;
	block_info *compile_block(uint32 entry);
	static void call_do_record_step(powerpc_cpu * cpu, uint32 pc, uint32 opcode);
#if DYNGEN_DIRECT_BLOCK_CHAINING
	void *compile_chain_block(block_info *sbi);
	static void * call_compile_chain_block(powerpc_cpu * the_cpu, block_info *sbi);
#endif
#endif

	// Semantic action templates
	template< bool SB, bool OE >
	uint32 do_execute_divide(uint32, uint32);
	template< bool EX, bool CA, bool OE >
	uint32 do_execute_addition(uint32, uint32);
	template< bool CA, bool OE >
	uint32 do_execute_subtract(uint32, uint32);
	template< bool OE >
	uint32 do_execute_subtract_extended(uint32, uint32);

	// Instruction handlers
	void execute_nop(uint32 opcode);
	void execute_illegal(uint32 opcode);
	static void call_execute_illegal(powerpc_cpu * cpu, uint32 opcode);
	template< class RA, class RB, class RC, class CA, class OE, class Rc >
	void execute_addition(uint32 opcode);
	template< class OP, class RD, class RA, class RB, class RC, class OE, class Rc >
	void execute_generic_arith(uint32 opcode);
	template< class PC, class BO, class DP, class AA, class LK >
	void execute_branch(uint32 opcode);
	template< class RB, typename CT >
	void execute_compare(uint32 opcode);
	template< class OP >
	void execute_cr_op(uint32 opcode);
	template< bool SB, class OE, class Rc >
	void execute_divide(uint32 opcode);
	template< class FP, class OP, class RD, class RA, class RB, class RC, class Rc, bool FPSCR >
	void execute_fp_arith(uint32 opcode);
 	template< class OP, class RA, class RB, bool LD, int SZ, bool UP, bool RX >
	void execute_loadstore(uint32 opcode);
	template< class RA, class DP, bool LD >
	void execute_loadstore_multiple(uint32 opcode);
	template< class RA, bool IM, class NB >
	void execute_load_string(uint32 opcode);
	template< class RA, bool IM, class NB >
	void execute_store_string(uint32 opcode);
	template< class RA >
	void execute_lwarx(uint32 opcode);
	template< class RA >
	void execute_stwcx(uint32 opcode);
	void execute_mcrf(uint32 opcode);
	void execute_mcrfs(uint32 opcode);
	void execute_mcrxr(uint32 opcode);
	void execute_mtcrf(uint32 opcode);
	template< class FM, class RB, class Rc >
	void execute_mtfsf(uint32 opcode);
	template< class RB, class Rc >
	void execute_mtfsfi(uint32 opcode);
	template< class RB, class Rc >
	void execute_mtfsb(uint32 opcode);
	template< bool HI, bool SB, class OE, class Rc >
	void execute_multiply(uint32 opcode);
	template< class Rc >
	void execute_mffs(uint32 opcode);
	void execute_mfmsr(uint32 opcode);
	void execute_mtmsr(uint32 opcode);   // Wave 0: SR/MSR stored state
	void execute_mtsr(uint32 opcode);
	void execute_mtsrin(uint32 opcode);
	void execute_mfsr(uint32 opcode);
	void execute_mfsrin(uint32 opcode);
	/* #1621 S3: TLB management.  Unarmed (NS_M18_XLATE unset) each one is exactly
	 * execute_illegal(opcode), the route these opcodes took while undecoded. */
	void execute_tlbie(uint32 opcode);
	void execute_tlbia(uint32 opcode);
	void execute_tlbsync(uint32 opcode);
	template< class SPR >
	void execute_mfspr(uint32 opcode);
	template< class TBR >
	void execute_mftbr(uint32 opcode);
	template< class SPR >
	void execute_mtspr(uint32 opcode);
	template< class SH, class MA, class Rc >
	void execute_rlwimi(uint32 opcode);
	template< class OP, class RD, class RA, class SH, class SO, class CA, class Rc >
	void execute_shift(uint32 opcode);
	void execute_syscall(uint32 opcode);
	template< bool OC >
	void execute_fp_compare(uint32 opcode);
	template< class RA, class RB, bool LD, bool DB, bool UP, bool INTEGER_WORD = false >
	void execute_fp_loadstore(uint32 opcode);
	template< class RN, class Rc >
	void execute_fp_int_convert(uint32 opcode);
	template< class Rc >
	void execute_fp_round(uint32 opcode);
	template< class RA, class RB >
	void execute_icbi(uint32 opcode);
	void execute_isync(uint32 opcode);
	void execute_rfi(uint32 opcode);
	void execute_invalidate_cache_range();
	void execute_invalidate_cache_range(uint32 source_pc, uint32 source_kind);
	static void call_execute_invalidate_cache_range(powerpc_cpu * cpu);
	template< class RA, class RB >
	void execute_dcbz(uint32 opcode);
	template< bool SL >
	void execute_vector_load_for_shift(uint32 opcode);
	template< class VD, class RA, class RB >
	void execute_vector_load(uint32 opcode);
	template< class VS, class RA, class RB >
	void execute_vector_store(uint32 opcode);
	void execute_mfvscr(uint32 opcode);
	void execute_mtvscr(uint32 opcode);
	void execute_vaddfp(uint32 opcode);
	void execute_vsubfp(uint32 opcode);
	void execute_vmaddfp(uint32 opcode);
	void execute_vnmsubfp(uint32 opcode);
	void execute_vmaxfp(uint32 opcode);
	void execute_vminfp(uint32 opcode);
	void execute_vrefp(uint32 opcode);
	void execute_vrsqrtefp(uint32 opcode);
	void execute_vlogefp(uint32 opcode);
	void execute_vcfsx(uint32 opcode);
	void execute_vcfux(uint32 opcode);
	template< class OP, int C1 >
	void execute_vector_fp_compare(uint32 opcode);
	template< class OP >
	void execute_vector_explog(uint32 opcode);
	template< class OP >
	void execute_vector_directional_round(uint32 opcode);
	template< class OP, class VD, class VA, class VB, class VC, class Rc, int C1 >
	void execute_vector_arith(uint32 opcode);
	template< class OP, class VD, class VA, class VB, class VC >
	void execute_vector_arith_mixed(uint32 opcode);
	template< int ODD, class OP, class VD, class VA, class VB, class VC >
	void execute_vector_arith_odd(uint32 opcode);
	template< class VD, class VA, class VB, int LO >
	void execute_vector_merge(uint32 opcode);
	template< class VD, class VA, class VB >
	void execute_vector_pack(uint32 opcode);
	void execute_vector_pack_pixel(uint32 opcode);
	template< int LO >
	void execute_vector_unpack_pixel(uint32 opcode);
	template< int LO, class VD, class VA >
	void execute_vector_unpack(uint32 opcode);
	void execute_vector_permute(uint32 opcode);
	template< int SD >
	void execute_vector_shift(uint32 opcode);
	template< int SD, class VD, class VA, class VB, class SH >
	void execute_vector_shift_octet(uint32 opcode);
	template< class OP, class VD, class VB, bool IM >
	void execute_vector_splat(uint32 opcode);
	template< int SZ, class VD, class VA, class VB >
	void execute_vector_sum(uint32 opcode);

	// Specialized instruction decoders
	template< class RA, class RB, class RC, class CA >
	execute_fn decode_addition(uint32 opcode);
	template< class RA, class RS >
	execute_fn decode_rlwinm(uint32 opcode);
};


/**
 *	Interrupts handling
 **/

inline uint32 powerpc_cpu::trigger_interrupt()
{
#if PPC_CHECK_INTERRUPTS
	return spcflags().set(SPCFLAG_CPU_TRIGGER_INTERRUPT);
#else
	return 0;
#endif
}

#ifdef SHEEPSHAVER
extern void HandleInterrupt(powerpc_registers *r);
/* M3a Task 4: real DEC exception delivery hook (sheepshaver_glue.cpp).
 * Called from check_spcflags' HANDLE arm on the newworld profile, BEFORE the
 * legacy HandleInterrupt path. Returns true iff a pending DEC exception was
 * delivered in place (live regs mutated; the dispatcher re-derives from pc()).
 * Returns false when nothing is pending or delivery was deferred (EE off /
 * execute_depth > 1) — the caller then falls through to the legacy path. */
extern bool SheepExcDeliverPending(void);
/* NS_M18 S3 (Operation NewSheep) T2: the host->NK EXT-injection shim
 * (LOAD-BEARING). Called from check_spcflags' HANDLE arm on the newworld profile
 * UNDER NkSupervisorEnabled() (default OFF), BEFORE the legacy
 * SheepExcDeliverPending() path. Polls the KEPT host-IRQ pending flag, resolves
 * the NK's real EXT vector from the live KDP table (KDP+0x374), and injects via
 * ExcEnter(EXC_EXTERNAL) re-pointed at the NK vector (NOT g_exc_entry_table).
 * Returns true iff an EXT was injected; false when nothing pending, deferred, or
 * the vector is unresolved (install not run — EXPECTED pre-S2b). Inert at
 * default OFF (never called paravirtual or gated-OFF newworld). */
extern bool SheepExcDeliverExtInjection(void);
extern bool SheepExcDeliverDecInjection(void);   // NS_M18 S3: DEC-only delivery (current SPRG3 + 0x24)
/* #888: apply an ARM/FREEZE postmortem request while all architectural state
 * belongs to the emulation thread. The callback only observes the supplied
 * register image; it never changes guest state. */
extern void SheepSfxCapsuleApplyPending(const powerpc_registers &regs);
/* NS_M18 S3 (Operation NewSheep) master gate (defined in ppc-cpu.cpp). True iff
 * NS_M18_NK_SUPERVISOR is set AND MachineProfileIsNewWorld(); resolved ONCE at
 * boot (default OFF => false). Consumers OUTSIDE the CPU TU (sheepshaver_glue.cpp
 * T3 retirement) call this; the pure machine/ modules (virt_clock/event_sched)
 * stay gate-symbol-free (their standalone unit tests don't link ppc-cpu.o) and
 * are yielded via setters the gated glue path flips. */
extern bool NkSupervisorEnabled(void);
/* M3a Task 4 telemetry: out[0]=delivered_dec, out[1]=deferred_ee, out[2]=deferred_depth.
 * M6a W2: out[3]=deferred_native (DEC fence during MixedMode native excursions).
 * NK-syscall-surface Task A: out[4]=delivered_sc (plan rev 2 P-M4).
 * FE1F-service-surface Task A: out[5]=delivered_program (the 6th exc= field).
 * Wave-2 W2-3: out[6]=delivered_ext (7th field, appended LAST; emitters print
 * it only when SheepExcExtConfigured() so gated-off tuples stay byte-identical). */
extern "C" void SheepExcStats(uint64_t out[7]);
/* Wave-2 W2-3: the level-held EXC_EXTERNAL source (the OpenPIC output flag,
 * single-copy-atomic — sheepshaver_glue.cpp owns it; main_unix's PIC output
 * callback writes it via SheepExcExtSetPending + kicks the CPU thread on the
 * assert edge, rev 2 F5). SheepExcExtPending: lock-free sample for the
 * delivery hook + the EE-edge re-raise sites. SheepExcExtConfigured: gates
 * the exc= tuple's 7th field (set once at PIC bring-up / harness knob). */
extern "C" int SheepExcExtPending(void);
/* #2067 NS_NESTED_STUCK_MS watchdog, defined in sheepshaver_glue.cpp
 * (decision: ns_nested_stuck.h); powerpc_cpu::execute() records nested levels. */
extern uint32_t ns_nested_stuck_ms;
void ns_nested_stuck_enter(int new_depth, uint32 caller_pc, uint32 entry_pc, uint32 r24);
extern "C" int SheepExcExtConfigured(void);
extern "C" void SheepExcExtSetPending(int asserted);
extern "C" void SheepExcExtConfigure(void);
/* M7 Task A (interrupt-injection): the HOST interrupt source — a dedicated
 * deliver-once-per-assert-edge typed receipt beside the PIC level (THIRD
 * semantics; C1 level-held stays PIC-only). The device thread publishes a
 * monotonic receipt and only the CPU thread may consume that exact generation
 * after applying the architectural entry; host_ext_input.cpp owns the atomics.
 * main_unix's SetInterruptFlag newworld arm asserts it (Assert returns 1 on a
 * true 0->1 edge — the caller kicks on exactly those), ClearInterruptFlag
 * retires it when InterruptFlags reaches 0, and the delivery hook consumes it
 * at EXT delivery. Configure() also configures the EXT seam (7th exc= field).
 * FormatStats returns 0 unless enabled — gated-off output byte-identical. */
extern "C" int SheepExcHostIrqPending(void);
// Source presence only. The tick retry and vector delivery have their own gates.
bool ExcAsyncPending();
extern "C" int SheepExcHostIrqEnabled(void);
extern "C" int SheepExcHostIrqAssert(void);
extern "C" void SheepExcHostIrqDeassert(void);
extern "C" void SheepExcHostIrqConfigure(void);
extern "C" int SheepExcHostIrqFormatStats(char *buf, int len);
/* NK-syscall-surface Task A: the sc-side vector-stub shim (sheepshaver_glue.cpp).
 * Called from execute_syscall's newworld arm when the syscall entry is RESOLVED,
 * before the architectural transition is applied (the DEC-shim seam precedent —
 * MACHINE-LAYER-PLAN §2d keeps powerpc_cpu honest). Architectural effect is
 * exactly two SPR writes (SPRG1:=caller r1, SPRG2:=caller LR — the real 0xC00
 * vector stub's postconditions, Q-S2); selector_r0 is telemetry only.
 * resolved_entry (#1252): the ACTUAL vector this delivery used (the caller's
 * ExcTransition.pc — g_exc_entry_table.syscall_entry under the legacy path,
 * or the live KDP-resolved vector under NkSupervisorEnabled()); the shim only
 * logs it, it does not re-resolve or consult g_exc_entry_table itself. */
extern "C" void SheepExcSyscallShim(uint32 caller_r1, uint32 caller_lr, uint32 selector_r0,
                                    uint32 resolved_entry);
/* FE1F-service-surface Task A: the 0x700-side vector-stub shim (sheepshaver_glue.cpp)
 * — the sc-shim's sibling. Called from execute_illegal's newworld trap arm when the
 * program entry is RESOLVED, before the transition is applied. Architectural effect
 * is exactly the same two SPR writes (SPRG1:=caller r1, SPRG2:=caller LR — the 0x700
 * handler's save helper 0x50313d40 consumes both, [STATIC] raw==patched);
 * trap_word/srr0 are telemetry (slot-id decode + the relocated Task-T slot-15
 * exhaustion diagnostic). resolved_entry (#1252): the ACTUAL vector this delivery
 * used (the caller's ExcTransition.pc), same caveat as the sc shim above — under
 * NkSupervisorEnabled() this is the live KDP-resolved vector, NOT the NULLED
 * g_exc_entry_table.program_entry field. */
extern "C" void SheepExcProgramShim(uint32 caller_r1, uint32 caller_lr,
                                    uint32 trap_word, uint32 srr0,
                                    uint32 resolved_entry);
extern "C" bool SheepExcProgramTrapLatched(uint32 caller_r1, uint32 trap_word,
                                           uint32 srr0, uint32 sdr1,
                                           uint32 *out_vec);
/* NS_M18 S3-impl T4 (Operation NewSheep): the sc/program LIVE-vector resolvers
 * (sheepshaver_glue.cpp) are declared in exc_core.h (the ExcTransition home), which
 * ppc-execute.cpp includes alongside this header. */
#endif

#endif /* PPC_CPU_H */
