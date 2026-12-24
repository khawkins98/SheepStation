/* Focused fake-platform tests for the sealed live AArch64 compile session. */
#include "../../kpx_cpu/guest_instruction_jit_live.h"
#include "../../include/ns_chrp_execution_authority.h"
#include "../../include/ns_chrp_access_ledger.h"
#include "../../kpx_cpu/guest_data_mmu_live_platform.h"
#include "paged_mmu_live.h"
#include "vm_shadow_map.h"

#include <assert.h>
#include <fstream>
#include <sstream>
#include <stdio.h>
#include <stdlib.h>
#include <map>
#include <string>
#include <type_traits>
#if defined(__APPLE__)
#include <mach/mach_time.h>
#ifdef NS_IJIT_COST_BENCH
extern "C" void ns_ijit_cost_bench_read(uint64_t *, uint64_t *);
#endif
#endif

using namespace newsheep::nkdr;
using namespace newsheep::nkdr::internal;

static bool g_authority_dispatch_scope;
static bool g_ledger_emit_wrong_pc;

extern "C" volatile uint32_t ns_m18_vm_shadow_active_flag = 0;
extern "C" NsVmShadowActiveGeometry ns_m18_vm_shadow_geometry = {};
uint8_t *ROMBaseHost = 0;
uint32_t ROMBase = 0x50000000u;
uint32_t RAMBase = 0x10000000u;
uint32_t RAMSize = 0x10000000u;
/* #1366: the emulator-owned R+X window declaration. Zero = not declared, which
 * is what every pre-existing case below relies on. */
extern "C" uint32_t ns_host_rom_area_size = 0;
extern "C" uint32_t ns_host_thunk_base = 0;
extern "C" uint32_t ns_host_thunk_size = 0;
/* #1366 E3-B: the observe-only ROM-seal census registers an end-of-run dump.
 * This offline harness links no emulator runtime, so accept the registration
 * and discard it -- the census itself is default-OFF and never fires here. */
extern "C" int NSExitDumpRegisterNamed(const char *, void (*)(void)) { return 0; }
static bool g_rom_v27;
static bool g_rom_v28;
bool RomCompatIsV0227(void) { return g_rom_v27; }
bool RomCompatIsV0228(void) { return g_rom_v28; }
bool TrampolineLoaderRan(void) { return g_authority_dispatch_scope; }
bool TrampolineLoaderActiveRomIsExactV0227(void) { return g_authority_dispatch_scope; }
bool ns_opcode_test_v0227_instruction_mmu_scope_active(void) { return false; }
/* The focused adapter binary intentionally omits glue's lexical scope. */
extern "C" bool ns_opcode_test_v0227_authority_dispatch_scope_active(void)
{
	return g_authority_dispatch_scope;
}

static unsigned n_pass;
#define CHECK(c) do { assert(c); ++n_pass; } while (0)

/* #1634: NS_CHRP_ACCESS_LEDGER is cached by the lane, so every runtime change
 * here goes through one helper that pairs the env write with the reload. */
static bool set_ledger_env(const char *value)
{
	const int rc = value ? setenv("NS_CHRP_ACCESS_LEDGER", value, 1) :
		unsetenv("NS_CHRP_ACCESS_LEDGER");
	newsheep::nkdr::internal::ns_chrp_access_ledger_mode_reload();
	return rc == 0;
}

static std::map<uint32_t, uint32_t> g_words;
static GuestDataMmuCpuSnapshot g_cpu;
static paged_mmu_arch_state_t g_pml;
static bool g_cpu_available;
static bool g_pml_available;
static bool g_isi_enabled;
static uint64_t g_geometry_generation;
static unsigned g_cas_calls;
static unsigned g_endpoint_reads;
static uint64_t g_cpu_snapshot_calls;
static uint64_t g_pml_snapshot_calls;
static uint64_t g_ram_word_captures;
static uint64_t g_ram_word_currents;
static uint64_t g_ram_word_fused_reads;
static bool g_change_cpu_pml_after_capture;
static bool g_span_once;
static bool g_execution_observer; /* Historical fixture knob; #1546 uses the literal env gate. */
static unsigned g_adapter_guest_calls;
static bool g_stale_after_read;
static uint64_t g_span_currents;
static unsigned g_mutate_opcode_on_read;
static uint32_t g_mutate_opcode_pa;
static uint32_t g_mutate_opcode_value;
static bool g_mutate_pte_on_endpoint_capture;
static uint32_t g_mutate_pte_pa;
static uint32_t g_mutate_pte_value;
static bool g_mutate_cpu_on_read;
static uint32_t g_mutate_cpu_msr_value;
static GuestDataMmuMemoryKind g_endpoint_kind;

bool newsheep::nkdr::internal::guest_data_mmu_live_matches_registers(
	const void *registers, uintptr_t expected_owner, uint64_t expected_scope)
{
	return registers == reinterpret_cast<const void *>(g_cpu.owner_cookie) &&
	       expected_owner == g_cpu.owner_cookie &&
	       expected_scope == g_cpu.scope_serial;
}

static void adapter_guest_entry(void *registers)
{
	CHECK(registers == reinterpret_cast<void *>(g_cpu.owner_cookie));
	++g_adapter_guest_calls;
}

static void adapter_guest_entry_active(void *registers)
{
	adapter_guest_entry(registers);
	CHECK(guest_instruction_jit_live_execution_active());
}

static void adapter_guest_entry_unchecked(void *)
{
	++g_adapter_guest_calls;
}

static void adapter_guest_entry_ledger_emitted(void *registers)
{
	adapter_guest_entry(registers);
	const uint32_t emitted_pc = g_ledger_emit_wrong_pc ? g_cpu.pc + 4u : g_cpu.pc;
	CHECK(guest_instruction_jit_live_execution_emitted_instruction_enter(emitted_pc) ==
	      !g_ledger_emit_wrong_pc);
}


static void adapter_guest_entry_identity_refused(void *)
{
	/* Called before execute_block leaves. This pins the immediate adapter
	 * refusal, rather than allowing a later WRONG_LEAVE to mask it. */
	CHECK(guest_instruction_jit_live_execution_incomplete());
	CHECK(guest_instruction_jit_live_execution_failure() ==
	      (uint8_t)NS_CHRP_AUTH_IDENTITY);
	++g_adapter_guest_calls;
}

enum class FakeIsi : uint8_t {
	Completed,
	Fault,
	Rejected,
	Fatal
};
static FakeIsi g_fake_isi;
static unsigned g_isi_calls;
/* Sized for the whole declared window (ROM area + signal stack + SheepMem), so
 * a ROM-relative endpoint past the ROM FILE is addressable exactly as it is in
 * the real build, where NATMEM makes the window one linear host mapping. */
static uint8_t g_test_rom[0x00590000u];

static bool fake_read(void *, uint32_t pa, uint32_t *out)
{
	std::map<uint32_t, uint32_t>::const_iterator it = g_words.find(pa);
	if (!out || it == g_words.end())
		return false;
	*out = it->second;
	return true;
}

static InstructionFaultCause g_fault_cause;
static uint32_t g_fault_srr1, g_fault_handler_msr, g_fault_handler_pc;

/* #1164 NS_IJIT_BRACKET_CERT: a bracketed legacy-path hit takes exactly one
 * entry capture and one closing capture, whatever its record count. The
 * expectation comes from the environment, never from the accessor under test. */
static unsigned expect_snapshots(unsigned per_record_count)
{
	/* Default on; only the literal 0 restores per-record checks. */
	const char *v = getenv("NS_IJIT_BRACKET_CERT");
	return (v && strcmp(v, "0") == 0) ? per_record_count : 2u;
}

static void reset_fixture(uint32_t pc)
{
	g_words.clear();
	g_cpu = GuestDataMmuCpuSnapshot();
	g_cpu.pc = pc;
	g_cpu.owner_cookie = 0x4a49544cu;
	g_cpu.scope_serial = 1;
	g_cpu.state.mapping_generation = 7;
	g_pml = g_cpu.state;
	g_cpu_available = true;
	g_pml_available = true;
	g_isi_enabled = true;
	g_geometry_generation = 11;
	g_cas_calls = 0;
	g_endpoint_reads = 0;
	g_cpu_snapshot_calls = 0;
	g_pml_snapshot_calls = 0;
	g_ram_word_captures = 0;
	g_ram_word_currents = 0;
	g_ram_word_fused_reads = 0;
	g_change_cpu_pml_after_capture = false;
	g_stale_after_read = false;
	g_mutate_opcode_on_read = 0;
	g_mutate_opcode_pa = 0;
	g_mutate_opcode_value = 0;
	g_mutate_pte_on_endpoint_capture = false;
	g_mutate_pte_pa = 0;
	g_mutate_pte_value = 0;
	g_mutate_cpu_on_read = false;
	g_mutate_cpu_msr_value = 0;
	g_fake_isi = FakeIsi::Completed;
	g_fault_cause = InstructionFaultCause::TranslationMiss;
	g_fault_srr1 = 0x40000000u;
	g_fault_handler_msr = 0;
	g_fault_handler_pc = 0x400u;
	g_endpoint_kind = GuestDataMmuMemoryKind::Ram;
	g_isi_calls = 0;
	g_rom_v27 = false;
	g_rom_v28 = false;
}

static uint32_t pteg_base(uint32_t ea, uint32_t vsid, uint32_t sdr1)
{
	const uint32_t page_index = (ea >> 12) & 0xffffu;
	const uint32_t hash = (vsid ^ page_index) & 0x7ffffu;
	const uint32_t htaborg = sdr1 & 0xffff0000u;
	const uint32_t htabmask = sdr1 & 0x1ffu;
	return (htaborg & 0xfe000000u) |
	       ((((htaborg & 0x01ff0000u) >> 16) |
	         ((hash >> 10) & htabmask)) << 16) |
	       ((hash & 0x3ffu) << 6);
}

static uint32_t secondary_pteg_base(uint32_t ea, uint32_t vsid,
	                                uint32_t sdr1)
{
	const uint32_t page_index = (ea >> 12) & 0xffffu;
	const uint32_t hash = (~(vsid ^ page_index)) & 0x7ffffu;
	const uint32_t htaborg = sdr1 & 0xffff0000u;
	const uint32_t htabmask = sdr1 & 0x1ffu;
	return (htaborg & 0xfe000000u) |
	       ((((htaborg & 0x01ff0000u) >> 16) |
	         ((hash >> 10) & htabmask)) << 16) |
	       ((hash & 0x3ffu) << 6);
}

static uint32_t install_pte(uint32_t ea, uint32_t vsid, uint32_t sdr1,
	                         uint32_t rpn, uint32_t attributes)
{
	const uint32_t page_index = (ea >> 12) & 0xffffu;
	const uint32_t base = pteg_base(ea, vsid, sdr1);
	for (unsigned i = 0; i < 16; ++i) {
		g_words[base + i * 4u] = 0;
	}
	g_words[base] = 0x80000000u | (vsid << 7) |
	                ((page_index >> 10) & 0x3fu);
	g_words[base + 4] = (rpn << 12) | attributes;
	return base;
}

static void setup_pte_pages(uint32_t entry, uint32_t next_attributes)
{
	static const uint32_t vsid = 0x00123456u;
	static const uint32_t sdr1 = 0x00080000u;
	g_cpu.state.msr = 0x20u;
	g_cpu.state.sdr1 = sdr1;
	g_cpu.state.sr[entry >> 28] = vsid;
	g_pml = g_cpu.state;
	install_pte(entry, vsid, sdr1, 0x100u, 0x102u); /* PP2,R */
	install_pte((entry & ~0xfffu) + 0x1000u, vsid, sdr1, 0x101u,
	            next_attributes);
	g_words[0x00100ff8u] = 0x38630001u;
	g_words[0x00100ffcu] = 0x38840001u;
	g_words[0x00101000u] = 0x38a50001u;
}

static TranslationEvidenceCandidate candidate_for(
	const InstructionFetchRequest &request,
	const paged_mmu_instruction_walk_t &walk)
{
	TranslationEvidenceCandidate candidate;
	candidate.common.source = request.source;
	candidate.common.logical_ea = walk.ea;
	candidate.common.resolved_pa = walk.pa;
	candidate.common.kind = request.kind;
	candidate.common.width = request.width;
	candidate.common.byte_order = request.byte_order;
	candidate.common.storage = GuestStorage::Memory;
	candidate.common.permission_claim = TranslationPermission::Allowed;
	candidate.common.page_crossing = false;
	candidate.common.snapshot_present = true;
	candidate.common.msr = g_cpu.state.msr;
	candidate.common.relevant_sr = walk.relevant_sr;
	candidate.common.sdr1 = g_cpu.state.sdr1;
	candidate.common.mapping_generation = g_pml.mapping_generation;
	if (walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_REAL) {
		candidate.route = TranslationRoute::RealModeIdentity;
	} else if (walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_BAT) {
		candidate.route = TranslationRoute::Bat;
		candidate.bat.present = true;
		candidate.bat.instruction_bank = true;
		candidate.bat.pair = walk.bat_pair;
		candidate.bat.upper = walk.bat_upper;
		candidate.bat.lower = walk.bat_lower;
	} else if (walk.status == PAGED_MMU_INSTRUCTION_RESOLVED_PTE) {
		candidate.route = TranslationRoute::Pte;
		candidate.pte.present = true;
		candidate.pte.pte0_address = walk.pte0_address;
		candidate.pte.pte1_address = walk.pte1_address;
		candidate.pte.pte0 = walk.pte0;
		candidate.pte.pte1 = walk.pte1;
	}
	return candidate;
}

