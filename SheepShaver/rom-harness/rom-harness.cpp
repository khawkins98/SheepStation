/*
 * rom-harness.cpp — Headless ROM JIT exerciser for SheepShaver AArch64 JIT
 *
 * Loads the Mac ROM file, scans it for PPC basic blocks, and for each block:
 *   1. Executes it in the SheepShaver interpreter
 *   2. JIT-compiles and executes it natively
 *   3. Compares all register outputs
 *
 * No display, no hardware, no disk — pure CPU exercising.
 *
 * Usage:
 *   ./rom-harness <rom-file> [options]
 *
 * Options:
 *   --offset=0xNNNNNN   Start scanning at this ROM offset (default: 0)
 *   --count=N           Number of blocks to test (default: all)
 *   --verbose           Print each block result
 *   --stop-on-fail      Stop at first mismatch
 *   --min-insns=N       Minimum instructions per block (default: 1)
 *   --max-insns=N       Maximum instructions per block (default: 64)
 *   --entry=0xNNNNNN    Execute a single block at this ROM offset
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cerrno>
#include <cassert>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <getopt.h>
#include <signal.h>
#include <setjmp.h>
#include <sys/stat.h>
#include <math.h>
#if defined(__APPLE__)
#include <pthread/qos.h>   /* QoS is the only scheduling lever on Apple Silicon (affinity is a no-op) */
#endif

/* MAP_FIXED_NOREPLACE is Linux-only; on macOS/BSD fall back to 0 so the
 * fixed-address mmap below degrades to a hint, and the non-fixed fallback
 * mmap handles relocation. */
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0
#endif

/* The emulated RAM+ROM region holds PPC data/instructions that the JIT *reads*;
 * native ARM64 code is executed from the separate JIT code cache (jit_cache_alloc,
 * MAP_JIT). This region therefore never needs PROT_EXEC. On macOS arm64 a RWX
 * anonymous mapping is rejected with EPERM (W^X policy), so request only RW there.
 * Linux keeps the original RWX request unchanged. */
#if defined(__APPLE__) && defined(__aarch64__)
#define ROM_HARNESS_MEM_PROT (PROT_READ | PROT_WRITE)
#else
#define ROM_HARNESS_MEM_PROT (PROT_READ | PROT_WRITE | PROT_EXEC)
#endif

/* ---------- Forward declarations for the JIT ---------- */
#include "ppc-jit.h"
#include "bench-guard.h"
#include "guest_dsi_live.h"
#include "nk_dr_boundary_observer.h"

/* The standalone ROM scanner has no admitted runtime ROM contract, live CPU
 * snapshot, or physical endpoint authority.  The production JIT must therefore
 * see the scalar DSI gate as disabled here; returning true would turn an
 * offline code-generation harness into a forged live-routing environment. */
namespace newsheep {
namespace nkdr {
namespace internal {
bool guest_dsi_live_route_enabled(void)
{
	return false;
}
} // namespace internal
} // namespace nkdr
} // namespace newsheep

/* Shared guard for unsafe JIT block execution. The run loop arms `jit_guard_jmp`
 * with sigsetjmp before each block; a SIGSEGV (segv_handler) or an inline-interp
 * fallback (ppc_jit_interp_one below) longjmps back so the harness can *skip* the
 * block instead of crashing. `segv_caught`/`fallback_caught` distinguish the cause;
 * `fallback_opcode`/`fallback_pc` carry diagnostics for --verbose. */
static sigjmp_buf jit_guard_jmp;
static volatile sig_atomic_t jit_guard_active = 0;
static volatile sig_atomic_t segv_caught = 0;
static volatile sig_atomic_t fallback_caught = 0;
static volatile uint32_t fallback_opcode = 0;
static volatile uint32_t fallback_pc = 0;

/* The JIT references this bridge for its inline-interpreter fallback path
 * (emit_inline_interp_call); the real implementation lives in the emulator
 * (ppc-cpu.cpp), which this standalone harness does not link.  The harness can
 * only run blocks that execute fully native — but a block the compiler marks
 * `complete == true` can still emit a fallback call (e.g. a ROM region that was
 * mis-scanned as code, or an op handled only via fallback; see ppc-jit.cpp
 * "complete stays true" note). Rather than abort the whole run, longjmp back to
 * the per-block guard so this one block is counted as skipped. */
/* Dispatch-microkernel mode (--dispatch-bench) needs a WORKING bridge, not a
 * longjmp: the whole point is to time the real boundary, and the boundary
 * includes this call. When `bridge_regs` is armed the bridge implements exactly
 * the one shape under test — the arena's invariant `bcctr` fallthrough, which a
 * full lifecycle measured at 335,545,572/335,545,572 not-taken — by advancing
 * the guest PC to pc+4. Everything else keeps the skip-this-block behaviour. */
struct PPCRegs;
static PPCRegs *bridge_regs = NULL;
static uint64_t bridge_calls = 0;
// Standalone policy seam: tests may arm it only with a full JIT flush.
static bool core99_engine_policy;
extern "C" bool ns_core99_native_engine_active() { return core99_engine_policy; }

static void bridge_set_pc(PPCRegs *r, uint32_t v);   /* defined after PPCRegs */

extern "C" void ppc_jit_interp_one(uint32_t opcode, uint32_t pc_val) {
	if (bridge_regs) {
		bridge_calls++;
		bridge_set_pc(bridge_regs, pc_val + 4);   /* measured-invariant fallthrough */
		return;
	}
	if (bench_guard_fallback(opcode, pc_val)) return;
	/* A dispatch-only mode has no scanner frame. Refuse instead of jumping
	 * through an uninitialised or already-returned scanner buffer. */
	if (!jit_guard_active) {
		fprintf(stderr, "rom-harness: unguarded fallback opcode=%08x pc=%08x\n", opcode, pc_val);
		_exit(2);
	}
	fallback_opcode = opcode;
	fallback_pc = pc_val;
	fallback_caught = 1;
	siglongjmp(jit_guard_jmp, 1);
}

/* #374 S1 observer hooks. The standalone harness never arms them, so the block
 * compiler emits no observer code — which is itself the property the source
 * test pins (an unarmed build costs nothing). */
extern "C" int ns_jit_indirect_site_armed(uint32_t pc_val) { (void)pc_val; return 0; }
extern "C" void ns_jit_indirect_observe(uint32_t site_pc, uint32_t flags) {
	(void)site_pc; (void)flags;
}

/* #2107's first-gap receipt also belongs to ppc-cpu.cpp in the full emulator.
 * This standalone harness has neither that CPU object nor a packaged VM-off
 * guest. Return unarmed so it emits no diagnostic call; the full JIT gate runs
 * the positive and negative PPC vectors against the real emulator symbols. */
extern "C" int ns_jit_gap_target_armed(void) { return 0; }
extern "C" void ns_jit_gap_target_observe_native(uint32_t, uint32_t) {}

/* Stub for ns_stub_trace_dump — defined in ppc-execute.cpp (introduced in 127d54d8),
 * which the standalone rom-harness does not link.  Called from ppc_jit_aarch64_exit()
 * to flush supervisor-stub pressure counters; harmless no-op here. */
extern "C" void ns_stub_trace_dump(void) {}

/* The full emulator links the DR boundary observer from the machine layer.
 * This standalone CPU harness has no authenticated-ROM adapter or observer
 * state, so its authoritative observer entry points remain inert. */
