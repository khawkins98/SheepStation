// Recording adapter for the pinned writers and the Stage 3 applier. The
// fixture owns the registers and guest words, so neither build maps a guest.
#include "exc_inject.h"
#include "vec_unavailable_nk.h"
#include "virt_clock.h"
#if defined(WP3_STAGE3_CANDIDATE) || defined(WP3_STAGE3_WIRING)
#include "exc_entry_plan.h"
#ifdef WP3_STAGE3_WIRING
#include "sc_sprg3_route.h"   /* the sc_live slice names ns_sc_sprg3::kStubReturn */
#endif
#ifdef WP3_STAGE3_WIRING
// Supply the dedicated WP3 SRR-write ordering witness below instead of ns_wp3.h's no-op seam.
#define NS_WP3_SRR_WITNESS_CUSTOM 1
#endif
// The production applier body counts entries through ns_wp3.h (#3116).
#include "ns_wp3.h"
#endif
#ifdef WP3_STAGE3_WIRING
#include "ns_wp3_line_witness.h"
#include "host_ext_input.hpp"
#endif

#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>

using uint32 = uint32_t;
using uint64 = uint64_t;

static void record(const char *name, uint32 value)
{
	std::printf(" %s=%08x", name, value);
}

struct Register {
	const char *name;
	uint32 value;

	operator uint32() const { return value; }
	Register &operator=(uint32 next)
	{
		value = next;
		record(name, value);
		return *this;
	}
	Register &operator=(const Register &other) { return *this = other.value; }
};

constexpr uint32 kPc = 0x5004e4f0;
constexpr uint32 kMsr = 0x0000d032;
constexpr uint32 kR1 = 0x1f71e1c0;
constexpr uint32 kLr = 0x50066594;
constexpr uint32 kKdp = 0x1fdfe000;
constexpr uint32 kTable = kKdp + 0x360;
constexpr uint32 kAlternate = kKdp + 0x420;
constexpr uint32 KERNEL_DATA_BASE = 0x68ffe000;
constexpr uint32 KernelDataAddr = KERNEL_DATA_BASE;

struct powerpc_registers {
	enum Index { PC };
	Register pc{"PC", kPc};
	Register msr{"MSR", kMsr};
	Register srr0{"SRR0", 0xaaaaaaaa};
	Register srr1{"SRR1", 0xbbbbbbbb};
	uint32 sdr1 = 0x10001u;
};

static std::map<uint32, uint32> words;
static int g_nk_dec_sentinel_reports = 6; // Skip bounded diagnostic output.
static int g_nk_ext_sentinel_reports = 6;

static uint32 ReadMacInt32(uint32 address) { return words.at(address); }
static void WriteMacInt32(uint32 address, uint32 value)
{
	words[address] = value;
	record("GUEST_ADDR", address);
	record("GUEST_WORD", value);
}

// The legacy shim uses one fixed rotate/mask and CR0 update. This adapter
// models those CPU primitives only for the mapped-KDP case with XER.SO clear.
struct op_ppc_rlwimi {
	static uint32 apply(uint32 source, unsigned shift, uint32 mask, uint32 destination)
	{
		assert(shift == 8);
		return (((source << 8) | (source >> 24)) & mask) | (destination & ~mask);
	}
};

struct Condition {
	Register bits{"CR", 0x5abcdef0};
	void set(uint32 value) { bits = value; }
	uint32 get() const { return bits; }
};

enum class Dec { Published, Bare, Legacy };

enum { SPCFLAG_CPU_HANDLE_INTERRUPT = 1 };
struct Flags {
	void set(unsigned flag)
	{
		assert(flag == SPCFLAG_CPU_HANDLE_INTERRUPT);
		record("REPOLL", 1);
	}
};

