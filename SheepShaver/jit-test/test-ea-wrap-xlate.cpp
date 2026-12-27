/* Red-first verification for Slice 2: AArch64 JIT 32-bit wrapping EA under active XLATE.
 * Links against the production SheepShaver/src/Unix/obj/ppc-jit.o + ns_xlate_jit_leaf.o
 * so both absorbed cold_wrap (emit_xl_cold_tails) and non-absorbed inline wrap guards
 * (emit_ea_wrap_guard_end / emit_guest_word_store) are exercised directly on real ARM64 code.
 */
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

#include "sysdeps.h"
#include "cpu/ppc/ppc-registers.hpp"
#include "cpu/jit/aarch64/ppc-jit.h"
#include "guest_xlate.h"
#include "mmio_bus.h"
#include "vm_shadow_map.h"
#include "nk_kdp.h"
#include "ns_m18_same_store_observer.h"
#include "ns_wp3_bridge.h"

/* ---- Minimal runtime symbols referenced by ppc-jit.o + helper objects ---- */
uint32_t RAMBase = 0x10000000u;
uint32_t RAMSize = 0x01000000u;
uint32_t ROMBase = 0x50000000u;
uint32_t PVR = 0x000c0000u;

volatile uint32_t ns_xlate_armed = 0;
volatile uint32_t ns_xlate_requested = 0;
ns_xlate_jit_tlb_tables_t ns_xlate_jit_tlb = {};
ns_xlate_jit_tlb_meta_t ns_xlate_jit_tlb_meta = {};
uint16_t ns_xlate_jit_tlb_seg_mask = 0;
guest_xlate_status_t (*ns_xlate_jit_test_data)(
	uint32_t ea, uint32_t width, bool store, uint32_t msr, uint8_t **host) = nullptr;

volatile uint32_t ns_m18_vm_shadow_active_flag = 0;
NsVmShadowActiveGeometry ns_m18_vm_shadow_geometry = {};
uint64_t ns_m18_natmem_emu_base = 0;
volatile uint32_t ns_fl_jit_armed = 0;
uint64_t ns_fl_jit_sites = 0, ns_fl_jit_sites_refused = 0;
uint64_t ns_fl_jit_dr0 = 0, ns_fl_jit_straddle = 0, ns_fl_jit_cells = 0, ns_fl_jit_words = 0;
volatile uint64_t ns_fptb_lane_tag = 0;
void **ns_ppc_active_cache_range_ptr = nullptr;
uint64_t g_guest_tlb_fetch_epoch = 1;
int g_paged_mmu_active = 0;

bool PrefsFindBool(const char *) { return false; }
bool RomCompatIsV0227() { return false; }
bool PagedMmuEnabled() { return false; }
bool MachineFrontierGate(const char *) { return false; }
bool MachineProfileIsNewClassic() { return false; }
bool ns_nk_integrity_enabled() { return false; }
bool ns_nk_integrity_safe_boundary() { return false; }
uint32_t ns_nk_integrity_request_word_address() { return 0; }
bool guest_xlate_ctlb_4way_enabled() { return false; }
void ns_chrp_relocated_entry_observe(uint32_t, uint32_t, uint32_t, NsChrpRelocatedLane) {}

namespace ns_same_store {
size_t format_record(char *, size_t, const Record &) { return 0; }
void begin(Record &, const Input &) {}
void finish(Record &, const Input &) {}
}
namespace ns_wp3_bridge {
void emit_phase(bool, uint64_t) {}
}
namespace wp4_ext_trial {
bool context_open = false, active = false, path_open = false;
unsigned path_window_left = 0, path_attempts_left = 0;
}
namespace wp4_arena_poll {
int mode() { return 0; }
}
namespace newsheep { namespace nkdr { namespace internal {
class GuestInstructionJitLiveSession;
struct GuestDataMmuPhysicalGeometry;
bool guest_dsi_live_route_enabled() { return false; }
bool guest_instruction_jit_live_probe(void *, uint32_t, uint32_t *) { return false; }
void guest_instruction_jit_live_discard(GuestInstructionJitLiveSession *) {}
void guest_instruction_jit_live_finalize(GuestInstructionJitLiveSession *) {}
bool guest_data_mmu_live_register_geometry(const GuestDataMmuPhysicalGeometry &) { return true; }
bool guest_instruction_jit_live_execution_codegen_enabled() { return false; }
void guest_instruction_jit_live_execution_emitted_instruction_enter(uint32_t) {}
}}}