namespace newsheep {
namespace nkdr {

InstructionTransactionResult guest_instruction_mmu_execute_live(
	const InstructionFetchRequest &request)
{
	InstructionTransactionResult result;
	result.fault_ea = request.source.bits();
	paged_mmu_instruction_walk_t walk;
	const paged_mmu_instruction_walk_status_t status =
		paged_mmu_walk_instruction(&g_cpu.state, request.source.bits(),
		                           fake_read, 0, &walk);
	if (status != PAGED_MMU_INSTRUCTION_RESOLVED_REAL &&
	    status != PAGED_MMU_INSTRUCTION_RESOLVED_BAT &&
	    status != PAGED_MMU_INSTRUCTION_RESOLVED_PTE) {
		result.status = InstructionTransactionStatus::ArchitecturalFault;
		result.fault = InstructionFaultCause::TranslationMiss;
		return result;
	}
	uint32_t opcode = 0;
	if (!fake_read(0, walk.pa, &opcode)) {
		result.status = InstructionTransactionStatus::Rejected;
		result.reject = InstructionRejectCause::BackingUnsupported;
		return result;
	}
	result.status = InstructionTransactionStatus::Completed;
	result.opcode = opcode;
	result.candidate = candidate_for(request, walk);
	result.candidate_present = true;
	result.witness = TranslationWitness(
		result.candidate, WitnessState::Resolved);
	return result;
}

namespace internal {

bool guest_isi_live_route_enabled(void)
{
	return g_isi_enabled;
}

GuestIsiLiveOutcome guest_isi_live_execute(
	const InstructionFetchRequest &request)
{
	++g_isi_calls;
	const InstructionTransactionResult empty;
	const GuestIsiLiveDeliveryPlan no_plan;
	if (g_fake_isi == FakeIsi::Rejected)
		return GuestIsiLiveOutcome(
			GuestIsiLiveOutcomeStatus::PreflightRejected,
			GuestIsiLiveRejectCause::RouteInvalid, false, empty, no_plan);
	if (g_fake_isi == FakeIsi::Fatal)
		return GuestIsiLiveOutcome(
			GuestIsiLiveOutcomeStatus::TransactionFatal,
			GuestIsiLiveRejectCause::ResultInvalid, false, empty, no_plan);
	if (g_fake_isi == FakeIsi::Fault) {
		InstructionTransactionResult fault;
		fault.status = InstructionTransactionStatus::ArchitecturalFault;
		fault.fault = g_fault_cause;
		fault.fault_ea = request.source.bits();
		const GuestIsiLiveDeliveryPlan plan(
			1, 2, request.source.bits(), g_fault_srr1,
			g_fault_handler_msr, g_fault_handler_pc);
		return GuestIsiLiveOutcome(
			GuestIsiLiveOutcomeStatus::FaultPrepared,
			GuestIsiLiveRejectCause::None, true, fault, plan);
	}
	const InstructionTransactionResult result =
		guest_instruction_mmu_execute_live(request);
	return GuestIsiLiveOutcome(
		GuestIsiLiveOutcomeStatus::Completed,
		GuestIsiLiveRejectCause::None, true, result, no_plan);
}

bool guest_data_mmu_live_capture_cpu_snapshot(
	GuestDataMmuCpuSnapshot *out)
{
	++g_cpu_snapshot_calls;
	if (!out || !g_cpu_available)
		return false;
	*out = g_cpu;
	return true;
}

bool guest_data_mmu_live_capture_writable_ram_span(
	uint32_t pa, uint32_t length, GuestDataMmuWritableRamSpanReceipt *out)
{
	if (!out || length == 0 || length > kGuestDataMmuWritableRamSpanMax ||
	    pa > UINT32_MAX - length || g_words.find(pa) == g_words.end())
		return false;
	*out = GuestDataMmuWritableRamSpanReceipt(
		pa, length, 1, g_geometry_generation, 0x57524954u);
	return true;
}

bool guest_data_mmu_live_writable_ram_span_current(
	const GuestDataMmuWritableRamSpanReceipt *receipt)
{
	return receipt && receipt->seal_ == 0x57524954u &&
	       receipt->geometry_generation_ == g_geometry_generation &&
	       receipt->length_ != 0 && g_words.find(receipt->pa_) != g_words.end();
}

bool guest_data_mmu_live_capture_be32_ram_word(
	uint32_t pa, GuestDataMmuBe32RamWordReceipt *out)
{
	++g_ram_word_captures;
	GuestDataMmuWritableRamSpanReceipt span;
	if (!out || (pa & 3u) != 0 ||
	    !guest_data_mmu_live_capture_writable_ram_span(pa, 4, &span))
		return false;
	*out = GuestDataMmuBe32RamWordReceipt(
		pa, g_words[pa], span, 0x42453332u);
	return true;
}

bool guest_data_mmu_live_be32_ram_word_current(
	const GuestDataMmuBe32RamWordReceipt *receipt)
{
	++g_ram_word_currents;
	return receipt && receipt->seal_ == 0x42453332u &&
	       guest_data_mmu_live_writable_ram_span_current(&receipt->span_) &&
	       g_words[receipt->pa_] == receipt->value_;
}

bool guest_data_mmu_live_read_be32_ram_word_now(uint32_t pa,
	uint32_t *out_value)
{
	++g_ram_word_fused_reads;
	const std::map<uint32_t, uint32_t>::const_iterator word = g_words.find(pa);
	if (!out_value || (pa & 3u) != 0 || word == g_words.end())
		return false;
	*out_value = word->second;
	return true;
}

GuestDataMmuMemorySpanStatus guest_data_mmu_live_capture_readable_memory_span(
	uint32_t pa, uint32_t length, GuestDataMmuReadableMemorySpanReceipt *out)
{
	if (!out || length == 0 || (length & 3u) != 0 || (pa & 3u) != 0)
		return GuestDataMmuMemorySpanStatus::Unsupported;
	for (uint32_t offset = 0; offset < length; offset += 4u) {
		if (g_words.find(pa + offset) == g_words.end())
			return GuestDataMmuMemorySpanStatus::Unsupported;
	}
	*out = GuestDataMmuReadableMemorySpanReceipt(
		pa, length, g_endpoint_kind, 2,
		g_geometry_generation, 0x52454144u);
	if (g_mutate_pte_on_endpoint_capture) {
		g_words[g_mutate_pte_pa] = g_mutate_pte_value;
		g_mutate_pte_on_endpoint_capture = false;
	}
	return GuestDataMmuMemorySpanStatus::Resolved;
}

/* #1151 BC.  The lane under test is read_endpoint_current's back-to-back
 * revalidation; these two hooks make the gate settable and the call COUNT
 * observable, which is the property the collapse changes and which no
 * differential assertion can see. */
bool guest_data_mmu_live_span_once_enabled(void) { return g_span_once; }
uint64_t guest_data_mmu_live_span_query_count(void) { return g_span_currents; }

bool guest_data_mmu_live_readable_memory_span_current(
	const GuestDataMmuReadableMemorySpanReceipt *receipt)
{
	++g_span_currents;
	if (!receipt || receipt->seal_ != 0x52454144u ||
	    receipt->geometry_generation_ != g_geometry_generation ||
	    receipt->length_ == 0 || (receipt->length_ & 3u) != 0 ||
	    (receipt->pa_ & 3u) != 0)
		return false;
	const std::map<uint32_t, uint32_t>::const_iterator first = g_words.find(receipt->pa_);
	if (first == g_words.end())
		return false;
	if (receipt->length_ == 4)
		return true;
	const std::map<uint32_t, uint32_t>::const_iterator last =
		g_words.find(receipt->pa_ + receipt->length_ - 4u);
	return last != g_words.end();
}

bool guest_data_mmu_live_read_be32_memory_span(
	const GuestDataMmuReadableMemorySpanReceipt *receipt, uint32_t *out)
{
	if (!out || !guest_data_mmu_live_readable_memory_span_current(receipt))
		return false;
	*out = g_words[receipt->pa_];
	++g_endpoint_reads;
	if (g_stale_after_read) {
/* #1151 BC: the endpoint goes stale DURING the load.  Only a check
		 * placed AFTER the load can see this, so a collapse that removed the
		 * post-load half instead of the pre-load half is caught here. */
		g_stale_after_read = false;
		++g_geometry_generation;
	}
	if (g_mutate_opcode_on_read != 0 &&
	    g_endpoint_reads == g_mutate_opcode_on_read)
		g_words[g_mutate_opcode_pa] = g_mutate_opcode_value;
	if (g_mutate_cpu_on_read) {
		g_mutate_cpu_on_read = false;
		g_cpu.state.msr = g_mutate_cpu_msr_value;
	}
	return true;
}

bool guest_data_mmu_live_verify_readable_span_words(
	const GuestDataMmuReadableMemorySpanReceipt *receipt,
	const uint32_t *expected_opcodes,
	uint32_t count)
{
	if (!receipt || !expected_opcodes || count == 0 ||
	    (receipt->pa_ & 3u) != 0 ||
	    receipt->length_ != count * 4u ||
	    !guest_data_mmu_live_readable_memory_span_current(receipt))
		return false;

	std::map<uint32_t, uint32_t>::const_iterator it = g_words.find(receipt->pa_);
	for (uint32_t i = 0; i < count; ++i) {
		if (i > 0)
			++it;
		if (it == g_words.end() || it->first != receipt->pa_ + i * 4u ||
		    it->second != expected_opcodes[i])
			return false;
		++g_endpoint_reads;
		if (g_stale_after_read) {
			g_stale_after_read = false;
			++g_geometry_generation;
		}
		if (g_mutate_opcode_on_read != 0 &&
		    g_endpoint_reads == g_mutate_opcode_on_read)
			g_words[g_mutate_opcode_pa] = g_mutate_opcode_value;
		if (g_mutate_cpu_on_read) {
			g_mutate_cpu_on_read = false;
			g_cpu.state.msr = g_mutate_cpu_msr_value;
		}
	}

	return guest_data_mmu_live_readable_memory_span_current(receipt);
}

GuestDataMmuBe32RamCasStatus
guest_data_mmu_live_compare_exchange_be32_ram_word(
	uint32_t, uint32_t, uint32_t, uint32_t *)
{
	++g_cas_calls;
	return GuestDataMmuBe32RamCasStatus::Failure;
}

} // namespace internal
} // namespace nkdr
} // namespace newsheep

extern "C" int pml_live_try_arch_state(paged_mmu_arch_state_t *out)
{
	++g_pml_snapshot_calls;
	if (!out || !g_pml_available)
		return 0;
	*out = g_pml;
	if (g_change_cpu_pml_after_capture) {
		/* Mutate after returning the first consistent pair. A cached hit must
		 * notice the change at the walk's next live-pair check. */
		g_change_cpu_pml_after_capture = false;
		g_cpu.state.msr ^= 0x40u;
		g_pml = g_cpu.state;
	}
	return 1;
}

static GuestInstructionJitLiveSession begin_completed(uint32_t pc,
	                                                   uint32_t opcode)
{
	reset_fixture(pc);
	g_words[pc] = opcode;
	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() ==
	      GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(session.entry_pc() == pc);
	CHECK(session.has_entry_outcome());
	return session;
}