struct powerpc_cpu {
	powerpc_registers state;
	Register sprg[4] = {{"SPRG0", kKdp}, {"SPRG1", 0x11111111},
	                   {"SPRG2", 0x22222222}, {"SPRG3", kTable}};
	Register gprs[14] = {
		{"r0", 0x14}, {"r1", kR1}, {}, {}, {}, {}, {"r6", 0x60}, {"r7", 0x70},
		{"r8", 0x80}, {"r9", 0x90}, {"r10", 0xa0}, {"r11", 0xb0},
		{"r12", 0xc0}, {"r13", 0xd0},
	};
	Register link{"LR", kLr};
	Register dar{"DAR", 0xcccccccc};
	Register dsisr{"DSISR", 0xdddddddd};
	Flags flags;
	Condition condition;

#ifdef WP3_STAGE3_WIRING
	unsigned applier_calls = 0;
	int execute_depth = 1;
	uint32 origin_pc = kPc;
	uint32 sdr1_reg() const { return state.sdr1; }
	void isi_jit(const struct IsiOutcome &outcome);
	void isi_interpreter(const struct IsiOutcome &outcome);
#endif
	powerpc_registers &regs() { return state; }
	powerpc_registers *regs_ptr() { return &state; }
	Register &pc() { return state.pc; }
	Register &srr0_reg() { return state.srr0; }
	Register &srr1_reg() { return state.srr1; }
	Register &dar_reg() { return dar; }
	Register &dsisr_reg() { return dsisr; }
	Register &sprg_reg(unsigned index) { return sprg[index]; }
	Register &gpr(unsigned index) { return gprs[index]; }
	Register &lr() { return link; }
	uint32 msr_reg() const { return state.msr; }
	Flags &spcflags() { return flags; }
	int current_execute_depth() const { return 1; }
	Condition &cr() { return condition; }
	uint32 get_cr() const { return condition.bits; }
	void record_cr0(uint32 value)
	{
		const uint32 cr0 = value == 0 ? 2 : (value & 0x80000000u) ? 8 : 4;
		cr().set((get_cr() & 0x0fffffff) | (cr0 << 28));
	}
#ifdef WP3_STAGE3_WIRING
	void set_msr_architectural(uint32 value, const char *caller = __builtin_FUNCTION());
	void *regs_for_jit() { return &state; }
#else
	void set_msr_architectural(uint32 value);
#endif
#if defined(WP3_STAGE3_CANDIDATE) || defined(WP3_STAGE3_WIRING)
	void apply_exception_entry(const ExcEntryPlan &plan, const char *srr_kind = nullptr,
	                           const char *srr_site = nullptr);
#endif
#ifdef WP3_STAGE3_CANDIDATE
	ExcEntryPlan entry_with_saves(ExcTransition entry);
#endif
	void set_register(powerpc_registers::Index index, uint32 value)
	{
		assert(index == powerpc_registers::PC);
		pc() = value;
	}

	bool ext(bool live, bool physical = false);
	bool dec(Dec route);
	void syscall(bool live);
	void program(bool live, bool diagnostic);
	void dsi(bool composite);
	void unavailable(ns_vec_gate::Kind kind);
	void print_final() const;
};

#if !defined(WP3_STAGE3_CANDIDATE) && !defined(WP3_STAGE3_WIRING)
static uint32 any_register(uint32 value) { return value; }
#endif

#ifdef WP3_STAGE3_WIRING
static bool ns_wp3_srr_write_before(powerpc_cpu *cpu, int depth, const char *kind,
                                    const char *site, uint32 *before0, uint32 *before1)
{
	assert(depth == 1 && kind && site);
	assert(cpu->sprg_reg(1) == kR1 && cpu->sprg_reg(2) == kLr);
	assert(cpu->pc() == cpu->origin_pc);
	*before0 = cpu->srr0_reg();
	*before1 = cpu->srr1_reg();
	record("SRR_BEFORE0", *before0);
	record("SRR_BEFORE1", *before1);
	return true;
}