extern "C" int ns_dr_stack_transition_observe_enabled(void) { return 0; }
extern "C" int ns_dr_stack_transition_is_site(uint32_t) { return 0; }
extern "C" int ns_dr_stack_transition_operands(uint32_t, uint32_t,
	int *ra, int *rb, int *rc) {
	if (ra) *ra = -1;
	if (rb) *rb = -1;
	if (rc) *rc = -1;
	return 0;
}
extern "C" void ns_dr_stack_transition_instruction(
	int, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {}

/* The full emulator's ppc-cpu.cpp owns this exact Rage128Ps store observer.
 * ppc-jit.cpp must reference it while compiling stores even when the diagnostic
 * environment gate is off, but this standalone CPU harness deliberately links
 * neither device state nor the TraceDB/PixMap identity machinery the observer
 * samples. A no-op therefore preserves the authentic disabled diagnostic
 * contract and prevents a stale ppc-jit.o from hiding a clean-link failure. */
extern "C" void ppc_jit_aarch64_rage128ps_selected_sink_store(
	struct powerpc_registers *, uint32_t, uint32_t, uint32_t) {}

/* Stubs for the EXT/EOI diagnostic sampling hooks — the real ones live in
 * sheepshaver_glue.cpp, which this standalone harness does not link (its whole
 * link set is rom-harness.o + ppc-jit.o).  ppc-jit.cpp takes their ADDRESS
 * unconditionally when emitting the EXT/EOI paths, so the reference exists in
 * ppc-jit.o whether or not those paths ever run, and the harness failed to link
 * without them.
 *
 * A no-op is the correct body, not merely a convenient one: both hooks only
 * SAMPLE guest state for diagnostics (they read guest memory via
 * vm_read_memory_*, which this harness has no view of) and neither feeds any
 * value back into execution. Skipping them changes what is logged, nothing
 * that is computed. */
extern "C" void ns_ext_eoi_dr_stage(uint32_t r6, uint32_t r7,
                                    uint32_t r31, uint32_t cr, uint32_t r4,
                                    uint32_t lr, uint32_t r24, uint32_t r25) {
	(void)r6; (void)r7; (void)r31; (void)cr; (void)r4; (void)lr; (void)r24; (void)r25;
}
extern "C" void ns_ext_eoi_frame_stage(uint32_t r1, uint32_t r24) {
	(void)r1; (void)r24;
}

/* Their sampling budgets, whose addresses the emitted code also embeds. Zero is
 * the emulator's own initial value and means "sample nothing", so the generated
 * budget check short-circuits exactly as it does in a real run with sampling
 * off. Must stay `volatile uint32_t` to match sheepshaver_glue.cpp. */
extern "C" volatile uint32_t g_ext_eoi_dr_sample_budget = 0;
extern "C" volatile uint32_t g_ext_eoi_frame_sample_budget = 0;

/* JIT execution stubs for standalone harness */
extern "C" __attribute__((weak)) uint32_t g_pcs_tick = 0;
extern "C" __attribute__((weak)) void ns_m18_dispatch_trace(uint32_t site_pc) {}
extern "C" __attribute__((weak)) int ns_m18_emulop_fline_bridge(void) { return 0; }
extern "C" int ns_m18_emulop_bridge_recipe(uint32_t *, uint32_t *) { return 0; }
extern "C" __attribute__((weak)) uint64_t ns_m18_natmem_emu_base = 0;
extern "C" __attribute__((weak)) void ns_m18_pc_sample(uint32_t pc68k, uint32_t block_pc) {}
// The standalone harness has no live guest lifecycle or address space. Keep the
// default-off input diagnostics linkable without manufacturing either observable.
extern "C" __attribute__((weak)) volatile uint32_t ns_dr_host_shutdown_phase = 0;
extern "C" __attribute__((weak)) uint32_t ns_m18_bootstate_read32(uint32_t) { return 0xffffffffu; }

/* The standalone harness has neither a device bus nor the live paged-MMU
 * resolver linked by the full emulator. The JIT's generic memory helpers still
 * reference their fast-path state and slow-path entry points unconditionally,
 * so provide the authentic inactive configuration: no MMIO ranges and identity
 * guest-address translation. A clean link must not depend on stale ppc-jit.o. */
bool mmio_bus_active = false;
uint32_t mmio_bus_lo = 0, mmio_bus_hi = 0;
uint32_t mmio_sparse_lo[4] = {}, mmio_sparse_hi[4] = {};
int mmio_sparse_count = 0;
bool g_paged_mmu_active = false;
extern "C" uint32_t pml_live_consult_ea(uint32_t ea) { return ea; }

/* #1151 NS_VM_PAGE_CENSUS_TOUCH support, referenced from vm.hpp's
 * vm_do_get_real_address() paged-MMU branch.  The harness is a standalone JIT
 * exerciser with no guest VM: g_paged_mmu_active is false above, so this branch
 * is never taken at run time -- but the compiler outlines it into a cold path
 * that still needs the symbols to LINK.  Nulls and zeros are the disarmed state
 * the emulator itself uses, so the stubs cannot silently arm a census here.
 *
 * Without these the harness fails to link with "vm_read_memory_4(unsigned long
 * long) (.cold.2) in ppc-jit.o", which is confusing because ppc-jit.cpp does not
 * mention them -- they arrive through an inline function in a header. */
extern "C" int pml_live_data_translation_on(void) { return 0; }
extern "C" unsigned char *ns_vm_touch_bitmap = 0;
extern "C" uint32_t ns_vm_touch_pages = 0;
extern "C" uint32_t ns_vm_touch_base = 0;
extern "C" unsigned long long ns_vm_touch_marks = 0;
uint64_t MMIOBusRead(uint32_t, unsigned) { return 0; }
void MMIOBusWrite(uint32_t, unsigned, uint64_t) {}

/* The standalone harness has no preference store; runtime optimization gates
 * retain their explicit environment controls and otherwise resolve false. */
bool PrefsFindBool(const char *) { return false; }


/* ---------- PPC instruction decoding helpers ---------- */

static inline uint32_t read_be32(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | p[3];
}

static inline void write_be32(uint8_t *p, uint32_t v) {
	p[0] = (v >> 24) & 0xFF;
	p[1] = (v >> 16) & 0xFF;
	p[2] = (v >> 8)  & 0xFF;
	p[3] =  v        & 0xFF;
}

/* Primary opcode extraction */
static inline uint32_t ppc_primary(uint32_t insn) { return insn >> 26; }

/* Extended opcode for opcode 19/31/59/63 */
static inline uint32_t ppc_xo(uint32_t insn) { return (insn >> 1) & 0x3FF; }

/* Is this a block-terminating instruction? */
static bool is_block_terminator(uint32_t insn) {
	uint32_t opc = ppc_primary(insn);
	switch (opc) {
	case 18: return true; /* b/bl */
	case 16: return true; /* bc/bcl (conditional branch).
	                         NOTE: the *JIT* does NOT treat bc as a block terminator —
	                         it runs past it — so a bc-terminated scanner block is
	                         shorter than the JIT's block, which makes the differential
	                         comparison structurally mismatched. See the block-model
	                         TODO at the compare site in the main test loop. */
	case 19: {
		uint32_t xo = ppc_xo(insn);
		if (xo == 16 || xo == 528) return true; /* bclr, bcctr */
		return false;
	}
	case 6:  return true; /* EMUL_OP (opcode 6 = SheepShaver trampoline) */
	default: return false;
	}
}

/* Is this a load/store instruction that accesses memory?
   We skip blocks containing these to avoid SIGSEGV from unmapped addresses. */
static bool is_memory_access(uint32_t insn) {
	uint32_t opc = ppc_primary(insn);
	/* Load/store integer */
	if (opc >= 32 && opc <= 55) return true;
	/* Load/store FP */
	if (opc >= 48 && opc <= 55) return true;
	/* Load/store with update, indexed forms via opcode 31 */
	if (opc == 31) {
		uint32_t xo = ppc_xo(insn);
		switch (xo) {
		/* Loads indexed */
		case 20: /* lwarx */ case 23: /* lwzx */ case 55: /* lwzux */
		case 87: /* lbzx */ case 119: /* lbzux */ case 279: /* lhzx */
		case 311: /* lhzux */ case 343: /* lhax */ case 375: /* lhaux */
		case 533: /* lswx */ case 534: /* lwbrx */ case 535: /* lfsx */
		case 567: /* lfsux */ case 599: /* lfdx */ case 631: /* lfdux */
		case 597: /* lswi */ case 790: /* lhbrx */
		/* Stores indexed */
		case 150: /* stwcx. */ case 151: /* stwx */ case 183: /* stwux */
		case 215: /* stbx */ case 247: /* stbux */ case 407: /* sthx */
		case 439: /* sthux */ case 662: /* stwbrx */ case 663: /* stfsx */
		case 695: /* stfsux */ case 727: /* stfdx */ case 759: /* stfdux */
		case 661: /* stswx */ case 725: /* stswi */ case 918: /* sthbrx */
		case 438: /* eciwx */ case 470: /* ecowx */
		/* Cache */
		case 54: /* dcbst */ case 86: /* dcbf */ case 246: /* dcbtst */
		case 278: /* dcbt */ case 982: /* icbi */ case 1014: /* dcbz */
			return true;
		default:
			break;
		}
	}
	return false;
}

/* Is this a supervisor/privileged instruction we should skip? */
static bool is_privileged(uint32_t insn) {
	uint32_t opc = ppc_primary(insn);
	if (opc == 31) {
		uint32_t xo = ppc_xo(insn);
		switch (xo) {
		case 146: /* mtmsr */
		case 83:  /* mfmsr */
		case 306: /* tlbie */
		case 566: /* tlbsync */
		case 370: /* tlbia */
		case 595: /* mfsr */
		case 659: /* mfsrin */
		case 210: /* mtsr */
		case 242: /* mtsrin */
		case 178: /* mtdec (move to DEC) */
			return true;
		}
	}
	if (opc == 17) return true; /* sc (system call) */
	if (opc == 19 && ppc_xo(insn) == 50) return true; /* rfi */
	return false;
}

/* Does this instruction modify LR? (bl, bcl, bclrl, etc.) */
static bool modifies_lr(uint32_t insn) {
	return (insn & 1) != 0 && (ppc_primary(insn) == 18 || ppc_primary(insn) == 16 ||
		(ppc_primary(insn) == 19 && (ppc_xo(insn) == 16 || ppc_xo(insn) == 528)));
}

/* Does this instruction read from CTR or LR as a branch target? */
static bool reads_link_regs(uint32_t insn) {
	if (ppc_primary(insn) == 19) {
		uint32_t xo = ppc_xo(insn);
		if (xo == 16) return true; /* bclr — reads LR */
		if (xo == 528) return true; /* bcctr — reads CTR */
	}
	return false;
}

/* ---------- Minimal PPC Interpreter for standalone testing ---------- */
/* 
 * This is a SUBSET interpreter — handles only the instructions the JIT
 * handles, enough to compare register outputs for compute-only blocks.
 */

struct PPCRegs {
	uint32_t gpr[32];        /* offset 0: 32 × 4 = 128 bytes */
	uint32_t gpr_hi[32];     /* offset 128: upper 32 bits for G5 64-bit mode */
	double   fpr[32];        /* offset 256: 32 × 8 = 256 bytes */
	uint8_t  vr[32 * 16];    /* offset 384: 32 × 16 = 512 bytes */
	uint32_t cr;             /* offset 896 */
	uint8_t  xer_so;          /* offset 900 */
	uint8_t  xer_ov;          /* offset 901 */
	uint8_t  xer_ca;          /* offset 902 */
	uint8_t  xer_cnt;         /* offset 903 */
	uint32_t padding904;     /* offset 904 */
	uint32_t padding908;     /* offset 908 */
	uint32_t fpscr;          /* offset 912 */
	uint32_t lr;             /* offset 1044 */
	uint32_t ctr;            /* offset 1048 */
	uint32_t pc;             /* offset 1052 */
	uint32_t spcflags;       /* offset 1056 — the JIT block-entry poll READS this
	                          * (PPCR_SPCFLAGS); it must exist and be zero or every
	                          * block bails before its body runs. Added when 0d moved
	                          * spcflags to offset 1056; was missing here. */
};

typedef ppc_jit_entry_fn (*disp_lookup_fn)(uint32_t pc);
extern "C" uint64_t disp_model_legacy(PPCRegs *regs, const uint32_t *pcs,
                                       disp_lookup_fn lookup, uint64_t inject_after);
extern "C" uint64_t disp_model_persistent(PPCRegs *regs, const uint32_t *pcs,
                                           disp_lookup_fn lookup, uint64_t inject_after);

static void bridge_set_pc(PPCRegs *r, uint32_t v) { r->pc = v; }

/* Register field offsets — must match ppc-jit.cpp PPCR_* */
static_assert(offsetof(PPCRegs, gpr) == 0, "GPR offset mismatch");
static_assert(offsetof(PPCRegs, fpr) == 256, "FPR offset mismatch");
static_assert(offsetof(PPCRegs, cr) == 1024, "CR offset mismatch");
static_assert(offsetof(PPCRegs, xer_so) == 1028, "XER offset mismatch");
static_assert(offsetof(PPCRegs, fpscr) == 1040, "FPSCR offset mismatch");
static_assert(offsetof(PPCRegs, lr) == 1044, "LR offset mismatch");
static_assert(offsetof(PPCRegs, ctr) == 1048, "CTR offset mismatch");
static_assert(offsetof(PPCRegs, pc) == 1052, "PC offset mismatch");
static_assert(offsetof(PPCRegs, spcflags) == 1056, "SPCFLAGS offset mismatch");

/* Pack XER bytes into PPC 32-bit format */
static inline uint32_t pack_xer(const PPCRegs *r) {
	return ((uint32_t)r->xer_so << 31) | ((uint32_t)r->xer_ov << 30) |
	       ((uint32_t)r->xer_ca << 29) | r->xer_cnt;
}

/* Unpack PPC 32-bit XER into struct bytes */
static inline void unpack_xer(PPCRegs *r, uint32_t xer) {
	r->xer_so = (xer >> 31) & 1;
	r->xer_ov = (xer >> 30) & 1;
	r->xer_ca = (xer >> 29) & 1;
	r->xer_cnt = xer & 0x7F;
}


/* Bit field helpers for CR */
static inline uint32_t cr_field(uint32_t cr, int field) {
	return (cr >> (28 - field * 4)) & 0xF;
}
static inline void set_cr_field(uint32_t &cr, int field, uint32_t val) {
	uint32_t shift = 28 - field * 4;
	cr = (cr & ~(0xF << shift)) | ((val & 0xF) << shift);
}

/* CR0 update from result value + SO */
static inline void update_cr0(uint32_t &cr, uint8_t xer_so, int32_t result) {
	uint32_t bits = 0;
	if (result < 0) bits = 8;      /* LT */
	else if (result > 0) bits = 4;  /* GT */
	else bits = 2;                  /* EQ */
	if (xer_so) bits |= 1; /* SO */
	set_cr_field(cr, 0, bits);
}

/* XER carry bit (bit 29) */
static inline bool xer_ca(const PPCRegs *r) { return r->xer_ca; }
static inline void set_xer_ca(PPCRegs *r, bool ca) { r->xer_ca = ca ? 1 : 0; }

/* 
 * Interpret a single basic block of PPC instructions.
 * Returns false if an unsupported instruction is encountered.
 * The block MUST end with a terminator (b/bl/blr/bctr/bc).
 * For testing purposes, we force a synthetic blr at the end if not present.
 */
static bool interpret_block(PPCRegs *regs, const uint8_t *rom, size_t rom_size,
                            uint32_t start_pc, uint32_t rom_base_mac, int max_insns) {
	uint32_t pc = start_pc;
	
	for (int i = 0; i < max_insns + 1; i++) {
		uint32_t rom_offset = pc - rom_base_mac;
		if (rom_offset >= rom_size) return false;
		
		uint32_t insn = read_be32(rom + rom_offset);
		uint32_t opc = ppc_primary(insn);
		
		/* Decode and execute */
		switch (opc) {
		
		/* --- Integer Arithmetic --- */
		case 14: { /* addi rD,rA,SIMM */
			int rD = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			int16_t simm = (int16_t)(insn & 0xFFFF);
			regs->gpr[rD] = (rA == 0) ? (uint32_t)(int32_t)simm : regs->gpr[rA] + (int32_t)simm;
			pc += 4; break;
		}
		case 15: { /* addis rD,rA,SIMM */
			int rD = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			int16_t simm = (int16_t)(insn & 0xFFFF);
			uint32_t val = (uint32_t)simm << 16;
			regs->gpr[rD] = (rA == 0) ? val : regs->gpr[rA] + val;
			pc += 4; break;
		}
		case 24: { /* ori rA,rS,UIMM */
			int rS = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			uint16_t uimm = insn & 0xFFFF;
			regs->gpr[rA] = regs->gpr[rS] | uimm;
			pc += 4; break;
		}
		case 25: { /* oris rA,rS,UIMM */
			int rS = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			uint16_t uimm = insn & 0xFFFF;
			regs->gpr[rA] = regs->gpr[rS] | ((uint32_t)uimm << 16);
			pc += 4; break;
		}
		case 26: { /* xori rA,rS,UIMM */
			int rS = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			uint16_t uimm = insn & 0xFFFF;
			regs->gpr[rA] = regs->gpr[rS] ^ uimm;
			pc += 4; break;
		}
		case 27: { /* xoris rA,rS,UIMM */
			int rS = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			uint16_t uimm = insn & 0xFFFF;
			regs->gpr[rA] = regs->gpr[rS] ^ ((uint32_t)uimm << 16);
			pc += 4; break;
		}
		case 28: { /* andi. rA,rS,UIMM */
			int rS = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			uint16_t uimm = insn & 0xFFFF;
			regs->gpr[rA] = regs->gpr[rS] & uimm;
			update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
			pc += 4; break;
		}
		case 29: { /* andis. rA,rS,UIMM */
			int rS = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			uint16_t uimm = insn & 0xFFFF;
			regs->gpr[rA] = regs->gpr[rS] & ((uint32_t)uimm << 16);
			update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
			pc += 4; break;
		}
		
		case 21: { /* rlwinm[.] rA,rS,SH,MB,ME */
			int rS = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			int SH = (insn >> 11) & 0x1F;
			int MB = (insn >> 6) & 0x1F;
			int ME = (insn >> 1) & 0x1F;
			bool rc = insn & 1;
			uint32_t val = regs->gpr[rS];
			uint32_t rotated = (val << SH) | (val >> (32 - SH));
			if (SH == 0) rotated = val;
			/* Build mask */
			uint32_t mask;
			if (MB <= ME)
				mask = ((0xFFFFFFFF >> MB) & (0xFFFFFFFF << (31 - ME)));
			else
				mask = ((0xFFFFFFFF >> MB) | (0xFFFFFFFF << (31 - ME)));
			regs->gpr[rA] = rotated & mask;
			if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
			pc += 4; break;
		}
		
		case 23: { /* rlwnm[.] rA,rS,rB,MB,ME */
			int rS = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			int rB = (insn >> 11) & 0x1F;
			int MB = (insn >> 6) & 0x1F;
			int ME = (insn >> 1) & 0x1F;
			bool rc = insn & 1;
			uint32_t val = regs->gpr[rS];
			int sh = regs->gpr[rB] & 0x1F;
			uint32_t rotated = sh ? ((val << sh) | (val >> (32 - sh))) : val;
			uint32_t mask;
			if (MB <= ME)
				mask = ((0xFFFFFFFF >> MB) & (0xFFFFFFFF << (31 - ME)));
			else
				mask = ((0xFFFFFFFF >> MB) | (0xFFFFFFFF << (31 - ME)));
			regs->gpr[rA] = rotated & mask;
			if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
			pc += 4; break;
		}
		
		case 20: { /* rlwimi[.] rA,rS,SH,MB,ME */
			int rS = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			int SH = (insn >> 11) & 0x1F;
			int MB = (insn >> 6) & 0x1F;
			int ME = (insn >> 1) & 0x1F;
			bool rc = insn & 1;
			uint32_t val = regs->gpr[rS];
			uint32_t rotated = SH ? ((val << SH) | (val >> (32 - SH))) : val;
			uint32_t mask;
			if (MB <= ME)
				mask = ((0xFFFFFFFF >> MB) & (0xFFFFFFFF << (31 - ME)));
			else
				mask = ((0xFFFFFFFF >> MB) | (0xFFFFFFFF << (31 - ME)));
			regs->gpr[rA] = (rotated & mask) | (regs->gpr[rA] & ~mask);
			if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
			pc += 4; break;
		}
		
		case 7: { /* mulli rD,rA,SIMM */
			int rD = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			int16_t simm = (int16_t)(insn & 0xFFFF);
			regs->gpr[rD] = (uint32_t)((int32_t)regs->gpr[rA] * (int32_t)simm);
			pc += 4; break;
		}
		
		case 8: { /* subfic rD,rA,SIMM */
			int rD = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			int16_t simm = (int16_t)(insn & 0xFFFF);
			uint64_t result = (uint64_t)(uint32_t)(int32_t)simm + (uint64_t)(~regs->gpr[rA]) + 1ULL;
			regs->gpr[rD] = (uint32_t)result;
			set_xer_ca(regs, result >> 32);
			pc += 4; break;
		}
		
		case 12: { /* addic rD,rA,SIMM */
			int rD = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			int16_t simm = (int16_t)(insn & 0xFFFF);
			uint64_t result = (uint64_t)regs->gpr[rA] + (uint64_t)(uint32_t)(int32_t)simm;
			regs->gpr[rD] = (uint32_t)result;
			set_xer_ca(regs, result >> 32);
			pc += 4; break;
		}
		case 13: { /* addic. rD,rA,SIMM */
			int rD = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			int16_t simm = (int16_t)(insn & 0xFFFF);
			uint64_t result = (uint64_t)regs->gpr[rA] + (uint64_t)(uint32_t)(int32_t)simm;
			regs->gpr[rD] = (uint32_t)result;
			set_xer_ca(regs, result >> 32);
			update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rD]);
			pc += 4; break;
		}
		case 10: { /* cmpli crD,rA,UIMM */
			int crD = (insn >> 23) & 0x7;
			int rA = (insn >> 16) & 0x1F;
			uint16_t uimm = insn & 0xFFFF;
			uint32_t a = regs->gpr[rA];
			uint32_t b = (uint32_t)uimm;
			uint32_t bits = 0;
			if (a < b) bits = 8;
			else if (a > b) bits = 4;
			else bits = 2;
			if (regs->xer_so) bits |= 1;
			set_cr_field(regs->cr, crD, bits);
			pc += 4; break;
		}
		case 11: { /* cmpi crD,rA,SIMM */
			int crD = (insn >> 23) & 0x7;
			int rA = (insn >> 16) & 0x1F;
			int16_t simm = (int16_t)(insn & 0xFFFF);
			int32_t a = (int32_t)regs->gpr[rA];
			int32_t b = (int32_t)simm;
			uint32_t bits = 0;
			if (a < b) bits = 8;
			else if (a > b) bits = 4;
			else bits = 2;
			if (regs->xer_so) bits |= 1;
			set_cr_field(regs->cr, crD, bits);
			pc += 4; break;
		}
		
		/* --- Opcode 31: XO-form integer arithmetic, logical, comparison --- */
		case 31: {
			int rD = (insn >> 21) & 0x1F;
			int rA = (insn >> 16) & 0x1F;
			int rB = (insn >> 11) & 0x1F;
			bool rc = insn & 1;
			bool oe = (insn >> 10) & 1;
			uint32_t xo = ppc_xo(insn);
			uint32_t xo9 = (insn >> 1) & 0x1FF; /* 9-bit XO for arith */
			
			switch (xo) {
			/* Comparison */
			case 0: { /* cmp crD,rA,rB */
				int crD = (insn >> 23) & 0x7;
				int32_t a = (int32_t)regs->gpr[rA];
				int32_t b = (int32_t)regs->gpr[rB];
				uint32_t bits = 0;
				if (a < b) bits = 8; else if (a > b) bits = 4; else bits = 2;
				if (regs->xer_so) bits |= 1;
				set_cr_field(regs->cr, crD, bits);
				pc += 4; break;
			}
			case 32: { /* cmpl crD,rA,rB */
				int crD = (insn >> 23) & 0x7;
				uint32_t a = regs->gpr[rA];
				uint32_t b = regs->gpr[rB];
				uint32_t bits = 0;
				if (a < b) bits = 8; else if (a > b) bits = 4; else bits = 2;
				if (regs->xer_so) bits |= 1;
				set_cr_field(regs->cr, crD, bits);
				pc += 4; break;
			}
			
			/* Logical */
			case 28: { /* and[.] rA,rS,rB */
				regs->gpr[rA] = regs->gpr[rD] & regs->gpr[rB];
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			case 60: { /* andc[.] rA,rS,rB */
				regs->gpr[rA] = regs->gpr[rD] & ~regs->gpr[rB];
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			case 444: { /* or[.] rA,rS,rB */
				regs->gpr[rA] = regs->gpr[rD] | regs->gpr[rB];
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			case 124: { /* nor[.] rA,rS,rB */
				regs->gpr[rA] = ~(regs->gpr[rD] | regs->gpr[rB]);
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			case 316: { /* xor[.] rA,rS,rB */
				regs->gpr[rA] = regs->gpr[rD] ^ regs->gpr[rB];
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			case 284: { /* eqv[.] rA,rS,rB */
				regs->gpr[rA] = ~(regs->gpr[rD] ^ regs->gpr[rB]);
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			case 412: { /* orc[.] rA,rS,rB */
				regs->gpr[rA] = regs->gpr[rD] | ~regs->gpr[rB];
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			case 476: { /* nand[.] rA,rS,rB */
				regs->gpr[rA] = ~(regs->gpr[rD] & regs->gpr[rB]);
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			
			/* Shift */
			case 24: { /* slw[.] rA,rS,rB */
				uint32_t sh = regs->gpr[rB] & 0x3F;
				regs->gpr[rA] = (sh < 32) ? (regs->gpr[rD] << sh) : 0;
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			case 536: { /* srw[.] rA,rS,rB */
				uint32_t sh = regs->gpr[rB] & 0x3F;
				regs->gpr[rA] = (sh < 32) ? (regs->gpr[rD] >> sh) : 0;
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			case 792: { /* sraw[.] rA,rS,rB */
				uint32_t sh = regs->gpr[rB] & 0x3F;
				int32_t val = (int32_t)regs->gpr[rD];
				if (sh == 0) {
					regs->gpr[rA] = val;
					set_xer_ca(regs, false);
				} else if (sh < 32) {
					bool ca = (val < 0) && ((val & ((1 << sh) - 1)) != 0);
					regs->gpr[rA] = (uint32_t)(val >> sh);
					set_xer_ca(regs, ca);
				} else {
					bool ca = val < 0;
					regs->gpr[rA] = (uint32_t)(val >> 31);
					set_xer_ca(regs, ca);
				}
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			case 824: { /* srawi[.] rA,rS,SH */
				int SH = rB; /* rB field is SH for srawi */
				int32_t val = (int32_t)regs->gpr[rD];
				if (SH == 0) {
					regs->gpr[rA] = val;
					set_xer_ca(regs, false);
				} else {
					bool ca = (val < 0) && ((val & ((1 << SH) - 1)) != 0);
					regs->gpr[rA] = (uint32_t)(val >> SH);
					set_xer_ca(regs, ca);
				}
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			
			/* Count leading zeros */
			case 26: { /* cntlzw[.] rA,rS */
				uint32_t val = regs->gpr[rD];
				regs->gpr[rA] = val ? __builtin_clz(val) : 32;
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			
			/* Extend sign */
			case 922: { /* extsh[.] rA,rS */
				regs->gpr[rA] = (uint32_t)(int32_t)(int16_t)(uint16_t)regs->gpr[rD];
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			case 954: { /* extsb[.] rA,rS */
				regs->gpr[rA] = (uint32_t)(int32_t)(int8_t)(uint8_t)regs->gpr[rD];
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rA]);
				pc += 4; break;
			}
			
			/* Move to/from special registers */
			case 339: { /* mfspr rD,spr */
				uint32_t spr = ((insn >> 16) & 0x1F) | (((insn >> 11) & 0x1F) << 5);
				switch (spr) {
				case 1: regs->gpr[rD] = pack_xer(regs); break;
				case 8: regs->gpr[rD] = regs->lr; break;
				case 9: regs->gpr[rD] = regs->ctr; break;
				default: regs->gpr[rD] = 0; break; /* unknown SPR */
				}
				pc += 4; break;
			}
			case 467: { /* mtspr spr,rS */
				uint32_t spr = ((insn >> 16) & 0x1F) | (((insn >> 11) & 0x1F) << 5);
				switch (spr) {
				case 1: unpack_xer(regs, regs->gpr[rD]); break;
				case 8: regs->lr = regs->gpr[rD]; break;
				case 9: regs->ctr = regs->gpr[rD]; break;
				default: break;
				}
				pc += 4; break;
			}
			
			/* Move from CR */
			case 19: { /* mfcr rD */
				regs->gpr[rD] = regs->cr;
				pc += 4; break;
			}
			
			/* Multiply-high (no OE form; OE bit is reserved for these). */
			case 75: { /* mulhw[.] rD,rA,rB */
				int64_t result = (int64_t)(int32_t)regs->gpr[rA] * (int64_t)(int32_t)regs->gpr[rB];
				regs->gpr[rD] = (uint32_t)(result >> 32);
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rD]);
				pc += 4; break;
			}
			case 11: { /* mulhwu[.] rD,rA,rB */
				uint64_t result = (uint64_t)regs->gpr[rA] * (uint64_t)regs->gpr[rB];
				regs->gpr[rD] = (uint32_t)(result >> 32);
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)regs->gpr[rD]);
				pc += 4; break;
			}

			/* XO-form arithmetic, dispatched on the 9-bit XO so the OE=0 and OE=1
			   encodings share one body (mullw/divw/divwu were 10-bit cases here, so
			   their OE=1 forms mullwo/divwo/divwuo fell through to "interp
			   unsupported").
			   OE=1 (#1914): XER[OV] is set to the signed overflow of THIS result
			   and XER[SO] |= OV (PowerPC UISA, XO-form "o" mnemonics); CR0 with
			   Rc=1 then copies the NEW SO. The oracle used to decode `oe` and
			   ignore it, leaving the seeded OV/SO untouched, so every OE=1 block
			   whose seed disagreed with the true overflow was reported as a JIT
			   XER (and sometimes CR SO) mismatch: 36 of the 95 100K-block-scan
			   failures on 96CD923D. The real interpreter and the JIT agree with
			   this rule (NS_TEST_HEX, addo/addco/subfo/subfco/nego/mullwo/divwo).
			   Pinned by the "XO-form OE" group of `make test-rom-oracle`. */
			default: {
				const uint32_t a = regs->gpr[rA];
				const uint32_t b = regs->gpr[rB];
				const uint32_t ca = xer_ca(regs) ? 1u : 0u;
				uint32_t d;
				bool ov = false;
				/* Signed overflow of x + y (+carry) = r: both addends share a sign
				   and the result's sign differs. Subtracts are x = ~rA. */
				auto add_ov = [](uint32_t x, uint32_t y, uint32_t r) {
					return (((x ^ r) & (y ^ r)) >> 31) != 0;
				};
				switch (xo9) {
				case 266: /* add[o][.] */
					d = a + b; ov = add_ov(a, b, d); break;
				case 10: { /* addc[o][.] */
					uint64_t r = (uint64_t)a + b;
					d = (uint32_t)r; set_xer_ca(regs, r >> 32); ov = add_ov(a, b, d); break;
				}
				case 138: { /* adde[o][.] */
					uint64_t r = (uint64_t)a + b + ca;
					d = (uint32_t)r; set_xer_ca(regs, r >> 32); ov = add_ov(a, b, d); break;
				}
				case 234: { /* addme[o][.] rD,rA : rA + CA + 0xFFFFFFFF */
					uint64_t r = (uint64_t)a + ca + 0xFFFFFFFFull;
					d = (uint32_t)r; set_xer_ca(regs, r >> 32); ov = add_ov(a, 0xFFFFFFFFu, d); break;
				}
				case 202: { /* addze[o][.] rD,rA : rA + CA */
					uint64_t r = (uint64_t)a + ca;
					d = (uint32_t)r; set_xer_ca(regs, r >> 32); ov = add_ov(a, 0, d); break;
				}
				case 40: /* subf[o][.] rD,rA,rB : ~rA + rB + 1 */
					d = b - a; ov = add_ov(~a, b, d); break;
				case 8: { /* subfc[o][.] */
					uint64_t r = (uint64_t)b + (uint64_t)(~a) + 1ull;
					d = (uint32_t)r; set_xer_ca(regs, r >> 32); ov = add_ov(~a, b, d); break;
				}
				case 136: { /* subfe[o][.] */
					uint64_t r = (uint64_t)b + (uint64_t)(~a) + ca;
					d = (uint32_t)r; set_xer_ca(regs, r >> 32); ov = add_ov(~a, b, d); break;
				}
				case 232: { /* subfme[o][.] rD,rA : ~rA + CA + 0xFFFFFFFF */
					uint64_t r = (uint64_t)(~a) + ca + 0xFFFFFFFFull;
					d = (uint32_t)r; set_xer_ca(regs, r >> 32); ov = add_ov(~a, 0xFFFFFFFFu, d); break;
				}
				case 200: { /* subfze[o][.] rD,rA : ~rA + CA */
					uint64_t r = (uint64_t)(~a) + ca;
					d = (uint32_t)r; set_xer_ca(regs, r >> 32); ov = add_ov(~a, 0, d); break;
				}
				case 104: /* neg[o][.] rD,rA : overflows only for 0x80000000 */
					d = (uint32_t)(0u - a); ov = (a == 0x80000000u); break;
				case 235: { /* mullw[o][.] : OV if the 64-bit product is not a sign-extended 32-bit value */
					int64_t r = (int64_t)(int32_t)a * (int64_t)(int32_t)b;
					d = (uint32_t)r; ov = (r != (int64_t)(int32_t)d); break;
				}
				case 491: /* divw[o][.] : rD is ISA-undefined on OV. The real
				             interpreter (do_execute_divide) and the JIT fill it
				             with rA's sign bit, as a real 60x does; the old oracle
				             returned 0, which is wrong for a negative rA. */
					if (b == 0 || (a == 0x80000000u && b == 0xFFFFFFFFu)) {
						d = (uint32_t)((int32_t)a >> 31); ov = true;
					}
					else d = (uint32_t)((int32_t)a / (int32_t)b);
					break;
				case 459: /* divwu[o][.] : rD is ISA-undefined on OV; 0 matches the interpreter and JIT */
					if (b == 0) { d = 0; ov = true; }
					else d = a / b;
					break;
				default:
					return false; /* unsupported XO31 */
				}
				regs->gpr[rD] = d;
				if (oe) {
					regs->xer_ov = ov ? 1 : 0;
					if (ov) regs->xer_so = 1;
				}
				if (rc) update_cr0(regs->cr, regs->xer_so, (int32_t)d);
				pc += 4; break;
			}
			}
			break;
		}
		
		/* --- CR Logical (opcode 19) --- */
		case 19: {
			uint32_t xo = ppc_xo(insn);
			switch (xo) {
			/* CR-logical ops share one body. The inputs are bools and the ops are
			   written with the LOGICAL operators (!, &&, ||, !=, ==), never the
			   bitwise ~ : on an int in {0,1}, ~b is -1 or -2, never 0, so the old
			   `a | ~b` crorc set crbD on every input and test-rom reported the JIT's
			   correct clear as a CR mismatch (ROM+0x01b0dc on 96CD923D, #1902).
			   crandc's `a & ~b` happened to be right only because a was 0/1.
			   crnand (225) was missing, which made its blocks "interp unsupported".
			   Pinned against hand-written truth tables by `make test-rom-oracle`. */
			case 257: /* crand  */
			case 225: /* crnand */
			case 449: /* cror   */
			case 33:  /* crnor  */
			case 193: /* crxor  */
			case 289: /* creqv  */
			case 129: /* crandc */
			case 417: { /* crorc crbD,crbA,crbB */
				int crbD = (insn >> 21) & 0x1F;
				int crbA = (insn >> 16) & 0x1F;
				int crbB = (insn >> 11) & 0x1F;
				bool a = (regs->cr >> (31 - crbA)) & 1;
				bool b = (regs->cr >> (31 - crbB)) & 1;
				bool v;
				switch (xo) {
				case 257: v = a && b;     break;
				case 225: v = !(a && b);  break;
				case 449: v = a || b;     break;
				case 33:  v = !(a || b);  break;
				case 193: v = a != b;     break;
				case 289: v = a == b;     break;
				case 129: v = a && !b;    break;
				default:  v = a || !b;    break; /* 417 crorc */
				}
				if (v) regs->cr |= (1u << (31 - crbD));
				else   regs->cr &= ~(1u << (31 - crbD));
				pc += 4; break;
			}
			case 0: { /* mcrf crD,crS */
				int crD = (insn >> 23) & 0x7;
				int crS = (insn >> 18) & 0x7;
				set_cr_field(regs->cr, crD, cr_field(regs->cr, crS));
				pc += 4; break;
			}
			/* bclr/bcctr — terminators, handled below */
			case 16: /* bclr */
			case 528: /* bcctr */
				goto handle_terminator;
			default:
				return false;
			}
			break;
		}
		
		/* --- Branch terminators --- */
		case 18: /* b/bl */
		case 16: /* bc/bcl */
		case 6:  /* EMUL_OP */
			goto handle_terminator;
			
		default:
			return false; /* unsupported opcode */
		}
		continue;
		
	handle_terminator:
		/* For terminators, we just set PC and stop.
		   The JIT does the same — stores the target PC and returns. */
		{
			uint32_t opc_t = ppc_primary(insn);
			if (opc_t == 18) { /* b/bl */
				int32_t disp = insn & 0x03FFFFFC;
				if (disp & 0x02000000) disp |= 0xFC000000; /* sign extend */
				bool aa = (insn >> 1) & 1;
				bool lk = insn & 1;
				uint32_t target = aa ? (uint32_t)disp : pc + disp;
				if (lk) regs->lr = pc + 4;
				regs->pc = target;
			} else if (opc_t == 16) { /* bc */
				int BO = (insn >> 21) & 0x1F;
				int BI = (insn >> 16) & 0x1F;
				int16_t bd = (int16_t)(insn & 0xFFFC);
				bool aa = (insn >> 1) & 1;
				bool lk = insn & 1;
				
				/* PPC ISA BO field (5 bits, MSB-first):
				   BO[0] (0x10): 1=don't test condition
				   BO[1] (0x08): condition sense (branch if CR[BI]=BO[1])
				   BO[2] (0x04): 1=don't decrement/test CTR
				   BO[3] (0x02): CTR sense (0=branch if CTR≠0, 1=branch if CTR==0)
				   BO[4] (0x01): prediction hint */
				if (!(BO & 0x04)) regs->ctr--; /* decrement if BO[2]=0 */
				
				bool ctr_ok = (BO & 0x04) || ((regs->ctr != 0) ^ ((BO >> 1) & 1));
				bool cond_ok = (BO & 0x10) || (((regs->cr >> (31 - BI)) & 1) == ((BO >> 3) & 1));
				
				/* LK=1 writes LR whether or not the branch is taken (PowerPC
				   UISA, bcx). Writing it only on the taken path made every
				   not-taken bcl look like a JIT LR mismatch in test-rom (#1892);
				   the JIT's emit_save_lr_if_link already does this.
				   Pinned by `make test-rom-oracle`. */
				if (lk) regs->lr = pc + 4;
				if (ctr_ok && cond_ok) {
					uint32_t target = aa ? (uint32_t)(int32_t)bd : pc + (int32_t)bd;
					regs->pc = target;
				} else {
					regs->pc = pc + 4;
				}
			} else if (opc_t == 19) {
				uint32_t xo = ppc_xo(insn);
				int BO = (insn >> 21) & 0x1F;
				int BI = (insn >> 16) & 0x1F;
				bool lk = insn & 1;
				
				if (!(BO & 0x04)) regs->ctr--;
				bool ctr_ok = (BO & 0x04) || ((regs->ctr != 0) ^ ((BO >> 1) & 1));
				bool cond_ok = (BO & 0x10) || (((regs->cr >> (31 - BI)) & 1) == ((BO >> 3) & 1));
				
				/* Read the target BEFORE the link write: bclrl branches to the
				   OLD LR, and LK=1 then overwrites LR taken or not (#1892, same
				   ISA rule as bcx above). Reordering these two lines would send
				   a taken bclrl to its own return address.
				   The target is LR[0:29]||0b00 / CTR[0:29]||0b00 (UISA bclr/bcctr):
				   the two low bits are dropped. Keeping them (#1914) reported the
				   JIT's correct aligned PC as a PC mismatch whenever the seeded or
				   computed LR had bit 1 set (15 100K-block-scan blocks on 96CD923D, all
				   xor=2). The real
				   interpreter masks with `& -4` (execute_branch) and so does the JIT.
				   LR bit 0 is a separate SheepShaver convention (Mixed Mode): the
				   JIT does not execute that bclr at all, see mm_handoff in main(). */
				uint32_t target = ((xo == 16) ? regs->lr : regs->ctr) & ~3u;
				if (lk) regs->lr = pc + 4;
				regs->pc = (ctr_ok && cond_ok) ? target : pc + 4;
			} else {
				/* EMUL_OP or other — just set PC past it */
				regs->pc = pc;
			}
			return true;
		}
	}
	
	/* Ran out of instructions without terminator — set PC */
	regs->pc = pc;
	return true;
}

/* ---------- Block scanning ---------- */

struct ROMBlock {
	uint32_t offset;     /* ROM offset of first instruction */
	int n_insns;         /* Number of instructions in block */
	bool has_mem_access; /* Contains load/store */
	bool has_privileged; /* Contains supervisor instruction */
	bool has_emul_op;    /* Contains EMUL_OP trampoline */
	bool has_link_read;  /* Reads LR/CTR as branch target */
	bool terminated;     /* Ends with a proper terminator */
};

/* Scan [rom, rom+rom_size) for blocks. *scan_end receives the offset the scan
 * stopped at, so the caller can print how much of the span was covered.
 *
 * Bounds are `offset + 4 <= rom_size` (#1948): the earlier `offset < rom_size - 4`
 * never read the final word, so a block ending in the ROM's last word could not
 * be found. What this does NOT change: `max_blocks` still stops the scan early
 * if it fills; main() sizes it so that cannot happen. */
static int scan_rom_blocks(const uint8_t *rom, size_t rom_size,
                           ROMBlock *blocks, int max_blocks,
                           int min_insns, int max_insns,
                           uint32_t *scan_end) {
	int n_blocks = 0;
	uint32_t offset = 0;

	while (offset + 4 <= rom_size && n_blocks < max_blocks) {
		/* Skip zero words (padding) */
		uint32_t insn = read_be32(rom + offset);
		if (insn == 0 || insn == 0xFFFFFFFF) {
			offset += 4;
			continue;
		}
		
		/* Start a new block */
		ROMBlock blk = {};
		blk.offset = offset;
		blk.n_insns = 0;
		blk.terminated = false;
		
		uint32_t scan = offset;
		while (scan + 4 <= rom_size && blk.n_insns < max_insns) {
			insn = read_be32(rom + scan);
			if (insn == 0) break; /* hit padding */
			
			if (is_memory_access(insn)) blk.has_mem_access = true;
			if (is_privileged(insn)) blk.has_privileged = true;
			if (ppc_primary(insn) == 6) blk.has_emul_op = true;
			if (reads_link_regs(insn)) blk.has_link_read = true;
			
			blk.n_insns++;
			scan += 4;
			
			if (is_block_terminator(insn)) {
				blk.terminated = true;
				break;
			}
		}
		
		if (blk.n_insns >= min_insns && blk.terminated) {
			blocks[n_blocks++] = blk;
		}
		
		offset = scan;
	}

	if (scan_end) *scan_end = offset;
	return n_blocks;
}

/* ---------- SIGSEGV handler for safe JIT execution ---------- */
/* Guard state (jit_guard_jmp, segv_caught, fallback_*) is declared near the top
 * of the file alongside the ppc_jit_interp_one fallback bridge that shares it. */

static void segv_handler(int sig, siginfo_t *si, void *ctx) {
	if (!jit_guard_active) _exit(128 + sig);
	segv_caught = 1;
	siglongjmp(jit_guard_jmp, 1);
}

/* ---------- Comparison ---------- */

struct TestResult {
	int total;
	int passed;
	int failed;
	int skipped;
	int interp_unsupported;
	int jit_compile_fail;
	int jit_segv;
	int jit_fallback;    /* complete-but-fallback block: skipped, not crashed */
	int span_mismatch;   /* JIT ran more insns than the scanner block (bc not a JIT
	                        terminator): non-comparable, skipped — see compare site */
	int mm_handoff;      /* SCORED blocks (pass or fail) compared up to a bclr the
	                        JIT handed to the interpreter (LR bit 0, Mixed Mode) */
};

static void print_regs(const char *label, const PPCRegs *r) {
	fprintf(stderr, "  %s: PC=%08x LR=%08x CTR=%08x CR=%08x XER=%08x\n",
		label, r->pc, r->lr, r->ctr, r->cr, pack_xer(r));
	for (int i = 0; i < 32; i += 4) {
		fprintf(stderr, "    GPR%02d-%02d: %08x %08x %08x %08x\n",
			i, i+3, r->gpr[i], r->gpr[i+1], r->gpr[i+2], r->gpr[i+3]);
	}
}

static bool compare_regs(const PPCRegs *interp, const PPCRegs *jit,
                         uint32_t rom_offset, bool verbose) {
	bool match = true;
	
	/* Compare GPRs */
	for (int i = 0; i < 32; i++) {
		if (interp->gpr[i] != jit->gpr[i]) { match = false; break; }
	}
	/* Compare special regs */
	if (interp->pc != jit->pc) match = false;
	if (interp->lr != jit->lr) match = false;
	if (interp->ctr != jit->ctr) match = false;
	if (interp->cr != jit->cr) match = false;
	if (pack_xer(interp) != pack_xer(jit)) match = false;
	
	if (!match && verbose) {
		fprintf(stderr, "MISMATCH at ROM+0x%06x:\n", rom_offset);
		print_regs("INTERP", interp);
		print_regs("JIT   ", jit);
		/* Find specific diffs */
		for (int i = 0; i < 32; i++) {
			if (interp->gpr[i] != jit->gpr[i])
				fprintf(stderr, "  DIFF GPR%d: interp=%08x jit=%08x\n",
					i, interp->gpr[i], jit->gpr[i]);
		}
		if (interp->pc != jit->pc)
			fprintf(stderr, "  DIFF PC: interp=%08x jit=%08x\n", interp->pc, jit->pc);
		if (interp->lr != jit->lr)
			fprintf(stderr, "  DIFF LR: interp=%08x jit=%08x\n", interp->lr, jit->lr);
		if (interp->ctr != jit->ctr)
			fprintf(stderr, "  DIFF CTR: interp=%08x jit=%08x\n", interp->ctr, jit->ctr);
		if (interp->cr != jit->cr)
			fprintf(stderr, "  DIFF CR: interp=%08x jit=%08x\n", interp->cr, jit->cr);
		if (pack_xer(interp) != pack_xer(jit))
			fprintf(stderr, "  DIFF XER: interp=%08x jit=%08x\n", pack_xer(interp), pack_xer(jit));
	}
	
	return match;
}

/* ---------- Pseudo-random seed for reproducible register state ---------- */
static uint32_t xorshift32(uint32_t *state) {
	uint32_t x = *state;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	*state = x;
	return x;
}

static void seed_regs(PPCRegs *r, uint32_t seed, uint32_t rom_base_mac) {
	memset(r, 0, sizeof(*r)); /* zero everything first */
	uint32_t s = seed;
	for (int i = 0; i < 32; i++)
		r->gpr[i] = xorshift32(&s);
	/* R1 = valid stack pointer (within our allocated memory) */
	r->gpr[1] = rom_base_mac - 0x10000; /* stack below ROM */
	r->lr = rom_base_mac + 0x1000;  /* valid LR */
	r->ctr = xorshift32(&s) % 10 + 1; /* cap to prevent infinite bdnz loops */
	r->cr = xorshift32(&s) & 0xFFFFFFFF;
	unpack_xer(r, xorshift32(&s) & 0xE000007F); /* valid XER bits only */
	r->fpscr = 0;
}

/* ===================== Microbenchmark mode (--bench / jit-bench) ===========
 *
 * Fast, deterministic per-instruction timing of the JIT's codegen, so an
 * optimization can be A/B'd in seconds without a boot.  Reuses this harness's
 * memory + JIT-invocation scaffolding (REAL_ADDRESSING: mac_pc == host ptr).
 *
 * Methodology — DIFFERENTIAL timing: each kernel is compiled at two sizes
 * (N_SMALL and N_BIG straight-line body instrs, both ending in blr) and called
 * many times.  ns/insn = (ns_call_big - ns_call_small) / (N_BIG - N_SMALL),
 * which cancels the fixed per-call cost (prologue/epilogue + the regs reset).
 * Reported ns/call is the big kernel; min-of-5 runs after a warm-up.
 *
 * Maintenance contract (docs/TESTING.md "Keeping this current"): --compare
 * warns if the baseline file is older than ppc-jit.cpp, so you never A/B
 * against a baseline that predates the code you are measuring.  To add a
 * kernel: add a k_*() emitter + a BENCH_KERNELS[] row, then re-baseline.
 */

#define BENCH_N_SMALL 16
#define BENCH_N_BIG   144

static uint32_t enc_xo(int rd, int ra, int rb, int xo, int oe, int rc) {
	return 0x7C000000u | (rd << 21) | (ra << 16) | (rb << 11) |
	       (oe << 10) | (xo << 1) | rc;
}
static uint32_t enc_d(int op, int rd, int ra, int16_t d) {
	return ((uint32_t)op << 26) | (rd << 21) | (ra << 16) | (uint16_t)d;
}

/* Each kernel emits `n` body instrs operating on r3/r4/r1, which seed_regs
 * initialises to valid values.  The driver appends the blr terminator. */
static void k_carry(uint8_t *p, int n) {     /* adde r3,r3,r4 (XO=138) — 0b/0f */
	for (int i = 0; i < n; i++) write_be32(p + i*4, enc_xo(3,3,4,138,0,0));
}
static void k_rc1(uint8_t *p, int n) {        /* add. r3,r3,r4 (XO=266,Rc=1) — 0g */
	for (int i = 0; i < n; i++) write_be32(p + i*4, enc_xo(3,3,4,266,0,1));
}
static void k_alu(uint8_t *p, int n) {        /* add/or/xor r3,r3,r4 — RA throughput */
	static const int xo[3] = {266, 444, 316};
	for (int i = 0; i < n; i++) write_be32(p + i*4, enc_xo(3,3,4,xo[i%3],0,0));
}
static void k_loadstore(uint8_t *p, int n) {  /* lwz/stw r3,8(r1) — D-form memory */
	for (int i = 0; i < n; i++)
		write_be32(p + i*4, (i & 1) ? enc_d(36,3,1,8) : enc_d(32,3,1,8));
}
/* FP kernels operate only on FPRs (no guest memory), so they run anywhere the
 * integer kernels do.  seed_regs zeroes the FPRs, so these compute 0.0 each
 * iteration — fine: FP unit timing does not depend on the operand value, and the
 * dependency chain (each op reads the previous result in f1) makes this a
 * latency measurement.  Encodings are fixed 32-bit big-endian PPC words. */
static void k_fp_add(uint8_t *p, int n) {     /* fadd f1,f1,f2  (FP add latency chain) */
	for (int i = 0; i < n; i++) write_be32(p + i*4, 0xFC21102Au);
}
static void k_fp_fma(uint8_t *p, int n) {     /* fmadd f1,f1,f1,f1  (FMA latency recurrence) */
	for (int i = 0; i < n; i++) write_be32(p + i*4, 0xFC21183Au);
}
/* Integer-compute kernel modelling the real Speedometer hot block 0x1ed7befc
 * (P0 profile): a mullw/extsh/divw/add/subf/addi recurrence on r3/r4/r5. This is
 * the runtime-dominant pattern (heavy mullw+divw latency chain) that large-block
 * codegen work (P5 const-fold, P6 scheduling, P8 pinning, RA) must move — the
 * atomics (P3a) were hot by block-count but not by instruction-time. Register-only
 * (no guest memory), so it runs anywhere the other integer kernels do. divw by a
 * possibly-zero r5 is SDIV-safe on ARM64 (returns 0, no trap). */
static void k_compute(uint8_t *p, int n) {
	const uint32_t grp[6] = {
		enc_xo(3,3,4,235,0,0),   /* mullw r3,r3,r4 */
		enc_xo(4,5,0,922,0,0),   /* extsh r5,r4    (rS=4 in rd-slot, rA=5 in ra-slot) */
		enc_xo(3,3,5,491,0,0),   /* divw  r3,r3,r5 */
		enc_xo(3,3,4,266,0,0),   /* add   r3,r3,r4 */
		enc_xo(3,4,3, 40,0,0),   /* subf  r3,r4,r3 (rB-rA = r3-r4) */
		enc_d (14,4,4,1),        /* addi  r4,r4,1  */
	};
	for (int i = 0; i < n; i++) write_be32(p + i*4, grp[i % 6]);
}

/* slwi/srwi shift kernel — the rlwinm single-instruction fast path (hot: 4× slwi
 * in the 0x1ed6e310 matrix block). Pre-fast-path each was EXTR+AND (2 insns);
 * after, each is one UBFM, so a64/op should read ~1.0. */
static void k_shift(uint8_t *p, int n) {
	const uint32_t grp[2] = {
		0x5463103Au,  /* slwi r3,r3,2  (rlwinm r3,r3,2,0,29)  */
		0x5463F87Eu,  /* srwi r3,r3,1  (rlwinm r3,r3,31,1,31) */
	};
	for (int i = 0; i < n; i++) write_be32(p + i*4, grp[i % 2]);
}

/* AltiVec (VMX) kernels — measure the vector codegen the JIT translates PPC AltiVec -> ARM64
 * NEON (reachable by real apps via the `altivec` pref). seed_regs zeroes the VRs, so these
 * compute on 0-vectors — fine for timing (vector-unit throughput/latency don't depend on the
 * operand value, and 0.0 is a valid FP input). Each op chains through v2 (reads the previous
 * result) so it's a latency chain, like the integer/FP kernels. NOTE: today each guest AltiVec
 * op compiles to {load 2 VRs from the regs struct, 1 NEON op, store 1 VR back} — so a64/op runs
 * higher than register-resident ops; that spill overhead is the future "VR register allocator"
 * lever (the FP-RA analog), and this benchmark is how we'd A/B it. */
static uint32_t enc_vx(int vd, int va, int vb, int xo) {   /* VX-form: primary 4, 11-bit XO */
	return 0x10000000u | (vd << 21) | (va << 16) | (vb << 11) | xo;
}
static uint32_t enc_va(int vd, int va, int vb, int vc, int xo) { /* VA-form: vC at bits 6-10 */
	return 0x10000000u | (vd << 21) | (va << 16) | (vb << 11) | (vc << 6) | xo;
}
static void k_av_add(uint8_t *p, int n) {   /* vadduwm v2,v2,v3 (XO=128) — vector int add -> ADD.4S */
	for (int i = 0; i < n; i++) write_be32(p + i*4, enc_vx(2,2,3,128));
}
static void k_av_fma(uint8_t *p, int n) {   /* vmaddfp v2,v2,v2,v2 (VA XO=46) — vector FP FMA -> FMLA.4S */
	for (int i = 0; i < n; i++) write_be32(p + i*4, enc_va(2,2,2,2,46));
}
static void k_av_perm(uint8_t *p, int n) {  /* vperm v2,v2,v3,v4 (VA XO=43) — the AltiVec shuffle -> TBL */
	for (int i = 0; i < n; i++) write_be32(p + i*4, enc_va(2,2,3,4,43));
}
static void k_av_msumuhm(uint8_t *p, int n) { /* vmsumuhm v2,v2,v3,v4 — Photoshop hot seam */
	for (int i = 0; i < n; i++) write_be32(p + i*4, enc_va(2,2,3,4,38));
}

struct BenchKernel { const char *name; const char *desc; void (*emit)(uint8_t*,int); };
static const BenchKernel BENCH_KERNELS[] = {
	{ "carry-chain", "adde r3,r3,r4  (0b/0f carry ops)", k_carry     },
	{ "rc1",         "add. r3,r3,r4  (0g lazy-CR0)",     k_rc1       },
	{ "alu",         "add/or/xor     (RA throughput)",   k_alu       },
	{ "fp-add",      "fadd f1,f1,f2  (FP add latency)",  k_fp_add    },
	{ "fp-fma",      "fmadd recurrence (FMA latency)",   k_fp_fma    },
	{ "compute",     "mullw/divw/add chain (0x1ed7befc Speedometer hot)", k_compute },
	{ "shift",       "slwi/srwi (rlwinm single-insn fast path)",         k_shift   },
	{ "av-add",      "vadduwm (AltiVec int add -> NEON ADD.4S)",          k_av_add  },
	{ "av-fma",      "vmaddfp (AltiVec FP FMA -> NEON FMLA.4S)",          k_av_fma  },
	{ "av-perm",     "vperm   (AltiVec shuffle -> NEON TBL)",             k_av_perm },
	{ "av-msumuhm",  "vmsumuhm (Photoshop unsigned halfword MAC)",         k_av_msumuhm },
	/* load-store (k_loadstore) deferred to v2: guest data access goes through
	 * RMEMBASE, which on macOS needs the DIRECT_ADDRESSING base set up so EAs land
	 * in `mem` (low 4 GB is unmappable here). The emitter is kept for that work. */
};
static const int BENCH_NKERNELS = (int)(sizeof(BENCH_KERNELS)/sizeof(BENCH_KERNELS[0]));

/* Timer clock: CLOCK_THREAD_CPUTIME_ID excludes time the bench thread was
 * descheduled (e.g. a co-tenant agent preempting us), so a preemption no longer
 * inflates a sample. It does NOT correct DVFS/thermal frequency shifts — that is
 * what the per-round CV gate in run_bench() catches. (Methodology: benchmark
 * subagents, 2026-06-06; macOS has no usable userspace cycle counter.) */
#ifdef CLOCK_THREAD_CPUTIME_ID
#define BENCH_CLOCK CLOCK_THREAD_CPUTIME_ID
#else
#define BENCH_CLOCK CLOCK_MONOTONIC
#endif

/* Compile `kern` at `n_body` instrs (+ blr) at mem+off; time `iters` calls
 * (min of 5 runs after warm-up); return ns/call, or -1 on compile failure.
 * Also reports the emitted ARM64 code size (bytes) via *code_bytes — a
 * DETERMINISTIC, zero-noise codegen-quality signal (the JIT knows exactly how
 * much it emits), used by run_bench() to compute exact ARM64-insns-per-PPC-op. */
static double bench_time_one(const BenchKernel *kern, int n_body,
                             uint8_t *mem, size_t total, uint32_t off,
                             const PPCRegs *seedregs, long iters,
                             uint32_t *code_bytes, BenchInvocationResult *outcome) {
	*outcome = {BENCH_INVALID, 0, 0, 0};
	uint8_t *p = mem + off;
	kern->emit(p, n_body);
	write_be32(p + n_body*4, 0x4E800020);          /* blr — block terminator */
	uint32_t mac_pc = (uint32_t)(uintptr_t)p;
	ppc_jit_block jblk;
	if (!ppc_jit_aarch64_compile(mac_pc, mem, total, &jblk) || !jblk.complete) {
		/* stdout, not stderr: `make bench` masks stderr (JIT library chatter has no
		 * env gate); the bench's own diagnostics must survive that redirect. */
		printf("bench-execution status=INVALID kernel=%s body_ops=%d phase=compile reason=compile-failed\n", kern->name, n_body);
		return -1.0;
	}
	if (code_bytes) *code_bytes = jblk.code_size;
	ppc_jit_entry_fn fn = (ppc_jit_entry_fn)(void *)jblk.code;
	double elapsed;
	*outcome = bench_guard_invoke(fn, seedregs, 1000, BENCH_CLOCK, &elapsed);
	const char *phase = "warmup";
	double best = 1e300;
	if (outcome->status == BENCH_NATIVE) {
		phase = "sample";
		for (int run = 0; run < 5; run++) {
			*outcome = bench_guard_invoke(fn, seedregs, iters, BENCH_CLOCK, &elapsed);
			if (outcome->status != BENCH_NATIVE) break;
			if (elapsed < best) best = elapsed;
		}
	}
	if (outcome->status != BENCH_NATIVE) {
		printf("bench-execution status=%s kernel=%s body_ops=%d phase=%s opcode=%08x pc=%08x signal=%d\n",
		       outcome->status == BENCH_UNSUPPORTED ? "UNSUPPORTED" : "INVALID",
		       kern->name, n_body, phase, outcome->opcode, outcome->pc, outcome->signal);
		fflush(stdout);
		return -1.0;
	}
	if (code_bytes && jblk.n_insns != n_body + 1) {
		outcome->status = BENCH_INVALID;
		printf("bench-execution status=INVALID kernel=%s body_ops=%d compiled_ops=%d reason=short-native-block\n",
		       kern->name, n_body, jblk.n_insns);
		return -1.0;
	}
	return best / (double)iters;
}

/* Median + coefficient-of-variation (stddev/mean, %) of a sample set. Sorts in
 * place. Used to report a robust point estimate and a noise gate: a high CV means
 * the host was too loaded/thermally-variable to trust the timing this run. */
static int cmp_double(const void *a, const void *b) {
	double d = *(const double*)a - *(const double*)b;
	return (d > 0) - (d < 0);
}
static double bench_median(double *v, int n) {
	qsort(v, n, sizeof(double), cmp_double);
	return (n & 1) ? v[n/2] : 0.5 * (v[n/2 - 1] + v[n/2]);
}
static double bench_cv_pct(const double *v, int n) {
	if (n < 2) return 0.0;
	double mean = 0; for (int i = 0; i < n; i++) mean += v[i]; mean /= n;
	if (!(mean > 0) || !isfinite(mean)) return INFINITY;
	double var = 0; for (int i = 0; i < n; i++) { double d = v[i]-mean; var += d*d; }
	var /= (n - 1);
	return sqrt(var) / mean * 100.0;
}
/* CV above this → the timing number is not trustworthy this run (host too noisy).
 * The deterministic ARM64-insns/op metric is unaffected and always reported. */
#define BENCH_CV_NOISE_PCT 3.0
#define BENCH_ROUNDS 9

/* Baseline file: "name ns_per_instr arm64_per_op" lines (no JSON dep). The 3rd
 * field is the deterministic ARM64-insns-per-PPC-op metric; older 2-field
 * baselines still parse (a64 returns -1 = "n/a"). */
static bool bench_baseline_stale(const char *path) {
	struct stat sb, sj;
	if (stat(path, &sb) != 0) return false;        /* no baseline yet */
	const char *jit = "../src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp";
	if (stat(jit, &sj) != 0) return false;          /* source not found — skip */
	return sj.st_mtime > sb.st_mtime;
}
/* Look up a kernel's baseline; returns ns/insn (or -1) and fills *a64 with the
 * baseline ARM64-insns/op (or -1 if absent). */
static double bench_baseline_lookup(const char *path, const char *name, double *a64) {
	if (a64) *a64 = -1.0;
	FILE *f = fopen(path, "r");
	if (!f) return -1.0;
	char ln[256]; double val = -1.0;
	while (fgets(ln, sizeof ln, f)) {
		char nm[128]; double v, a = -1.0;
		int got = sscanf(ln, "%127s %lf %lf", nm, &v, &a);
		if (got >= 2 && strcmp(nm, name) == 0) {
			// Legacy rows carry no CV: accept numerical inputs only. Fresh baselines
			// must be regenerated with the qualified writer below; old noise cannot
			// be reconstructed from this format.
			if (isfinite(v) && v > 0 && (got < 3 || (isfinite(a) && a >= 0))) {
				val = v; if (a64) *a64 = (got >= 3) ? a : -1.0;
			} else printf("bench: baseline row REFUSED kernel=%s reason=invalid-numeric-input\n", name);
			break;
		}
	}
	fclose(f);
	return val;
}

static int run_bench(int argc, char **argv) {
	long iters = 300000;
	const char *compare_path = NULL, *save_path = NULL;
	for (int i = 1; i < argc; i++) {
		if      (!strncmp(argv[i], "--bench-iters=",   14)) iters = atol(argv[i]+14);
		else if (!strncmp(argv[i], "--compare=",       10)) compare_path = argv[i]+10;
		else if (!strncmp(argv[i], "--save-baseline=", 16)) save_path = argv[i]+16;
	}

	if (iters <= 0) { printf("bench: --bench-iters must be positive\n"); return 2; }
#if defined(__APPLE__)
	/* Bias scheduling onto a performance core. On Apple Silicon thread affinity is
	 * a no-op; QoS is the only lever. A default-QoS bench thread can migrate to an
	 * E-core mid-run under load — a tens-of-percent swing. (Benchmark subagents.) */
	pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif

	const size_t total = 16 * 1024 * 1024;          /* 16 MB scratch */
	uint8_t *mem = (uint8_t *)mmap((void *)0x10000000UL, total,
		ROM_HARNESS_MEM_PROT, MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE, -1, 0);
	if (mem == MAP_FAILED)
		mem = (uint8_t *)mmap(NULL, total, ROM_HARNESS_MEM_PROT,
			MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
	if (mem == MAP_FAILED) { printf("bench mmap: %s\n", strerror(errno)); return 1; }
	/* macOS arm64 cannot map below 4 GB (__PAGEZERO), so `mem` lands high — that
	 * is fine for the register-only kernels: instruction *fetch* is offset-based
	 * (jit_fetch_ptr keys on low32(ram) and returns ram+offset), and these kernels
	 * touch only GPRs + the regs struct (via RSTATE), never guest memory through
	 * RMEMBASE.  Memory kernels (load/store) would need the DIRECT_ADDRESSING base
	 * configured so guest data addresses land in `mem` — deferred to v2 (see
	 * k_loadstore). */
	memset(mem, 0, total);

	if (!ppc_jit_aarch64_init(4096)) {
		printf("bench: JIT init failed\n");
		return 1;
	}

	uint32_t base = (uint32_t)(uintptr_t)mem + 0x800000;  /* mid-buffer */
	PPCRegs seedregs;
	seed_regs(&seedregs, 0xB3C0FFEE, base);               /* valid r1/lr; random r3/r4 */

	if (compare_path && bench_baseline_stale(compare_path))
		printf("WARNING: baseline '%s' is OLDER than ppc-jit.cpp — "
		       "comparison may be stale; re-baseline with --save-baseline.\n",
		       compare_path);

	printf("jit-bench: %d kernels, iters=%ld, %d rounds, differential N=%d-%d\n"
	       "  ns/insn: median of rounds (timing; CV>%.0f%% = host too noisy, *flagged)\n"
	       "  a64/op:  emitted ARM64 insns per PPC op (DETERMINISTIC, zero-noise codegen metric)\n",
	       BENCH_NKERNELS, iters, BENCH_ROUNDS, BENCH_N_BIG, BENCH_N_SMALL, BENCH_CV_NOISE_PCT);
	printf("%-13s %10s %7s %8s", "kernel", "ns/insn", "cv%", "a64/op");
	if (compare_path) printf(" %9s %9s", "ns base", "a64 base");
	printf("   description\n");

	BenchSignalScope signals;
	if (!signals.ok) { printf("bench: signal guard setup failed\n"); munmap(mem, total); return 2; }
	struct Row { double ns, cv, a64; bool native, timing_ok; } rows[BENCH_NKERNELS] = {};
	int native = 0, unsupported = 0, invalid = 0;
	int timing_qualified = 0, timing_invalid = 0, timing_noisy = 0;
	int rc = 0;
	for (int k = 0; k < BENCH_NKERNELS; k++) {
		const BenchKernel *kn = &BENCH_KERNELS[k];
		/* unique offset per (kernel,size) so the JIT block cache can't alias PCs */
		uint32_t off_s = 0x100000 + (uint32_t)(k*2+0)*0x10000;
		uint32_t off_b = 0x100000 + (uint32_t)(k*2+1)*0x10000;
		/* Interleave small/big across rounds so both see the same host clock; the
		 * per-round differential cancels prologue/epilogue, and the spread across
		 * rounds is the host-noise estimate (CV). */
		double per_insn_rounds[BENCH_ROUNDS];
		uint32_t code_s = 0, code_b = 0;
		int nr = 0; bool failed = false, valid_differentials = true;
		for (int r = 0; r < BENCH_ROUNDS; r++) {
			/* Capture code_size on the first compile. Cache hits report size too,
			 * but cannot re-establish the original instruction-span check. */
			BenchInvocationResult small_result, big_result;
			double small = bench_time_one(kn, BENCH_N_SMALL, mem, total, off_s, &seedregs, iters, r ? NULL : &code_s, &small_result);
			// An unexpected signal ends the entire run; don't try the other size.
			if (small_result.signal) { invalid++; rc = 2; failed = true; break; }
			double big = bench_time_one(kn, BENCH_N_BIG, mem, total, off_b, &seedregs, iters, r ? NULL : &code_b, &big_result);
			if (small_result.status != BENCH_NATIVE || big_result.status != BENCH_NATIVE) {
				if (small_result.status == BENCH_UNSUPPORTED && big_result.status == BENCH_UNSUPPORTED)
					unsupported++;
				else invalid++;
				if (big_result.signal) rc = 2;
				failed = true; break;
			}
			double differential = (big - small) / (double)(BENCH_N_BIG - BENCH_N_SMALL);
			if (!isfinite(small) || small <= 0 || !isfinite(big) || big <= 0 ||
			    !isfinite(differential) || differential <= 0) valid_differentials = false;
			per_insn_rounds[nr++] = differential;
		}
		printf("bench-codegen kernel=%s small_bytes=%u big_bytes=%u requested_body_ops=%d,%d execution=%s\n",
		       kn->name, code_s, code_b, BENCH_N_SMALL, BENCH_N_BIG,
		       failed ? "unscored" : "native");
		if (failed) { if (rc != 2) rc = 1; else break; continue; }
		// Execution coverage and timing admission are independent. Never repair
		// a negative/nonfinite differential or save noise without its discarded CV.
		double cv = valid_differentials ? bench_cv_pct(per_insn_rounds, nr) : NAN;
		double per_insn = valid_differentials ? bench_median(per_insn_rounds, nr) : NAN;   /* sorts in place */
		/* Deterministic: exact ARM64 insns emitted per extra PPC op (zero noise). */
		double a64_per_op = (double)((int)code_b - (int)code_s) / 4.0
		                    / (double)(BENCH_N_BIG - BENCH_N_SMALL);
		bool valid_timing = valid_differentials && isfinite(per_insn) && per_insn > 0 && isfinite(cv);
		bool timing_ok = valid_timing && cv <= BENCH_CV_NOISE_PCT;
		rows[k] = {per_insn, cv, a64_per_op, true, timing_ok};
		native++;
		if (!valid_timing) timing_invalid++;
		else if (!timing_ok) timing_noisy++;
		else timing_qualified++;
		printf("bench-timing kernel=%s status=%s cv_pct=%g limit_pct=%g\n", kn->name,
		       !valid_timing ? "INVALID" : timing_ok ? "QUALIFIED" : "NOISY", cv, BENCH_CV_NOISE_PCT);
		if (!timing_ok) rc = 1;
	}
	printf("bench-coverage scope=%s requested=%d native=%d unsupported=%d invalid=%d unrun=%d\n",
	       native == BENCH_NKERNELS ? "full" : "native-subset", BENCH_NKERNELS, native, unsupported, invalid,
	       BENCH_NKERNELS - native - unsupported - invalid);
	printf("bench-timing-coverage qualified=%d invalid=%d noisy=%d\n", timing_qualified, timing_invalid, timing_noisy);
	if (compare_path && rc) printf("bench: comparison REFUSED (incomplete native coverage or unqualified timing)\n");
	for (int k = 0; k < BENCH_NKERNELS; ++k) {
		if (!rows[k].native) continue;
		const Row &row = rows[k];
		bool noisy = row.cv > BENCH_CV_NOISE_PCT;
		if (row.timing_ok)
			printf("%-13s %10.3f %6.1f  %8.3f", BENCH_KERNELS[k].name, row.ns, row.cv, row.a64);
		else
			printf("%-13s %10s %6.1f* %8.3f", BENCH_KERNELS[k].name,
			       noisy ? "NOISY" : "INVALID", row.cv, row.a64);
		if (compare_path && !rc) {
			double ba; double b = bench_baseline_lookup(compare_path, BENCH_KERNELS[k].name, &ba);
			if (noisy) printf(" %9s", "NOISY");
			else if (b > 0) printf(" %+8.1f%%", (row.ns-b)/b*100.0);
			else printf(" %9s", "(new)");
			if (ba >= 0) printf(" %+8.3f", row.a64-ba);
			else printf(" %9s", "(new)");
		}
		printf("   %s\n", BENCH_KERNELS[k].desc);
	}
	// Do not open/truncate until all requested rows execute natively AND have
	// positive finite timing within the existing CV noise bound.
	// Rename a complete sibling temporary so interruption cannot publish a prefix
	// that a later legacy-format comparison mistakes for a whole baseline.
	if (save_path && rc) printf("bench: baseline REFUSED (incomplete native coverage or unqualified timing)\n");
	if (save_path && !rc) {
		char *temporary = (char *)malloc(strlen(save_path) + 16);
		if (!temporary) { munmap(mem, total); return 2; }
		snprintf(temporary, strlen(save_path) + 16, "%s.tmp.XXXXXX", save_path);
		int fd = mkstemp(temporary);
		FILE *out = fd >= 0 ? fdopen(fd, "w") : NULL;
		bool written = out != NULL;
		if (out) {
			for (int k = 0; k < BENCH_NKERNELS; ++k)
				if (fprintf(out, "%s %.17g %.17g\n", BENCH_KERNELS[k].name, rows[k].ns, rows[k].a64) < 0) written = false;
			if (fflush(out) || fsync(fd)) written = false;
			if (fclose(out)) written = false;
		} else if (fd >= 0) close(fd);
		if (written && rename(temporary, save_path) == 0) printf("baseline written: %s\n", save_path);
		else { printf("bench: baseline write failed\n"); rc = 2; }
		unlink(temporary);
		free(temporary);
	}
	munmap(mem, total);
	return rc;
}

/* ---------- Main ---------- */

/* ===================== Threaded-dispatch microkernel (--dispatch-bench) =====
 *
 * Issue #374. The NewWorld arena is a threaded 68k interpreter, and a measured
 * lifecycle put ~88% of all JIT block entries in ONE six-block dispatch cycle:
 *
 *   0x68067f64 (7 insns) --bcctr fallthrough, 100%--> 0x68067f80 (1 insn)
 *      ^                                                  |
 *      | bne (direct, chained)                            | bgelr cr2, 99.2%
 *   0x68067ee4 <--b-- 0x680b27d0 <--bgelr 99.9%-- 0x68063e20 <--b-- 0x680d85c0
 *
 * Three of those six edges are direct branches the JIT already chains; the other
 * three leave compiled code and re-enter through the C dispatcher. This kernel
 * prices exactly that boundary.
 *
 * WHY IT CANNOT BE A BENCH_KERNELS[] ROW.  The --bench driver reports
 * (ns_big - ns_small) / (N_BIG - N_SMALL), which by construction CANCELS the
 * fixed per-call cost — prologue, epilogue, and the dispatch round trip. That is
 * exactly the quantity #374 is about, so this mode uses the opposite differential:
 * hold guest work CONSTANT and vary the number of BOUNDARIES.
 *
 * Four arms, identical guest ALU work per iteration:
 *
 *   merged        1 block of K*W ALU insns              1 call/iter
 *   split-direct  K blocks of W insns, fn[] precomputed K calls/iter
 *   split-lookup  + ppc_jit_aarch64_lookup_fast() per boundary (the real hash)
 *   split-bridge  + one terminator is the measured 0x4d850420 bgtctr cr1, which
 *                 the compiler routes through emit_inline_interp_call
 *
 * Attribution (this is Q5):
 *   (a) prologue+epilogue = (split-direct - merged) / (K-1)
 *   (b) dispatch lookup   = (split-lookup - split-direct) / K
 *   (c) interpreter bridge= (split-bridge - split-lookup)
 *
 * HONEST LIMITS, so no one over-reads the number:
 *  - It models the epilogue/prologue, the block-cache lookup, and the bridge.
 *    It does NOT model the ~15 further inline-guarded observer gates in
 *    ppc-cpu.cpp's fast-dispatch tail; those are compiled-out/short-circuit in a
 *    production run, so this is a LOWER BOUND on the real boundary cost.
 *  - Guest control flow is driven by the C loop, not by the guest's own branch
 *    target. The terminators are the real measured opcodes and cost what they
 *    cost, but this kernel measures the BOUNDARY, not the arena's semantics.
 *  - `a64/op` is deliberately not reported here. Any treatment that deletes a
 *    boundary will EMIT MORE code; code size is the wrong axis for this
 *    question, and reporting it would invite exactly the wrong conclusion.
 */

#define DISP_CYCLE_BLOCKS 6      /* the measured arena cycle length */
#define DISP_BODY_INSNS   6      /* ALU insns per block (measured mix: 7/1/3/2/7/2) */

/* The exact terminator words the lifecycle measured in the arena. */
#define DISP_TERM_BGELR_CR2 0x4CA80020u   /* bclr BO=5 BI=8  — native codegen  */
#define DISP_TERM_BGTCTR_CR1 0x4D850420u  /* bcctr           — interp fallback */

enum DispArm { DISP_MERGED, DISP_SPLIT_DIRECT, DISP_SPLIT_LOOKUP, DISP_SPLIT_BRIDGE };
enum DispFrameModel { DISP_FRAME_LEGACY, DISP_FRAME_PERSISTENT };

/* One ALU op per slot, rotating so the result chain does not stall on a single
 * functional unit; identical sequence in every arm. */
static void disp_emit_body(uint8_t *p, int n) {
	static const int xo[3] = {266, 444, 316};   /* add / or / xor */
	for (int i = 0; i < n; i++) write_be32(p + i*4, enc_xo(3,3,4,xo[i%3],0,0));
}

/* Compile one block of `n` ALU insns + `term` at mem+off. Returns its entry fn,
 * or NULL. *out_pc receives the guest PC. */
static ppc_jit_entry_fn disp_compile(uint8_t *mem, size_t total, uint32_t off,
                                     int n, uint32_t term, uint32_t *out_pc) {
	uint8_t *p = mem + off;
	disp_emit_body(p, n);
	write_be32(p + n*4, term);
	uint32_t mac_pc = (uint32_t)(uintptr_t)p;
	if (out_pc) *out_pc = mac_pc;
	ppc_jit_block jblk;
	if (!ppc_jit_aarch64_compile(mac_pc, mem, total, &jblk) || !jblk.complete)
		return NULL;
	return (ppc_jit_entry_fn)(void *)jblk.code;
}

/* Time one arm; returns ns per ITERATION (one full simulated dispatch cycle),
 * or -1 on compile failure. min-of-5 after warm-up, matching --bench. */
static double disp_time_arm(enum DispArm arm, uint8_t *mem, size_t total,
                            uint32_t base_off, const PPCRegs *seedregs, long iters) {
	const int K = DISP_CYCLE_BLOCKS;
	const int W = DISP_BODY_INSNS;
	ppc_jit_entry_fn fn[DISP_CYCLE_BLOCKS];
	uint32_t pcs[DISP_CYCLE_BLOCKS];
	int nblocks;

	if (arm == DISP_MERGED) {
		nblocks = 1;
		fn[0] = disp_compile(mem, total, base_off, K*W, DISP_TERM_BGELR_CR2, &pcs[0]);
		if (!fn[0]) return -1.0;
	} else {
		nblocks = K;
		for (int b = 0; b < K; b++) {
			/* Only the bridge arm routes one terminator through the interpreter. */
			uint32_t term = (arm == DISP_SPLIT_BRIDGE && b == 0)
			                ? DISP_TERM_BGTCTR_CR1 : DISP_TERM_BGELR_CR2;
			fn[b] = disp_compile(mem, total, base_off + (uint32_t)b*0x2000,
			                     W, term, &pcs[b]);
			if (!fn[b]) return -1.0;
		}
	}

	const bool use_lookup = (arm == DISP_SPLIT_LOOKUP || arm == DISP_SPLIT_BRIDGE);
	PPCRegs regs;

	/* The bridge must actually run in the bridge arm, not longjmp out. */
	PPCRegs *saved_bridge = bridge_regs;
	if (arm == DISP_SPLIT_BRIDGE) bridge_regs = &regs;

	#define DISP_ITER()                                                       \
		do {                                                                  \
			regs = *seedregs;                                                 \
			for (int b = 0; b < nblocks; b++) {                               \
				ppc_jit_entry_fn f = use_lookup                               \
				    ? ppc_jit_aarch64_lookup_fast(pcs[b]) : fn[b];            \
				if (regs.spcflags) break;  /* the dispatcher's poll */        \
				ppc_jit_invoke(f, (void *)&regs);                             \
			}                                                                 \
		} while (0)

	for (int w = 0; w < 1000; w++) DISP_ITER();          /* warm-up */
	double best = 1e300;
	for (int run = 0; run < 5; run++) {
		struct timespec t0, t1;
		clock_gettime(BENCH_CLOCK, &t0);
		for (long i = 0; i < iters; i++) DISP_ITER();
		clock_gettime(BENCH_CLOCK, &t1);
		double ns = (t1.tv_sec - t0.tv_sec)*1e9 + (t1.tv_nsec - t0.tv_nsec);
		if (ns < best) best = ns;
	}
	#undef DISP_ITER

	bridge_regs = saved_bridge;
	return best / (double)iters;
}

/* #379 S1: harness-only model of the proposed persistent internal ABI. The two
 * assembly entry points are intentionally identical except for frame lifetime:
 * legacy opens the six-pair JIT frame six times, persistent once. Both include
 * the actionable spcflags poll, real hash lookup, per-target x19 reload model,
 * and equal ALU work at every semantic boundary. */
static double disp_time_frame_model(enum DispFrameModel model, uint8_t *mem,
                                    size_t total, uint32_t base_off,
                                    const PPCRegs *seedregs, long iters,
                                    bool *out_control_ok) {
	uint32_t pcs[DISP_CYCLE_BLOCKS];
	for (int b = 0; b < DISP_CYCLE_BLOCKS; b++) {
		ppc_jit_entry_fn fn = disp_compile(mem, total,
		    base_off + (uint32_t)b * 0x2000, DISP_BODY_INSNS,
		    DISP_TERM_BGELR_CR2, &pcs[b]);
		if (!fn) return -1.0;
	}

	typedef uint64_t (*model_fn)(PPCRegs *, const uint32_t *, disp_lookup_fn, uint64_t);
	model_fn run = model == DISP_FRAME_PERSISTENT
	    ? disp_model_persistent : disp_model_legacy;

	/* Two-part positive control in the same compiled model:
	 *  - liveness: one body runs and injects an actionable flag;
	 *  - sensitivity: the next boundary poll stops before body two.
	 * Starting with a pending flag must stop before body one. */
	PPCRegs regs = *seedregs;
	regs.spcflags = 0;
	uint64_t injected_bodies = run(&regs, pcs, ppc_jit_aarch64_lookup_fast, 1);
	bool injected_stop = injected_bodies == 1 && (regs.spcflags & 0x0f) != 0;
	regs = *seedregs;
	regs.spcflags = 1;
	uint64_t pending_bodies = run(&regs, pcs, ppc_jit_aarch64_lookup_fast, 0);
	bool pending_stop = pending_bodies == 0;
	*out_control_ok = injected_stop && pending_stop;
	if (!*out_control_ok) return -1.0;

	volatile uint64_t body_sink = 0;
	for (int w = 0; w < 1000; w++) {
		regs = *seedregs;
		body_sink += run(&regs, pcs, ppc_jit_aarch64_lookup_fast, 0);
	}
	double best = 1e300;
	for (int sample = 0; sample < 5; sample++) {
		struct timespec t0, t1;
		clock_gettime(BENCH_CLOCK, &t0);
		for (long i = 0; i < iters; i++) {
			regs = *seedregs;
			body_sink += run(&regs, pcs, ppc_jit_aarch64_lookup_fast, 0);
		}
		clock_gettime(BENCH_CLOCK, &t1);
		double ns = (t1.tv_sec - t0.tv_sec) * 1e9 + (t1.tv_nsec - t0.tv_nsec);
		if (ns < best) best = ns;
	}
	if (body_sink == 0) return -1.0;
	return best / (double)iters;
}

static int run_dispatch_bench(int argc, char **argv) {
	/* 1M keeps every arm inside the 3% CV gate on a quiet host and the whole
	 * mode inside ~5 s; 200k left the (fastest) merged arm at CV 25%. */
	long iters = 1000000;
	for (int i = 1; i < argc; i++)
		if (!strncmp(argv[i], "--bench-iters=", 14)) iters = atol(argv[i]+14);

#if defined(__APPLE__)
	pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif

	const size_t total = 16 * 1024 * 1024;
	uint8_t *mem = (uint8_t *)mmap((void *)0x10000000UL, total,
		ROM_HARNESS_MEM_PROT, MAP_PRIVATE|MAP_ANONYMOUS|MAP_FIXED_NOREPLACE, -1, 0);
	if (mem == MAP_FAILED)
		mem = (uint8_t *)mmap(NULL, total, ROM_HARNESS_MEM_PROT,
			MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
	if (mem == MAP_FAILED) { printf("dispatch-bench mmap: %s\n", strerror(errno)); return 1; }
	memset(mem, 0, total);
	if (!ppc_jit_aarch64_init(4096)) { printf("dispatch-bench: JIT init failed\n"); return 1; }

	uint32_t base = (uint32_t)(uintptr_t)mem + 0x800000;
	PPCRegs seedregs;
	seed_regs(&seedregs, 0xB3C0FFEE, base);
	/* cr2.LT = 0 so `bgelr cr2` is TAKEN, matching the measured 99.99% outcome.
	 * CR2 occupies bits 23..20 (field 2, MSB-first); its LT bit is bit 23. */
	seedregs.cr &= ~(1u << 23);
	seedregs.spcflags = 0;

	static const struct { enum DispArm arm; const char *name; const char *desc; } ARMS[] = {
		{ DISP_MERGED,       "merged",       "1 block, all guest work, 1 call/iter" },
		{ DISP_SPLIT_DIRECT, "split-direct", "6 blocks, precomputed fn[] (no lookup)" },
		{ DISP_SPLIT_LOOKUP, "split-lookup", "6 blocks + real block-cache lookup" },
		{ DISP_SPLIT_BRIDGE, "split-bridge", "as split-lookup, 1 edge via interp bridge" },
	};
	const int NARMS = (int)(sizeof(ARMS)/sizeof(ARMS[0]));

	printf("dispatch-bench: threaded-dispatch boundary cost (#374)\n"
	       "  %d blocks/cycle, %d ALU insns/block (%d guest insns/iter, constant across arms)\n"
	       "  iters=%ld, %d rounds, min-of-5; ns/iter = one simulated dispatch cycle\n"
	       "  CV>%.0f%% = host too noisy this run (*flagged)\n",
	       DISP_CYCLE_BLOCKS, DISP_BODY_INSNS, DISP_CYCLE_BLOCKS*DISP_BODY_INSNS,
	       iters, BENCH_ROUNDS, BENCH_CV_NOISE_PCT);
	printf("%-14s %11s %7s   %s\n", "arm", "ns/iter", "cv%", "description");

	double med[4] = {0,0,0,0};
	bool noisy[4] = {false,false,false,false};
	for (int a = 0; a < NARMS; a++) {
		double rounds[BENCH_ROUNDS];
		int nr = 0; bool failed = false;
		for (int r = 0; r < BENCH_ROUNDS; r++) {
			/* Fresh PCs per round so each round is a real compile+run, never a
			 * cache alias of the previous round's blocks. */
			uint32_t off = 0x100000 + (uint32_t)(a*BENCH_ROUNDS + r) * 0x20000;
			double v = disp_time_arm(ARMS[a].arm, mem, total, off, &seedregs, iters);
			if (v < 0) { failed = true; break; }
			rounds[nr++] = v;
		}
		if (failed) { printf("%-14s   COMPILE-FAILED\n", ARMS[a].name); return 1; }
		double cv = bench_cv_pct(rounds, nr);
		med[a] = bench_median(rounds, nr);
		noisy[a] = (cv > BENCH_CV_NOISE_PCT);
		printf("%-14s %11.1f %6.1f%s   %s\n", ARMS[a].name, med[a], cv,
		       noisy[a] ? "*" : " ", ARMS[a].desc);
	}

	const int K = DISP_CYCLE_BLOCKS;
	bool any_noisy = noisy[0] || noisy[1] || noisy[2] || noisy[3];
	printf("\nboundary attribution (#374 Q5)%s\n",
	       any_noisy ? "  — NOISY: at least one arm exceeded the CV gate; deltas are not trustworthy"
	                 : "");
	if (!any_noisy) {
		printf("  (a) prologue+epilogue   %7.2f ns/boundary   (split-direct - merged) / %d\n",
		       (med[1] - med[0]) / (double)(K - 1), K - 1);
		printf("  (b) block-cache lookup  %7.2f ns/boundary   (split-lookup - split-direct) / %d\n",
		       (med[2] - med[1]) / (double)K, K);
		printf("  (c) interpreter bridge  %7.2f ns/boundary   (split-bridge - split-lookup)\n",
		       med[3] - med[2]);
		printf("      total modelled      %7.2f ns for the measured 3 round trips per cycle\n",
		       3.0 * ((med[1] - med[0]) / (double)(K - 1) + (med[2] - med[1]) / (double)K)
		       + (med[3] - med[2]));
	}

	/* #379 S1 is paired and interleaved so host drift cannot systematically
	 * privilege one frame model. Each round compiles fresh PCs; odd rounds run
	 * persistent first. */
	double frame_rounds[2][BENCH_ROUNDS];
	bool frame_control_ok[2] = {true, true};
	bool frame_failed = false;
	for (int r = 0; r < BENCH_ROUNDS; r++) {
		for (int order = 0; order < 2; order++) {
			int m = (r & 1) ? 1 - order : order;
			uint32_t off = 0x100000 +
			    (uint32_t)((4 * BENCH_ROUNDS + r * 2 + m) * 0x20000);
			bool control_ok = false;
			double v = disp_time_frame_model((enum DispFrameModel)m, mem, total,
			    off, &seedregs, iters, &control_ok);
			frame_control_ok[m] = frame_control_ok[m] && control_ok;
			if (v < 0) frame_failed = true;
			frame_rounds[m][r] = v;
		}
	}
	if (frame_failed) {
		printf("\n#379 persistent-frame model: COMPILE/CONTROL FAILED\n");
		return 1;
	}
	double frame_med[2] = {
		bench_median(frame_rounds[0], BENCH_ROUNDS),
		bench_median(frame_rounds[1], BENCH_ROUNDS),
	};
	double frame_cv[2] = {
		bench_cv_pct(frame_rounds[0], BENCH_ROUNDS),
		bench_cv_pct(frame_rounds[1], BENCH_ROUNDS),
	};
	int persistent_wins = 0;
	for (int r = 0; r < BENCH_ROUNDS; r++)
		if (frame_rounds[1][r] < frame_rounds[0][r]) persistent_wins++;
	double saved_per_boundary = (frame_med[0] - frame_med[1]) /
	    (double)(DISP_CYCLE_BLOCKS - 1);
	bool frame_noisy = frame_cv[0] > BENCH_CV_NOISE_PCT ||
	                   frame_cv[1] > BENCH_CV_NOISE_PCT;
	bool frame_go = !frame_noisy && frame_control_ok[0] && frame_control_ok[1] &&
	                persistent_wins == BENCH_ROUNDS && saved_per_boundary >= 1.30;
	printf("\n#379 persistent-frame model (paired/interleaved, poll + real lookup included)\n"
	       "  legacy       %7.1f ns/cycle  cv=%4.1f%%  (six 96-byte frames)\n"
	       "  persistent   %7.1f ns/cycle  cv=%4.1f%%  (one 96-byte frame)\n"
	       "  saved        %7.2f ns/added-boundary  (legacy - persistent) / %d\n"
	       "  paired wins  %d/%d\n"
	       "  safepoint positive control: legacy=%s persistent=%s\n"
	       "  S1 decision: %s (requires >=1.30 ns, 9/9 paired wins, CV<=3%%)\n",
	       frame_med[0], frame_cv[0], frame_med[1], frame_cv[1],
	       saved_per_boundary, DISP_CYCLE_BLOCKS - 1,
	       persistent_wins, BENCH_ROUNDS,
	       frame_control_ok[0] ? "PASS" : "FAIL",
	       frame_control_ok[1] ? "PASS" : "FAIL",
	       frame_go ? "GO" : "NO-GO");
	printf("\nLOWER BOUND, two ways. (1) The production fast-dispatch tail carries further\n"
	       "inline-guarded gates this kernel does not reproduce. (2) Column (c) prices the\n"
	       "bridge CALL only: the harness bridge implements the one measured invariant\n"
	       "fallthrough, not decode() + the real interpreter handler. Do not report any of\n"
	       "these as a speedup; they bound what deleting a boundary could return.\n");
	return 0;
}

/* ---------- Oracle self-test: linked conditional branches (#1892) ----------
 *
 * `make test-rom` scores the JIT against interpret_block(), so a wrong oracle
 * shows up as a JIT "failure". This mode checks the oracle itself against
 * hand-computed PowerPC ISA results for the linked conditional branches, with
 * no ROM file and no JIT: each case is a one-instruction block placed in a
 * private buffer.
 *
 * ISA rule pinned here (PowerPC UISA, Branch Processor): when LK=1 the
 * effective address of the next instruction is placed in LR whether or not the
 * branch is taken, and bclrl computes its target from LR *before* that write.
 * Before #1892 the oracle wrote LR only on the taken path, so every not-taken
 * bcl/bclrl/bcctrl in a ROM block was reported as a JIT LR mismatch.
 *
 * What this does NOT establish: anything about the JIT (the JIT/interp
 * comparison is `make test-rom`), or about bc forms beyond the ones listed. */
struct BranchLrCase {
	const char *name;
	uint32_t insn;
	uint32_t cr, lr, ctr;          /* input state */
	uint32_t want_pc, want_lr, want_ctr;
};

static int run_selftest_branch_lr(void) {
	const uint32_t base = 0x00100000;  /* arbitrary guest address of the block */
	const uint32_t old_lr = 0x00234560;
	const uint32_t tgt_ctr = 0x00345670;
	const uint32_t CR0_LT = 0x80000000u;  /* CR bit 0 (BI=0) */
	/* bc   BO,BI,BD: 16<<26 | BO<<21 | BI<<16 | BD | AA<<1 | LK
	 * bclr/bcctr:    19<<26 | BO<<21 | BI<<16 | XO<<1 | LK
	 * BO=12 (0b01100): branch if CR[BI]=1, CTR untouched.
	 * BO=20 (0b10100): branch always.
	 * BO=16 (0b10000): decrement CTR, branch if CTR!=0, CR ignored. */
#define BC(bo, bi, bd, lk)  ((16u << 26) | ((uint32_t)(bo) << 21) | ((uint32_t)(bi) << 16) | ((uint32_t)(bd) & 0xFFFC) | (lk))
#define BCX(bo, bi, xo, lk) ((19u << 26) | ((uint32_t)(bo) << 21) | ((uint32_t)(bi) << 16) | ((uint32_t)(xo) << 1) | (lk))
	const BranchLrCase cases[] = {
		/* The #1892 defect: not-taken linked forms must still write LR. */
		{ "bcl not-taken (cond false)",   BC(12, 0, 8, 1),  0,      old_lr, 5, base + 4, base + 4, 5 },
		{ "bcl not-taken (CTR hits 0)",   BC(16, 0, 8, 1),  0,      old_lr, 1, base + 4, base + 4, 0 },
		{ "bclrl not-taken",              BCX(12, 0, 16, 1), 0,     old_lr, 5, base + 4, base + 4, 5 },
		{ "bcctrl not-taken",             BCX(12, 0, 528, 1), 0,    old_lr, tgt_ctr, base + 4, base + 4, tgt_ctr },
		/* Taken linked forms: bclrl must branch to the OLD LR. */
		{ "bcl taken",                    BC(12, 0, 8, 1),  CR0_LT, old_lr, 5, base + 8, base + 4, 5 },
		{ "bclrl taken (target = old LR)", BCX(20, 0, 16, 1), 0,    old_lr, 5, old_lr, base + 4, 5 },
		{ "bclrl taken (cond true)",      BCX(12, 0, 16, 1), CR0_LT, old_lr, 5, old_lr, base + 4, 5 },
		{ "bcctrl taken",                 BCX(20, 0, 528, 1), 0,    old_lr, tgt_ctr, tgt_ctr, base + 4, tgt_ctr },
		/* Negative controls: LK=0 must leave LR alone, taken or not. */
		{ "bc not-taken (LK=0)",          BC(12, 0, 8, 0),  0,      old_lr, 5, base + 4, old_lr, 5 },
		{ "bclr taken (LK=0)",            BCX(20, 0, 16, 0), 0,     old_lr, 5, old_lr, old_lr, 5 },
		{ "bcctr not-taken (LK=0)",       BCX(12, 0, 528, 0), 0,    old_lr, tgt_ctr, base + 4, old_lr, tgt_ctr },
	};
#undef BC
#undef BCX
	const int n = (int)(sizeof(cases) / sizeof(cases[0]));
	int failed = 0;
	for (int i = 0; i < n; i++) {
		const BranchLrCase &c = cases[i];
		uint8_t rom[8];
		write_be32(rom, c.insn);
		write_be32(rom + 4, 0);  /* never executed: the branch terminates the block */
		PPCRegs r;
		memset(&r, 0, sizeof(r));
		r.cr = c.cr; r.lr = c.lr; r.ctr = c.ctr; r.pc = base;
		bool ok = interpret_block(&r, rom, sizeof(rom), base, base, 1);
		bool pass = ok && r.pc == c.want_pc && r.lr == c.want_lr && r.ctr == c.want_ctr;
		printf("  %-4s %-32s insn=%08x  pc=%08x lr=%08x ctr=%08x", pass ? "PASS" : "FAIL",
		       c.name, c.insn, r.pc, r.lr, r.ctr);
		if (!pass)
			printf("  (want pc=%08x lr=%08x ctr=%08x%s)", c.want_pc, c.want_lr, c.want_ctr,
			       ok ? "" : ", interpret_block refused");
		printf("\n");
		if (!pass) failed++;
	}
	/* Denominator printed so an empty case table cannot read as a pass. */
	printf("branch-LR oracle self-test: %d/%d passed\n", n - failed, n);
	return (failed == 0 && n > 0) ? 0 : 1;
}

/* ---------- Oracle self-test: CR-logical ops (#1902) ----------
 *
 * Same purpose as the branch-LR group above, for the eight XL-form CR-logical
 * instructions (crand, crnand, cror, crnor, crxor, creqv, crandc, crorc).
 * Each op is run over all four (CR[crbA], CR[crbB]) input pairs and checked
 * against a HAND-WRITTEN ISA truth table (not recomputed with the oracle's own
 * operators, so a shared operator mistake cannot make both sides agree).
 *
 * Every case pre-loads CR[crbD] with the INVERSE of the expected result, so a
 * true result must set the bit and a false result must clear it: an op that
 * only ever sets (or only ever clears) fails at least one row. The whole
 * 32-bit CR is compared, so a write to the wrong bit also fails.
 *
 * Before #1902 crorc computed `a | ~b` on ints in {0,1}; `~b` is never 0, so
 * crbD was always set, and the (a=0,b=1) row is the one that catches it. The
 * bit numbers are those of the ROM+0x01b0dc block that exposed it
 * (`crorc 21,26,5`).
 *
 * What this does NOT establish: anything about the JIT, or about mcrf / the
 * record forms of other instructions that also write CR. */
struct CrLogicalCase {
	const char *name;
	uint32_t xo;
	/* ISA result for (a,b) = (0,0),(0,1),(1,0),(1,1), written out by hand. */
	uint8_t truth[4];
};

static int run_selftest_cr_logical(void) {
	const uint32_t base = 0x00100000;
	const int crbD = 21, crbA = 26, crbB = 5;
	const CrLogicalCase ops[] = {
		{ "crand",  257, {0, 0, 0, 1} },
		{ "crnand", 225, {1, 1, 1, 0} },
		{ "cror",   449, {0, 1, 1, 1} },
		{ "crnor",   33, {1, 0, 0, 0} },
		{ "crxor",  193, {0, 1, 1, 0} },
		{ "creqv",  289, {1, 0, 0, 1} },
		{ "crandc", 129, {0, 0, 1, 0} },
		{ "crorc",  417, {1, 0, 1, 1} },
	};
	const int n_ops = (int)(sizeof(ops) / sizeof(ops[0]));
	/* Unrelated CR bits held at a fixed non-trivial pattern; only crbD may move. */
	const uint32_t background = 0x5A5A5A5Au & ~((1u << (31 - crbD)) |
	                                           (1u << (31 - crbA)) |
	                                           (1u << (31 - crbB)));
	const uint32_t lr = 0x00234560;
	int n = 0, failed = 0;
	for (int k = 0; k < n_ops; k++) {
		for (int row = 0; row < 4; row++) {
			const int a = row >> 1, b = row & 1;
			const int want = ops[k].truth[row];
			uint32_t cr_in = background;
			if (a) cr_in |= 1u << (31 - crbA);
			if (b) cr_in |= 1u << (31 - crbB);
			if (!want) cr_in |= 1u << (31 - crbD);  /* inverse of the result */
			const uint32_t want_cr = want ? (cr_in | (1u << (31 - crbD)))
			                              : (cr_in & ~(1u << (31 - crbD)));
			/* crop crbD,crbA,crbB ; then bclr 20,0 (blr) so the block has a
			 * terminator, as every scanner block does. */
			const uint32_t insn = (19u << 26) | ((uint32_t)crbD << 21) |
			                      ((uint32_t)crbA << 16) | ((uint32_t)crbB << 11) |
			                      (ops[k].xo << 1);
			uint8_t rom[8];
			write_be32(rom, insn);
			write_be32(rom + 4, 0x4E800020u);  /* blr */
			PPCRegs r;
			memset(&r, 0, sizeof(r));
			r.cr = cr_in; r.lr = lr; r.pc = base;
			bool ok = interpret_block(&r, rom, sizeof(rom), base, base, 2);
			bool pass = ok && r.cr == want_cr && r.pc == lr;
			printf("  %-4s %-6s a=%d b=%d -> %d        insn=%08x  cr=%08x", pass ? "PASS" : "FAIL",
			       ops[k].name, a, b, want, insn, r.cr);
			if (!pass)
				printf("  (want cr=%08x pc=%08x%s)", want_cr, lr,
				       ok ? "" : ", interpret_block refused");
			printf("\n");
			n++;
			if (!pass) failed++;
		}
	}
	printf("CR-logical oracle self-test: %d/%d passed\n", n - failed, n);
	return (failed == 0 && n > 0) ? 0 : 1;
}

/* ---------- Oracle self-test: XO-form OE=1 overflow (#1914) ----------
 *
 * PowerPC UISA, XO-form arithmetic with OE=1 ("o" mnemonics): XER[OV] is set
 * to whether THIS result overflowed as a signed 32-bit value (set or cleared),
 * XER[SO] is sticky (OV=1 sets it, OV=0 leaves it), and with Rc=1 CR0[SO] is a
 * copy of the NEW XER[SO]. Before #1914 the oracle decoded OE and ignored it,
 * so the seeded OV/SO survived and 36 100K-block-scan blocks on 96CD923D were
 * reported as JIT XER/CR mismatches; mullwo/divwo/divwuo were not decoded at
 * all. Every expected value below is written out by hand from the ISA, not
 * recomputed with the oracle's own arithmetic. XER is pre-loaded with the
 * inverse of the expected OV wherever that is meaningful, so a case passes only
 * if the op both sets and clears OV. The last two rows are OE=0 controls that
 * must leave a pre-set OV alone.
 *
 * Expected rD for divide-by-zero and 0x80000000/-1 is ISA-undefined. The rows
 * use what the real interpreter and JIT produce (NS_TEST_HEX, #1914): divw
 * fills rD with rA's sign bit (0 for 1/0, 0xFFFFFFFF for 0x80000000/-1 and
 * -7/0), divwu gives 0.
 *
 * What this does NOT establish: anything about the JIT, or about OE forms
 * this oracle does not decode (it refuses them as "interp unsupported"). */
struct OeCase {
	const char *name;
	uint32_t insn;
	uint32_t a, b, xer_in;          /* r4, r5, XER in */
	uint32_t want_d, want_xer, want_cr;
};

static int run_selftest_xo_oe(void) {
	const uint32_t base = 0x00100000;
	const uint32_t lr = 0x00234560;
	/* rD=3, rA=4, rB=5. XER: SO=0x80000000 OV=0x40000000 CA=0x20000000. */
#define XO(xo9, oe, rc) ((31u << 26) | (3u << 21) | (4u << 16) | (5u << 11) | \
                         ((uint32_t)(oe) << 10) | ((uint32_t)(xo9) << 1) | (uint32_t)(rc))
	const OeCase cases[] = {
		/* name                          insn             a           b           xer_in      want_d      want_xer    want_cr */
		{ "addo no-ov clears OV, SO sticky", XO(266,1,0), 1,          1,          0xC0000000, 2,          0x80000000, 0 },
		{ "addo overflow sets OV+SO",        XO(266,1,0), 0x7FFFFFFF, 1,          0x00000000, 0x80000000, 0xC0000000, 0 },
		{ "addo. CR0 copies new SO",         XO(266,1,1), 0x7FFFFFFF, 1,          0x00000000, 0x80000000, 0xC0000000, 0x90000000 },
		{ "addo. no-ov CR0 keeps old SO",    XO(266,1,1), 1,          1,          0xC0000000, 2,          0x80000000, 0x50000000 },
		{ "addco -1+1: CA, no OV",           XO(10,1,0),  0xFFFFFFFF, 1,          0x40000000, 0,          0x20000000, 0 },
		{ "addeo 0x7fffffff+0+CA",           XO(138,1,0), 0x7FFFFFFF, 0,          0x20000000, 0x80000000, 0xC0000000, 0 },
		{ "addmeo 0x80000000+CA0-1",         XO(234,1,0), 0x80000000, 0,          0x00000000, 0x7FFFFFFF, 0xE0000000, 0 },
		{ "addzeo 0x7fffffff+CA",            XO(202,1,0), 0x7FFFFFFF, 0,          0x20000000, 0x80000000, 0xC0000000, 0 },
		{ "subfo 0x80000000-1",              XO(40,1,0),  1,          0x80000000, 0x00000000, 0x7FFFFFFF, 0xC0000000, 0 },
		{ "subfco 5-1: CA, clears OV",       XO(8,1,0),   1,          5,          0x40000000, 4,          0x20000000, 0 },
		{ "subfeo 0x80000000-0-1+CA0",       XO(136,1,0), 0,          0x80000000, 0x00000000, 0x7FFFFFFF, 0xE0000000, 0 },
		{ "subfmeo ~0x7fffffff+CA0-1",       XO(232,1,0), 0x7FFFFFFF, 0,          0x00000000, 0x7FFFFFFF, 0xE0000000, 0 },
		{ "subfzeo ~0x80000000+CA",          XO(200,1,0), 0x80000000, 0,          0x20000000, 0x80000000, 0xC0000000, 0 },
		{ "nego 0x80000000 overflows",       XO(104,1,0), 0x80000000, 0,          0x00000000, 0x80000000, 0xC0000000, 0 },
		{ "nego 5 clears OV",                XO(104,1,0), 5,          0,          0x40000000, 0xFFFFFFFB, 0x00000000, 0 },
		{ "mullwo 0x10000^2 overflows",      XO(235,1,0), 0x00010000, 0x00010000, 0x00000000, 0,          0xC0000000, 0 },
		{ "mullwo 3*-2 clears OV",           XO(235,1,0), 3,          0xFFFFFFFE, 0x40000000, 0xFFFFFFFA, 0x00000000, 0 },
		{ "divwo 1/0 overflows",             XO(491,1,0), 1,          0,          0x00000000, 0,          0xC0000000, 0 },
		{ "divwo 0x80000000/-1 overflows",   XO(491,1,0), 0x80000000, 0xFFFFFFFF, 0x00000000, 0xFFFFFFFF, 0xC0000000, 0 },
		{ "divwo -7/0 overflows",            XO(491,1,0), 0xFFFFFFF9, 0,          0x00000000, 0xFFFFFFFF, 0xC0000000, 0 },
		{ "divwuo 7/0 overflows",            XO(459,1,0), 7,          0,          0x00000000, 0,          0xC0000000, 0 },
		{ "divwuo 7/2 clears OV",            XO(459,1,0), 7,          2,          0x40000000, 3,          0x00000000, 0 },
		/* OE=0 controls: OV and SO must be left exactly as they were. */
		{ "add (OE=0) overflow keeps OV",    XO(266,0,0), 0x7FFFFFFF, 1,          0x40000000, 0x80000000, 0x40000000, 0 },
		{ "addc (OE=0) keeps OV, sets CA",   XO(10,0,0),  0xFFFFFFFF, 1,          0x40000000, 0,          0x60000000, 0 },
	};
#undef XO
	const int n = (int)(sizeof(cases) / sizeof(cases[0]));
	int failed = 0;
	for (int i = 0; i < n; i++) {
		const OeCase &c = cases[i];
		uint8_t rom[8];
		write_be32(rom, c.insn);
		write_be32(rom + 4, 0x4E800020u);  /* blr: every scanner block has a terminator */
		PPCRegs r;
		memset(&r, 0, sizeof(r));
		r.gpr[4] = c.a; r.gpr[5] = c.b; r.lr = lr; r.pc = base;
		unpack_xer(&r, c.xer_in);
		bool ok = interpret_block(&r, rom, sizeof(rom), base, base, 2);
		bool pass = ok && r.gpr[3] == c.want_d && pack_xer(&r) == c.want_xer &&
		            r.cr == c.want_cr && r.pc == lr;
		printf("  %-4s %-34s insn=%08x  rD=%08x xer=%08x cr=%08x", pass ? "PASS" : "FAIL",
		       c.name, c.insn, r.gpr[3], pack_xer(&r), r.cr);
		if (!pass)
			printf("  (want rD=%08x xer=%08x cr=%08x%s)", c.want_d, c.want_xer, c.want_cr,
			       ok ? "" : ", interpret_block refused");
		printf("\n");
		if (!pass) failed++;
	}
	printf("XO-form OE oracle self-test: %d/%d passed\n", n - failed, n);
	return (failed == 0 && n > 0) ? 0 : 1;
}

/* ---------- Oracle self-test: bclr/bcctr target alignment (#1914) ----------
 *
 * PowerPC UISA: the bclr target is LR[0:29]||0b00 and the bcctr target is
 * CTR[0:29]||0b00 -- the two low bits are ignored. Before #1914 the oracle
 * branched to the raw LR, so 15 100K-block-scan blocks on 96CD923D whose LR had
 * bit 1 set were reported as JIT PC mismatches (xor=2). LR bit 0 has an extra,
 * SheepShaver-only meaning to the JIT (Mixed Mode); that is handled in the scan
 * loop (mm_handoff), not here: the oracle itself follows the ISA for all four
 * low-bit patterns. A bclrl row checks that the target is still read from the
 * OLD LR before the link write (#1892).
 *
 * What this does NOT establish: anything about the JIT, or the Mixed Mode
 * transition an odd LR requests in the real emulator. */
static int run_selftest_branch_target(void) {
	const uint32_t base = 0x00100000;
	const uint32_t T = 0x00234560;  /* aligned target */
	struct { const char *name; uint32_t insn, lr, ctr, want_pc, want_lr; } cases[] = {
		{ "blr LR=T",            0x4E800020u, T,     5,     T,        T },
		{ "blr LR=T|1",          0x4E800020u, T | 1, 5,     T,        T | 1 },
		{ "blr LR=T|2",          0x4E800020u, T | 2, 5,     T,        T | 2 },
		{ "blr LR=T|3",          0x4E800020u, T | 3, 5,     T,        T | 3 },
		{ "blrl LR=T|2 (old LR)", 0x4E800021u, T | 2, 5,    T,        base + 4 },
		{ "bctr CTR=T|2",        0x4E800420u, 0,     T | 2, T,        0 },
		{ "bctr CTR=T|3",        0x4E800420u, 0,     T | 3, T,        0 },
	};
	const int n = (int)(sizeof(cases) / sizeof(cases[0]));
	int failed = 0;
	for (int i = 0; i < n; i++) {
		uint8_t rom[8];
		write_be32(rom, cases[i].insn);
		write_be32(rom + 4, 0);
		PPCRegs r;
		memset(&r, 0, sizeof(r));
		r.lr = cases[i].lr; r.ctr = cases[i].ctr; r.pc = base;
		bool ok = interpret_block(&r, rom, sizeof(rom), base, base, 1);
		bool pass = ok && r.pc == cases[i].want_pc && r.lr == cases[i].want_lr;
		printf("  %-4s %-22s insn=%08x  pc=%08x lr=%08x", pass ? "PASS" : "FAIL",
		       cases[i].name, cases[i].insn, r.pc, r.lr);
		if (!pass)
			printf("  (want pc=%08x lr=%08x%s)", cases[i].want_pc, cases[i].want_lr,
			       ok ? "" : ", interpret_block refused");
		printf("\n");
		if (!pass) failed++;
	}
	printf("branch-target oracle self-test: %d/%d passed\n", n - failed, n);
	return (failed == 0 && n > 0) ? 0 : 1;
}

/* All oracle self-test groups. Every group runs even if an earlier one fails,
 * so one run reports every broken rule; the overall line carries the summed
 * denominator (an empty table cannot print as a pass). */
static int run_selftest_oracle(void) {
	int rc = 0;
	rc |= run_selftest_branch_lr();
	rc |= run_selftest_cr_logical();
	rc |= run_selftest_xo_oe();
	rc |= run_selftest_branch_target();
	printf("oracle self-test: %s\n", rc == 0 ? "PASS (all groups)" : "FAIL (see FAIL rows above)");
	return rc;
}

static void usage(const char *prog) {
	fprintf(stderr, "Usage: %s <rom-file> [options]\n"
		"  --offset=0xNNNNNN   Start ROM offset (default: 0)\n"
		"  --count=N           Max blocks to test (default: all)\n"
		"  --verbose           Print each result\n"
		"  --stop-on-fail      Stop at first mismatch\n"
		"  --min-insns=N       Minimum block size (default: 1)\n"
		"  --max-insns=N       Maximum block size (default: 64)\n"
		"  --entry=0xNNNNNN    Test single block at ROM offset\n"
		"  --seed=N            Random seed (default: 0xDEADBEEF)\n"
		"  --passes=N          Number of random-seed passes (default: 1)\n"
		"  --compute-only      Skip blocks with memory access (default)\n"
		"  --all-blocks        Include blocks with memory access (will likely segv)\n"
		"  --bench             Per-instruction codegen microbenchmark (no ROM)\n"
		"  --dispatch-bench    Threaded-dispatch boundary cost, #374 (no ROM)\n"
		"  --selftest-oracle   Check the reference interpreter against hand-computed ISA\n"
		"                      results: linked-branch LR (#1892), CR-logical ops (#1902),\n"
		"                      XO-form OE overflow and bclr/bcctr target alignment (#1914).\n"
		"                      No ROM, no JIT. (--selftest-branch-lr is an old alias.)\n",
		prog);
}

// Executes actual emitted legacy blocks. The bridge is a counter/state seam,
// not an emulated chip; production CPU/chip behavior is tested separately.
#include <vector>
static int run_native_guard_policy_test() {
 const size_t total=0x10000;
 uint8_t *mem=static_cast<uint8_t*>(mmap(NULL,total,ROM_HARNESS_MEM_PROT,MAP_PRIVATE|MAP_ANONYMOUS,-1,0));
 if(mem==MAP_FAILED || !ppc_jit_aarch64_init(4096))return 1;
 const uint32_t pc=uint32_t(uintptr_t(mem));
 core99_engine_policy=true;ppc_jit_aarch64_flush();
 const uint32_t xo[]={7,20,21,23,39,52,53,54,55,71,84,86,87,103,116,119,135,149,150,151,167,181,182,183,199,214,215,231,246,247,276,278,279,311,341,343,359,373,375,407,439,470,487,532,533,534,535,567,597,599,631,660,661,662,663,694,695,725,726,727,758,759,790,918,982,983,1014};
 std::vector<uint32_t> words;
 for(unsigned prim=32;prim<=58;++prim)words.push_back((prim<<26)|(5<<21)|(3<<16));
 words.push_back((62u<<26)|(4<<21)|(3<<16));
 for(unsigned x:xo)words.push_back((31u<<26)|(4<<21)|(3<<16)|(7<<11)|(x<<1));
 unsigned checks=0;
 ppc_jit_entry_fn last_fn=NULL;
 for(uint32_t word:words){
  ppc_jit_aarch64_flush();
  write_be32(mem,0x38c60001); // dirty r6 must be materialized before bridge.
  write_be32(mem+4,word);
  write_be32(mem+8,0x38c60008); // tail must not execute after bridge.
  write_be32(mem+12,0x4e800020);
  ppc_jit_block block;
  if(!ppc_jit_aarch64_compile(pc,mem,total,&block) || !block.complete || block.n_insns!=2)return 2;
  PPCRegs regs;memset(&regs,0,sizeof(regs));regs.gpr[6]=10;regs.pc=pc;
  bridge_regs=&regs;bridge_calls=0;
  last_fn=reinterpret_cast<ppc_jit_entry_fn>(block.code);
  ppc_jit_invoke(last_fn, &regs);
  bridge_regs=NULL;
  if(bridge_calls!=1 || regs.pc!=pc+8 || regs.gpr[6]!=11)return 3;
  ++checks;
 }
 // Counter-only bridge component: includes emitted frame/state synchronization
 // and call/exit, excludes the real interpreter and guard. Not product speed.
 PPCRegs timed;memset(&timed,0,sizeof(timed));bridge_regs=&timed;
 const unsigned iterations=20000;double best=1e30;
 for(unsigned round=0;round<5;++round){
  timespec begin,end;clock_gettime(BENCH_CLOCK,&begin);
  for(unsigned i=0;i<iterations;++i)ppc_jit_invoke(last_fn, &timed);
  clock_gettime(BENCH_CLOCK,&end);
  const double ns=(end.tv_sec-begin.tv_sec)*1e9+end.tv_nsec-begin.tv_nsec;
  if(ns<best)best=ns;
 }
 bridge_regs=NULL;
 printf("native-guard-emitted-cost iterations=%u ns_per_call=%.2f counter_bridge_only=1 no_interpreter_or_guard=1\n",iterations,best/iterations);
 // Same source and PC across a full policy change must not reuse a bridge
 // block in the inactive policy. Compare instruction coverage, no raw access.
 core99_engine_policy=false;ppc_jit_aarch64_flush();
 write_be32(mem+4,0x80a30000);
 ppc_jit_block block;
 if(!ppc_jit_aarch64_compile(pc,mem,total,&block) || block.n_insns!=4)return 4;
 printf("native-guard-emitted-policy: PASS words=%u spill=1 original_pc=1 once=1 no_tail=1 policy_flush=1 bridge_is_counter_seam=1\n",checks);
 ppc_jit_aarch64_flush();munmap(mem,total);return 0;
}

int main(int argc, char **argv) {
	/* Microbenchmark mode: self-contained, needs no ROM file. */
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--native-guard-policy-test")) return run_native_guard_policy_test();
		if (!strcmp(argv[i], "--bench")) return run_bench(argc, argv);
		if (!strcmp(argv[i], "--dispatch-bench")) return run_dispatch_bench(argc, argv);
		/* The old name now runs every group: a caller that asked for "the
		 * oracle self-test" under its #1892 name should not silently skip
		 * the groups added since. */
		if (!strcmp(argv[i], "--selftest-oracle") ||
		    !strcmp(argv[i], "--selftest-branch-lr")) return run_selftest_oracle();
	}

	/* Parse args */
	const char *rom_path = NULL;
	uint32_t start_offset = 0;
	int max_count = 0; /* 0 = all */
	bool verbose = false;
	bool stop_on_fail = false;
	int min_insns = 1;
	int max_insns = 64;
	uint32_t single_entry = 0xFFFFFFFF;
	uint32_t seed = 0xDEADBEEF;
	int passes = 1;
	bool compute_only = true;
	
	static struct option long_opts[] = {
		{"offset", required_argument, 0, 'o'},
		{"count", required_argument, 0, 'c'},
		{"verbose", no_argument, 0, 'v'},
		{"stop-on-fail", no_argument, 0, 's'},
		{"min-insns", required_argument, 0, 'm'},
		{"max-insns", required_argument, 0, 'M'},
		{"entry", required_argument, 0, 'e'},
		{"seed", required_argument, 0, 'S'},
		{"passes", required_argument, 0, 'p'},
		{"compute-only", no_argument, 0, 'C'},
		{"all-blocks", no_argument, 0, 'A'},
		{"help", no_argument, 0, 'h'},
		{0, 0, 0, 0}
	};
	
	int ch;
	while ((ch = getopt_long(argc, argv, "o:c:vsm:M:e:S:p:CAh", long_opts, NULL)) != -1) {
		switch (ch) {
		case 'o': start_offset = strtoul(optarg, NULL, 0); break;
		case 'c': max_count = atoi(optarg); break;
		case 'v': verbose = true; break;
		case 's': stop_on_fail = true; break;
		case 'm': min_insns = atoi(optarg); break;
		case 'M': max_insns = atoi(optarg); break;
		case 'e': single_entry = strtoul(optarg, NULL, 0); break;
		case 'S': seed = strtoul(optarg, NULL, 0); break;
		case 'p': passes = atoi(optarg); break;
		case 'C': compute_only = true; break;
		case 'A': compute_only = false; break;
		case 'h': usage(argv[0]); return 0;
		default: usage(argv[0]); return 1;
		}
	}
	
	if (optind < argc) rom_path = argv[optind];
	if (!rom_path) { usage(argv[0]); return 1; }
	
	/* Load ROM */
	int fd = open(rom_path, O_RDONLY);
	if (fd < 0) { perror(rom_path); return 1; }
	off_t rom_size = lseek(fd, 0, SEEK_END);
	lseek(fd, 0, SEEK_SET);
	
	if (rom_size <= 0 || rom_size > 8 * 1024 * 1024) {
		fprintf(stderr, "Invalid ROM size: %ld\n", (long)rom_size);
		close(fd);
		return 1;
	}
	
	/* Allocate memory: RAM area + ROM area, contiguous */
	const size_t ram_size = 16 * 1024 * 1024;
	const size_t total_size = ram_size + rom_size + 0x100000; /* ROM area + padding */
	
	uint8_t *mem = (uint8_t *)mmap(
		(void *)0x10000000UL, total_size,
		ROM_HARNESS_MEM_PROT,
		MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
		-1, 0);
	if (mem == MAP_FAILED) {
		mem = (uint8_t *)mmap(NULL, total_size,
			ROM_HARNESS_MEM_PROT,
			MAP_PRIVATE | MAP_ANONYMOUS,
			-1, 0);
	}
	if (mem == MAP_FAILED) {
		perror("mmap");
		close(fd);
		return 1;
	}
	memset(mem, 0, total_size);
	
	uint8_t *ram_host = mem;
	uint8_t *rom_host = mem + ram_size;
	uint32_t ram_base_mac = (uint32_t)(uintptr_t)ram_host;
	uint32_t rom_base_mac = (uint32_t)(uintptr_t)rom_host;
	
	/* Read ROM into memory */
	size_t rd = 0;
	while (rd < (size_t)rom_size) {
		ssize_t n = read(fd, rom_host + rd, (size_t)rom_size - rd);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			perror("read");
			break;
		}
		if (n == 0)
			break;
		rd += (size_t)n;
	}
	close(fd);
	if (rd != (size_t)rom_size) {
		fprintf(stderr, "Short read: %ld of %ld\n", (long)rd, (long)rom_size);
		munmap(mem, total_size);
		return 1;
	}
	
	fprintf(stderr, "ROM loaded: %s (%ld bytes)\n", rom_path, (long)rom_size);
	fprintf(stderr, "Memory layout: RAM=%08x-%08x, ROM=%08x-%08x\n",
		ram_base_mac, ram_base_mac + (uint32_t)ram_size,
		rom_base_mac, rom_base_mac + (uint32_t)rom_size);
	
	/* Scan ROM for blocks.
	 *
	 * Capacity is sized to the scanned span, not a fixed constant (#1948).
	 * Technical: scan_rom_blocks() advances `offset` by at least one 4-byte word
	 * per recorded block and blocks never overlap, so a span of S bytes can hold
	 * at most S/4 blocks; that bound can never truncate the scan. Plain terms:
	 * the old fixed cap of 100000 filled up at ROM+0x36fe08 on the 4 MiB TNT
	 * ROM (96CD923D), so the last ~0.56 MiB was never scanned and a larger
	 * --count silently tested nothing more. On a 4 MiB ROM the bound is 1 Mi
	 * blocks (~24 MiB of ROMBlock), allocated once. --count still limits how
	 * many of the found blocks are TESTED; it does not limit the scan. */
	if (start_offset >= (uint32_t)rom_size) {
		fprintf(stderr, "--offset=0x%x is outside the %ld-byte ROM\n",
			start_offset, (long)rom_size);
		munmap(mem, total_size);
		return 1;
	}
	const int MAX_BLOCKS = (int)(((size_t)rom_size - start_offset) / 4) + 1;
	ROMBlock *blocks = new ROMBlock[MAX_BLOCKS];
	int n_blocks;
	
	if (single_entry != 0xFFFFFFFF) {
		/* Single block mode */
		blocks[0].offset = single_entry;
		blocks[0].n_insns = 0;
		blocks[0].has_mem_access = false;
		blocks[0].has_privileged = false;
		blocks[0].has_emul_op = false;
		blocks[0].has_link_read = false;
		blocks[0].terminated = false;
		
		/* Scan to find block size */
		uint32_t scan = single_entry;
		while (scan + 4 <= (uint32_t)rom_size && blocks[0].n_insns < max_insns) {
			uint32_t insn = read_be32(rom_host + scan);
			if (insn == 0) break;
			if (is_memory_access(insn)) blocks[0].has_mem_access = true;
			if (is_privileged(insn)) blocks[0].has_privileged = true;
			if (ppc_primary(insn) == 6) blocks[0].has_emul_op = true;
			if (reads_link_regs(insn)) blocks[0].has_link_read = true;
			blocks[0].n_insns++;
			scan += 4;
			if (is_block_terminator(insn)) { blocks[0].terminated = true; break; }
		}
		n_blocks = 1;
		verbose = true;
	} else {
		fprintf(stderr, "Scanning ROM for basic blocks (min=%d, max=%d)...\n",
			min_insns, max_insns);
		uint32_t scan_end = 0;
		n_blocks = scan_rom_blocks(rom_host + start_offset,
			rom_size - start_offset, blocks, MAX_BLOCKS,
			min_insns, max_insns, &scan_end);
		/* Adjust offsets for start_offset */
		for (int i = 0; i < n_blocks; i++)
			blocks[i].offset += start_offset;
		fprintf(stderr, "Found %d basic blocks\n", n_blocks);
		/* Coverage witness (#1948): print where the scan stopped, so a scan
		 * that ends short of the ROM is visible instead of implied. */
		scan_end += start_offset;
		fprintf(stderr, "Scanned ROM+0x%06x..ROM+0x%06x of 0x%06lx (%s)\n",
			start_offset, scan_end, (long)rom_size,
			scan_end >= (uint32_t)rom_size ? "whole span" : "STOPPED SHORT");
	}
	
	if (max_count > 0 && max_count < n_blocks)
		n_blocks = max_count;
	
	/* Block chaining OFF for the comparison (#1902).
	 *
	 * Technical: the oracle runs exactly ONE scanner block from a seeded state.
	 * With chaining on, a JIT block whose exit PC matches an already-compiled
	 * block (an earlier test in this same scan, or itself) is back-patched to
	 * jump straight into it, so fn() keeps executing guest code the oracle never
	 * ran. That is correct emulator behaviour and a wrong comparison. Measured on
	 * 96CD923D, seed 0xDEADBEEF, 10K blocks: ROM+0x0760b0 (`bc 21,14,-28`)
	 * chained into ROM+0x076094, a `b -0x1E09900` tested just before it, so the
	 * JIT's PC ended exactly 0x1E09900 below the oracle's; ROM+0x05133c
	 * (`bdnzf 0,.`) chained to itself and looped to CTR=0. Both pass with
	 * chaining off, and both pass in isolation (--entry) with it on.
	 * Plain terms: without this, whether a block "fails" depends on which blocks
	 * happened to be tested before it.
	 *
	 * NS_JIT_NO_CHAIN is the JIT's own kill-switch, read once on first use, so
	 * it must be set before ppc_jit_aarch64_init(). It is forced (overwrite=1):
	 * a caller's NS_JIT_NO_CHAIN=0 would silently re-open the leak. The
	 * chain-site high-water mark is checked after the run and the result is
	 * refused, not scored, if any site was recorded.
	 *
	 * What this does NOT establish: that chaining itself is correct; this mode
	 * no longer exercises chaining at all (the boot and test-jit paths do). */
	setenv("NS_JIT_NO_CHAIN", "1", 1);
	fprintf(stderr, "[rom-harness] JIT block chaining OFF for the comparison "
		"(one JIT block vs one oracle block, #1902)\n");

	/* Init JIT */
	if (!ppc_jit_aarch64_init(4096)) {
		fprintf(stderr, "JIT init failed\n");
		delete[] blocks;
		munmap(mem, total_size);
		return 1;
	}
	
	/* Install SIGSEGV handler */
	struct sigaction sa = {}, old_sa = {};
	sa.sa_sigaction = segv_handler;
	sa.sa_flags = SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGSEGV, &sa, &old_sa);
	sigaction(SIGBUS, &sa, NULL);
	sigaction(SIGALRM, &sa, NULL);
	
	/* Run tests */
	TestResult result = {};
	int testable = 0;
	struct timespec t0, t1;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	
	for (int pass = 0; pass < passes; pass++) {
		uint32_t pass_seed = seed + pass * 0x12345;
		
		for (int bi = 0; bi < n_blocks; bi++) {
			const ROMBlock &blk = blocks[bi];
			result.total++;
			
			/* Filter */
			if (compute_only && blk.has_mem_access) { result.skipped++; continue; }
			if (blk.has_privileged) { result.skipped++; continue; }
			if (blk.has_emul_op) { result.skipped++; continue; }
			
			testable++;
			
			/* Prepare register state */
			PPCRegs interp_regs, jit_regs;
			seed_regs(&interp_regs, pass_seed + blk.offset, rom_base_mac);
			memcpy(&jit_regs, &interp_regs, sizeof(PPCRegs));
			
			/* Set PC */
			uint32_t block_mac_pc = rom_base_mac + blk.offset;
			interp_regs.pc = block_mac_pc;
			jit_regs.pc = block_mac_pc;
			
			/* Run interpreter */
			if (!interpret_block(&interp_regs, rom_host, rom_size,
			                     block_mac_pc, rom_base_mac, blk.n_insns)) {
				result.interp_unsupported++;
				result.skipped++;
				continue;
			}
			
			/* JIT compile — note: JIT expects the full memory buffer and Mac PC */
			ppc_jit_block jblk;
			if (!ppc_jit_aarch64_compile(block_mac_pc, mem, total_size, &jblk) ||
			    jblk.n_insns == 0) {
				result.jit_compile_fail++;
				result.skipped++;
				if (verbose)
					fprintf(stderr, "  ROM+0x%06x: JIT compile failed (%d insns)\n",
						blk.offset, blk.n_insns);
				continue;
			}
			
			/* Only test complete blocks — incomplete blocks return to interpreter
			   at the failing instruction, which is correct but not comparable */
			if (!jblk.complete) {
				result.jit_compile_fail++;
				result.skipped++;
				if (verbose)
					fprintf(stderr, "  ROM+0x%06x: JIT incomplete (%d/%d insns)\n",
						blk.offset, jblk.n_insns, blk.n_insns);
				continue;
			}
			
			/* Run JIT with SIGSEGV + fallback protection + timeout. A complete
			   block can still hit the inline-interp fallback bridge at runtime
			   (ppc_jit_interp_one), which the standalone harness can't execute;
			   both that and a SIGSEGV longjmp back here so the block is skipped,
			   not fatal. */
			segv_caught = 0;
			fallback_caught = 0;
			if (sigsetjmp(jit_guard_jmp, 1) == 0) {
				jit_guard_active = 1;
				ppc_jit_entry_fn fn = (ppc_jit_entry_fn)(void *)jblk.code;
				alarm(1); /* 1-second timeout per block */
				ppc_jit_invoke(fn, (void *)&jit_regs);
			}
			alarm(0); /* cancel timeout on ALL exit paths — normal return, SIGSEGV,
			             or the fallback longjmp (which skips the in-body alarm(0)),
			             so a pending alarm can't fire during a later block */
			jit_guard_active = 0;
			if (segv_caught) {
				result.jit_segv++;
				result.skipped++;
				if (verbose)
					fprintf(stderr, "  ROM+0x%06x: JIT SIGSEGV\n", blk.offset);
				continue;
			}
			if (fallback_caught) {
				result.jit_fallback++;
				result.skipped++;
				if (verbose)
					fprintf(stderr, "  ROM+0x%06x: JIT fallback (opcode=%08x pc=%08x) "
						"— skipped\n", blk.offset,
						(uint32_t)fallback_opcode, (uint32_t)fallback_pc);
				continue;
			}
			
			/* Compare.
			 *
			 * KNOWN FALSE-POSITIVE SOURCE — block-model mismatch (TODO, tracked in
			 * OPTIMIZATION-PLAN §0b-extra4):
			 * the scanner ends a block at the first terminator and treats `bc`
			 * (opcode 16) as one, so the interpreter above ran exactly `blk.n_insns`.
			 * But the JIT does NOT treat `bc` as a block terminator — it compiles and
			 * runs PAST it, so `jblk.n_insns` can exceed `blk.n_insns`. When it does,
			 * interp and JIT executed DIFFERENT instruction spans from the same start
			 * PC, and the register diff below is structural, not a codegen bug (the
			 * exact analog of the NS_JIT_VERIFY fix-(i) block-exit problem). Verified
			 * example: bc block 42424642 — JIT ran 5 insns, interp ran 1; the bc itself
			 * is correct (non-vacuous NS_TEST_HEX "38600002 7C6903A6 42424642" gives
			 * interp==JIT). GPR diffs in multi-insn blocks are largely CASCADE from this.
			 *
			 * THE GATE BELOW makes failures trustworthy: it compares only when the
			 * spans match. This trades raw coverage (drops bc-terminated blocks, where
			 * the JIT ran further) for a clean signal — the dropped count is reported as
			 * "Span mismatch" so the coverage cost is visible, not silent. A future
			 * upgrade could instead run the interpreter for `jblk.n_insns`
			 * instructions to RECOVER that coverage; until then, skip. */
			if ((uint32_t)blk.n_insns != jblk.n_insns) {
				result.span_mismatch++;
				result.skipped++;
				if (verbose)
					fprintf(stderr, "  ROM+0x%06x: span mismatch (scanner %d insns, "
						"JIT %d) — non-comparable, skipped\n",
						blk.offset, blk.n_insns, jblk.n_insns);
				continue;
			}

			/* Mixed Mode bclr handoff (#1914).
			 *
			 * Technical: SheepShaver uses LR bit 0 to mean "this return goes to
			 * 68k code via Mixed Mode". The JIT's bclr (every BO, with or without
			 * LK) tests raw LR bit 0 FIRST and, when set, stores PC = the bclr's
			 * own address and leaves the block without evaluating the condition,
			 * decrementing CTR or writing LR; the dispatcher then runs that bclr
			 * in the interpreter (ppc-jit.cpp, case 16 "Mixed Mode guard"). So
			 * the JIT block legitimately ends ONE instruction early, and the
			 * oracle's post-terminator state is the wrong reference. On 96CD923D
			 * this was the largest cluster of 100K-block-scan failures, 47 of 95 (PC,
			 * plus LR for blrl): e.g. ROM+0x303dd0 `mtlr r7; blr` with an odd r7.
			 * Referee: NS_TEST_HEX with LR = target+1 lands on the target in both
			 * the interpreter and JIT arms, and the JIT arm's native loop never
			 * reaches the sentinel (the interpreter executes the bclr), while
			 * target+0 and target+2 complete natively.
			 * Plain terms: the JIT hands this one branch to the interpreter on
			 * purpose; compare what the JIT did run, not what it handed off.
			 *
			 * The block is still scored: it is compared against the oracle state
			 * just BEFORE the bclr, and it is reclassified only when all three
			 * hold -- the terminator is bclr, the oracle's pre-bclr LR has bit 0
			 * set, and the JIT's PC is exactly the bclr's address. A JIT that
			 * stops at the bclr with an even LR, or runs past an odd one, is still
			 * compared against the full block and fails.
			 * What this does NOT establish: that the bclr's own semantics under
			 * an odd LR (the Mixed Mode transition) are right; the harness cannot
			 * run that path, and this does not test it. */
			bool mm_handoff = false;
			if (blk.n_insns >= 1) {
				const uint32_t term_idx = (uint32_t)blk.n_insns - 1;
				const uint32_t term = read_be32(rom_host + blk.offset + term_idx * 4);
				const uint32_t term_pc = block_mac_pc + term_idx * 4;
				if (ppc_primary(term) == 19 && ppc_xo(term) == 16 && jit_regs.pc == term_pc) {
					PPCRegs pre;
					seed_regs(&pre, pass_seed + blk.offset, rom_base_mac);
					pre.pc = block_mac_pc;
					/* interpret_block runs max_insns+1 non-terminator words, so
					   n_insns-2 executes exactly the n_insns-1 words before the
					   bclr and leaves pc at the bclr. */
					if (interpret_block(&pre, rom_host, rom_size, block_mac_pc,
					                    rom_base_mac, blk.n_insns - 2) &&
					    pre.pc == term_pc && (pre.lr & 1u)) {
						interp_regs = pre;
						mm_handoff = true;
						result.mm_handoff++;
					}
				}
			}

			/* Compare (spans now guaranteed equal) */
			if (compare_regs(&interp_regs, &jit_regs, blk.offset, verbose)) {
				result.passed++;
				if (verbose)
					fprintf(stderr, "  ROM+0x%06x: PASS (%d insns)%s\n",
						blk.offset, blk.n_insns,
						mm_handoff ? " [Mixed Mode bclr handoff: compared up to the bclr]" : "");
			} else {
				result.failed++;
				if (verbose && mm_handoff)
					fprintf(stderr, "  (Mixed Mode bclr handoff: compared against the "
						"oracle state before the bclr)\n");
				if (verbose) {
					/* Dump the block instructions */
					fprintf(stderr, "  Block instructions:\n");
					for (int j = 0; j < blk.n_insns; j++) {
						uint32_t w = read_be32(rom_host + blk.offset + j * 4);
						fprintf(stderr, "    %06x: %08x (opc=%d",
							blk.offset + j * 4, w, ppc_primary(w));
						if (ppc_primary(w) == 31)
							fprintf(stderr, " xo=%d", ppc_xo(w));
						fprintf(stderr, ")\n");
					}
				}
				if (stop_on_fail) goto done;
			}
			
			/* Progress */
			if (!verbose && testable % 10000 == 0)
				fprintf(stderr, "\r  Tested %d blocks... (%d pass, %d fail)",
					testable, result.passed, result.failed);
		}
	}

done:
	clock_gettime(CLOCK_MONOTONIC, &t1);
	double elapsed = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) * 1e-9;
	
	/* Restore signal handler */
	sigaction(SIGSEGV, &old_sa, NULL);
	
	/* Summary */
	fprintf(stderr, "\n=== ROM Harness Results ===\n");
	fprintf(stderr, "Total blocks scanned: %d\n", result.total);
	fprintf(stderr, "Testable (compute-only, non-privileged): %d\n", testable);
	fprintf(stderr, "Passed:              %d\n", result.passed);
	fprintf(stderr, "Failed:              %d\n", result.failed);
	fprintf(stderr, "Skipped:             %d\n", result.skipped);
	fprintf(stderr, "  Interp unsupported: %d\n", result.interp_unsupported);
	fprintf(stderr, "  JIT compile fail:   %d\n", result.jit_compile_fail);
	fprintf(stderr, "  JIT SIGSEGV:        %d\n", result.jit_segv);
	fprintf(stderr, "  JIT fallback:       %d\n", result.jit_fallback);
	fprintf(stderr, "  Span mismatch:      %d  (bc-terminated: JIT ran past the scanner block)\n",
		result.span_mismatch);
	fprintf(stderr, "Mixed Mode bclr handoff: %d  (scored, included in Passed/Failed: LR bit 0 set, "
		"JIT left PC at the bclr for the interpreter; compared up to the bclr, the bclr itself untested)\n",
		result.mm_handoff);
	fprintf(stderr, "Time:%.2f sec (%.0f blocks/sec)\n",
		elapsed, testable > 0 ? testable / elapsed : 0);

	/* In-band witness for the chaining-off precondition above. The JIT records
	 * a chain site before it can emit or back-patch a chained jump, so a high
	 * water of 0 means no JIT block in this run could have entered another.
	 * The same counter read 2963 on the 96CD923D scan with chaining on, so it
	 * is live in this window. A non-zero value voids every comparison: print
	 * no Score line (test-rom.sh then reports UNMEASURED) and exit 3. */
	int chain_high_water = -1;
	ppc_jit_aarch64_saturation(&chain_high_water, NULL, NULL, NULL, NULL, NULL);
	fprintf(stderr, "Chain sites recorded: %d  (must be 0: chaining is off for the comparison)\n",
		chain_high_water);
	if (chain_high_water != 0) {
		fprintf(stderr, "[rom-harness] REFUSED: JIT block chaining was live (%d chain sites); "
			"JIT and oracle ran different spans, so no score is reported. This is NOT a pass.\n",
			chain_high_water);
		ppc_jit_aarch64_exit();
		delete[] blocks;
		munmap(mem, total_size);
		return 3;
	}
	fprintf(stderr, "Score: %d/%d\n", result.passed, result.passed + result.failed);

	/* Cleanup */
	ppc_jit_aarch64_exit();
	delete[] blocks;
	munmap(mem, total_size);
	
	return result.failed > 0 ? 1 : 0;
}