static void check_identity_and_lifecycle()
{
	GuestInstructionJitLiveSession invalid;
	uint32_t opcode = 0xa5a5a5a5u;
	CHECK(guest_instruction_jit_live_probe(&invalid, 0x100u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Invalid);
	CHECK(guest_instruction_jit_live_finalize(&invalid) ==
	      GuestInstructionJitLiveFinalizeStatus::Invalid);

	GuestInstructionJitLiveSession session =
		begin_completed(0x100u, 0x60000000u);
	CHECK(session.data_real_mode());
	CHECK(guest_instruction_jit_live_probe(&session, 0x100u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(opcode == 0x60000000u);
	g_words[0x104u] = 0x38630001u;
	CHECK(guest_instruction_jit_live_probe(&session, 0x104u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(opcode == 0x38630001u);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Invalid);
	CHECK(g_cas_calls == 0u);

	reset_fixture(0x140u);
	g_cpu.state.msr = 0x10u;
	g_pml = g_cpu.state;
	g_words[0x140u] = 0x80640000u; /* lwz r3,0(r4) */
	GuestInstructionJitLiveSession translated =
		guest_instruction_jit_live_begin();
	CHECK(translated.entry_status() ==
	      GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(!translated.data_real_mode());
	CHECK(guest_instruction_jit_live_probe(&translated, 0x140u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	/* A DR transition after begin invalidates the sealed compile policy. */
	g_cpu.state.msr = 0;
	g_pml = g_cpu.state;
	CHECK(guest_instruction_jit_live_finalize(&translated) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);

	GuestInstructionJitLiveSession stale =
		begin_completed(0x180u, 0x4e800020u);
	GuestInstructionJitLiveSession replacement =
		begin_completed(0x200u, 0x60000000u);
	CHECK(guest_instruction_jit_live_probe(&stale, 0x180u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Invalid);
	guest_instruction_jit_live_discard(&replacement);
	CHECK(guest_instruction_jit_live_finalize(&replacement) ==
	      GuestInstructionJitLiveFinalizeStatus::Invalid);
}

static void check_entry_fault_receipt()
{
	const char *names[] = {"TranslationMiss", "Protection", "NoExecute",
	                      "DirectStore", "Guarded"};
	for (unsigned id = 1; id <= 5; ++id) {
		reset_fixture(0x304u);
		g_fake_isi = FakeIsi::Fault;
		g_fault_cause = static_cast<InstructionFaultCause>(id);
		// Deliberately distinct values test copying, not synthetic ISI encoding.
		g_fault_srr1 = 0x40000020u + id;
		g_fault_handler_msr = 0x1000u + id;
		g_fault_handler_pc = 0x400u + id * 4u;
		GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
		CHECK(session.entry_status() == GuestInstructionJitLiveEntryStatus::FaultAtEntry);
		const GuestIsiLiveOutcome outcome = session.entry_outcome();
		guest_instruction_jit_live_discard(&session);
		FILE *stream = tmpfile();
		CHECK(stream != NULL);
		guest_instruction_jit_live_report_entry_fault(stream, 0x304u, 0x2030u, outcome);
		rewind(stream);
		char actual[512] = {}, expected[512] = {};
		CHECK(fgets(actual, sizeof actual, stream) != NULL);
		CHECK(fgetc(stream) == EOF);
		fclose(stream);
		snprintf(expected, sizeof expected,
		         "[GUEST-IJIT-FAULT] pc=00000304 fault=%s fault_id=%u "
		         "srr1=%08x pre_msr=00002030 handler_msr=%08x handler_pc=%08x\n",
		         names[id-1], id, g_fault_srr1, g_fault_handler_msr, g_fault_handler_pc);
		CHECK(std::string(actual) == expected);
	}
}

static void check_entry_outcomes()
{
	uint32_t opcode = 0xfeedfaceu;
	reset_fixture(0x300u);
	g_isi_enabled = false;
	GuestInstructionJitLiveSession rejected = guest_instruction_jit_live_begin();
	CHECK(rejected.entry_status() == GuestInstructionJitLiveEntryStatus::Rejected);
	CHECK(guest_instruction_jit_live_finalize(&rejected) ==
	      GuestInstructionJitLiveFinalizeStatus::Rejected);

	reset_fixture(0x304u);
	g_fake_isi = FakeIsi::Fault;
	GuestInstructionJitLiveSession fault = guest_instruction_jit_live_begin();
	CHECK(fault.entry_status() == GuestInstructionJitLiveEntryStatus::FaultAtEntry);
	CHECK(fault.entry_outcome().delivery_plan().srr0() == 0x304u);
	CHECK(guest_instruction_jit_live_probe(&fault, 0x304u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::ArchitecturalFaultAtEntry);
	CHECK(opcode == 0xfeedfaceu);
	CHECK(guest_instruction_jit_live_finalize(&fault) ==
	      GuestInstructionJitLiveFinalizeStatus::Discarded);

	reset_fixture(0x308u);
	g_fake_isi = FakeIsi::Fatal;
	GuestInstructionJitLiveSession fatal = guest_instruction_jit_live_begin();
	CHECK(fatal.entry_status() == GuestInstructionJitLiveEntryStatus::Fatal);
	CHECK(guest_instruction_jit_live_finalize(&fatal) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);
}

static void check_bat_and_rejects()
{
	reset_fixture(0x80000100u);
	g_cpu.state.msr = 0x20u;
	g_cpu.state.bat[0] = 0x80000002u;
	g_cpu.state.bat[1] = 0x20000002u;
	g_pml = g_cpu.state;
	g_words[0x20000100u] = 0x7c0802a6u;
	g_words[0x20000104u] = 0x4e800020u;
	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	CHECK(session.entry_status() == GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(guest_instruction_jit_live_probe(&session, 0x80000100u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(opcode == 0x7c0802a6u);
	CHECK(guest_instruction_jit_live_probe(&session, 0x80000108u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Rejected);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Rejected);
}

static GuestInstructionJitLiveSession begin_pte(uint32_t next_attributes)
{
	static const uint32_t entry = 0x10012ff8u;
	reset_fixture(entry);
	setup_pte_pages(entry, next_attributes);
	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() == GuestInstructionJitLiveEntryStatus::EntryCompleted);
	return session;
}

/* #1164 fresh-session bracket (NS_IJIT_BRACKET_CERT): a register change made
 * DURING a probe or DURING finalize's record loop must still refuse, in both
 * modes. Here it is an MSR bit that plays no part in translation, set while an
 * endpoint is read. Without the bracket, the next per-walk/per-record pair
 * check refuses. With it, only the probe's and finalize's closing captures
 * can, so these cases kill variants that drop either capture. */
static void check_fresh_session_mid_certification_change()
{
	const uint32_t pc = 0x10012ff8u;
	uint32_t opcode = 0;

	/* 1. Change during the second word's probe (the entry word is already
	 * certified by begin): the probe itself refuses, not only a later
	 * finalize. */
	GuestInstructionJitLiveSession session = begin_pte(0x102u);
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	const uint32_t saved_msr = g_cpu.state.msr;
	g_endpoint_reads = 0;
	g_mutate_cpu_on_read = true;
	g_mutate_cpu_msr_value = saved_msr ^ 0x8000u; /* EE */
	CHECK(guest_instruction_jit_live_probe(&session, pc + 4u, &opcode) !=
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(g_endpoint_reads >= 1); /* the injection point was reached */
	g_mutate_cpu_on_read = false;
	guest_instruction_jit_live_discard(&session);

	/* 2. Change during finalize's first record re-read: finalize must be
	 * Fatal, never Ready. */
	session = begin_pte(0x102u);
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, pc + 4u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, pc + 8u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	g_mutate_cpu_on_read = true;
	g_mutate_cpu_msr_value = g_cpu.state.msr ^ 0x8000u;
	CHECK(guest_instruction_jit_live_finalize(&session) !=
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	g_mutate_cpu_on_read = false;

	/* Control: the same session shape with no change is Ready. */
	session = begin_pte(0x102u);
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, pc + 4u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, pc + 8u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
}

static void check_pte_and_boundaries()
{
	uint32_t opcode = 0;
	GuestInstructionJitLiveSession session = begin_pte(0x102u);
	/* Fused is the default; only the literal 0 selects the legacy pair. */
	const char *fused = getenv("NS_IJIT_PTE_FUSED_READ");
	if (!(fused && strcmp(fused, "0") == 0))
		CHECK(g_ram_word_fused_reads > 0);
	CHECK(guest_instruction_jit_live_probe(&session, 0x10012ff8u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, 0x10012ffcu, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	opcode = 0xdeadbeefu;
	CHECK(guest_instruction_jit_live_probe(&session, 0x10013000u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	CHECK(opcode == 0xdeadbeefu);
	CHECK(session.stop_cause() ==
	      GuestInstructionJitLiveStopCause::BoundaryResolved);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);

	session = begin_pte(0x2u); /* next selected PTE has R clear */
	CHECK(guest_instruction_jit_live_probe(&session, 0x10012ff8u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, 0x10012ffcu, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, 0x10013000u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	CHECK(session.stop_cause() ==
	      GuestInstructionJitLiveStopCause::BoundaryNeedsReferenced);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	CHECK(g_cas_calls == 0u);

	session = begin_pte(0x102u);
	/* Remove the boundary PTE entirely: the lookahead records a stable miss. */
	const uint32_t base = pteg_base(0x10013000u, 0x00123456u, 0x00080000u);
	g_words[base] = 0;
	g_words[base + 4] = 0;
	const uint32_t secondary = secondary_pteg_base(
		0x10013000u, 0x00123456u, 0x00080000u);
	for (unsigned i = 0; i < 16; ++i)
		g_words[secondary + i * 4u] = 0;
	CHECK(guest_instruction_jit_live_probe(&session, 0x10012ff8u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, 0x10012ffcu, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, 0x10013000u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	CHECK(session.stop_cause() == GuestInstructionJitLiveStopCause::BoundaryFault);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
}

static void check_observer_stop_seam()
{
	/* Zero/default control: refusing a zero request leaves the real session's
	 * result words byte-identical to a session with no observer call. */
	uint32_t baseline[2] = {0, 0}, zero_control[2] = {0, 0};
	GuestInstructionJitLiveSession session =
		begin_completed(0x600u, 0x60000000u);
	g_words[0x604u] = 0x38630001u;
	CHECK(guest_instruction_jit_live_probe(&session, 0x600u, &baseline[0]) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, 0x604u, &baseline[1]) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);

	session = begin_completed(0x600u, 0x60000000u);
	g_words[0x604u] = 0x38630001u;
	CHECK(!guest_instruction_jit_live_set_observer_stop(&session, 0));
	CHECK(guest_instruction_jit_live_probe(&session, 0x600u, &zero_control[0]) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, 0x604u, &zero_control[1]) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(memcmp(baseline, zero_control, sizeof(baseline)) == 0);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);

	/* A nonzero stop returns an authenticated prefix and performs no read/walk
	 * of the target. The following session therefore owns its normal fault. */
	session = begin_completed(0x700u, 0x60000000u);
	g_words[0x704u] = 0x38630001u;
	CHECK(guest_instruction_jit_live_set_observer_stop(&session, 0x704u));
	uint32_t opcode = 0;
	CHECK(guest_instruction_jit_live_probe(&session, 0x700u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	const unsigned reads_before_target = g_endpoint_reads;
	opcode = 0xdeadbeefu;
	CHECK(guest_instruction_jit_live_probe(&session, 0x704u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	CHECK(opcode == 0xdeadbeefu);
	CHECK(g_endpoint_reads == reads_before_target);
	CHECK(session.stop_cause() == GuestInstructionJitLiveStopCause::ObserverTarget);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);

	reset_fixture(0x704u);
	g_fake_isi = FakeIsi::Fault;
	session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() ==
	      GuestInstructionJitLiveEntryStatus::FaultAtEntry);
	CHECK(session.entry_outcome().delivery_plan().srr0() == 0x704u);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Discarded);
}

static void check_full_page_still_gets_one_lookahead()
{
	reset_fixture(0x00001800u);
	for (unsigned i = 0; i <= 512; ++i)
		g_words[0x00001800u + i * 4u] = 0x60000000u;
	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() == GuestInstructionJitLiveEntryStatus::EntryCompleted);
	uint32_t opcode = 0;
	for (unsigned i = 0; i < 512; ++i)
		CHECK(guest_instruction_jit_live_probe(
			&session, 0x00001800u + i * 4u, &opcode) ==
		      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, 0x00002000u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	CHECK(session.stop_cause() ==
	      GuestInstructionJitLiveStopCause::BoundaryResolved);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
}

static void check_drift_fails_closed()
{
	uint32_t opcode = 0;
	GuestInstructionJitLiveSession session =
		begin_completed(0x400u, 0x60000000u);
	CHECK(guest_instruction_jit_live_probe(&session, 0x400u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	g_cpu.state.msr ^= 0x20u; /* CPU authority changed; PML stayed still. */
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);

	session = begin_completed(0x440u, 0x60000000u);
	CHECK(guest_instruction_jit_live_probe(&session, 0x440u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	++g_geometry_generation;
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);

	session = begin_completed(0x480u, 0x60000000u);
	CHECK(guest_instruction_jit_live_probe(&session, 0x480u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	g_words[0x480u] = 0x4e800020u;
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);

	/* Endpoint capture sits between walk one and walk two. Mutating the selected
	 * PTE there must not let a different route authenticate. */
	session = begin_pte(0x102u);
	const uint32_t entry_pte = pteg_base(
		0x10012ff8u, 0x00123456u, 0x00080000u);
	g_mutate_pte_on_endpoint_capture = true;
	g_mutate_pte_pa = entry_pte + 4u;
	g_mutate_pte_value = g_words[g_mutate_pte_pa] + 0x1000u;
	CHECK(guest_instruction_jit_live_probe(&session, 0x10012ff8u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word); /* retained entry */
	CHECK(guest_instruction_jit_live_probe(&session, 0x10012ffcu, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Fatal);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);

	/* The final endpoint read is independent of the first. */
	session = begin_completed(0x500u, 0x60000000u);
	g_words[0x504u] = 0x38630001u;
	CHECK(guest_instruction_jit_live_probe(&session, 0x500u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	g_endpoint_reads = 0;
	g_mutate_opcode_on_read = 1;
	g_mutate_opcode_pa = 0x504u;
	g_mutate_opcode_value = 0x4e800020u;
	CHECK(guest_instruction_jit_live_probe(&session, 0x504u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Fatal);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);
}

static void store_rom_word(uint32_t ea, uint32_t word)
{
	const uint32_t off = ea - ROMBase;
	g_test_rom[off + 0] = (uint8_t)(word >> 24);
	g_test_rom[off + 1] = (uint8_t)(word >> 16);
	g_test_rom[off + 2] = (uint8_t)(word >> 8);
	g_test_rom[off + 3] = (uint8_t)word;
}

static void check_sealed_rom_direct()
{
	ROMBaseHost = g_test_rom;
	reset_fixture(0x50000100u);
	g_rom_v28 = true;
	store_rom_word(0x50000100u, 0x38600001u);
	store_rom_word(0x50000104u, 0x4e800020u);
	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() == GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(!session.has_entry_outcome());
	CHECK(g_isi_calls == 0u);
	uint32_t opcode = 0;
	CHECK(guest_instruction_jit_live_probe(&session, 0x50000100u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(opcode == 0x38600001u);
	CHECK(guest_instruction_jit_live_probe(&session, 0x50000104u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(opcode == 0x4e800020u);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	CHECK(g_isi_calls == 0u);

	/* A page boundary always ends the direct prefix. The candidate outside ROM
	 * is classified only; it never starts a PTE walk or ISI transaction. */
	reset_fixture(0x503ffff8u);
	g_rom_v27 = true;
	store_rom_word(0x503ffff8u, 0x60000000u);
	store_rom_word(0x503ffffcu, 0x60000000u);
	session = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&session, 0x503ffff8u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, 0x503ffffcu, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, 0x50400000u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	CHECK(g_isi_calls == 0u);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);

	/* Opcode and seal are both retained authority, not compile-time hints. */
	reset_fixture(0x50000200u);
	g_rom_v28 = true;
	store_rom_word(0x50000200u, 0x60000000u);
	session = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&session, 0x50000200u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	store_rom_word(0x50000200u, 0x4e800020u);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);

	reset_fixture(0x50000300u);
	store_rom_word(0x50000300u, 0x60000000u);
	session = guest_instruction_jit_live_begin();
	CHECK(g_isi_calls == 1u); /* no seal delegates to canonical authority */
	guest_instruction_jit_live_discard(&session);

	reset_fixture(0x50000300u);
	g_rom_v28 = true;
	ROMBase = 0x51000000u;
	session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() == GuestInstructionJitLiveEntryStatus::Fatal);
	CHECK(g_isi_calls == 0u);
	ROMBase = 0x50000000u;

	reset_fixture(0x50000400u);
	g_rom_v28 = true;
	store_rom_word(0x50000400u, 0x60000000u);
	session = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&session, 0x50000400u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	g_cpu.state.msr ^= 0x30u; /* both IR and DR drift */
	g_pml.msr = g_cpu.state.msr;
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);

	/* A sealed family does not widen the direct realm into high/PTE space. */
	reset_fixture(0x10012ff8u);
	setup_pte_pages(0x10012ff8u, 0x102u);
	g_rom_v28 = true;
	session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() == GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(g_isi_calls == 1u);
	guest_instruction_jit_live_discard(&session);
	ROMBaseHost = 0;
}

/* #1366 -- a declared host window seals the ROM patch/mirror space and the
 * SheepMem thunk region, and refuses every ill-formed declaration.
 *
 * The address under test is the real one: 0x5058ffc8 is
 * native_op[NATIVE_VIDEO_DO_DRIVER_IO].func, and 0x180010c2 is the EmulOp word
 * SheepShaver writes there. Undeclared it takes an architectural ISI even
 * though the bytes are ours and present. */
static void check_sealed_host_window()
{
	ROMBaseHost = g_test_rom;
	ns_host_rom_area_size = 0x00500000u;
	ns_host_thunk_base = 0x50510000u;
	ns_host_thunk_size = 0x00080000u;

	uint32_t opcode = 0;
	reset_fixture(0x5058ffc8u);
	g_rom_v28 = true;
	store_rom_word(0x5058ffc8u, 0x180010c2u);
	store_rom_word(0x5058ffccu, 0x4e800020u);
	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() ==
	      GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(!session.has_entry_outcome());
	CHECK(g_isi_calls == 0u); /* the whole point: no canonical walk, no ISI */
	CHECK(guest_instruction_jit_live_probe(&session, 0x5058ffc8u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(opcode == 0x180010c2u);
	CHECK(guest_instruction_jit_live_probe(&session, 0x5058ffccu, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(opcode == 0x4e800020u);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);

	/* Retained authority holds for the thunk region too. */
	reset_fixture(0x5058ffc8u);
	g_rom_v28 = true;
	session = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&session, 0x5058ffc8u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	store_rom_word(0x5058ffc8u, 0x60000000u);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);

	/* The ROM patch/mirror space above the 4 MB file is inside the ROM AREA. */
	reset_fixture(0x50400100u);
	g_rom_v28 = true;
	store_rom_word(0x50400100u, 0x60000000u);
	session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() ==
	      GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(g_isi_calls == 0u);
	guest_instruction_jit_live_discard(&session);

	/* The signal stack between the two declarations stays CANONICAL: a fetch
	 * into a stack is a real wild-branch signal and must still reach the ISI
	 * route. This is the case that proves the fix is a declaration and not a
	 * blanket "anything in 0x50xxxxxx is fine". */
	reset_fixture(0x50508000u);
	g_rom_v28 = true;
	session = guest_instruction_jit_live_begin();
	CHECK(g_isi_calls == 1u);
	guest_instruction_jit_live_discard(&session);

	/* Just past the top of SheepMem is outside every declaration. */
	reset_fixture(0x50590000u);
	g_rom_v28 = true;
	session = guest_instruction_jit_live_begin();
	CHECK(g_isi_calls == 1u);
	guest_instruction_jit_live_discard(&session);

	/* An ill-formed declaration declares NOTHING rather than widening the
	 * seal: a thunk region overlapping the ROM area would make one ROM-relative
	 * offset mean two things. */
	ns_host_thunk_base = 0x504f0000u;
	reset_fixture(0x504f0004u);
	g_rom_v28 = true;
	session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() ==
	      GuestInstructionJitLiveEntryStatus::EntryCompleted); /* inside ROM area */
	guest_instruction_jit_live_discard(&session);
	reset_fixture(0x50560000u);
	g_rom_v28 = true;
	session = guest_instruction_jit_live_begin();
	CHECK(g_isi_calls == 1u); /* overlapping thunk declaration is refused */
	guest_instruction_jit_live_discard(&session);
	ns_host_thunk_base = 0x50510000u;

	/* A declared ROM area smaller than the ROM file is refused outright. */
	ns_host_rom_area_size = 0x00100000u;
	reset_fixture(0x50000100u);
	g_rom_v28 = true;
	session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() == GuestInstructionJitLiveEntryStatus::Fatal);
	guest_instruction_jit_live_discard(&session);

	ns_host_rom_area_size = 0x00500000u;

	/* The real VM-on shape: paging on, the guest has no mapping for our
	 * fabricated EA, so its own walk MISSES. That is the agreement condition --
	 * we are not overriding an opinion the guest holds, we are answering an
	 * address it has never heard of. */
	const uint32_t thunk = 0x5058ffc8u;
	reset_fixture(thunk);
	g_rom_v28 = true;
	store_rom_word(thunk, 0x180010c2u);
	g_cpu.state.msr = 0x20u;
	g_cpu.state.sdr1 = 0x00080000u;
	g_cpu.state.sr[thunk >> 28] = 0x00123456u;
	g_pml = g_cpu.state;
	for (unsigned i = 0; i < 16; ++i) {
		g_words[pteg_base(thunk, 0x00123456u, 0x00080000u) + i * 4u] = 0;
		g_words[secondary_pteg_base(thunk, 0x00123456u, 0x00080000u) + i * 4u] = 0;
	}
	session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() ==
	      GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(g_isi_calls == 0u);
	CHECK(guest_instruction_jit_live_probe(&session, thunk, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(opcode == 0x180010c2u);
	guest_instruction_jit_live_discard(&session);

	/* THE HIJACK CASE. If the guest genuinely maps that EA somewhere else, the
	 * seal must stand down: reading host bytes would hand the guest's own code
	 * our thunk, and no fault counter could ever show it. An IBAT covering
	 * 0x50580000 with a different BRPN is the cheapest way to say "the guest
	 * has an opinion here". */
	reset_fixture(thunk);
	g_rom_v28 = true;
	g_cpu.state.msr = 0x20u;
	g_cpu.state.bat[0] = 0x50580000u | 0x2u;      /* BEPI, BL=0 (128K), Vs */
	g_cpu.state.bat[1] = 0x00580000u | 0x2u;      /* BRPN elsewhere, PP=rw */
	g_pml = g_cpu.state;
	session = guest_instruction_jit_live_begin();
	CHECK(g_isi_calls == 1u); /* declined -> the architectural route answers */
	guest_instruction_jit_live_discard(&session);

	/* Same BAT, but identity: the guest agrees with us, so the seal holds. */
	reset_fixture(thunk);
	g_rom_v28 = true;
	store_rom_word(thunk, 0x180010c2u);
	g_cpu.state.msr = 0x20u;
	g_cpu.state.bat[0] = 0x50580000u | 0x2u;
	g_cpu.state.bat[1] = 0x50580000u | 0x2u;
	g_pml = g_cpu.state;
	session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() ==
	      GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(g_isi_calls == 0u);
	guest_instruction_jit_live_discard(&session);

	ns_host_rom_area_size = 0;
	ns_host_thunk_base = 0;
	ns_host_thunk_size = 0;
	ROMBaseHost = 0;
}

static void check_main_ram_miss_direct()
{
	const uint32_t pc = 0x10000500u;
	reset_fixture(pc);
	g_rom_v28 = true;
	ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0x20u;
	g_cpu.state.sdr1 = 0x00080000u;
	g_cpu.state.sr[pc >> 28] = 0x00123456u;
	g_pml = g_cpu.state;
	for (unsigned i = 0; i < 16; ++i) {
		g_words[pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
		g_words[secondary_pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
	}
	g_words[pc] = 0x38a50001u;
	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() == GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(g_isi_calls == 0u);
	uint32_t opcode = 0;
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(opcode == 0x38a50001u);
	CHECK(guest_instruction_jit_live_probe(&session, pc + 4u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);

	reset_fixture(pc);
	g_rom_v27 = true;
	ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0x20u;
	g_cpu.state.sdr1 = 0x00080000u;
	g_cpu.state.sr[pc >> 28] = 0x00123456u;
	g_pml = g_cpu.state;
	for (unsigned i = 0; i < 16; ++i) {
		g_words[pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
		g_words[secondary_pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
	}
	g_words[pc] = 0x60000000u;
	session = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	g_words[pc] = 0x4e800020u;
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);

	/* A selected PTE remains canonical; the miss-only tier may not consume it. */
	reset_fixture(0x10012ff8u);
	setup_pte_pages(0x10012ff8u, 0x102u);
	g_rom_v28 = true;
	ns_m18_vm_shadow_active_flag = 1;
	session = guest_instruction_jit_live_begin();
	CHECK(g_isi_calls == 1u);
	CHECK(g_endpoint_reads > 0u); /* canonical selected-PTE endpoint was fetched */
	/* This fixture seeds R. The process-isolated 45/45 gate separately proves
	 * the production transaction's clear-to-set R transition. */
	CHECK((g_words[pteg_base(0x10012ff8u, 0x00123456u, 0x00080000u) + 4u] &
	       0x100u) != 0);
	guest_instruction_jit_live_discard(&session);

	/* Protection, no-execute and guarded selected walks never reach the miss
	 * endpoint. Each delegates the current instruction to precise ISI once. */
	for (unsigned fault_case = 0; fault_case < 3; ++fault_case) {
		reset_fixture(0x10012ff8u);
		setup_pte_pages(0x10012ff8u, 0x102u);
		g_rom_v28 = true; ns_m18_vm_shadow_active_flag = 1;
		if (fault_case == 0)
			g_cpu.state.sr[1] |= 0x40000000u; /* key selects PP denial */
		else if (fault_case == 1)
			g_cpu.state.sr[1] |= 0x10000000u; /* N */
		else {
			const uint32_t pte = pteg_base(
				0x10012ff8u, 0x00123456u, 0x00080000u);
			g_words[pte + 4u] |= 0x8u; /* G */
		}
		g_pml = g_cpu.state;
		g_fake_isi = FakeIsi::Fault;
		g_endpoint_reads = 0;
		session = guest_instruction_jit_live_begin();
		CHECK(g_isi_calls == 1u);
		CHECK(session.entry_status() == GuestInstructionJitLiveEntryStatus::FaultAtEntry);
		CHECK(g_endpoint_reads == 0u);
		guest_instruction_jit_live_discard(&session);
	}

	/* A readable ROM-kind receipt at the same numeric endpoint is not RAM
	 * ownership and must fail before a word can escape. */
	reset_fixture(pc);
	g_rom_v28 = true;
	ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0x20u;
	g_cpu.state.sdr1 = 0x00080000u;
	g_cpu.state.sr[pc >> 28] = 0x00123456u;
	g_pml = g_cpu.state;
	for (unsigned i = 0; i < 16; ++i) {
		g_words[pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
		g_words[secondary_pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
	}
	g_words[pc] = 0x60000000u;
	g_endpoint_kind = GuestDataMmuMemoryKind::Rom;
	session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() == GuestInstructionJitLiveEntryStatus::Fatal);
	CHECK(g_isi_calls == 0u);

	/* Exact miss-direct records retain every independent authority input. */
	reset_fixture(pc);
	g_rom_v27 = true;
	ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0x20u;
	g_cpu.state.sdr1 = 0x00080000u;
	g_cpu.state.sr[pc >> 28] = 0x00123456u;
	g_pml = g_cpu.state;
	for (unsigned i = 0; i < 16; ++i) {
		g_words[pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
		g_words[secondary_pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
	}
	g_words[pc] = 0x60000000u;
	session = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	++g_geometry_generation; /* endpoint remap/generation */
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);

	reset_fixture(pc);
	g_rom_v28 = true; ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0x20u; g_cpu.state.sdr1 = 0x00080000u;
	g_cpu.state.sr[pc >> 28] = 0x00123456u; g_pml = g_cpu.state;
	for (unsigned i = 0; i < 16; ++i) {
		g_words[pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
		g_words[secondary_pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
	}
	g_words[pc] = 0x60000000u;
	session = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	ns_m18_vm_shadow_active_flag = 0;
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);
	ns_m18_vm_shadow_active_flag = 1;

	/* Outside the admitted main-RAM endpoint, the same stable miss remains a
	 * canonical architectural fault rather than a direct host read. */
	reset_fixture(0x20000500u);
	g_rom_v28 = true; ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0x20u; g_cpu.state.sdr1 = 0x00080000u;
	g_cpu.state.sr[2] = 0x00123456u; g_pml = g_cpu.state;
	for (unsigned i = 0; i < 16; ++i) {
		g_words[pteg_base(0x20000500u, 0x00123456u, 0x00080000u) + i * 4u] = 0;
		g_words[secondary_pteg_base(0x20000500u, 0x00123456u, 0x00080000u) + i * 4u] = 0;
	}
	g_fake_isi = FakeIsi::Fault;
	session = guest_instruction_jit_live_begin();
	CHECK(g_isi_calls == 1u);
	CHECK(session.entry_status() == GuestInstructionJitLiveEntryStatus::FaultAtEntry);

	/* Realm geometry and family seal are part of the retained receipt. */
	reset_fixture(pc); g_rom_v28 = true; ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0x20u; g_cpu.state.sdr1 = 0x00080000u;
	g_cpu.state.sr[1] = 0x00123456u; g_pml = g_cpu.state;
	for (unsigned i = 0; i < 16; ++i) {
		g_words[pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
		g_words[secondary_pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
	}
	g_words[pc] = 0x60000000u;
	session = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	RAMSize -= 0x1000u;
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);
	RAMSize += 0x1000u;

	reset_fixture(pc); g_rom_v28 = true; ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0x20u; g_cpu.state.sdr1 = 0x00080000u;
	g_cpu.state.sr[1] = 0x00123456u; g_pml = g_cpu.state;
	for (unsigned i = 0; i < 16; ++i) {
		g_words[pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
		g_words[secondary_pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
	}
	g_words[pc] = 0x60000000u;
	session = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	g_rom_v28 = false;
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);

	/* Publishing a PTE or changing the corroborating generation after the word
	 * was captured invalidates the retained translation-miss proof. */
	reset_fixture(pc); g_rom_v28 = true; ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0x20u; g_cpu.state.sdr1 = 0x00080000u;
	g_cpu.state.sr[1] = 0x00123456u; g_pml = g_cpu.state;
	const uint32_t miss_pteg = pteg_base(pc, 0x00123456u, 0x00080000u);
	for (unsigned i = 0; i < 16; ++i) {
		g_words[miss_pteg + i * 4u] = 0;
		g_words[secondary_pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
	}
	g_words[pc] = 0x60000000u;
	session = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	g_words[miss_pteg] = 0x80000000u | (0x00123456u << 7) |
		(((pc >> 12) >> 10) & 0x3fu);
	g_words[miss_pteg + 4u] = (pc & 0xfffff000u) | 0x102u;
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);

	reset_fixture(pc); g_rom_v27 = true; ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0x20u; g_cpu.state.sdr1 = 0x00080000u;
	g_cpu.state.sr[1] = 0x00123456u; g_pml = g_cpu.state;
	for (unsigned i = 0; i < 16; ++i) {
		g_words[pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
		g_words[secondary_pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
	}
	g_words[pc] = 0x60000000u;
	session = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	++g_cpu.state.mapping_generation; ++g_pml.mapping_generation;
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);
}

/* The #1151 translation cache: a retained certified record set may be re-used
 * only while the CURRENT architectural state still reproduces it exactly.  These
 * are the falsifiable properties -- each negative has its positive control
 * immediately after it, so a check that passes for the wrong reason (an entry
 * that is simply never there) cannot hide. */
static void check_translation_cache()
{
	static uint32_t dummy_code[2] = { 0u, 0u };
	reset_fixture(0x80000100u);
	g_span_once = false;
	g_cpu.state.msr = 0x20u;
	g_cpu.state.bat[0] = 0x80000002u;
	g_cpu.state.bat[1] = 0x20000002u;
	g_pml = g_cpu.state;
	g_words[0x20000100u] = 0x7c0802a6u;
	g_words[0x20000104u] = 0x4e800020u;

	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	CHECK(session.entry_status() ==
	      GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(guest_instruction_jit_live_probe(&session, 0x80000100u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);

	GuestInstructionJitLiveCachedBlock block;
	memset(&block, 0, sizeof(block));
	block.code = dummy_code;
	block.code_size = sizeof(dummy_code);
	block.ppc_end_pc = 0x80000104u;
	block.n_insns = 1;
	block.code_generation = 7u;
	guest_instruction_jit_live_cache_commit(0x80000100u, &block);

	GuestInstructionJitLiveCachedBlock got;
	memset(&got, 0, sizeof(got));
	g_cpu_snapshot_calls = g_pml_snapshot_calls = 0;
	g_ram_word_captures = g_ram_word_currents = 0;
	g_span_currents = 0;
	g_endpoint_reads = 0;
	CHECK(guest_instruction_jit_live_cache_lookup(0x80000100u, 7u, &got));
	CHECK(g_cpu_snapshot_calls == 2 && g_pml_snapshot_calls == 2);
	CHECK(g_ram_word_captures == 0 && g_ram_word_currents == 0);
	CHECK(g_span_currents == 3 && g_endpoint_reads == 1);
	fprintf(stderr,
	        "[ijit-cache-hit-cost] kind=bat cpu=%llu pml=%llu ram_cap=%llu "
	        "ram_current=%llu span=%llu endpoint=%u\n",
	        (unsigned long long)g_cpu_snapshot_calls,
	        (unsigned long long)g_pml_snapshot_calls,
	        (unsigned long long)g_ram_word_captures,
	        (unsigned long long)g_ram_word_currents,
	        (unsigned long long)g_span_currents, g_endpoint_reads);
	CHECK(got.code == dummy_code && got.n_insns == 1 &&
	      got.ppc_end_pc == 0x80000104u);

	/* A different EA is never answered out of this entry. */
	CHECK(!guest_instruction_jit_live_cache_lookup(0x80000104u, 7u, &got));

	/* The retained word's CONTENT changing refuses the hit (this is what makes
	 * the cache safe against self-modifying code without an icbi hook). */
	g_words[0x20000100u] = 0x60000000u;
	CHECK(!guest_instruction_jit_live_cache_lookup(0x80000100u, 7u, &got));
	g_words[0x20000100u] = 0x7c0802a6u;
	CHECK(guest_instruction_jit_live_cache_lookup(0x80000100u, 7u, &got));

	/* The TRANSLATION changing refuses the hit even though the EA and the slot
	 * are unchanged -- the lane's stated invariant, enforced. */
	g_cpu.state.bat[1] = 0x21000002u;
	g_pml = g_cpu.state;
	CHECK(!guest_instruction_jit_live_cache_lookup(0x80000100u, 7u, &got));
	g_cpu.state.bat[1] = 0x20000002u;
	g_pml = g_cpu.state;
	CHECK(guest_instruction_jit_live_cache_lookup(0x80000100u, 7u, &got));

	/* A host code-cache rollover retires the retained pointer permanently. */
	CHECK(!guest_instruction_jit_live_cache_lookup(0x80000100u, 8u, &got));
	CHECK(!guest_instruction_jit_live_cache_lookup(0x80000100u, 7u, &got));
}

/* A joined block can cross the old eight-record retention ceiling. Exercise
 * the real commit/lookup seam, then change its final opcode: a longer entry
 * must still refuse stale source bytes rather than merely become cacheable. */
static void check_extended_cache_capacity_case(unsigned words, bool boundary,
                                               bool retained)
{
	static uint32_t dummy_code[2] = {0u, 0u};
	const uint32_t pc = boundary ? 0x80001000u - words * 4u :
	                    0x80000200u + (words - 9u) * 0x100u;
	const uint32_t pa = pc - 0x60000000u;
	reset_fixture(pc);
	g_span_once = false;
	g_cpu.state.msr = 0x20u;
	g_cpu.state.bat[0] = 0x80000002u;
	g_cpu.state.bat[1] = 0x20000002u;
	g_pml = g_cpu.state;
	for (unsigned i = 0; i < words; ++i)
		g_words[pa + i * 4u] = 0x60000000u;
	if (boundary)
		g_words[pa + words * 4u] = 0x60000000u;
	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	for (unsigned i = 0; i < words; ++i)
		CHECK(guest_instruction_jit_live_probe(&session, pc + i * 4u, &opcode) ==
		      GuestInstructionJitLiveProbeStatus::Word);
	if (boundary)
		CHECK(guest_instruction_jit_live_probe(&session, pc + words * 4u,
		      &opcode) == GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	GuestInstructionJitLiveCachedBlock block = {};
	block.code = dummy_code;
	block.code_size = sizeof(dummy_code);
	block.ppc_end_pc = pc + words * 4u;
	block.n_insns = words;
	block.code_generation = 17u;
	guest_instruction_jit_live_cache_commit(pc, &block);
	GuestInstructionJitLiveCachedBlock hit = {};
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 17u, &hit) == retained);
	if (!retained)
		return;
	CHECK(hit.code == dummy_code && hit.n_insns == int(words));
	g_words[pa + (words - 1u) * 4u] = 0x7c0802a6u;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
	g_words[pa + (words - 1u) * 4u] = 0x60000000u;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
	/* A long entry must also reject a changed translation, then the host code
	 * generation that makes its native pointer stale.  These are independent
	 * of the opcode check above. */
	g_cpu.state.bat[1] = 0x21000002u;
	g_pml = g_cpu.state;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
	g_cpu.state.bat[1] = 0x20000002u;
	g_pml = g_cpu.state;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 18u, &hit));
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
}

static void check_extended_cache_capacity()
{
	check_extended_cache_capacity_case(9u, false, true);
	check_extended_cache_capacity_case(32u, false, true);
	check_extended_cache_capacity_case(33u, false, false);
	/* A nonexecuted cross-page lookahead consumes one certified record. */
	check_extended_cache_capacity_case(31u, true, true);
	check_extended_cache_capacity_case(32u, true, false);
}

/* The old page-walk shortcut accepted a stale selected PTE when that word
 * changed after one endpoint read but before the next same-page record.  A
 * newly retainable long PTE entry must still reject that exact sequence. */
static void check_extended_pte_mutation()
{
	static uint32_t dummy_code[2] = {0u, 0u};
	const uint32_t pc = 0x10012f00u;
	const uint32_t pa = 0x00100f00u;
	reset_fixture(pc);
	setup_pte_pages(pc, 0x102u);
	g_span_once = false;
	for (unsigned i = 0; i < 9u; ++i)
		g_words[pa + i * 4u] = 0x60000000u;
	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	for (unsigned i = 0; i < 9u; ++i)
		CHECK(guest_instruction_jit_live_probe(&session, pc + i * 4u,
		      &opcode) == GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	GuestInstructionJitLiveCachedBlock block = {};
	block.code = dummy_code;
	block.code_size = sizeof(dummy_code);
	block.ppc_end_pc = pc + 9u * 4u;
	block.n_insns = 9;
	block.code_generation = 29u;
	guest_instruction_jit_live_cache_commit(pc, &block);
	GuestInstructionJitLiveCachedBlock hit = {};
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 29u, &hit));
	const uint32_t pte1 = pteg_base(pc, 0x00123456u, 0x00080000u) + 4u;
	const uint32_t old_pte1 = g_words[pte1];
	g_endpoint_reads = 0;
	g_mutate_opcode_on_read = 1;
	g_mutate_opcode_pa = pte1;
	g_mutate_opcode_value = old_pte1 ^ 0x1000u;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 29u, &hit));
	CHECK(g_endpoint_reads >= 1);
	g_mutate_opcode_on_read = 0;
	g_words[pte1] = old_pte1;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 29u, &hit));
}

/* Track 3 stage (a): the edge census classifies each consecutive edge by the
 * source hit's last executed opcode and the next PC, then admits only static,
 * same-page, spcflags-clear edges into a contiguous REAL RAM target. It stays
 * observation-only: no lookup result changes. */
static void commit_one_word_block(uint32_t pc, uint32_t word, uint64_t gen,
	                              uint32_t *code)
{
	g_words[pc] = word;
	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	CHECK(session.entry_status() ==
	      GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	GuestInstructionJitLiveCachedBlock block = {};
	block.code = code;
	block.code_size = 4u;
	block.ppc_end_pc = pc + 4u;
	block.n_insns = 1;
	block.code_generation = gen;
	guest_instruction_jit_live_cache_commit(pc, &block);
}

static void check_real_chain_edge_census()
{
	const uint32_t a = 0x10000700u, b = 0x10000800u;
	static uint32_t code_a[1] = {0u}, code_b[1] = {0u};
	reset_fixture(a);
	ns_m18_vm_shadow_active_flag = 1;
	ns_m18_vm_shadow_geometry.ea = 0x00378000u;
	ns_m18_vm_shadow_geometry.pa = 0x0037c000u;
	ns_m18_vm_shadow_geometry.size = 0x00100000u;
	ns_m18_vm_shadow_geometry.union_end = 0x0047c000u;
	g_cpu.state.msr = 0u;
	g_pml = g_cpu.state;
	commit_one_word_block(a, 0x48000100u /* b +0x100 -> 0x10000800 */, 91u,
	                      code_a);
	g_cpu.pc = b;
	commit_one_word_block(b, 0x60000000u /* nop */, 91u, code_b);

	GuestInstructionJitLiveCachedBlock hit = {};
	GuestInstructionJitRealChainCensus c0 = {}, c = {};
	auto edge = [&](uint32_t next, uint32_t spc) {
		g_cpu.pc = a;
		guest_instruction_jit_live_real_chain_entry(a);
		CHECK(guest_instruction_jit_live_cache_lookup(a, 91u, &hit));
		guest_instruction_jit_live_real_chain_exit(next, spc);
		g_cpu.pc = next;
		guest_instruction_jit_live_real_chain_entry(next);
		CHECK(guest_instruction_jit_live_cache_lookup(next, 91u, &hit));
		guest_instruction_jit_live_real_chain_leave();
	};

	/* 1. b to its static target on the same page, flags clear: admitted. */
	guest_instruction_jit_live_real_chain_census(&c0);
	edge(b, 0u);
	guest_instruction_jit_live_real_chain_census(&c);
	CHECK(c.src_branch_edges == c0.src_branch_edges + 1u);
	CHECK(c.static_same_page_edges == c0.static_same_page_edges + 1u);
	CHECK(c.static_same_page_spc_clear_edges ==
	      c0.static_same_page_spc_clear_edges + 1u);
	CHECK(c.admitted_edges == c0.admitted_edges + 1u);
	CHECK(c.admitted_strict_edges == c0.admitted_strict_edges + 1u);
	CHECK(c.admitted_instructions == c0.admitted_instructions + 1u);

	/* 2. Only SPCFLAG_JIT_EXEC_RETURN (bit 4) set: still admitted, and
	 * counted as bit4_only. */
	c0 = c;
	edge(b, 0x10u);
	guest_instruction_jit_live_real_chain_census(&c);
	CHECK(c.static_same_page_bit4_only_edges ==
	      c0.static_same_page_bit4_only_edges + 1u);
	CHECK(c.admitted_edges == c0.admitted_edges + 1u);

	/* 3. An actionable flag (HANDLE_INTERRUPT) refuses admission. */
	c0 = c;
	edge(b, 0x04u);
	guest_instruction_jit_live_real_chain_census(&c);
	CHECK(c.static_same_page_edges == c0.static_same_page_edges + 1u);
	CHECK(c.static_same_page_spc_clear_edges ==
	      c0.static_same_page_spc_clear_edges);
	CHECK(c.admitted_edges == c0.admitted_edges);

	/* 4. A next PC that is not the branch target (e.g. interrupt delivery
	 * redirected it) is Other, never admitted. */
	c0 = c;
	edge(a, 0u);
	guest_instruction_jit_live_real_chain_census(&c);
	CHECK(c.src_other_edges == c0.src_other_edges + 1u);
	CHECK(c.admitted_edges == c0.admitted_edges);

	/* 5. A source that was not a cache hit has no known exit kind. */
	c0 = c;
	g_cpu.pc = a;
	guest_instruction_jit_live_real_chain_entry(a); /* no lookup: fresh path */
	guest_instruction_jit_live_real_chain_exit(b, 0u);
	g_cpu.pc = b;
	guest_instruction_jit_live_real_chain_entry(b);
	CHECK(guest_instruction_jit_live_cache_lookup(b, 91u, &hit));
	guest_instruction_jit_live_real_chain_leave();
	guest_instruction_jit_live_real_chain_census(&c);
	CHECK(c.src_unknown_edges == c0.src_unknown_edges + 1u);
	CHECK(c.admitted_edges == c0.admitted_edges);
	ns_m18_vm_shadow_active_flag = 0;
	ns_m18_vm_shadow_geometry = {};
}

/* A live cache hit is only an entry candidate. The edge counter also requires
 * the previous native block to have returned to this exact next PC in the same
 * canonical loop; neither observation changes fetch or execution authority. */
static void check_real_chain_census()
{
	const uint32_t pc = 0x10000600u;
	static uint32_t dummy_code[2] = {0u, 0u};
	reset_fixture(pc);
	ns_m18_vm_shadow_active_flag = 1;
	ns_m18_vm_shadow_geometry.ea = 0x00378000u;
	ns_m18_vm_shadow_geometry.pa = 0x0037c000u;
	ns_m18_vm_shadow_geometry.size = 0x00100000u;
	ns_m18_vm_shadow_geometry.union_end = 0x0047c000u;
	g_cpu.state.msr = 0u; /* IR=0: architectural EA=PA. */
	g_pml = g_cpu.state;
	g_words[pc] = 0x60000000u;
	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	CHECK(session.entry_status() ==
	      GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	GuestInstructionJitLiveCachedBlock block = {};
	block.code = dummy_code;
	block.code_size = sizeof(dummy_code);
	block.ppc_end_pc = pc + 4u;
	block.n_insns = 1;
	block.code_generation = 41u;
	guest_instruction_jit_live_cache_commit(pc, &block);
	GuestInstructionJitRealChainCensus before = {}, after = {};
	guest_instruction_jit_live_real_chain_census(&before);
	guest_instruction_jit_live_real_chain_entry(pc);
	GuestInstructionJitLiveCachedBlock hit = {};
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 41u, &hit));
	guest_instruction_jit_live_real_chain_exit(pc);
	guest_instruction_jit_live_real_chain_entry(pc);
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 41u, &hit));
	guest_instruction_jit_live_real_chain_census(&after);
	CHECK(after.cache_hits == before.cache_hits + 2u);
	CHECK(after.consecutive_edges == before.consecutive_edges + 1u);
	CHECK(after.ir_off_hits == before.ir_off_hits + 2u);
	CHECK(after.all_real_hits == before.all_real_hits + 2u);
	CHECK(after.candidate_hits == before.candidate_hits + 2u);
	CHECK(after.candidate_edges == before.candidate_edges + 1u);
	CHECK(after.candidate_records == before.candidate_records + 2u);
	CHECK(after.candidate_instructions == before.candidate_instructions + 2u);
	/* An intervening noncanonical lane clears the proposed edge. The same PC
	 * remains a valid entry candidate, but no edge is counted. */
	guest_instruction_jit_live_real_chain_exit(pc);
	guest_instruction_jit_live_real_chain_leave();
	guest_instruction_jit_live_real_chain_entry(pc);
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 41u, &hit));
	guest_instruction_jit_live_real_chain_census(&after);
	CHECK(after.candidate_hits == before.candidate_hits + 3u);
	CHECK(after.candidate_edges == before.candidate_edges + 1u);
	/* A shadow-overlapping source may be REAL but is deliberately excluded
	 * from the narrower direct-RAM candidate class. */
	ns_m18_vm_shadow_geometry.ea = pc;
	ns_m18_vm_shadow_geometry.pa = pc + 0x4000u;
	ns_m18_vm_shadow_geometry.size = 0x100000u;
	ns_m18_vm_shadow_geometry.union_end = pc + 0x104000u;
	guest_instruction_jit_live_real_chain_entry(pc);
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 41u, &hit));
	guest_instruction_jit_live_real_chain_census(&after);
	CHECK(after.all_real_hits == before.all_real_hits + 4u);
	CHECK(after.candidate_hits == before.candidate_hits + 3u);
	ns_m18_vm_shadow_geometry = {};
}

/* #2163: Fast hit-certification for all-REAL mode blocks.
 * Asserts:
 * 1. Under fast certification, exactly 2 CPU/PML captures occur (entry capture
 *    and trailing live_pair bracket), vs 1 + N captures under legacy verification.
 * 2. Opcode mutation at any word in the block fails closed.
 * 3. Mid-lookup opcode mutation fails closed.
 * 4. Mid-lookup CPU register mutation is caught by the exit bracket and fails closed.
 * 5. Pre-lookup translation mode change (MSR[IR]=1) fails closed.
 * 6. Geometry invalidation (generation bump) fails closed.
 * 7. Host code-cache generation rollover retires entry. */
static void check_fast_hit_cert_real_routes(void)
{
	const uint32_t pc = 0x10000700u;
	const uint32_t pa = pc;
	static uint32_t dummy_code[3] = {0x60000000u, 0x60000000u, 0x60000000u};
	reset_fixture(pc);
	ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0u; /* IR=0: REAL mode (architectural ea=pa) */
	g_pml = g_cpu.state;
	for (unsigned i = 0; i < 3; ++i)
		g_words[pa + i * 4u] = dummy_code[i];

	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	for (unsigned i = 0; i < 3; ++i) {
		CHECK(guest_instruction_jit_live_probe(&session, pc + i * 4u, &opcode) ==
		      GuestInstructionJitLiveProbeStatus::Word);
	}
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);

	GuestInstructionJitLiveCachedBlock block = {};
	block.code = dummy_code;
	block.code_size = sizeof(dummy_code);
	block.ppc_end_pc = pc + 3 * 4u;
	block.n_insns = 3;
	block.code_generation = 50u;
	guest_instruction_jit_live_cache_commit(pc, &block);

	GuestInstructionJitLiveCachedBlock hit = {};

	/* 1. Fast certification armed: exactly 2 CPU/PML captures (entry + exit bracket). */
	CHECK(setenv("NS_IJIT_FAST_HIT_CERT", "1", 1) == 0);
	guest_instruction_jit_live_fast_hit_cert_reload();
	CHECK(guest_instruction_jit_live_fast_hit_cert_enabled());

	g_cpu_snapshot_calls = g_pml_snapshot_calls = 0;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 50u, &hit));
	CHECK(g_cpu_snapshot_calls == 2 && g_pml_snapshot_calls == 2);
	CHECK(hit.code == dummy_code && hit.n_insns == 3);

	/* 2. Fast certification disabled: 4 CPU/PML captures (1 at entry + 3 per-record). */
	CHECK(setenv("NS_IJIT_FAST_HIT_CERT", "0", 1) == 0);
	guest_instruction_jit_live_fast_hit_cert_reload();
	CHECK(!guest_instruction_jit_live_fast_hit_cert_enabled());

	g_cpu_snapshot_calls = g_pml_snapshot_calls = 0;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 50u, &hit));
	CHECK(g_cpu_snapshot_calls == expect_snapshots(4) &&
	      g_pml_snapshot_calls == expect_snapshots(4));

	/* Re-enable fast cert for mutation safety tests. */
	CHECK(setenv("NS_IJIT_FAST_HIT_CERT", "1", 1) == 0);
	guest_instruction_jit_live_fast_hit_cert_reload();
	CHECK(guest_instruction_jit_live_fast_hit_cert_enabled());

	/* 3. Opcode mutation at word 0, 1, and 2 refuses hit; restoring accepts. */
	for (unsigned i = 0; i < 3; ++i) {
		g_words[pa + i * 4u] = 0x7c0802a6u; /* mflr r0 */
		CHECK(!guest_instruction_jit_live_cache_lookup(pc, 50u, &hit));
		g_words[pa + i * 4u] = dummy_code[i];
		CHECK(guest_instruction_jit_live_cache_lookup(pc, 50u, &hit));
	}

	/* 4. Mid-lookup opcode mutation during read. */
	g_endpoint_reads = 0;
	g_mutate_opcode_on_read = 2; /* mutate 2nd word while reading */
	g_mutate_opcode_pa = pa + 8u;
	g_mutate_opcode_value = 0x7c0802a6u;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 50u, &hit));
	g_mutate_opcode_on_read = 0;
	g_words[pa + 8u] = dummy_code[2];
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 50u, &hit));

	/* 5. Mid-lookup CPU register mutation caught by exit live_pair bracket. */
	g_mutate_cpu_on_read = true;
	g_mutate_cpu_msr_value = 0x20u; /* flip MSR[IR] */
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 50u, &hit));
	g_cpu.state.msr = 0u;
	g_pml = g_cpu.state;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 50u, &hit));

	/* 6. Pre-lookup translation mode switch (MSR[IR]=1 refuses REAL block). */
	g_cpu.state.msr = 0x20u;
	g_pml = g_cpu.state;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 50u, &hit));
	g_cpu.state.msr = 0u;
	g_pml = g_cpu.state;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 50u, &hit));

	/* 7. Memory geometry generation invalidation refuses hit. */
	++g_geometry_generation;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 50u, &hit));
	--g_geometry_generation;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 50u, &hit));

	/* 8. Host code generation rollover permanently retires entry. */
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 51u, &hit));
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 50u, &hit));

	/* 9. A sealed-ROM block in REAL mode carries realm receipts, not walks.
	 * The fast path must hand those records to record_current() rather than
	 * refuse them; the first version missed every such hit and recompiled. */
	const uint32_t rom_pc = 0x50000100u;
	ROMBaseHost = g_test_rom;
	reset_fixture(rom_pc);
	g_rom_v28 = true;
	ns_m18_vm_shadow_active_flag = 1;
	CHECK((g_cpu.state.msr & 0x20u) == 0u);
	store_rom_word(rom_pc, 0x38600001u);
	store_rom_word(rom_pc + 4u, 0x4e800020u);
	session = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&session, rom_pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, rom_pc + 4u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	block.ppc_end_pc = rom_pc + 8u;
	block.n_insns = 2;
	block.code_generation = 60u;
	guest_instruction_jit_live_cache_commit(rom_pc, &block);
	CHECK(guest_instruction_jit_live_fast_hit_cert_enabled());
	CHECK(guest_instruction_jit_live_cache_lookup(rom_pc, 60u, &hit));
	/* ROM opcode drift is still refused through record_current(). */
	store_rom_word(rom_pc + 4u, 0x60000000u);
	CHECK(!guest_instruction_jit_live_cache_lookup(rom_pc, 60u, &hit));
	store_rom_word(rom_pc + 4u, 0x4e800020u);
	CHECK(guest_instruction_jit_live_cache_lookup(rom_pc, 60u, &hit));
	ROMBaseHost = 0;
}