static void ns_wp3_srr_write_after(powerpc_cpu *cpu, int depth, const char *kind,
                                   const char *site, uint32 before0, uint32 before1)
{
	assert(depth == 1 && kind && site);
	assert(before0 == 0xaaaaaaaa && before1 == 0xbbbbbbbb);
	assert(cpu->pc() == cpu->origin_pc);
	std::printf(" SRR_WRITER=%s/%s", kind, site);
	record("SRR_AFTER0", cpu->srr0_reg());
	record("SRR_AFTER1", cpu->srr1_reg());
}
#elif !defined(WP3_STAGE3_CANDIDATE)
// Historical BASE slices (04eb60cde, compiled by check.py) still reference the
// retired #1151 excursion observer macros; keep a local inert stub for check.py only.
namespace ns_vec_trace {
struct Snapshot { uint32 srr0, srr1; };
static const int read_cpu = 0;
static struct Observer {
	bool enabled() const { return false; }
	bool before_writer(powerpc_cpu *, int, int, bool, Snapshot &) const { return false; }
	void writer(powerpc_cpu *, int, int, bool, const char *, const char *, int, uint32, uint32) const
	{
		assert(false);
	}
} observer;
}
#define NS_VEC_SRR_BEFORE(...)
#define NS_VEC_SRR_AFTER(...)
#endif

static bool ns_copy_call_observer_on = true;
static void ns_copy_call_observer_invalidate(const char *) { record("MSR_INVALIDATE", 1); }
struct NsNativeTransitionCapture {
	const powerpc_registers &regs;
	NsNativeTransitionCapture(const powerpc_registers &state, const void *, const char *)
		: regs(state) {}
	void committed() const { record("MSR_OBSERVER_PC", regs.pc); }
};
static bool PagedMmuEnabled() { return true; }
static bool ns_core99_native_engine_active() { return false; }
static bool ns_xlate_requested = false;
static void pml_live_notify_msr(uint32 msr) { record("MMU_MSR", msr); }
static bool ns_m18_2337_history_on = false;
namespace ns2337 { enum { MsrStore }; }
#ifdef WP3_STAGE3_WIRING
static unsigned pending_samples = 0;
static bool ExcAsyncPending()
{
	++pending_samples;
	return true;  // The positive control plants a pending source behind the host seam.
}
#else
static int execute_depth = 1;
#endif
static void ns_m18_2337_history_note(int, powerpc_registers *, int, uint32, int, uint32)
{
	assert(false);
}

namespace newsheep { namespace nkdr { namespace internal {
static bool guest_dsi_live_route_enabled() { return false; }
static bool guest_isi_live_route_requested() { return false; }

// These fields are the synthetic delivery-plan seam. The standalone DSI/ISI
// tests independently exercise the actual private plan producers.
class GuestIsiLiveDeliveryPlan {
	ExcTransition entry_;
	uint32 dsisr_;
public:
	GuestIsiLiveDeliveryPlan(ExcTransition entry, uint32 syndrome = 0)
		: entry_(entry), dsisr_(syndrome) {}
	uint32 dar() const { return 0x000d5a58; }
	uint32 dsisr() const { return dsisr_; }
	uint32 sprg1() const { return kR1; }
	uint32 sprg2() const { return kLr; }
	uint32 srr0() const { return entry_.srr0; }
	uint32 srr1() const { return entry_.srr1; }
	uint32 msr() const { return entry_.msr; }
	uint32 handler_pc() const { return entry_.pc; }
	/* Foreign-realm physical entry (guest_vec_route.h) is outside this kernel-route
	 * trace; the appliers' guest_vector() branch stays untaken here. */
	bool guest_vector() const { return false; }
};
#ifdef WP3_STAGE3_WIRING
using GuestDsiLiveDeliveryPlan = GuestIsiLiveDeliveryPlan;
#endif
}}}

#define SHEEPSHAVER
#include "msr.inc"
#undef SHEEPSHAVER

static powerpc_cpu *ppc_cpu;