extern "C" {
uint64_t ns_xlate_jit_leaf_fill(uint32_t, uint32_t, const void *) { return 0; }
ns_xlate_leaf_geo_t ns_xlate_leaf_geo_state = {};
guest_tlb_t *const ns_xlate_leaf_tlb_ptr = nullptr;
void (*const ns_xlate_leaf_expected_mmio_hook)(void) = nullptr;
uint32_t ns_xlate_leaf_fastfill_armed = 0;
uint64_t ns_xlate_leaf_hits = 0;
uint64_t ns_xlate_leaf_fallbacks = 0;
uint32_t ns_xlate_leaf_straddle_armed = 0;
uint64_t ns_xlate_leaf_straddle_hits = 0;
uint64_t ns_xlate_leaf_straddle_fallbacks = 0;
uint32_t g_ext_eoi_dr_sample_budget = 0, g_ext_eoi_frame_sample_budget = 0, g_pcs_tick = 0;
bool guest_xlate_adapter_ready() { return false; }
int guest_xlate_add_aperture(const char *, uint32_t, uint32_t) { return 0; }
bool guest_xlate_arm() { return true; }
void guest_xlate_flush_all(const char *) {}
void guest_xlate_reset_boot() {}
bool ns_core99_native_engine_active() { return false; }
int ns_detlog_on = 0;
int ns_dispatch_68k_observers_armed() { return 0; }
volatile uint32_t ns_dr_host_shutdown_phase = 0;
void ns_copy_call_observe() {}
int ns_cpu_state_snapshot_enabled() { return 0; }
void ns_dispatch_observe_arm() {}
void *ns_dispatch_observe_mask_addr() { static uint64_t m = 0; return &m; }
void ns_dr_stack_transition_instruction() {}
int ns_dr_stack_transition_is_site() { return 0; }
int ns_dr_stack_transition_observe_enabled() { return 0; }
void ns_dr_stack_transition_operands() {}
void ns_ext_eoi_dr_stage() {}
void ns_ext_eoi_frame_stage() {}
void ns_fl_hle_note() {}
uint32_t ns_fl_hle_scope = 0, ns_fl_jit_flush_pending = 0, ns_fl_tick_on = 0;
uint32_t ns_fl_ijit_armed_flag() { return 0; }
void ns_fl_ijit_note() {}
void ns_fl_request_jit_flush() {}
void ns_jit_flush_consume_dispatcher_latches() {}
void ns_jit_flush_gap_note_mapping_write() {}
void ns_jit_flush_gap_test_reset() {}
void ns_jit_flush_gap_test_set_exec() {}
void ns_jit_flush_gap_test_set_regs() {}
int ns_jit_flush_gap_test_state() { return 0; }
uint32_t ns_jit_flush_latch_pending() { return 0; }
void ns_jit_flush_test_force_jit_lane(int) {}
void ns_jit_flush_latch_report() {}
void ns_jit_flush_latch_request() {}
int ns_jit_gap_target_armed() { return 0; }
void ns_jit_gap_target_observe_native() {}
void ns_jit_indirect_observe() {}
int ns_jit_indirect_site_armed() { return 0; }
void *ns_lmwo_hook_vm = nullptr;
void ns_loader_read_instruction() {}
void ns_loader_read_native_fixture() {}
void ns_m18_2337_history_fatal() {}
uint32_t ns_m18_2337_history_on = 0;
int ns_m18_htab_fault_armed() { return 0; }
NsVmAliasCollateral ns_m18_irp_collateral = {};
volatile uint32_t ns_m18_vm_shadow_jit_flush_pending = 0;
uint32_t ns_mrt_armed_flag = 0, ns_mrt_token = 0;
int ns_nk_copy_access_requested_latched() { return 0; }
int ns_passive_caller_armed() { return 0; }
uint32_t ns_rtbg_armed_flag = 0, ns_rtbg_realm = 0;
uint32_t ns_s1_cache_flush_pending = 0, ns_s1_low_armed = 0;
uint32_t ns_spcflags_quiet_for_rejoin_test = 0;
bool ns_string_x_flat_ram_allowed() { return false; }
bool ns_string_x_observers_active() { return false; }
uint32_t ns_vec_gate_jit_flush_pending = 0, ns_vec_gate_jit_sites = 0;
uint32_t ns_vm_touch_base = 0, ns_vm_touch_pages = 0;
void *ns_vm_touch_bitmap = nullptr, *ns_vm_touch_marks = nullptr;
uint32_t ns_wp4_context_native_retired = 0, ns_wp4_native_fault_armed = 0;
uint32_t ns_wp4_native_fault_ordinal = 0, ns_wp4_path_native_retired = 0;
uint64_t ns_wp4_native_test_guard(uint32_t, bool, bool) { return 0; }
volatile uint32_t ns_xlate_hle_scope = 0;
uint32_t ns_xlate_rom_area_base = 0, ns_xlate_rom_area_size = 0, ns_xlate_static_low_end = 0;
void ns_xlate_test_consume(uint32_t) {}
uint32_t ns_xlate_test_force_alias = 0;
void *ns_xlate_test_mmio_hook = nullptr;
uint32_t ns_m18_bootstate_read32() { return 0; }
void ns_m18_dispatch_trace() {}
int ns_m18_emulop_bridge_recipe() { return 0; }
void ns_m18_emulop_fline_bridge() {}
void ns_m18_htab_fault_note() {}
void ns_m18_htab_fault_trace() {}
volatile uint64_t ns_m18_irp_collateral_routes[2] = {};
void ns_m18_pc_sample() {}
void ns_m18_vm_postpublish_receipt_store_value() {}
void ns_m18_vm_postpublish_scheduler_transition(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {}
void ns_m18_vm_shadow_request_jit_flush() {}
void ns_nk_integrity_instruction_jit() {}
int ns_opcode_test_v0227_authority_dispatch_scope_active() { return 0; }
int ns_opcode_test_v0227_data_mmu_scope_active() { return 0; }
void ns_passive_caller_native_begin() {}
void ns_passive_caller_native_complete() {}
void ns_s1_request_jit_flush() {}
void ns_saverec_return_instruction() {}
int ns_saverec_return_site() { return 0; }
void ns_stub_trace_dump() {}
void ns_test_dispatch_observe_cold() {}
void ns_test_dispatch_observe_settle() {}
void ns_test_guest_ticks_dispatch() {}
void ns_test_guest_ticks_exit_report() {}
void ns_test_guest_ticks_publish() {}
void ns_test_guest_ticks_restore() {}
void ns_test_guest_ticks_route_abandoned() {}
void ns_test_guest_ticks_route_bound() {}
void ns_test_guest_ticks_route_check() {}
void ns_test_guest_ticks_state() {}
void ns_test_guest_ticks_target() {}
void ns_ui_auth_service_calls() {}
void ns_vec_gate_request_jit_flush() {}
void ns_xlate_hle_bytes() {}
void *ns_xlate_hle_host() { return nullptr; }
void ns_xlate_host_tail() {}
int pml_live_consult_ea() { return 0; }
int pml_live_data_translation_on() { return 0; }
uint32_t pml_live_get_sdr1() { return 0; }
int pml_live_span_dbat_translate() { return 0; }
int pml_live_span_is_bat_identity() { return 0; }
int pml_live_span_is_identity() { return 0; }
int pml_live_translate_arch_data() { return 0; }
}

extern "C" void ns_xlate_fail_stop(const char *reason)
{
	std::fprintf(stderr, "UNEXPECTED ns_xlate_fail_stop: %s\n", reason);
	std::abort();
}

extern "C" void ns_xlate_jit_test_counts(uint64_t out[4]) { std::memset(out, 0, 32); }
extern "C" bool ns_xlate_jit_test_flush(const char *, uint32_t, uint32_t) { return false; }
extern "C" void ns_xlate_request_jit_flush() {}
extern "C" int ns_xlate_jit_fetch_class(uint32_t, uint32_t, uint32_t *, const uint8_t **) { return 0; }
extern "C" void *ns_xlate_jit_fetch_memo_entry(uint32_t) { return nullptr; }
extern "C" uint64_t ns_xlate_jit_miss(uint32_t, uint32_t, powerpc_registers *) { return 0; }
extern "C" void ns_jit_exit_census_note_ea_wrap(void) {}
extern "C" bool ns_lwarx_align_trap_enabled(void) { return false; }
extern "C" uint64_t ns_xlate_multi_straddle_c(uint32_t, uint32_t, powerpc_registers *) { return 1u; }
extern "C" uint64_t pk_guest_tb() { return 0; }

/* ---- Test state for ns_xlate_jit_resolve_byte and ppc_jit_interp_one ---- */
struct WrapTestState {
	uint8_t *frame_hi;
	uint8_t *frame_lo;
	bool ap_hi;
	bool fault_lo;
	bool fault_hi;
	bool ro_hi;
	uint32_t resolve_calls;

	uint32_t interp_calls;
	uint32_t interp_op;
	uint32_t interp_pc;
	uint32_t interp_reg_pc;
	uint32_t interp_r3;
	uint32_t interp_r4;
	uint32_t interp_r8;
	uint32_t interp_ctr;
	uint64_t interp_f2_bits;
	uint32_t interp_nzcv;
	powerpc_registers *regs;
};
static WrapTestState g_st = {};

extern "C" guest_xlate_status_t ns_xlate_jit_probe_byte(
	uint32_t byte_ea, bool store, uint32_t msr)
{
	if (!ns_xlate_armed || (msr & 0x10u) == 0)
		return GUEST_XLATE_APERTURE;
	const uint32_t page = byte_ea & 0xfffff000u;
	if (page == 0xfffff000u) {
		if (g_st.ap_hi)
			return GUEST_XLATE_APERTURE;
		if (g_st.fault_hi || (store && g_st.ro_hi))
			return GUEST_XLATE_FAULT;
		return GUEST_XLATE_OK;
	}
	if (page == 0x00000000u) {
		if (g_st.fault_lo)
			return GUEST_XLATE_FAULT;
		return GUEST_XLATE_OK;
	}
	return GUEST_XLATE_UNSERVED;
}

extern "C" guest_xlate_status_t ns_xlate_jit_resolve_byte(
	uint32_t byte_ea, bool store, uint32_t msr, uint8_t **out_host, uint32_t *out_fault_bits)
{
	if (out_host) *out_host = nullptr;
	if (out_fault_bits) *out_fault_bits = 0;
	++g_st.resolve_calls;
	if (!ns_xlate_armed || (msr & 0x10u) == 0)
		return GUEST_XLATE_APERTURE;
	const uint32_t page = byte_ea & 0xfffff000u;
	if (page == 0xfffff000u) {
		if (g_st.ap_hi)
			return GUEST_XLATE_APERTURE;
		if (g_st.fault_hi || (store && g_st.ro_hi)) {
			if (out_fault_bits) *out_fault_bits = store ? 0x0a000000u : 0x40000000u;
			return GUEST_XLATE_FAULT;
		}
		if (out_host) *out_host = g_st.frame_hi + (byte_ea & 0xfffu);
		return GUEST_XLATE_OK;
	}
	if (page == 0x00000000u) {
		if (g_st.fault_lo) {
			if (out_fault_bits) *out_fault_bits = store ? 0x42000000u : 0x40000000u;
			return GUEST_XLATE_FAULT;
		}
		if (out_host) *out_host = g_st.frame_lo + (byte_ea & 0xfffu);
		return GUEST_XLATE_OK;
	}
	return GUEST_XLATE_UNSERVED;
}

extern "C" void ppc_jit_interp_one(uint32_t opcode, uint32_t pc_val)
{
	uint64_t nzcv = 0;
	__asm__ volatile("mrs %0, nzcv" : "=r"(nzcv));
	++g_st.interp_calls;
	g_st.interp_op = opcode;
	g_st.interp_pc = pc_val;
	g_st.interp_nzcv = (uint32_t)nzcv;
	if (g_st.regs) {
		g_st.interp_reg_pc = g_st.regs->pc;
		g_st.interp_r3 = g_st.regs->gpr[3];
		g_st.interp_r4 = g_st.regs->gpr[4];
		g_st.interp_r8 = g_st.regs->gpr[8];
		g_st.interp_ctr = g_st.regs->ctr;
		std::memcpy(&g_st.interp_f2_bits, &g_st.regs->fpr[2].d, 8);
		/* Simulate architectural DSI delivery advancing PC to 0x00000300. */
		g_st.regs->pc = 0x00000300u;
	}
}

static uint32_t D(uint32_t op, uint32_t rt, uint32_t ra, int16_t disp)
{
	return ((op & 0x3fu) << 26) | ((rt & 0x1fu) << 21) | ((ra & 0x1fu) << 16) |
	       (uint32_t)(uint16_t)disp;
}

static uint32_t X(uint32_t op, uint32_t rt, uint32_t ra, uint32_t rb, uint32_t xo)
{
	return ((op & 0x3fu) << 26) | ((rt & 0x1fu) << 21) | ((ra & 0x1fu) << 16) |
	       ((rb & 0x1fu) << 11) | ((xo & 0x3ffu) << 1);
}

static void put_be32(uint8_t *p, uint32_t w)
{
	p[0] = (uint8_t)(w >> 24);
	p[1] = (uint8_t)(w >> 16);
	p[2] = (uint8_t)(w >> 8);
	p[3] = (uint8_t)w;
}

#define CHECK(cond) do { \
	if (!(cond)) { \
		std::fprintf(stderr, "[EA-WRAP-XLATE] FAIL line=%d: %s\n", __LINE__, #cond); \
		return 1; \
	} \
} while (0)

int main()
{
	const long pgl = sysconf(_SC_PAGESIZE);
	CHECK(pgl > 0);
	const size_t hpg = (size_t)pgl;
	const size_t ram_size = 0x00400000u;
	uint8_t *const host_of = (uint8_t *)(uintptr_t)0x400000000000ULL;
	uint8_t *const ram = (uint8_t *)mmap(host_of + RAMBase, ram_size,
	                                     PROT_READ | PROT_WRITE,
	                                     MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
	void *const guard = mmap(host_of + 0x100000000ULL, hpg, PROT_NONE,
	                         MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
	CHECK(ram == host_of + RAMBase);
	CHECK(guard == host_of + 0x100000000ULL);

	uint8_t *const frame_hi = ram + 0x00200000u;
	uint8_t *const frame_lo = ram + 0x00201000u;
	const uint32_t CODE = RAMBase + 0x00100000u;
	uint8_t *const code_ptr = ram + 0x00100000u;

	powerpc_registers regs = {};
	g_st.frame_hi = frame_hi;
	g_st.frame_lo = frame_lo;
	g_st.regs = &regs;

	CHECK(ppc_jit_aarch64_init(1024));

	auto reset_pages = [&]() {
		std::memset(frame_hi, 0x55, 4096);
		std::memset(frame_lo, 0x66, 4096);
		frame_hi[0xffe] = 0xde;
		frame_hi[0xfff] = 0xad;
		frame_lo[0x000] = 0xbe;
		frame_lo[0x001] = 0xef;
		frame_lo[0x002] = 0xca;
		frame_lo[0x003] = 0xfe;
	};

	auto seed_regs = [&](uint32_t ea, uint32_t r3_val) {
		std::memset(&regs, 0, sizeof(regs));
		regs.pc = CODE;
		regs.msr = 0x00002030u; /* FP=1, DR=1, IR=1 */
		regs.gpr[3] = r3_val;
		regs.gpr[4] = ea;
		regs.gpr[6] = 7u;
		regs.gpr[7] = 7u; /* cmpw r6, r7 -> EQ (Z=1 in NZCV: 0x40000000) */
		regs.gpr[8] = 0x11110000u;
		regs.ctr = 0x76543210u;
		uint64_t f1 = 0x400921fb54442d18ULL;
		std::memcpy(&regs.fpr[1].d, &f1, 8);
		std::memcpy(&regs.fpr[2].d, &f1, 8);
		g_st.interp_calls = 0;
		g_st.interp_op = 0;
		g_st.interp_pc = 0;
		g_st.resolve_calls = 0;
	};

	auto run_block = [&](const uint32_t *insns, size_t n) {
		for (size_t i = 0; i < n; ++i)
			put_be32(code_ptr + i * 4u, insns[i]);
		std::memset(&ns_xlate_jit_tlb, 0, sizeof(ns_xlate_jit_tlb));
		ppc_jit_aarch64_flush();
		ppc_jit_block blk = {};
		ppc_jit_aarch64_xlate_prepare(CODE, (CODE & 0xfffff000u) | 1u, code_ptr);
		const bool ok = ppc_jit_aarch64_compile(CODE, ram, ram_size, &blk) && blk.code != nullptr;
		ppc_jit_aarch64_xlate_done(CODE, (CODE & 0xfffff000u) | 1u);
		assert(ok);
		ppc_jit_invoke((ppc_jit_entry_fn)(void *)blk.code, &regs);
	};

	ns_xlate_armed = 1;
	ns_xlate_requested = 1;

	/* 1. Faulting lwz at ea=0xfffffffe (0x00000000 faults) with preceding dirty ALU + cmpw */
	{
		reset_pages();
		g_st.fault_hi = false;
		g_st.fault_lo = true;
		g_st.ro_hi = false;
		const uint32_t mem_op = D(32, 3, 4, 0); /* lwz r3, 0(r4) */
		const uint32_t prog[] = {
			D(14, 8, 8, 1),     /* addi r8, r8, 1 (dirty cached GPR) */
			X(31, 0, 6, 7, 0),  /* cmpw cr0, r6, r7 -> EQ */
			mem_op,
			0x41820040u,        /* beq +0x40 */
			0x48000100u,        /* b +0x100 */
		};
		seed_regs(0xfffffffeu, 0x12345678u);
		run_block(prog, 5);
		CHECK(g_st.interp_calls == 1);
		CHECK(g_st.interp_op == mem_op);
		CHECK(g_st.interp_pc == CODE + 8u);
		CHECK(g_st.interp_reg_pc == CODE + 8u);
		CHECK(g_st.interp_r3 == 0x12345678u); /* load did not mutate target */
		CHECK(g_st.interp_r8 == 0x11110001u); /* dirty GPR flushed before slow exit */
		/* cmpw 7, 7 emits SUBS WZR, 7, 7 -> Z=1, C=1 (0x60000000). */
		CHECK((g_st.interp_nzcv & 0xf0000000u) == 0x60000000u);
		CHECK((regs.cr.get() & 0xf0000000u) == 0x20000000u); /* CR0.EQ also flushed */
		CHECK(regs.pc == 0x00000300u);
		std::fprintf(stderr, "[EA-WRAP-XLATE] PASS faulting_lwz_absorbed\n");
	}

	/* 2. Faulting stw at ea=0xfffffffe (0xfffff000 writable, 0x00000000 faults) -> ZERO bytes mutated */
	{
		reset_pages();
		uint8_t hi_snap[4096];
		std::memcpy(hi_snap, frame_hi, 4096);
		g_st.fault_hi = false;
		g_st.fault_lo = true;
		g_st.ro_hi = false;
		const uint32_t mem_op = D(36, 3, 4, 0); /* stw r3, 0(r4) */
		const uint32_t prog[] = {
			D(14, 8, 8, 2),     /* addi r8, r8, 2 */
			X(31, 0, 6, 7, 0),  /* cmpw cr0, r6, r7 */
			mem_op,
			0x48000100u,
		};
		seed_regs(0xfffffffeu, 0x89abcdefu);
		regs.gpr[7] = 9u; /* LT */
		run_block(prog, 4);
		CHECK(g_st.interp_calls == 1);
		CHECK(g_st.interp_op == mem_op);
		CHECK(g_st.interp_pc == CODE + 8u);
		CHECK(g_st.interp_r8 == 0x11110002u);
		CHECK((g_st.interp_nzcv & 0xf0000000u) == 0x80000000u); /* LT preserved */
		CHECK(g_st.resolve_calls == 0); /* pre-validation stopped before mutating page 0 PTE.C */
		CHECK(std::memcmp(frame_hi, hi_snap, 4096) == 0); /* atomic: zero bytes written */
		std::fprintf(stderr, "[EA-WRAP-XLATE] PASS faulting_stw_atomic_zero_mutation\n");
	}

	/* 3. Faulting lwzu / stwu at ea=0xfffffffe: rA must remain unmodified for slow exit */
	{
		reset_pages();
		uint8_t hi_snap[4096];
		std::memcpy(hi_snap, frame_hi, 4096);
		g_st.fault_hi = false;
		g_st.fault_lo = true;
		g_st.ro_hi = false;
		const uint32_t stwu_op = D(37, 3, 4, -2); /* stwu r3, -2(r4), r4=0 -> ea=0xfffffffe */
		const uint32_t prog[] = { stwu_op, 0x48000100u };
		seed_regs(0x00000000u, 0xcafebabeu);
		run_block(prog, 2);
		CHECK(g_st.interp_calls == 1);
		CHECK(g_st.interp_op == stwu_op);
		CHECK(g_st.interp_r4 == 0x00000000u); /* rA not updated prematurely */
		CHECK(std::memcmp(frame_hi, hi_snap, 4096) == 0);
		std::fprintf(stderr, "[EA-WRAP-XLATE] PASS faulting_stwu_ra_intact\n");
	}

	/* 4. Faulting 2-byte sth (ea=0xffffffff) and 8-byte stfd (ea=0xfffffffc) */
	{
		reset_pages();
		uint8_t hi_snap[4096];
		std::memcpy(hi_snap, frame_hi, 4096);
		g_st.fault_hi = false;
		g_st.fault_lo = true;
		const uint32_t sth_op = D(44, 3, 4, 0); /* sth r3, 0(r4) */
		const uint32_t prog_h[] = { sth_op, 0x48000100u };
		seed_regs(0xffffffffu, 0x00001234u);
		run_block(prog_h, 2);
		CHECK(g_st.interp_calls == 1 && g_st.interp_op == sth_op);
		CHECK(std::memcmp(frame_hi, hi_snap, 4096) == 0);

		const uint32_t stfd_op = D(54, 1, 4, 0); /* stfd f1, 0(r4) */
		const uint32_t prog_d[] = { stfd_op, 0x48000100u };
		seed_regs(0xfffffffcu, 0);
		run_block(prog_d, 2);
		CHECK(g_st.interp_calls == 1 && g_st.interp_op == stfd_op);
		CHECK(std::memcmp(frame_hi, hi_snap, 4096) == 0);
		std::fprintf(stderr, "[EA-WRAP-XLATE] PASS faulting_sth_stfd_atomic\n");
	}

	/* 5. Non-faulting cross-boundary wrap still succeeds in-place (0 slow exits) */
	{
		reset_pages();
		g_st.fault_hi = false;
		g_st.fault_lo = false;
		g_st.ro_hi = false;
		const uint32_t lwz_op = D(32, 3, 4, 0);
		const uint32_t stw_op = D(36, 5, 4, 0);
		const uint32_t prog_ld[] = { X(31, 0, 6, 7, 0), lwz_op, 0x41820040u, 0x48000100u };
		seed_regs(0xfffffffeu, 0);
		run_block(prog_ld, 4);
		CHECK(g_st.interp_calls == 0);
		CHECK(regs.gpr[3] == 0xdeadbeefu);
		CHECK(regs.pc == CODE + 8u + 0x40u);

		/* Non-faulting lhz, sth, lfd, stfd across 2^32 */
		reset_pages();
		const uint32_t lhz_op = D(40, 3, 4, 0);
		const uint32_t sth_op = D(44, 5, 4, 0);
		const uint32_t lfd_op = D(50, 2, 4, 0);
		const uint32_t stfd_op = D(54, 1, 4, 0);
		const uint32_t prog_lh[] = { lhz_op, 0x48000100u };
		seed_regs(0xffffffffu, 0);
		run_block(prog_lh, 2);
		CHECK(g_st.interp_calls == 0 && regs.gpr[3] == 0xadbeu);

		const uint32_t prog_sh[] = { sth_op, 0x48000100u };
		seed_regs(0xffffffffu, 0);
		regs.gpr[5] = 0x1234u;
		run_block(prog_sh, 2);
		CHECK(g_st.interp_calls == 0 && frame_hi[0xfff] == 0x12 && frame_lo[0x000] == 0x34);

		reset_pages();
		frame_hi[0xffc] = 0x40; frame_hi[0xffd] = 0x09;
		frame_hi[0xffe] = 0x21; frame_hi[0xfff] = 0xfb;
		frame_lo[0x000] = 0x54; frame_lo[0x001] = 0x44;
		frame_lo[0x002] = 0x2d; frame_lo[0x003] = 0x18;
		const uint32_t prog_ld8[] = { lfd_op, 0x48000100u };
		seed_regs(0xfffffffcu, 0);
		regs.fpr[2].d = 0.0;
		run_block(prog_ld8, 2);
		uint64_t f2_got = 0;
		std::memcpy(&f2_got, &regs.fpr[2].d, 8);
		CHECK(g_st.interp_calls == 0);
		if (f2_got != 0x400921fb54442d18ULL) {
			std::fprintf(stderr, "[EA-WRAP-XLATE] f2_got=0x%016llx\n", (unsigned long long)f2_got);
			return 1;
		}

		reset_pages();
		const uint32_t prog_st8[] = { stfd_op, 0x48000100u };
		seed_regs(0xfffffffcu, 0);
		run_block(prog_st8, 2);
		CHECK(g_st.interp_calls == 0);
		CHECK(frame_hi[0xffc] == 0x40 && frame_hi[0xffd] == 0x09 &&
		      frame_hi[0xffe] == 0x21 && frame_hi[0xfff] == 0xfb &&
		      frame_lo[0x000] == 0x54 && frame_lo[0x001] == 0x44 &&
		      frame_lo[0x002] == 0x2d && frame_lo[0x003] == 0x18);

		const uint32_t prog_st[] = { stw_op, 0x48000100u };
		seed_regs(0xfffffffeu, 0);
		regs.gpr[5] = 0x11223344u;
		run_block(prog_st, 2);
		CHECK(g_st.interp_calls == 0);
		CHECK(frame_hi[0xffe] == 0x11 && frame_hi[0xfff] == 0x22);
		CHECK(frame_lo[0x000] == 0x33 && frame_lo[0x001] == 0x44);
		std::fprintf(stderr, "[EA-WRAP-XLATE] PASS non_faulting_wrap_succeeds\n");
	}

	/* 6. Faulting lhz (0xffffffff), lfd (0xfffffffc), lwzu (0xfffffffe) leave targets & rA intact */
	{
		reset_pages();
		g_st.ap_hi = false;
		g_st.fault_hi = false;
		g_st.fault_lo = true;
		g_st.ro_hi = false;
		const uint32_t lhz_op = D(40, 3, 4, 0);
		const uint32_t prog_lh[] = { lhz_op, 0x48000100u };
		seed_regs(0xffffffffu, 0xdead0001u);
		run_block(prog_lh, 2);
		CHECK(g_st.interp_calls == 1 && g_st.interp_op == lhz_op);
		CHECK(g_st.interp_r3 == 0xdead0001u);

		const uint32_t lfd_op = D(50, 2, 4, 0);
		const uint32_t prog_ld8[] = { lfd_op, 0x48000100u };
		seed_regs(0xfffffffcu, 0);
		regs.fpr[2].d = 1.5;
		uint64_t f2_want = 0;
		std::memcpy(&f2_want, &regs.fpr[2].d, 8);
		run_block(prog_ld8, 2);
		CHECK(g_st.interp_calls == 1 && g_st.interp_op == lfd_op);
		CHECK(g_st.interp_f2_bits == f2_want);

		const uint32_t lwzu_op = D(33, 3, 4, -2);
		const uint32_t prog_lu[] = { lwzu_op, 0x48000100u };
		seed_regs(0x00000000u, 0xfeedfaceu);
		run_block(prog_lu, 2);
		CHECK(g_st.interp_calls == 1 && g_st.interp_op == lwzu_op);
		CHECK(g_st.interp_r3 == 0xfeedfaceu);
		CHECK(g_st.interp_r4 == 0x00000000u);
		std::fprintf(stderr, "[EA-WRAP-XLATE] PASS faulting_lhz_lfd_lwzu_intact\n");
	}

	/* 7. Fault on byte 0 (0xfffff000 faults, 0x00000000 OK) -> zero bytes written */
	{
		reset_pages();
		uint8_t hi_snap[4096], lo_snap[4096];
		std::memcpy(hi_snap, frame_hi, 4096);
		std::memcpy(lo_snap, frame_lo, 4096);
		g_st.ap_hi = false;
		g_st.fault_hi = true;
		g_st.fault_lo = false;
		g_st.ro_hi = false;
		const uint32_t stw_op = D(36, 3, 4, 0);
		const uint32_t prog[] = { stw_op, 0x48000100u };
		seed_regs(0xfffffffeu, 0x13579bdfu);
		run_block(prog, 2);
		CHECK(g_st.interp_calls == 1 && g_st.interp_op == stw_op);
		CHECK(std::memcmp(frame_hi, hi_snap, 4096) == 0);
		CHECK(std::memcmp(frame_lo, lo_snap, 4096) == 0);
		std::fprintf(stderr, "[EA-WRAP-XLATE] PASS faulting_byte0_stw_atomic\n");
	}

	/* 8. Mixed GUEST_XLATE_APERTURE (0xfffff000) + GUEST_XLATE_FAULT (0x00000000) -> zero mutation */
	{
		uint8_t *const ap_page_base = (uint8_t *)mmap(
			host_of + (0x100000000ULL - hpg), hpg,
			PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
		CHECK(ap_page_base == host_of + (0x100000000ULL - hpg));
		uint8_t *const ap_hi_ptr = host_of + 0xfffff000ULL;
		std::memset(ap_hi_ptr, 0xaa, 4096);
		uint8_t ap_snap[4096];
		std::memcpy(ap_snap, ap_hi_ptr, 4096);
		g_st.ap_hi = true;
		g_st.fault_hi = false;
		g_st.fault_lo = true;
		g_st.ro_hi = false;
		const uint32_t stw_op = D(36, 3, 4, 0);
		const uint32_t prog[] = { stw_op, 0x48000100u };
		seed_regs(0xfffffffeu, 0x2468ace0u);
		run_block(prog, 2);
		CHECK(g_st.interp_calls == 1 && g_st.interp_op == stw_op);
		CHECK(std::memcmp(ap_hi_ptr, ap_snap, 4096) == 0);
		g_st.ap_hi = false;
		munmap(ap_page_base, hpg);
		std::fprintf(stderr, "[EA-WRAP-XLATE] PASS mixed_aperture_fault_stw_atomic\n");
	}

	/* 9. Live NZCV.C (addic carry) preserved across both faulting and non-faulting wrap lwz */
	{
		reset_pages();
		g_st.ap_hi = false;
		g_st.fault_hi = false;
		g_st.ro_hi = false;
		const uint32_t addic_op = D(12, 8, 8, -1); /* addic r8, r8, -1 -> C=1 when r8!=0 */
		const uint32_t lwz_op = D(32, 3, 4, 0);
		const uint32_t adde_op = X(31, 9, 6, 7, 138); /* adde r9, r6, r7 */
		const uint32_t prog[] = { addic_op, lwz_op, adde_op, 0x48000100u };

		g_st.fault_lo = true;
		seed_regs(0xfffffffeu, 0xaaaaaaaaU);
		run_block(prog, 4);
		CHECK(g_st.interp_calls == 1 && g_st.interp_op == lwz_op);
		CHECK((g_st.interp_nzcv & 0x20000000u) != 0); /* NZCV.C=1 live across cold_wrap */

		g_st.fault_lo = false;
		seed_regs(0xfffffffeu, 0);
		run_block(prog, 4);
		CHECK(g_st.interp_calls == 0);
		CHECK(regs.gpr[3] == 0xdeadbeefu);
		CHECK(regs.gpr[9] == 15u); /* r6(7) + r7(7) + CA(1) */
		std::fprintf(stderr, "[EA-WRAP-XLATE] PASS live_carry_preserved_across_wrap\n");
	}

	std::fprintf(stderr, "[EA-WRAP-XLATE] ALL PASS\n");
	return 0;
}