/* #2163: Contiguous physical span verification and batch opcode checking.
 * Asserts:
 * 1. Contiguous real block hits certify successfully in a single batch span verification.
 * 2. Exactly 2 span checks occur per hit (1 before loads, 1 after loads), down from 3*N.
 * 3. Opcode mutation at any word (first, middle, last) causes immediate certification failure.
 * 4. Mid-span opcode mutation during read causes immediate certification failure.
 * 5. Geometry generation change causes failure.
 * 6. Blocks with boundary records gracefully fall back to per-record verification.
 * 7. Blocks where contiguous span capture is unsupported gracefully fall back to per-record verification.
 */
static void check_fast_hit_cert_contiguous_span(void)
{
	const uint32_t pc = 0x10002000u;
	const uint32_t pa = pc;
	static uint32_t dummy_code[4] = {
		0x60000000u, 0x38600001u, 0x7c0802a6u, 0x4e800020u
	};
	reset_fixture(pc);
	ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0u; /* MSR[IR]=0: REAL mode */
	g_pml = g_cpu.state;
	for (unsigned i = 0; i < 4; ++i)
		g_words[pa + i * 4u] = dummy_code[i];

	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	for (unsigned i = 0; i < 4; ++i) {
		CHECK(guest_instruction_jit_live_probe(&session, pc + i * 4u, &opcode) ==
		      GuestInstructionJitLiveProbeStatus::Word);
	}
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);

	GuestInstructionJitLiveCachedBlock block = {};
	block.code = dummy_code;
	block.code_size = sizeof(dummy_code);
	block.ppc_end_pc = pc + 4 * 4u;
	block.n_insns = 4;
	block.code_generation = 75u;
	guest_instruction_jit_live_cache_commit(pc, &block);

	CHECK(setenv("NS_IJIT_FAST_HIT_CERT", "1", 1) == 0);
	guest_instruction_jit_live_fast_hit_cert_reload();
	CHECK(guest_instruction_jit_live_fast_hit_cert_enabled());

	GuestInstructionJitLiveCachedBlock hit = {};

	/* 1. Contiguous hit: exactly 2 span checks and 4 opcode reads. */
	g_cpu_snapshot_calls = g_pml_snapshot_calls = 0;
	g_span_currents = 0;
	g_endpoint_reads = 0;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 75u, &hit));
	CHECK(hit.code == dummy_code && hit.n_insns == 4);
	CHECK(g_cpu_snapshot_calls == 2 && g_pml_snapshot_calls == 2);
	CHECK(g_span_currents == 2);
	CHECK(g_endpoint_reads == 4);

	/* 2. Single opcode mutation at each position (0, 1, 2, 3) fails closed. */
	for (unsigned i = 0; i < 4; ++i) {
		g_words[pa + i * 4u] ^= 0x12345678u;
		CHECK(!guest_instruction_jit_live_cache_lookup(pc, 75u, &hit));
		g_words[pa + i * 4u] ^= 0x12345678u;
		CHECK(guest_instruction_jit_live_cache_lookup(pc, 75u, &hit));
	}

	/* 3. Mid-span opcode mutation during word verification fails closed. */
	g_endpoint_reads = 0;
	g_mutate_opcode_on_read = 2;
	g_mutate_opcode_pa = pa + 12u;
	g_mutate_opcode_value = 0x60000000u;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 75u, &hit));
	g_mutate_opcode_on_read = 0;
	g_words[pa + 12u] = dummy_code[3];
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 75u, &hit));

	/* 4. Geometry generation invalidation refuses hit. */
	++g_geometry_generation;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 75u, &hit));
	--g_geometry_generation;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 75u, &hit));

	/* 5. Boundary records: gracefully fall back to per-record verification. */
	const uint32_t b_pc = 0x10000ff8u;
	reset_fixture(b_pc);
	ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0u;
	g_pml = g_cpu.state;
	g_words[0x10000ff8u] = 0x60000000u;
	g_words[0x10000ffcu] = 0x60000000u;
	g_words[0x10001000u] = 0x60000000u;

	session = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&session, 0x10000ff8u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, 0x10000ffcu, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, 0x10001000u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	CHECK(session.stop_cause() == GuestInstructionJitLiveStopCause::BoundaryResolved);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);

	static uint32_t boundary_code[2] = {0x60000000u, 0x60000000u};
	GuestInstructionJitLiveCachedBlock b_block = {};
	b_block.code = boundary_code;
	b_block.code_size = sizeof(boundary_code);
	b_block.ppc_end_pc = 0x10001000u;
	b_block.n_insns = 2;
	b_block.code_generation = 80u;
	guest_instruction_jit_live_cache_commit(b_pc, &b_block);

	g_span_currents = 0;
	CHECK(guest_instruction_jit_live_cache_lookup(b_pc, 80u, &hit));
	CHECK(hit.code == boundary_code && hit.n_insns == 2);
	CHECK(g_span_currents > 2);

	/* 6. Non-contiguous / uncaptured span: gracefully falls back to per-record verification. */
	const uint32_t nc_pc = 0x10003000u;
	reset_fixture(nc_pc);
	ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0u;
	g_pml = g_cpu.state;
	static uint32_t nc_code[2] = {0x60000000u, 0x38600001u};
	g_words[nc_pc] = nc_code[0];
	g_words[nc_pc + 4u] = nc_code[1];

	session = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&session, nc_pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, nc_pc + 4u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);

	/* Temporarily remove the 2nd word from g_words so span capture fails at commit. */
	g_words.erase(nc_pc + 4u);
	GuestInstructionJitLiveCachedBlock nc_block = {};
	nc_block.code = nc_code;
	nc_block.code_size = sizeof(nc_code);
	nc_block.ppc_end_pc = nc_pc + 8u;
	nc_block.n_insns = 2;
	nc_block.code_generation = 85u;
	guest_instruction_jit_live_cache_commit(nc_pc, &nc_block);

	/* Restore word so per-record lookup succeeds via fallback. */
	g_words[nc_pc + 4u] = nc_code[1];
	g_span_currents = 0;
	CHECK(guest_instruction_jit_live_cache_lookup(nc_pc, 85u, &hit));
	CHECK(hit.code == nc_code && hit.n_insns == 2);
	CHECK(g_span_currents > 2);
}