#if defined(WP3_STAGE3_CANDIDATE) || defined(WP3_STAGE3_WIRING)
// The architectural trace runs with the WP4 observer disarmed. Its own
// fixture checks the observer callbacks against real delivery inputs.
namespace wp4_dec_frame {
static const struct { bool load() const { return false; } } active;
struct Identity {};
[[maybe_unused]] static Identity identity(const powerpc_registers *) { return {}; }
[[maybe_unused]] static void applied(const powerpc_registers *) { assert(false); }
struct Observer {
	void applying_entry(const ExcEntryPlan &, Identity) { assert(false); }
	void permit(const ExcEntryPlan &, Identity, bool) { assert(false); }
	void resolved(uint32, uint32) { assert(false); }
};
[[maybe_unused]] static Observer &core() { static Observer observer; return observer; }
}
// NS_EXC_RING hooks (ns_exc_ring_hook.h) only read the frame being applied; they write no
// register, so the architectural traces are the same with them stubbed out here.
#define NS_EXC_RING_HINT(v) ((void)0)
#define NS_EXC_RING_APPLY(regs, plan, kind, site) ((void)0)
#define NS_EXC_RING_DIRECT(regs, plan, vec, site) ((void)0)
#endif

#if defined(WP3_STAGE3_CANDIDATE) || defined(WP3_STAGE3_WIRING)
#include "candidate.inc"
#endif
#ifdef WP3_STAGE3_CANDIDATE
ExcEntryPlan powerpc_cpu::entry_with_saves(ExcTransition entry)
{
	ExcEntryPlan plan(entry, ExcEntryPlan::SaveSprg1 | ExcEntryPlan::SaveSprg2);
	plan.sprg1 = gpr(1);
	plan.sprg2 = lr();
	return plan;
}
#else
#ifdef WP3_STAGE3_WIRING
#define NS_ASSERT_CPU_THREAD() ((void)0)
static void ns_m18_patch_relocated_v2p() { record("PROGRAM_V2P", 1); }
static void ns_m18_patch_vm_page_coord() { record("PROGRAM_VM_COORD", 1); }
#endif
static void SheepExcSyscallShim(uint32 caller_r1, uint32 caller_lr, uint32, uint32)
{
	(void)caller_r1;
	(void)caller_lr;
#include "sc_save.inc"
}
static void SheepExcProgramShim(uint32 caller_r1, uint32 caller_lr, uint32, uint32, uint32)
{
	(void)caller_r1;
	(void)caller_lr;
#include "program_save.inc"
}
#endif
#ifndef WP3_STAGE3_WIRING
static void exc_host_irq_consume(bool host_input)
{
	assert(host_input);
	record("HOST_EDGE_CONSUME", 1);
}
#endif

static uint32 nk_kdp_read32(uint32 address, void *)
{
	const auto it = words.find(address);
	const uint32 value = it == words.end() ? 0 : it->second;
	record("VECTOR_READ", address);
	record("VECTOR_WORD", value);
	return value;
}

ExcEntryTable g_exc_entry_table = {
	0x50412b1c, 0x50314ac0, 0x50314700, 0x50314880, 0x00f132c0, 0x00f13940, 0
};

#ifdef WP3_STAGE3_WIRING
#include "wiring-adapters.inc"
#endif

bool powerpc_cpu::ext(bool live, bool physical)
{
	(void)physical;
#ifdef WP3_STAGE3_WIRING
#include "ext_host_receipt.inc"
#else
	const bool host_input = true;
#endif
	if (live) {
		sprg[3].value = kAlternate;
#include "ext_live_resolve.inc"
		uint32 out_vec = 0;
#include "ext_live_compose.inc"
#ifdef WP3_STAGE3_CANDIDATE
		apply_exception_entry(entry_with_saves(te));
#else
#include "ext_live.inc"
#endif
#include "ext_live_consume.inc"
	} else {
#ifndef WP3_STAGE3_WIRING
		const auto te = ExcEnter(pc(), msr_reg(), EXC_EXTERNAL, &g_exc_entry_table);
#endif
#ifdef WP3_STAGE3_CANDIDATE
		apply_exception_entry(entry_with_saves(te));
#else
#include "ext_static.inc"
#endif
#include "ext_static_consume.inc"
	}
	return true;
}

bool powerpc_cpu::dec(Dec route)
{
	const uint32 restart_pc = pc();
	ExcEntryTable dec_tbl = g_exc_entry_table;
	const ExcEntryTable *dec_tbl_p = &g_exc_entry_table;
	if (route == Dec::Published) {
		sprg[3].value = kAlternate;
#include "dec_live_resolve.inc"
	}
#include "dec_compose.inc"
#ifndef WP3_STAGE3_WIRING
#include "dec_clear.inc"
	record("DEC_PENDING", VirtClockDECPending(&g_virt_clock));
#endif
	const auto exc_dec_published_enabled = [route]() { return route == Dec::Published; };
	const bool exc_bare = route == Dec::Bare;
#ifdef WP3_STAGE3_WIRING
#include "dec_commit.inc"
#elif defined(WP3_STAGE3_CANDIDATE)
	// The legacy KDP shim is caller-owned. Its prelude changes r1 before
	// common entry, and the bare and shim routes both preserve SPRG1/2.
	if (route == Dec::Legacy) {
#include "dec_shim.inc"
	}
	apply_exception_entry(route == Dec::Published ? entry_with_saves(t) : ExcEntryPlan(t));
#else
#include "dec_shim.inc"
#include "dec_entry.inc"
#endif
	return true;
}

void powerpc_cpu::syscall(bool live)
{
	if (live) {
		uint32 vector = 0;
		const auto tnk = ExcInjectSyscall(pc(), msr_reg(), kKdp, nk_kdp_read32,
		                                 nullptr, &vector);
		assert(vector && tnk.pc == vector);
#ifdef WP3_STAGE3_CANDIDATE
		apply_exception_entry(entry_with_saves(tnk));
#else
		/* The production slice applies the stub's r1/LR only when the [SPRG3+0x30]
		 * route was taken. This fixture's live row models the [KDP+0x390] route that
		 * old-entry.trace pins, so the route flag is false here. Wiring builds only:
		 * check.py's pinned pre-route slice does not name it. */
#ifdef WP3_STAGE3_WIRING
		const bool sc_via_sprg3 = false;
#endif
#include "sc_live.inc"
#endif
	} else {
		const auto t = ExcEnter(pc(), msr_reg(), EXC_SC, &g_exc_entry_table);
#ifdef WP3_STAGE3_CANDIDATE
		apply_exception_entry(entry_with_saves(t));
#else
#include "sc_static.inc"
#endif
	}
}

void powerpc_cpu::program(bool live, bool diagnostic)
{
#ifndef WP3_STAGE3_CANDIDATE
	const uint32 opcode = 0x0fff0004;
#endif
	if (diagnostic) {
		ExcEntryTable table{};
		table.program_entry = 0x50314b80;
		const auto td = ExcEnter(pc(), msr_reg(), EXC_PROGRAM, &table);
#ifdef WP3_STAGE3_CANDIDATE
		apply_exception_entry(entry_with_saves(td));
#else
#include "program_probe.inc"
#endif
	} else if (live) {
#ifdef WP3_STAGE3_WIRING
#include "program_live_resolve.inc"
#else
		uint32 vector = 0;
		const auto tnk = ExcInjectProgram(pc(), msr_reg(), kKdp, nk_kdp_read32,
		                                  nullptr, &vector);
		assert(vector && tnk.pc == vector);
#endif
#ifdef WP3_STAGE3_CANDIDATE
		apply_exception_entry(entry_with_saves(tnk));
#else
#include "program_live.inc"
#endif
	} else {
		const auto t = ExcEnter(pc(), msr_reg(), EXC_PROGRAM, &g_exc_entry_table);
#ifdef WP3_STAGE3_CANDIDATE
		apply_exception_entry(entry_with_saves(t));
#else
#include "program_static.inc"
#endif
	}
}

void powerpc_cpu::dsi(bool composite)
{
	uint32 dsisr = 0;
	assert(ExcDataStorageSyndrome(EXC_DSI_TRANSLATION_MISS, composite, &dsisr));
	const auto transition = ExcEnter(pc(), msr_reg(), EXC_DATA_STORAGE, &g_exc_entry_table);
	const newsheep::nkdr::internal::GuestIsiLiveDeliveryPlan plan(transition, dsisr);
#ifdef WP3_STAGE3_CANDIDATE
	auto entry = entry_with_saves(transition);
	entry.writes |= ExcEntryPlan::WriteDarDsisr;
	entry.dar = plan.dar();
	entry.dsisr = plan.dsisr();
	apply_exception_entry(entry);
#else
	if (composite) {
#include "dsi_composite.inc"
	} else {
#include "dsi_scalar.inc"
	}
#endif
}