/* Count the fake platform calls made by one certified RAM-miss cache hit.
 * This route is the only place where record_current currently checks the
 * same live CPU/PML pair twice immediately before one walk. The endpoint and
 * walk checks are independent authority and must still run after a change. */
static void check_ram_miss_cache_hit_revalidation()
{
	const uint32_t pc = 0x10000500u;
	static uint32_t dummy_code[2] = { 0u, 0u };
	reset_fixture(pc);
	g_span_once = false;
	g_rom_v28 = true;
	ns_m18_vm_shadow_active_flag = 1;
	g_cpu.state.msr = 0x20u;
	g_cpu.state.sdr1 = 0x00080000u;
	g_cpu.state.sr[pc >> 28] = 0x00123456u;
	g_pml = g_cpu.state;
	for (unsigned i = 0; i < 16; ++i) {
		g_words[pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
		g_words[secondary_pteg_base(pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
	}
	g_words[pc] = 0x38a50001u;
	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() == GuestInstructionJitLiveEntryStatus::EntryCompleted);
	uint32_t opcode = 0;
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(opcode == g_words[pc]);
	CHECK(guest_instruction_jit_live_probe(&session, pc + 4u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	GuestInstructionJitLiveCachedBlock block = {};
	block.code = dummy_code;
	block.code_size = sizeof(dummy_code);
	block.ppc_end_pc = pc + 4u;
	block.n_insns = 1;
	block.code_generation = 17u;
	guest_instruction_jit_live_cache_commit(pc, &block);

	g_cpu_snapshot_calls = g_pml_snapshot_calls = 0;
	g_ram_word_captures = g_ram_word_currents = 0;
	g_ram_word_fused_reads = 0;
	g_span_currents = 0;
	g_endpoint_reads = 0;
	GuestInstructionJitLiveCachedBlock hit = {};
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
	CHECK(hit.code == dummy_code && hit.n_insns == 1);
	/* One initial capture and walk_once's required pre-walk check. Before
	 * #1164 this was three; the removed snapshot was adjacent to walk_once. */
	CHECK(g_cpu_snapshot_calls == 2 && g_pml_snapshot_calls == 2);
	fprintf(stderr,
	        "[ijit-cache-hit-cost] kind=ram-miss cpu=%llu pml=%llu ram_cap=%llu "
	        "ram_current=%llu span=%llu endpoint=%u\n",
	        (unsigned long long)g_cpu_snapshot_calls,
	        (unsigned long long)g_pml_snapshot_calls,
	        (unsigned long long)g_ram_word_captures,
	        (unsigned long long)g_ram_word_currents,
	        (unsigned long long)g_span_currents, g_endpoint_reads);
	/* Fused is the default; only the literal 0 selects the legacy pair. */
	const char *fused = getenv("NS_IJIT_PTE_FUSED_READ");
	if (!(fused && strcmp(fused, "0") == 0))
		CHECK(g_ram_word_captures == 0 && g_ram_word_currents == 0 &&
		      g_ram_word_fused_reads == 16);
	else
		CHECK(g_ram_word_captures == 16 && g_ram_word_currents == 16 &&
		      g_ram_word_fused_reads == 0);
	CHECK(g_span_currents == 3 && g_endpoint_reads == 1);
	/* The first pair can change before the walk. This refuses only if the
	 * remaining walk_once check really runs on a hit; changed code bytes alone
	 * would not exercise that check. */
	g_change_cpu_pml_after_capture = true;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
	CHECK(!g_change_cpu_pml_after_capture);
	g_cpu.state.msr ^= 0x40u;
	g_pml = g_cpu.state;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));

	/* The shortcut may drop only the redundant check. A changed endpoint or
	 * translation still refuses the hit, and restoring it is a positive control. */
	g_words[pc] ^= 1u;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
	g_words[pc] ^= 1u;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
	g_cpu.state.sr[pc >> 28] ^= 1u;
	g_pml = g_cpu.state;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
	g_cpu.state.sr[pc >> 28] ^= 1u;
	g_pml = g_cpu.state;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
	++g_geometry_generation; /* the retained endpoint receipt is stale */
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
	--g_geometry_generation;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
	/* A diagnostic generation change with identical current translation and
	 * opcode remains a valid hit: certification is anchored to the fresh pair. */
	++g_pml.mapping_generation;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
	--g_pml.mapping_generation;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 18u, &hit));
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 17u, &hit));
}