#ifndef WP3_STAGE3_CANDIDATE
#include "isi.inc"
#endif

#ifdef WP3_STAGE3_WIRING
void powerpc_cpu::isi_jit(const IsiOutcome &outcome)
{
#include "isi_jit_dispatch.inc"
}

void powerpc_cpu::isi_interpreter(const IsiOutcome &outcome)
{
	const auto &plan = outcome.delivery_plan();
	bool next = true;
	while (next) {
		next = false;
#include "isi_interpreter_dispatch.inc"
		assert(false && "the ISI handler must restart the fetch loop");
	}
}
#endif

static bool vec_read32(uint32 address, uint32 *out, void *)
{
	const auto it = words.find(address);
	if (it == words.end())
		return false;
	*out = it->second;
	return true;
}

void powerpc_cpu::unavailable(ns_vec_gate::Kind kind)
{
	const auto plan = ns_vec_gate::prepare(kind, pc(), msr_reg(), gpr(1), lr(),
	                                       sprg_reg(3), vec_read32, nullptr);
	assert(plan.outcome == ns_vec_gate::Outcome::Resolved);
#ifdef WP3_STAGE3_CANDIDATE
	ExcEntryPlan entry({plan.srr0, plan.srr1, plan.msr, plan.handler},
	                   ExcEntryPlan::SaveSprg1 | ExcEntryPlan::SaveSprg2 |
	                   ExcEntryPlan::WriteStubR1Lr);
	entry.sprg1 = plan.sprg1;
	entry.sprg2 = plan.sprg2;
	entry.r1 = plan.gpr1;
	entry.lr = plan.lr;
	apply_exception_entry(entry);
#else
#include "unavailable.inc"
#endif
}

void powerpc_cpu::print_final() const
{
	std::printf(" final=");
	const uint32_t final[] = {state.pc, state.msr, state.srr0, state.srr1, sprg[0],
	                          sprg[1], sprg[2], sprg[3], gprs[1], link, dar, dsisr,
	                          VirtClockDECPending(&g_virt_clock)};
	const char *separator = "";
	for (uint32_t value : final) {
		std::printf("%s%08x", separator, value);
		separator = ",";
	}
	std::puts("");
}

static uint64_t fake_now(void *) { return 0; }

template <typename Run>
static void run(const char *name, Run route, bool dec_pending = false, uint32 msr = kMsr,
                uint32 pc = kPc)
{
	powerpc_cpu cpu;
	cpu.state.pc.value = pc;
	cpu.state.msr.value = msr;
#ifdef WP3_STAGE3_WIRING
	cpu.origin_pc = pc;
#endif
	ppc_cpu = &cpu;
	VirtClockInit(&g_virt_clock, 25000000, fake_now, nullptr);
	g_virt_clock.dec_pending = dec_pending;
	std::printf("%s", name);
	route(cpu);
#ifdef WP3_STAGE3_WIRING
	record("APPLIER_CALLS", cpu.applier_calls);
#endif
	cpu.print_final();
}