/* The PTE-backed two-word case is the control for the ordinary translated
 * path: a RAM-miss-only shortcut must leave its walk and endpoint population
 * alone, including a changed PTE word that invalidates a retained block. */
static void check_pte_cache_hit_revalidation()
{
	const uint32_t pc = 0x10012ff8u;
	static uint32_t dummy_code[2] = { 0u, 0u };
	GuestInstructionJitLiveSession session = begin_pte(0x102u);
	g_span_once = false;
	uint32_t opcode = 0;
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, pc + 4u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&session, pc + 8u, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	GuestInstructionJitLiveCachedBlock block = {};
	block.code = dummy_code;
	block.code_size = sizeof(dummy_code);
	block.ppc_end_pc = pc + 8u;
	block.n_insns = 2;
	block.code_generation = 23u;
	guest_instruction_jit_live_cache_commit(pc, &block);

	g_cpu_snapshot_calls = g_pml_snapshot_calls = 0;
	g_ram_word_captures = g_ram_word_currents = 0;
	g_ram_word_fused_reads = 0;
	g_span_currents = 0;
	g_endpoint_reads = 0;
	GuestInstructionJitLiveCachedBlock hit = {};
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 23u, &hit));
	CHECK(hit.code == dummy_code && hit.n_insns == 2);
	CHECK(g_cpu_snapshot_calls == expect_snapshots(4) &&
	      g_pml_snapshot_calls == expect_snapshots(4));
	fprintf(stderr,
	        "[ijit-cache-hit-cost] kind=pte-two-word cpu=%llu pml=%llu "
	        "ram_cap=%llu ram_current=%llu span=%llu endpoint=%u\n",
	        (unsigned long long)g_cpu_snapshot_calls,
	        (unsigned long long)g_pml_snapshot_calls,
	        (unsigned long long)g_ram_word_captures,
	        (unsigned long long)g_ram_word_currents,
	        (unsigned long long)g_span_currents, g_endpoint_reads);
	/* Fused is the default; only the literal 0 selects the legacy pair. */
	const char *fused = getenv("NS_IJIT_PTE_FUSED_READ");
	if (!(fused && strcmp(fused, "0") == 0))
		CHECK(g_ram_word_captures == 0 && g_ram_word_currents == 0 &&
		      g_ram_word_fused_reads == 6);
	else
		CHECK(g_ram_word_captures == 6 && g_ram_word_currents == 6 &&
		      g_ram_word_fused_reads == 0);
	CHECK(g_span_currents == 9 && g_endpoint_reads == 3);
	const uint32_t pte1 = pteg_base(pc, 0x00123456u, 0x00080000u) + 4u;
	g_words[pte1] ^= 0x1000u;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 23u, &hit));
	g_words[pte1] ^= 0x1000u;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 23u, &hit));
	const uint32_t pa = 0x00100ff8u;
	g_words[pa] ^= 1u;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 23u, &hit));
	g_words[pa] ^= 1u;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 23u, &hit));
	/* #1164 bracket: a register change DURING the lookup (here an MSR bit that
	 * plays no part in translation, set while record 0's endpoint is read) must
	 * refuse the hit. Without the bracket, record 1's per-record pair check
	 * refuses it. With the bracket, only the closing capture can, so this case
	 * kills a variant that drops that capture. */
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 23u, &hit));
	const uint32_t saved_msr = g_cpu.state.msr;
	g_mutate_cpu_on_read = true;
	g_mutate_cpu_msr_value = saved_msr ^ 0x8000u; /* EE */
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, 23u, &hit));
	g_mutate_cpu_on_read = false;
	g_cpu.state.msr = saved_msr;
	g_pml = g_cpu.state;
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 23u, &hit));
}