int main()
{
#ifdef WP3_STAGE3_WIRING
	assert(ns_wp3_init_from_env(false));
	const char *witness = std::getenv("NS_WP3_LINE_WITNESS");
	ns_wp3_line_witness::enabled = witness && std::strcmp(witness, "1") == 0;
	// A synthetic EE rise exercises the actual setter and witness separately
	// from entry rows, which only preserve or clear EE.
	powerpc_cpu control;
	control.execute_depth = 2;
	control.state.msr.value = kMsr & ~0x8000;
	std::printf("ee-rise-control");
	control.set_msr_architectural(kMsr, "fixture-ee-rise");
	const auto &rows = ns_wp3_line_witness::cpu.ee_rises;
	if (ns_wp3_line_witness::enabled) {
		const auto &counts = rows.at({"fixture-ee-rise", 2});
		assert(rows.size() == 1 && counts.seen == 1 && counts.pending == 1);
		assert(pending_samples == 1);
		ns_wp3_line_witness::cpu.ee_rises.clear();
		pending_samples = 0;
	} else {
		assert(rows.empty() && pending_samples == 0);
	}
	record("LINE_WITNESS", ns_wp3_line_witness::enabled);
	std::puts("");
#endif
	words = {
		{kAlternate + NK_VECTOR_EXT_SLOT_OFFSET, 0x00f14880},
		{kAlternate + NK_VECTOR_DEC_SLOT_OFFSET, 0x00f13200},
		{kKdp + NK_KDP_SC_VECTOR_OFFSET, 0x00f14ac0},
		{kKdp + NK_KDP_PROGRAM_VECTOR_OFFSET, 0x00f14700},
		{KERNEL_DATA_BASE + 0x65c, 0x68fff000},
		{KERNEL_DATA_BASE + 0x660, 0x00800001},
	};
	#ifdef WP3_STAGE3_WIRING
	for (bool second_lookup : {false, true}) {
		const auto address = kAlternate + NK_VECTOR_EXT_SLOT_OFFSET;
		words[address] = second_lookup ? 0x00f14880 : 0xdeadbeef;
		disappear_ext_vector = second_lookup;
		run(second_lookup ? "ext-vanished" : "ext-unresolved", [](powerpc_cpu &cpu) {
			const auto edge = exc_host_irq_input.assert_edge();
			assert(edge.valid());
			assert(!cpu.ext(true));
			assert(exc_host_irq_input.acquire_pending().generation == edge.generation);
			record("HOST_EDGE_PENDING", 1);
			assert(exc_host_irq_input.deassert());
		});
	}
	words[kAlternate + NK_VECTOR_EXT_SLOT_OFFSET] = 0x00f14880;
	disappear_ext_vector = false;
	run("ext-live", [](powerpc_cpu &cpu) {
		assert(exc_host_irq_input.assert_edge().valid());
		assert(cpu.ext(true));
		assert(!exc_host_irq_input.acquire_pending().valid());
	});
	run("ext-physical", [](powerpc_cpu &cpu) {
		assert(exc_host_irq_input.assert_edge().valid());
		assert(cpu.ext(true, true));
		assert(!exc_host_irq_input.acquire_pending().valid());
	});
	run("ext-static", [](powerpc_cpu &cpu) {
		assert(exc_host_irq_input.assert_edge().valid());
		assert(cpu.ext(false));
		assert(!exc_host_irq_input.acquire_pending().valid());
	});
#else
	run("ext-live", [](powerpc_cpu &cpu) { assert(cpu.ext(true)); });
	run("ext-static", [](powerpc_cpu &cpu) { assert(cpu.ext(false)); });
#endif
	run("dec-published", [](powerpc_cpu &cpu) { assert(cpu.dec(Dec::Published)); }, true);
	run("dec-bare", [](powerpc_cpu &cpu) { assert(cpu.dec(Dec::Bare)); }, true);
	run("dec-legacy-kdp", [](powerpc_cpu &cpu) { assert(cpu.dec(Dec::Legacy)); }, true);
	words[kAlternate + NK_VECTOR_DEC_SLOT_OFFSET] = 0xdeadbeef;
	run("dec-unresolved", [](powerpc_cpu &cpu) {
		assert(!cpu.dec(Dec::Published));
		assert(VirtClockDECPending(&g_virt_clock));
	}, true);
	run("sc-live", [](powerpc_cpu &cpu) { cpu.syscall(true); });
	run("sc-static", [](powerpc_cpu &cpu) { cpu.syscall(false); });
	run("program-live", [](powerpc_cpu &cpu) { cpu.program(true, false); });
#ifdef WP3_STAGE3_WIRING
	words[kForgeResume] = kResumeContinuation;
	words[kLiveResume] = 0x6806e8b0;
	run("program-live-redirect", [](powerpc_cpu &cpu) {
		cpu.program(true, false);
		assert(words.at(kLiveResume) == kResumeContinuation);
	}, false, kMsr, 0x6806e8c0);
#endif
	run("program-static", [](powerpc_cpu &cpu) { cpu.program(false, false); });
	run("program-probe", [](powerpc_cpu &cpu) { cpu.program(false, true); });
	run("dsi-scalar", [](powerpc_cpu &cpu) { cpu.dsi(false); });
	run("dsi-composite", [](powerpc_cpu &cpu) { cpu.dsi(true); });
	#ifdef WP3_STAGE3_WIRING
	for (bool jit : {true, false}) {
		run(jit ? "isi-jit" : "isi-interpreter", [jit](powerpc_cpu &cpu) {
			auto t = ExcEnter(cpu.pc(), cpu.msr_reg(), EXC_INSTRUCTION_STORAGE, &g_exc_entry_table);
			assert(ExcInstructionStorageSyndrome(EXC_ISI_TRANSLATION_MISS, cpu.msr_reg(), &t.srr1));
			const IsiOutcome outcome{newsheep::nkdr::internal::GuestIsiLiveDeliveryPlan(t)};
			if (jit)
				cpu.isi_jit(outcome);
			else
				cpu.isi_interpreter(outcome);
		}, false, 0x20);
	}
#else
	run("isi-fetch", [](powerpc_cpu &cpu) {
		auto t = ExcEnter(cpu.pc(), cpu.msr_reg(), EXC_INSTRUCTION_STORAGE, &g_exc_entry_table);
		assert(ExcInstructionStorageSyndrome(EXC_ISI_TRANSLATION_MISS, cpu.msr_reg(), &t.srr1));
#ifdef WP3_STAGE3_CANDIDATE
		cpu.apply_exception_entry(cpu.entry_with_saves(t));
#else
		guest_isi_apply_plan(&cpu, newsheep::nkdr::internal::GuestIsiLiveDeliveryPlan(t));
#endif
	}, false, 0x20);
#endif
	const uint32 fp_handler = 0x00f13da0;
	const uint32 vmx_handler = 0x00f14240;
	words[kTable + ns_vec_gate::kFpTableSlotOffset] = fp_handler;
	words[kTable + ns_vec_gate::kTableSlotOffset] = vmx_handler;
	for (unsigned i = 0; i < ns_vec_gate::kPrefixWords; ++i) {
		words[fp_handler + 4 * i] = ns_vec_gate::kFpUnavailPrefix[i];
		words[vmx_handler + 4 * i] = ns_vec_gate::kSharedEntryPrefix[i];
	}
	run("fp-unavailable", [](powerpc_cpu &cpu) { cpu.unavailable(ns_vec_gate::Kind::Fp); });
	run("vmx-unavailable", [](powerpc_cpu &cpu) { cpu.unavailable(ns_vec_gate::Kind::Vector); });
#ifdef WP3_STAGE3_CANDIDATE
	// These plan-API controls have no historical one-SPRG writer. Include a
	// same-value write and a zero write to prove selection uses only the mask.
	run("sprg1-only", [](powerpc_cpu &cpu) {
		const auto t = ExcEnter(cpu.pc(), cpu.msr_reg(), EXC_DECREMENTER, &g_exc_entry_table);
		ExcEntryPlan plan(t, ExcEntryPlan::SaveSprg1);
		plan.sprg1 = 0x11111111;
		cpu.apply_exception_entry(plan);
	});
	run("sprg2-only", [](powerpc_cpu &cpu) {
		const auto t = ExcEnter(cpu.pc(), cpu.msr_reg(), EXC_DECREMENTER, &g_exc_entry_table);
		cpu.apply_exception_entry(ExcEntryPlan(t, ExcEntryPlan::SaveSprg2));
	});
#endif
#ifdef WP3_STAGE3_WIRING
	assert(ns_wp3_line_witness::cpu.ee_rises.empty() && pending_samples == 0);
#endif
}