static void route_census_commit_hit(uint32_t pc, uint32_t endpoint_pa,
	                                uint64_t generation)
{
	static uint32_t dummy_code[2] = { 0u, 0u };
	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	CHECK(session.entry_status() ==
	      GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(guest_instruction_jit_live_probe(&session, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	GuestInstructionJitLiveCachedBlock block = {};
	block.code = dummy_code;
	block.code_size = sizeof(dummy_code);
	block.ppc_end_pc = pc + 4u;
	block.n_insns = 1;
	block.code_generation = generation;
	guest_instruction_jit_live_cache_commit(pc, &block);
	GuestInstructionJitLiveCachedBlock got = {};
	CHECK(guest_instruction_jit_live_cache_lookup(pc, generation, &got));
	CHECK(got.code == dummy_code);
	/* A changed opcode must be counted as an attempted lookup, never as a hit. */
	const uint32_t original = g_words[endpoint_pa];
	g_words[endpoint_pa] ^= 0x01000000u;
	CHECK(!guest_instruction_jit_live_cache_lookup(pc, generation, &got));
	g_words[endpoint_pa] = original;
}

static void check_route_census(bool armed)
{
	CHECK(setenv("NS_IJIT_CACHE", "1", 1) == 0);
	CHECK(armed ? setenv("NS_IJIT_ROUTE_CENSUS", "1", 1) == 0 :
	      unsetenv("NS_IJIT_ROUTE_CENSUS") == 0);
	CHECK(guest_instruction_jit_live_cache_enabled());
	g_isi_enabled = true;
	ns_m18_vm_shadow_active_flag = 1;
	GuestInstructionJitLiveRouteCensus counts = {};
	CHECK(guest_instruction_jit_live_route_census_snapshot(&counts) == armed);
	if (armed) CHECK(counts.attempts == 0 && counts.hits == 0);

	const uint32_t bat_pc = 0x80000100u;
	reset_fixture(bat_pc);
	g_cpu.state.msr = 0x20u;
	g_cpu.state.bat[0] = 0x80000002u;
	g_cpu.state.bat[1] = 0x20000002u;
	g_pml = g_cpu.state;
	g_words[0x20000100u] = 0x60000000u;
	route_census_commit_hit(bat_pc, 0x20000100u, 41u);

	const uint32_t ram_pc = 0x10014000u;
	reset_fixture(ram_pc);
	g_rom_v27 = true;
	g_cpu.state.msr = 0x20u;
	g_cpu.state.sdr1 = 0x00080000u;
	g_cpu.state.sr[ram_pc >> 28] = 0x00123456u;
	g_pml = g_cpu.state;
	for (unsigned i = 0; i < 16; ++i) {
		g_words[pteg_base(ram_pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
		g_words[secondary_pteg_base(ram_pc, 0x00123456u, 0x00080000u) + i * 4u] = 0;
	}
	g_words[ram_pc] = 0x60000000u;
	route_census_commit_hit(ram_pc, ram_pc, 42u);

	const uint32_t pte_pc = 0x10012ff8u;
	reset_fixture(pte_pc);
	setup_pte_pages(pte_pc, 0x102u);
	route_census_commit_hit(pte_pc, 0x00100ff8u, 43u);
	CHECK(guest_instruction_jit_live_route_census_snapshot(&counts) == armed);
	if (armed) {
		CHECK(counts.attempts == 6u && counts.hits == 3u);
		CHECK(counts.first_ram_miss == 1u && counts.first_bat == 1u &&
		      counts.first_pte == 1u);
		CHECK(counts.first_real == 0u && counts.first_rom == 0u &&
		      counts.first_other == 0u);
		CHECK(counts.records == 3u && counts.record_word == 2u &&
		      counts.record_ram_miss == 1u);
		CHECK(counts.record_rom_word == 0u &&
		      counts.record_rom_boundary == 0u &&
		      counts.record_boundary_resolved == 0u &&
		      counts.record_boundary_needs_referenced == 0u &&
		      counts.record_boundary_fault == 0u);
	}
	fprintf(stderr, "[route-census-fixture] armed=%d attempts=%llu hits=%llu\n",
	        armed, (unsigned long long)counts.attempts,
	        (unsigned long long)counts.hits);
}

/* #1151 BC: the endpoint revalidation collapse.
 *
 * read_endpoint_current() asked readable_memory_span_current THREE times per
 * endpoint read: once, then again as read_be32_memory_span's own first act with
 * nothing in between, then once more after the load.  The collapse drops only
 * the first; the bracket AROUND the load is preserved.  Asserted here as exact
 * counts over an identical operation in both gate states, plus equality of
 * every answer, plus the fail-closed direction (a receipt that has gone stale
 * must still be refused with the gate armed). */
static void check_span_once_endpoint_revalidation()
{
	uint32_t opcode_off = 0, opcode_on = 0;
	uint64_t calls_off = 0, calls_on = 0;

	for (int arm = 0; arm < 2; ++arm) {
		g_span_once = (arm == 1);
		reset_fixture(0x900u);
		g_words[0x900u] = 0x60000000u;
		g_words[0x904u] = 0x4e800020u;
		GuestInstructionJitLiveSession s =
			guest_instruction_jit_live_begin();
		CHECK(s.entry_status() ==
		      GuestInstructionJitLiveEntryStatus::EntryCompleted);
		uint32_t opcode = 0;
		g_span_currents = 0;
		CHECK(guest_instruction_jit_live_probe(&s, 0x900u, &opcode) ==
		      GuestInstructionJitLiveProbeStatus::Word);
		const uint64_t calls = g_span_currents;
		CHECK(guest_instruction_jit_live_finalize(&s) ==
		      GuestInstructionJitLiveFinalizeStatus::Ready);
		if (arm == 0) { opcode_off = opcode; calls_off = calls; }
		else          { opcode_on  = opcode; calls_on  = calls; }
	}

	/* EQUIVALENCE. */
	CHECK(opcode_off == 0x60000000u);
	CHECK(opcode_on == opcode_off);
	/* TIGHTNESS: strictly fewer, and by exactly the number of endpoint reads
	 * the probe performed.  A gate that fired but removed nothing, or that
	 * removed the wrong call, fails here.  Exact counts, not bounds. */
	fprintf(stderr, "[gdm-once] endpoint currents off=%llu on=%llu\n",
	        (unsigned long long)calls_off, (unsigned long long)calls_on);
	CHECK(calls_off > calls_on);
	CHECK(calls_off == 3u);              /* current, read(current), current */
	CHECK(calls_on == 2u);               /* read(current), current */
	CHECK(calls_on > 0u);                /* the bracket still runs */

	/* FAIL-CLOSED with the gate armed: a receipt whose backing word changed
	 * under it must still be rejected, i.e. the post-load half of the bracket
	 * is the one that was preserved. */
	g_span_once = true;
	reset_fixture(0x920u);
	g_words[0x920u] = 0x60000000u;
	{
		GuestInstructionJitLiveSession s =
			guest_instruction_jit_live_begin();
		uint32_t opcode = 0;
		CHECK(guest_instruction_jit_live_probe(&s, 0x920u, &opcode) ==
		      GuestInstructionJitLiveProbeStatus::Word);
		++g_geometry_generation;   /* every endpoint receipt is now stale */
		CHECK(guest_instruction_jit_live_finalize(&s) ==
		      GuestInstructionJitLiveFinalizeStatus::Fatal);
	}
	/* THE POST-LOAD HALF IS THE ONE THAT WAS KEPT.  With the gate armed, an
	 * endpoint that goes stale during the byte load must still be refused; a
	 * collapse that dropped the trailing check instead of the leading one
	 * would accept it, at the same call count. */
	for (int arm = 0; arm < 2; ++arm) {
		g_span_once = (arm == 1);
		reset_fixture(0x940u);
		g_words[0x940u] = 0x60000000u;
		GuestInstructionJitLiveSession s =
			guest_instruction_jit_live_begin();
		CHECK(s.entry_status() ==
		      GuestInstructionJitLiveEntryStatus::EntryCompleted);
		uint32_t opcode = 0;
		g_stale_after_read = true;
		const GuestInstructionJitLiveProbeStatus st =
			guest_instruction_jit_live_probe(&s, 0x940u, &opcode);
		CHECK(st != GuestInstructionJitLiveProbeStatus::Word);
		guest_instruction_jit_live_discard(&s);
		guest_instruction_jit_live_finalize(&s);
		g_geometry_generation = 11;
	}

	g_span_once = false;
	g_execution_observer = false;
	g_geometry_generation = 11;
}

static void check_execution_authority_gate_inertness(void)
{
	static int code_identity;
	const uint32_t pc = 0x970u;
	const uint64_t shape = 17u;

	/* Disabled calls must leave no hidden staged authority. Re-enable and run a
	 * new certified session: deleting the stage gate leaves it BUSY here. */
	CHECK(set_ledger_env(nullptr));
	reset_fixture(pc);
	g_words[pc] = 0x60000000u;
	GuestInstructionJitLiveSession s = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	CHECK(guest_instruction_jit_live_probe(&s, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&s) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	CHECK(guest_instruction_jit_live_execution_bind_fresh(
	      pc, &code_identity, shape) == 0);
	CHECK(!guest_instruction_jit_live_execution_enter(
	      0, pc, &code_identity, shape,
	      reinterpret_cast<const void *>(g_cpu.owner_cookie)));
	CHECK(!guest_instruction_jit_live_execution_leave(0));
	CHECK(!guest_instruction_jit_live_execution_active());

	CHECK(set_ledger_env("1"));
	CHECK(!guest_instruction_jit_live_execution_incomplete());
	reset_fixture(pc);
	g_words[pc] = 0x60000000u;
	s = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&s, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&s) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	const uint64_t token = guest_instruction_jit_live_execution_bind_fresh(
		pc, &code_identity, shape);
	CHECK(token != 0);
	g_adapter_guest_calls = 0;
	guest_instruction_jit_live_execute_block(
		token, pc, &code_identity, shape, adapter_guest_entry_active,
		reinterpret_cast<void *>(g_cpu.owner_cookie));
	CHECK(g_adapter_guest_calls == 1);
	CHECK(!guest_instruction_jit_live_execution_active());
	CHECK(!guest_instruction_jit_live_execution_incomplete());
	CHECK(set_ledger_env(nullptr));
}

/* This is a producer-path control, separate from the generic authority
 * fixture. It uses the actual CHRP entry coordinate and records an emitted
 * callback under the same canonical begin/finalize/bind path. */
static void check_access_ledger_feed(bool refusal)
{
	static int code_identity;
	const uint32_t pc = 0x0020f078u;
	const uint64_t shape = 41u;
	CHECK(set_ledger_env("1"));
	CHECK(setenv("NS_IJIT_CACHE", "0", 1) == 0);
	reset_fixture(pc);
	g_execution_observer = true;
	g_ledger_emit_wrong_pc = refusal;
	g_words[pc] = 0x60000000u;
	g_authority_dispatch_scope = true;
	GuestInstructionJitLiveSession s = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	CHECK(s.entry_status() == GuestInstructionJitLiveEntryStatus::EntryCompleted);
	CHECK(guest_instruction_jit_live_probe(&s, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&s) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	const uint64_t token = guest_instruction_jit_live_execution_bind_fresh(
		pc, &code_identity, shape);
	CHECK(token != 0);
	g_adapter_guest_calls = 0;
	guest_instruction_jit_live_execute_block(
		token, pc, &code_identity, shape, adapter_guest_entry_ledger_emitted,
		reinterpret_cast<void *>(g_cpu.owner_cookie));
	CHECK(g_adapter_guest_calls == 1);
	GuestInstructionJitLiveLedgerObservation ledger = {};
	CHECK(guest_instruction_jit_live_access_ledger_observe(&ledger));
	CHECK(ledger.armed == 1 && ledger.frozen == 0);
	CHECK(ledger.ifetch_attempts == 1 && ledger.ifetch_results == 1);
	/* This successful Word was authenticated by the retained walk+endpoint,
	 * but its entry transaction candidate was intentionally not copied into
	 * ProbeRecord. Known-zero distinguishes that limit from known absence. */
	CHECK(ledger.first_candidate_known == 0 && ledger.first_candidate_present == 0);
	CHECK(ledger.first_endpoint_known == 1 &&
	      ledger.first_endpoint_kind == (uint8_t)GuestDataMmuMemoryKind::Ram);
	CHECK(ledger.first_route == NS_CHRP_ROUTE_REAL);
	CHECK(ledger.iexec_enters == (refusal ? 0u : 1u));
	CHECK(ledger.first_failure == (refusal ? NS_CHRP_ACCESS_FAILURE_EXEC_IDENTITY :
	      NS_CHRP_ACCESS_FAILURE_NONE));
	g_authority_dispatch_scope = false;
	g_ledger_emit_wrong_pc = false;
	CHECK(!guest_instruction_jit_live_access_ledger_observe(&ledger));
	CHECK(set_ledger_env(nullptr));
}

/* Fault/reject/fatal entry rows are raw diagnostic fetch results. They never
 * mint an execution token, and their incomplete terminal state is not a claim
 * that the architectural fault itself was observer corruption. */
static void check_access_ledger_entry_failure(const char *kind)
{
	const uint32_t pc = 0x0020f078u;
	const bool off = strcmp(kind, "off-fault") == 0;
	const char *actual = off ? "fault" : kind;
	CHECK(set_ledger_env(off ? "0" : "1"));
	reset_fixture(pc);
	g_execution_observer = true;
	g_authority_dispatch_scope = true;
	if (strcmp(actual, "fault") == 0)
		g_fake_isi = FakeIsi::Fault;
	else if (strcmp(actual, "reject") == 0)
		g_fake_isi = FakeIsi::Rejected;
	else
		g_fake_isi = FakeIsi::Fatal;
	GuestInstructionJitLiveSession s = guest_instruction_jit_live_begin();
	if (strcmp(actual, "fault") == 0) {
		CHECK(s.entry_status() == GuestInstructionJitLiveEntryStatus::FaultAtEntry);
		CHECK(guest_instruction_jit_live_finalize(&s) ==
		      GuestInstructionJitLiveFinalizeStatus::Discarded);
	} else if (strcmp(actual, "reject") == 0) {
		CHECK(s.entry_status() == GuestInstructionJitLiveEntryStatus::Rejected);
		CHECK(guest_instruction_jit_live_finalize(&s) ==
		      GuestInstructionJitLiveFinalizeStatus::Rejected);
	} else {
		CHECK(s.entry_status() == GuestInstructionJitLiveEntryStatus::Fatal);
		CHECK(guest_instruction_jit_live_finalize(&s) ==
		      GuestInstructionJitLiveFinalizeStatus::Fatal);
	}
	GuestInstructionJitLiveLedgerObservation ledger = {};
	CHECK(guest_instruction_jit_live_access_ledger_observe(&ledger));
	CHECK(ledger.armed == 1 && ledger.ifetch_attempts == 1 &&
	      ledger.ifetch_results == 1 && ledger.iexec_enters == 0);
	CHECK(ledger.first_failure == NS_CHRP_ACCESS_FAILURE_NONE);
	CHECK(ledger.outcome == NS_CHRP_ACCESS_INCOMPLETE);
	CHECK(ledger.first_source_domain == NS_CHRP_ACCESS_SOURCE_ISI);
	CHECK(ledger.first_source_status == (uint8_t)(
		strcmp(actual, "fault") == 0 ? GuestIsiLiveOutcomeStatus::FaultPrepared :
		strcmp(actual, "reject") == 0 ? GuestIsiLiveOutcomeStatus::PreflightRejected :
		GuestIsiLiveOutcomeStatus::TransactionFatal));
	CHECK(ledger.first_walk_available == 0 && ledger.first_pa_known == 0 &&
	      ledger.first_backing_known == 0);
	if (strcmp(actual, "fault") == 0) {
		CHECK(ledger.first_source_fault == (uint8_t)g_fault_cause);
		if (!off)
			CHECK(ledger.first_transaction_present == 1 &&
			      ledger.first_transaction_fault == (uint8_t)g_fault_cause);
	} else {
		CHECK(ledger.first_source_fault == 0);
		CHECK(ledger.first_transaction_present == 0);
	}
	if (off)
		CHECK(ledger.first_transaction_present == 0 && ledger.first_candidate_present == 0);
	g_authority_dispatch_scope = false;
	CHECK(set_ledger_env(nullptr));
}

/* Each early producer-local branch must retain its own typed custody cause.
 * This source control complements the runtime ISI/finalizer controls above;
 * those branches require distinct ROM/shadow setup that this focused harness
 * deliberately does not manufacture. */
static void check_access_ledger_local_failure_wiring(void)
{
	std::ifstream input("../kpx_cpu/guest_instruction_jit_live.cpp");
	std::ostringstream contents; contents << input.rdbuf();
	const std::string source=contents.str();
	const char *causes[] = {
		"NS_CHRP_ACCESS_LOCAL_REALM", "NS_CHRP_ACCESS_LOCAL_SEALED_PAIR",
		"NS_CHRP_ACCESS_LOCAL_SEALED_RECEIPT", "NS_CHRP_ACCESS_LOCAL_SHADOW_PAIR_WALK",
		"NS_CHRP_ACCESS_LOCAL_SHADOW_MISS_RECEIPT", "NS_CHRP_ACCESS_LOCAL_COMPLETED_CLOSURE",
		"NS_CHRP_ACCESS_LOCAL_COMPLETED_RECEIPT", "NS_CHRP_ACCESS_LOCAL_FINALIZE"
	};
	for (unsigned i=0;i<sizeof(causes)/sizeof(causes[0]);++i)
		CHECK(source.find(causes[i]) != std::string::npos);
}

static void check_access_ledger_finalize_failure(void)
{
	const uint32_t pc = 0x0020f078u;
	CHECK(set_ledger_env("1"));
	reset_fixture(pc);
	g_execution_observer = true;
	g_authority_dispatch_scope = true;
	g_words[pc] = 0x60000000u;
	GuestInstructionJitLiveSession s = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	CHECK(guest_instruction_jit_live_probe(&s, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	++g_geometry_generation; /* invalidate final record_current closure */
	CHECK(guest_instruction_jit_live_finalize(&s) ==
	      GuestInstructionJitLiveFinalizeStatus::Fatal);
	GuestInstructionJitLiveLedgerObservation ledger = {};
	CHECK(guest_instruction_jit_live_access_ledger_observe(&ledger));
	CHECK(ledger.armed == 1 && ledger.ifetch_attempts == 1 &&
	      ledger.ifetch_results == 1 && ledger.iexec_enters == 0);
	CHECK(ledger.first_failure == NS_CHRP_ACCESS_FAILURE_SOURCE_FINALIZE);
	CHECK(ledger.outcome == NS_CHRP_ACCESS_INCOMPLETE);
	g_geometry_generation = 11;
	g_authority_dispatch_scope = false;
	CHECK(set_ledger_env(nullptr));
}

static void check_execution_authority_token_zero(void)
{
	static int code_identity;
	const uint32_t pc = 0x970u;
	g_execution_observer = true;
	reset_fixture(pc);
	g_execution_observer = true;
	g_adapter_guest_calls = 0;
	guest_instruction_jit_live_execute_block(
		0, pc, &code_identity, 17u, adapter_guest_entry_unchecked,
		reinterpret_cast<void *>(g_cpu.owner_cookie));
	CHECK(g_adapter_guest_calls == 1);
	CHECK(guest_instruction_jit_live_execution_incomplete());
	CHECK(guest_instruction_jit_live_execution_failure() ==
	      (uint8_t)NS_CHRP_AUTH_STALE);
	g_execution_observer = false;
}

static void check_execution_authority_adapter(bool cache_enabled)
{
	static int code_identity;
	const uint32_t pc = 0x980u;
	const uint64_t shape = 19u;
	g_execution_observer = true;
	reset_fixture(pc);
	g_execution_observer = true;
	g_words[pc] = 0x60000000u;
	GuestInstructionJitLiveSession s = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	CHECK(guest_instruction_jit_live_probe(&s, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&s) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	const uint64_t fresh = guest_instruction_jit_live_execution_bind_fresh(
		pc, &code_identity, shape);
	CHECK(fresh != 0);
	g_adapter_guest_calls = 0;
	guest_instruction_jit_live_execute_block(
		fresh, pc, &code_identity, shape, adapter_guest_entry_active,
		reinterpret_cast<void *>(g_cpu.owner_cookie));
	CHECK(g_adapter_guest_calls == 1);
	CHECK(!guest_instruction_jit_live_execution_active());
	if (!cache_enabled) {
		fprintf(stderr,
		        "[chrp-authority-adapter] cache=off fresh=%llu active_after_leave=0\n",
		        (unsigned long long)fresh);
		g_execution_observer = false;
		return;
	}

	/* Commit consumes only cache pending state; fresh custody was already bound
	 * and completed independently above.  A hit mints a new token from its fresh
	 * revalidation and binds the same code identity. */
	GuestInstructionJitLiveCachedBlock block = {};
	block.code = &code_identity;
	block.code_size = 4;
	block.ppc_end_pc = pc + 4;
	block.n_insns = 1;
	block.compile_status = 1;
	block.code_generation = shape;
	guest_instruction_jit_live_cache_commit(pc, &block);
	GuestInstructionJitLiveCachedBlock hit = {};
	CHECK(guest_instruction_jit_live_cache_lookup(pc, shape, &hit));
	CHECK(hit.execution_token != 0);
	CHECK(hit.execution_token != fresh);
	g_adapter_guest_calls = 0;
	guest_instruction_jit_live_execute_block(
		hit.execution_token, pc, hit.code, shape,
		adapter_guest_entry_active, reinterpret_cast<void *>(g_cpu.owner_cookie));
	CHECK(g_adapter_guest_calls == 1);
	CHECK(!guest_instruction_jit_live_execution_active());

	/* A later hit gets a fresh token. Refusing its mismatched code must still
	 * invoke the selected guest entry and must not leave authority active. */
	GuestInstructionJitLiveCachedBlock refused = {};
	CHECK(guest_instruction_jit_live_cache_lookup(pc, shape, &refused));
	CHECK(refused.execution_token != 0);
	CHECK(refused.execution_token != hit.execution_token);
	g_adapter_guest_calls = 0;
	guest_instruction_jit_live_execute_block(
		refused.execution_token, pc,
		reinterpret_cast<const char *>(&code_identity) + 1, shape,
		adapter_guest_entry, reinterpret_cast<void *>(g_cpu.owner_cookie));
	CHECK(g_adapter_guest_calls == 1);
	CHECK(!guest_instruction_jit_live_execution_active());
	fprintf(stderr,
	        "[chrp-authority-adapter] cache=on fresh=%llu hit=%llu refusal_guest_calls=%u\n",
	        (unsigned long long)fresh,
	        (unsigned long long)hit.execution_token, g_adapter_guest_calls);
	g_execution_observer = false;
}

/* The ledger gate is dynamic, but code shape is retained with the cache entry.
 * This isolated process proves a disabled block cannot be reused after enable,
 * while literal ON and OFF retain the same callback-bearing cache shape. */
static void check_execution_authority_cache_shape(void)
{
	static int code_identity;
	const uint64_t shape = 31u;
	const uint32_t disabled_pc = 0x9a0u;
	const uint32_t requested_pc = 0x9a4u;
	CHECK(setenv("NS_IJIT_CACHE", "1", 1) == 0);
	CHECK(guest_instruction_jit_live_cache_enabled());

	/* Commit a cache entry made with no callback-bearing code shape. */
	CHECK(set_ledger_env(nullptr));
	reset_fixture(disabled_pc);
	g_words[disabled_pc] = 0x60000000u;
	GuestInstructionJitLiveSession disabled = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	CHECK(guest_instruction_jit_live_probe(&disabled, disabled_pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&disabled) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	GuestInstructionJitLiveCachedBlock block = {};
	block.code = &code_identity;
	block.code_size = 4;
	block.ppc_end_pc = disabled_pc + 4;
	block.n_insns = 1;
	block.compile_status = 1;
	block.code_generation = shape;
	guest_instruction_jit_live_cache_commit(disabled_pc, &block);
	/* Establish that the disabled-shape entry is live before changing mode. */
	GuestInstructionJitLiveCachedBlock hit = {};
	CHECK(guest_instruction_jit_live_cache_lookup(disabled_pc, shape, &hit));

	/* The enabled lookup must not reuse that existing disabled entry. */
	CHECK(set_ledger_env("1"));
	CHECK(!guest_instruction_jit_live_cache_lookup(disabled_pc, shape, &hit));

	/* Build and execute a requested-shape entry. Literal OFF must be able to
	 * reuse that same shape; execution consumes the bound authority cleanly. */
	reset_fixture(requested_pc);
	g_words[requested_pc] = 0x60000000u;
	GuestInstructionJitLiveSession requested = guest_instruction_jit_live_begin();
	CHECK(guest_instruction_jit_live_probe(&requested, requested_pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&requested) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	const uint64_t fresh = guest_instruction_jit_live_execution_bind_fresh(
		requested_pc, &code_identity, shape);
	CHECK(fresh != 0);
	g_adapter_guest_calls = 0;
	guest_instruction_jit_live_execute_block(
		fresh, requested_pc, &code_identity, shape, adapter_guest_entry_active,
		reinterpret_cast<void *>(g_cpu.owner_cookie));
	CHECK(g_adapter_guest_calls == 1);
	CHECK(!guest_instruction_jit_live_execution_active());
	block.ppc_end_pc = requested_pc + 4;
	guest_instruction_jit_live_cache_commit(requested_pc, &block);

	CHECK(set_ledger_env("0"));
	CHECK(guest_instruction_jit_live_cache_lookup(requested_pc, shape, &hit));
	CHECK(hit.execution_token != 0);
	g_adapter_guest_calls = 0;
	guest_instruction_jit_live_execute_block(
		hit.execution_token, requested_pc, hit.code, shape,
		adapter_guest_entry_active, reinterpret_cast<void *>(g_cpu.owner_cookie));
	CHECK(g_adapter_guest_calls == 1);
	CHECK(!guest_instruction_jit_live_execution_active());
	CHECK(set_ledger_env(nullptr));
	fprintf(stderr,
	        "[chrp-authority-adapter] cache-shape disabled-to-on-refused on-to-off-hit=1\n");
}

static void check_execution_authority_refusal(const char *kind)
{
	static int code_identity;
	const uint32_t pc = 0x960u;
	const uint64_t shape = 23u;
	g_execution_observer = true;
	reset_fixture(pc);
	g_execution_observer = true;
	g_words[pc] = 0x60000000u;
	GuestInstructionJitLiveSession s = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	CHECK(guest_instruction_jit_live_probe(&s, pc, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&s) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	if (strcmp(kind, "bind-snapshot") == 0)
		g_cpu_available = false;
	const uint64_t token = guest_instruction_jit_live_execution_bind_fresh(
		pc, &code_identity, shape);
	if (strcmp(kind, "bind-snapshot") == 0) {
		CHECK(token == 0);
		CHECK(guest_instruction_jit_live_execution_incomplete());
		CHECK(guest_instruction_jit_live_execution_failure() ==
		      (uint8_t)NS_CHRP_AUTH_IDENTITY);
	} else {
		CHECK(token != 0);
		if (strcmp(kind, "snapshot") == 0)
			g_cpu_available = false;
	}
	g_adapter_guest_calls = 0;
	guest_instruction_jit_live_execute_block(
		token, pc, &code_identity, shape, adapter_guest_entry_identity_refused,
		strcmp(kind, "registers") == 0 ? reinterpret_cast<void *>(1) :
		reinterpret_cast<void *>(g_cpu.owner_cookie));
	CHECK(g_adapter_guest_calls == 1);
	CHECK(!guest_instruction_jit_live_execution_active());
	CHECK(guest_instruction_jit_live_execution_incomplete());
	CHECK(guest_instruction_jit_live_execution_failure() ==
	      (uint8_t)NS_CHRP_AUTH_IDENTITY);
	fprintf(stderr, "[chrp-authority-adapter] refusal=%s guest_calls=%u\n",
	        kind, g_adapter_guest_calls);
	g_execution_observer = false;
}

static void check_execution_authority_boundary_lookahead(void)
{
	static int code_identity;
	const uint32_t entry = 0x0ffcu;
	const uint32_t lookahead = 0x1000u;
	const uint64_t shape = 29u;
	g_execution_observer = true;
	reset_fixture(entry);
	g_execution_observer = true;
	g_words[entry] = 0x60000000u;
	g_words[lookahead] = 0x60000000u;
	GuestInstructionJitLiveSession s = guest_instruction_jit_live_begin();
	uint32_t opcode = 0;
	CHECK(guest_instruction_jit_live_probe(&s, entry, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_probe(&s, lookahead, &opcode) ==
	      GuestInstructionJitLiveProbeStatus::StopAtCandidate);
	CHECK(guest_instruction_jit_live_finalize(&s) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	const uint64_t token = guest_instruction_jit_live_execution_bind_fresh(
		entry, &code_identity, shape);
	CHECK(token != 0);
	CHECK(guest_instruction_jit_live_execution_enter(
		token, entry, &code_identity, shape,
		reinterpret_cast<const void *>(g_cpu.owner_cookie)));
	CHECK(!guest_instruction_jit_live_execution_instruction_enter(token, lookahead));
	CHECK(guest_instruction_jit_live_execution_incomplete());
	CHECK(guest_instruction_jit_live_execution_leave(token));
	CHECK(!guest_instruction_jit_live_execution_active());
	fprintf(stderr, "[chrp-authority-adapter] lookahead=%08x refused\n", lookahead);
	g_execution_observer = false;
}

/* #1634 reload contract: the cached mode must NOT follow a bare setenv (that
 * is the whole point of the cache), and MUST follow it after the reload.  A
 * mutation that drops the cache fails the "stale" check; one that drops the
 * reload fails the "flipped" checks. */
static void check_access_ledger_mode_reload(void)
{
	const char *inherited = getenv("NS_CHRP_ACCESS_LEDGER");
	std::string saved = inherited ? inherited : "";
	const bool had = inherited != nullptr;
	CHECK(set_ledger_env("1"));
	CHECK(ns_chrp_access_ledger_mode_current() == NS_CHRP_ACCESS_ON);
	CHECK(setenv("NS_CHRP_ACCESS_LEDGER", "0", 1) == 0);
	CHECK(ns_chrp_access_ledger_mode_current() == NS_CHRP_ACCESS_ON); /* stale */
	ns_chrp_access_ledger_mode_reload();
	CHECK(ns_chrp_access_ledger_mode_current() == NS_CHRP_ACCESS_OFF); /* flipped */
	CHECK(set_ledger_env("bogus"));
	CHECK(ns_chrp_access_ledger_mode_current() == NS_CHRP_ACCESS_DISABLED);
	CHECK(set_ledger_env(nullptr));
	CHECK(ns_chrp_access_ledger_mode_current() == NS_CHRP_ACCESS_DISABLED);
	CHECK(set_ledger_env(had ? saved.c_str() : nullptr));
	fprintf(stderr, "[chrp-access-ledger] mode-reload stale=on flipped=off\n");
}

/* Offline-only hot-hit timing. The fake platform preserves the real IJIT
 * control flow and authority checks, but uses std::map for memory; these are
 * host costs of this fixture, not an emulator throughput or boot claim.
 * REAL and first/last-primary-slot PTE arms separate record and scan costs.
 * NS_TEST_IJIT_SPAN_ONCE explicitly selects the fixture endpoint-query arm;
 * it does not infer the guest machine profile or enroll production geometry. */
#if defined(__APPLE__)
static void bench_cache_hit(unsigned words)
{
	const uint32_t pc = 0x10000500u;
	const char *route_env = getenv("NS_TEST_IJIT_ROUTE");
	const std::string route = route_env ? route_env : "real";
	CHECK(route == "real" || route == "pte" || route == "pte-last");
	static uint32_t dummy_code[32];
	const char *ledger = getenv("NS_TEST_IJIT_LEDGER");
	CHECK(set_ledger_env(ledger && strcmp(ledger, "1") == 0 ? "1" : nullptr));
	CHECK(setenv("NS_IJIT_CACHE", "1", 1) == 0);
	reset_fixture(pc);
	g_rom_v28 = true;
	const char *span_once = getenv("NS_TEST_IJIT_SPAN_ONCE");
	g_span_once = span_once && strcmp(span_once, "1") == 0;
	ns_m18_vm_shadow_active_flag = 1;
	uint32_t pa = pc;
	if (route == "real") {
		g_cpu.state.msr = 0;
		g_pml = g_cpu.state;
	} else {
		setup_pte_pages(pc, 0x102u);
		pa = 0x00100000u | (pc & 0xfffu);
		if (route == "pte-last") {
			/* Force all eight primary slots to be observed. This measures
			 * scan work separately from record count; no cached walk is used. */
			const uint32_t base = pteg_base(pc, 0x00123456u, 0x00080000u);
			g_words[base + 56u] = g_words[base];
			g_words[base + 60u] = g_words[base + 4u];
			g_words[base] = g_words[base + 4u] = 0;
		}
	}
	for (unsigned i = 0; i < words; ++i)
		g_words[pa + i * 4u] = 0x60000000u;
	GuestInstructionJitLiveSession session = guest_instruction_jit_live_begin();
	CHECK(session.entry_status() == GuestInstructionJitLiveEntryStatus::EntryCompleted);
	uint32_t opcode = 0;
	for (unsigned i = 0; i < words; ++i)
		CHECK(guest_instruction_jit_live_probe(&session, pc + i * 4u, &opcode) ==
		      GuestInstructionJitLiveProbeStatus::Word);
	CHECK(guest_instruction_jit_live_finalize(&session) ==
	      GuestInstructionJitLiveFinalizeStatus::Ready);
	const bool ledger_on = ledger && strcmp(ledger, "1") == 0;
	if (ledger_on) {
		const uint64_t fresh = guest_instruction_jit_live_execution_bind_fresh(
			pc, dummy_code, 91u);
		CHECK(fresh != 0);
		guest_instruction_jit_live_execute_block(
			fresh, pc, dummy_code, 91u, adapter_guest_entry_unchecked,
			reinterpret_cast<void *>(g_cpu.owner_cookie));
	}
	GuestInstructionJitLiveCachedBlock block = {};
	block.code = dummy_code;
	block.code_size = sizeof(dummy_code);
	block.ppc_end_pc = pc + words * 4u;
	block.n_insns = words;
	block.code_generation = 91u;
	guest_instruction_jit_live_cache_commit(pc, &block);
	GuestInstructionJitLiveCachedBlock hit = {};
	CHECK(guest_instruction_jit_live_cache_lookup(pc, 91u, &hit));
	CHECK(hit.code == dummy_code);
	CHECK((hit.execution_token != 0) == ledger_on);
	if (ledger_on)
		guest_instruction_jit_live_execute_block(
			hit.execution_token, pc, hit.code, 91u,
			adapter_guest_entry_unchecked,
			reinterpret_cast<void *>(g_cpu.owner_cookie));
	g_cpu_snapshot_calls = g_pml_snapshot_calls = 0;
	g_span_currents = 0;
	g_endpoint_reads = 0;
	g_ram_word_fused_reads = g_ram_word_captures = g_ram_word_currents = 0;
	const unsigned iterations = 200000;
#ifdef NS_IJIT_COST_BENCH
	uint64_t before[4] = {}, after[4] = {}, before_count = 0, after_count = 0;
	ns_ijit_cost_bench_read(before, &before_count);
#endif
	const uint64_t start = mach_absolute_time();
	for (unsigned i = 0; i < iterations; ++i) {
		if (!guest_instruction_jit_live_cache_lookup(pc, 91u, &hit) || hit.code != dummy_code)
			abort();
		if (ledger_on) {
			if (!hit.execution_token) abort();
			guest_instruction_jit_live_execute_block(
				hit.execution_token, pc, hit.code, 91u,
				adapter_guest_entry_unchecked,
				reinterpret_cast<void *>(g_cpu.owner_cookie));
		}
	}
	const uint64_t elapsed = mach_absolute_time() - start;
	CHECK((hit.execution_token != 0) == ledger_on);
#ifdef NS_IJIT_COST_BENCH
	ns_ijit_cost_bench_read(after, &after_count);
	CHECK(after_count - before_count == iterations);
#endif
	mach_timebase_info_data_t scale = {};
	mach_timebase_info(&scale);
	const double ns_per_tick = double(scale.numer) / double(scale.denom);
	fprintf(stderr, "[ijit-cost] route=%s span_once=%u words=%u ledger=%s iterations=%u lookup%s_ns_per_hit=%.2f",
	        route.c_str(), unsigned(g_span_once), words, ledger && strcmp(ledger, "1") == 0 ? "on" : "off", iterations,
	        ledger_on ? "_and_execute" : "",
	        double(elapsed) * ns_per_tick / iterations);
	fprintf(stderr, " cpu_captures_per_hit=%.2f pml_captures_per_hit=%.2f"
	        " span_checks_per_hit=%.2f opcode_reads_per_hit=%.2f",
	        double(g_cpu_snapshot_calls) / iterations,
	        double(g_pml_snapshot_calls) / iterations,
	        double(g_span_currents) / iterations,
	        double(g_endpoint_reads) / iterations);
	fprintf(stderr, " pte_fresh_reads_per_hit=%.2f pte_receipt_captures_per_hit=%.2f"
	        " pte_receipt_checks_per_hit=%.2f",
	        double(g_ram_word_fused_reads) / iterations,
	        double(g_ram_word_captures) / iterations,
	        double(g_ram_word_currents) / iterations);
	/* Completed work and the required fresh reads are benchmark invariants,
	 * independent of timing. Each selected PTE requires both words, plus one
	 * PTE0 for each preceding slot. Legacy mode observes via receipt pairs. */
	const unsigned reads = route == "real" ? 0u : words * (route == "pte" ? 2u : 9u);
	CHECK(g_endpoint_reads == iterations * words);
	CHECK(g_ram_word_fused_reads + g_ram_word_captures == iterations * reads);
	CHECK(g_ram_word_currents == g_ram_word_captures);
#ifdef NS_IJIT_COST_BENCH
	fprintf(stderr, " capture_ns=%.2f shape_ns=%.2f records_ns=%.2f token_ns=%.2f",
	        double(after[0] - before[0]) * ns_per_tick / iterations,
	        double(after[1] - before[1]) * ns_per_tick / iterations,
	        double(after[2] - before[2]) * ns_per_tick / iterations,
	        double(after[3] - before[3]) * ns_per_tick / iterations);
#endif
	fputc('\n', stderr);
}
#endif

int main()
{
#if defined(__APPLE__)
	const char *bench_words = getenv("NS_TEST_IJIT_COST_BENCH");
	if (bench_words && atoi(bench_words) >= 1 && atoi(bench_words) <= 32) {
		bench_cache_hit(unsigned(atoi(bench_words)));
		return 0;
	}
#endif
	check_access_ledger_mode_reload();
	const char *route_census = getenv("NS_TEST_IJIT_ROUTE_CENSUS");
	if (route_census && (strcmp(route_census, "1") == 0 ||
	                     strcmp(route_census, "0") == 0)) {
		const bool armed = strcmp(route_census, "1") == 0;
		check_route_census(armed);
		printf("test_guest_instruction_jit_live: PASS route-census-%s (%u checks)\n",
		       armed ? "on" : "off", n_pass);
		return 0;
	}
	const char *ledger_wiring = getenv("NS_TEST_AUTH_LEDGER_WIRING");
	if (ledger_wiring && strcmp(ledger_wiring, "1") == 0) {
		check_access_ledger_local_failure_wiring();
		printf("test_guest_instruction_jit_live: PASS ledger-local-wiring (%u checks)\n", n_pass);
		return 0;
	}
	const char *ledger_finalize = getenv("NS_TEST_AUTH_LEDGER_FINALIZE");
	if (ledger_finalize && strcmp(ledger_finalize, "1") == 0) {
		g_isi_enabled = true;
		ns_m18_vm_shadow_active_flag = 1;
		check_access_ledger_finalize_failure();
		printf("test_guest_instruction_jit_live: PASS ledger-finalize-failure (%u checks)\n", n_pass);
		return 0;
	}
	const char *ledger_failure = getenv("NS_TEST_AUTH_LEDGER_FAILURE");
	if (ledger_failure && (strcmp(ledger_failure, "fault") == 0 ||
	                       strcmp(ledger_failure, "off-fault") == 0 ||
	                       strcmp(ledger_failure, "reject") == 0 ||
	                       strcmp(ledger_failure, "fatal") == 0)) {
		g_isi_enabled = true;
		ns_m18_vm_shadow_active_flag = 1;
		check_access_ledger_entry_failure(ledger_failure);
		printf("test_guest_instruction_jit_live: PASS ledger-entry-%s (%u checks)\n",
		       ledger_failure, n_pass);
		return 0;
	}
	const char *ledger_feed = getenv("NS_TEST_AUTH_LEDGER_FEED");
	if (ledger_feed && (strcmp(ledger_feed, "1") == 0 ||
	                    strcmp(ledger_feed, "refusal") == 0)) {
		g_isi_enabled = true;
		ns_m18_vm_shadow_active_flag = 1;
		const bool refusal = strcmp(ledger_feed, "refusal") == 0;
		check_access_ledger_feed(refusal);
		printf("test_guest_instruction_jit_live: PASS ledger-feed-%s (%u checks)\n",
		       refusal ? "refusal" : "success", n_pass);
		return 0;
	}
	const char *cache_shape = getenv("NS_TEST_AUTH_CACHE_SHAPE");
	if (cache_shape && strcmp(cache_shape, "1") == 0) {
		g_isi_enabled = true;
		ns_m18_vm_shadow_active_flag = 1;
		check_execution_authority_cache_shape();
		printf("test_guest_instruction_jit_live: PASS cache-shape (%u checks)\n", n_pass);
		return 0;
	}
	const char *lookahead = getenv("NS_TEST_AUTH_LOOKAHEAD");
	if (lookahead && strcmp(lookahead, "1") == 0) {
		CHECK(set_ledger_env("1"));
		CHECK(setenv("NS_IJIT_CACHE", "0", 1) == 0);
		g_isi_enabled = true;
		ns_m18_vm_shadow_active_flag = 1;
		check_execution_authority_boundary_lookahead();
		printf("test_guest_instruction_jit_live: PASS lookahead (%u checks)\n", n_pass);
		return 0;
	}
	const char *refusal = getenv("NS_TEST_AUTH_REFUSAL");
	if (refusal && (strcmp(refusal, "snapshot") == 0 ||
	                strcmp(refusal, "bind-snapshot") == 0 ||
	                strcmp(refusal, "registers") == 0)) {
		CHECK(set_ledger_env("1"));
		CHECK(setenv("NS_IJIT_CACHE", "0", 1) == 0);
		g_isi_enabled = true;
		ns_m18_vm_shadow_active_flag = 1;
		check_execution_authority_refusal(refusal);
		printf("test_guest_instruction_jit_live: PASS refusal-%s (%u checks)\n",
		       refusal, n_pass);
		return 0;
	}
	const char *token_zero = getenv("NS_TEST_AUTH_TOKEN_ZERO");
	if (token_zero && strcmp(token_zero, "1") == 0) {
		CHECK(set_ledger_env("1"));
		CHECK(setenv("NS_IJIT_CACHE", "0", 1) == 0);
		g_isi_enabled = true;
		ns_m18_vm_shadow_active_flag = 1;
		check_execution_authority_token_zero();
		printf("test_guest_instruction_jit_live: PASS token-zero (%u checks)\n", n_pass);
		return 0;
	}
	const char *cache_off = getenv("NS_TEST_AUTH_CACHE_OFF");
	if (cache_off && strcmp(cache_off, "1") == 0) {
		CHECK(set_ledger_env("1"));
		CHECK(setenv("NS_IJIT_CACHE", "0", 1) == 0);
		CHECK(!guest_instruction_jit_live_cache_enabled());
		g_isi_enabled = true;
		ns_m18_vm_shadow_active_flag = 1;
		check_execution_authority_adapter(false);
		check_execution_authority_gate_inertness();
		printf("test_guest_instruction_jit_live: PASS cache-off (%u checks)\n", n_pass);
		return 0;
	}
	/* The explicit switch remains useful before VM publication; afterward the
	 * one-way shadow latch independently makes the uncached lane mandatory. */
	g_isi_enabled = true;
	/* The cache gate is a cached getenv, so it must be set before the first
	 * finalize() this process runs. */
	CHECK(setenv("NS_IJIT_CACHE", "1", 1) == 0);
	CHECK(setenv("NS_IJIT_REAL_CHAIN_CENSUS", "1", 1) == 0);
	CHECK(guest_instruction_jit_live_real_chain_census_enabled());
	CHECK(guest_instruction_jit_live_cache_enabled());
	CHECK(unsetenv("NS_GUEST_INSTRUCTION_A64") == 0);
	CHECK(!guest_instruction_jit_live_route_requested());
	CHECK(g_guest_instruction_jit_live_route_ready == 0);
	CHECK(!guest_instruction_jit_live_route_enabled());
	CHECK(g_guest_instruction_jit_live_route_ready == 1);
	CHECK(!guest_instruction_jit_live_route_enabled());
	ns_m18_vm_shadow_active_flag = 1;
	CHECK(guest_instruction_jit_live_route_enabled());
	typedef GuestInstructionJitLiveProbeStatus (*Probe)(
		void *, uint32_t, uint32_t *);
	CHECK((std::is_same<decltype(&guest_instruction_jit_live_probe),
	                    Probe>::value));
	CHECK((!std::is_constructible<GuestInstructionJitLiveSession,
	       uint64_t, GuestInstructionJitLiveEntryStatus, uint32_t, bool,
	       const GuestIsiLiveOutcome &>::value));

	check_identity_and_lifecycle();
	check_entry_outcomes();
	check_entry_fault_receipt();
	check_bat_and_rejects();
	check_pte_and_boundaries();
	check_fresh_session_mid_certification_change();
	check_observer_stop_seam();
	check_full_page_still_gets_one_lookahead();
	check_drift_fails_closed();
	check_sealed_rom_direct();
	check_sealed_host_window();
	check_main_ram_miss_direct();
	check_translation_cache();
	check_extended_cache_capacity();
	check_extended_pte_mutation();
	check_real_chain_census();
	check_real_chain_edge_census();
	check_fast_hit_cert_real_routes();
	check_fast_hit_cert_contiguous_span();
	check_ram_miss_cache_hit_revalidation();
	check_pte_cache_hit_revalidation();
	check_span_once_endpoint_revalidation();
	/* Request the literal gate only after ordinary session tests completed: this
	 * process uses one sticky authority controller, just as production does. */
	CHECK(set_ledger_env("1"));
	check_execution_authority_adapter(true);
	CHECK(g_cas_calls == 0u);
	printf("test_guest_instruction_jit_live: PASS (%u checks)\n", n_pass);
	return 0;
}
