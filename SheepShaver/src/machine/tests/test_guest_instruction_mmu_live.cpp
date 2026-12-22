/* Focused request-only live instruction-fetch authority tests. */
#include "guest_instruction_mmu_live.hpp"
#include "../../kpx_cpu/guest_data_mmu_live_platform.h"
#include "mmio_bus.h"
#include "paged_mmu_live.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <type_traits>

using namespace newsheep::nkdr;
using namespace newsheep::nkdr::internal;

static unsigned n_pass;
#define CHECK(c) do { assert(c); ++n_pass; } while (0)

static const uint32_t kLowSize = 0x100000u;
static const uint32_t kMainBase = 0x10000000u;
static const uint32_t kMainSize = 0x20000u;
static const uint32_t kRomBase = 0x50000000u;
static const uint32_t kRomSize = 0x20000u;
alignas(8) static uint8_t low_ram[kLowSize];
alignas(8) static uint8_t main_ram[kMainSize];
alignas(8) static uint8_t rom[kRomSize];

static GuestDataMmuCpuSnapshot test_cpu_snapshot;
static bool test_cpu_snapshot_available = true;
static unsigned snapshot_captures;
static unsigned mutate_scope_at_capture;
static unsigned mutate_msr_at_capture;
static unsigned mutate_pte_at_capture;
static uint8_t *mutated_pte_bytes;
static uint32_t mutated_pte_value;

namespace newsheep {
namespace nkdr {
namespace internal {

bool guest_data_mmu_live_capture_cpu_snapshot(
	GuestDataMmuCpuSnapshot *out_snapshot)
{
	if (!out_snapshot || !test_cpu_snapshot_available)
		return false;
	++snapshot_captures;
	*out_snapshot = test_cpu_snapshot;
	if (snapshot_captures == mutate_scope_at_capture)
		++out_snapshot->scope_serial;
	if (snapshot_captures == mutate_msr_at_capture)
		out_snapshot->state.msr ^= 0x20u;
	if (snapshot_captures == mutate_pte_at_capture && mutated_pte_bytes) {
		mutated_pte_bytes[0] = static_cast<uint8_t>(mutated_pte_value >> 24);
		mutated_pte_bytes[1] = static_cast<uint8_t>(mutated_pte_value >> 16);
		mutated_pte_bytes[2] = static_cast<uint8_t>(mutated_pte_value >> 8);
		mutated_pte_bytes[3] = static_cast<uint8_t>(mutated_pte_value);
	}
	return true;
}

} // namespace internal
} // namespace nkdr
} // namespace newsheep

static void arch_reset()
{
	pml_live_reset();
	const uint64_t next_serial = test_cpu_snapshot.scope_serial + 1u;
	test_cpu_snapshot = GuestDataMmuCpuSnapshot();
	test_cpu_snapshot.owner_cookie = 0x49464554u;
	test_cpu_snapshot.scope_serial = next_serial != 0 ? next_serial : 1u;
	pml_live_notify_msr(0);
	test_cpu_snapshot_available = true;
	snapshot_captures = 0;
	mutate_scope_at_capture = 0;
	mutate_msr_at_capture = 0;
	mutate_pte_at_capture = 0;
	mutated_pte_bytes = NULL;
	mutated_pte_value = 0;
}

static void arch_notify_msr(uint32_t value)
{
	test_cpu_snapshot.state.msr = value;
	pml_live_notify_msr(value);
}

static void arch_notify_sdr1(uint32_t value)
{
	test_cpu_snapshot.state.sdr1 = value;
	pml_live_notify_sdr1(value);
}

static void arch_notify_sr(uint32_t index, uint32_t value)
{
	test_cpu_snapshot.state.sr[index] = value;
	pml_live_notify_sr(index, value);
}

static void arch_notify_bat(uint32_t spr, uint32_t value)
{
	test_cpu_snapshot.state.bat[spr - 528u] = value;
	pml_live_notify_bat(spr, value);
}

static GuestDataMmuPhysicalGeometry geometry()
{
	GuestDataMmuPhysicalGeometry g;
	g.ram[0] = GuestDataMmuPhysicalExtent(
		0, kLowSize, reinterpret_cast<uintptr_t>(low_ram));
	g.ram[1] = GuestDataMmuPhysicalExtent(
		kMainBase, kMainSize, reinterpret_cast<uintptr_t>(main_ram));
	g.ram_count = 2;
	g.rom = GuestDataMmuPhysicalExtent(
		kRomBase, kRomSize, reinterpret_cast<uintptr_t>(rom));
	return g;
}

static InstructionFetchRequest request(uint32_t ea)
{
	InstructionFetchRequest req;
	req.source = GuestAddress::claim_effective(ea, AccessIntent::PpcFetch);
	req.kind = AccessKind::PpcInstructionFetch;
	req.width = 4;
	req.byte_order = GuestByteOrder::BigEndian;
	return req;
}

static void store_be32(uint8_t *p, uint32_t value)
{
	p[0] = static_cast<uint8_t>(value >> 24);
	p[1] = static_cast<uint8_t>(value >> 16);
	p[2] = static_cast<uint8_t>(value >> 8);
	p[3] = static_cast<uint8_t>(value);
}

static uint32_t load_be32(const uint8_t *p)
{
	return (static_cast<uint32_t>(p[0]) << 24) |
	       (static_cast<uint32_t>(p[1]) << 16) |
	       (static_cast<uint32_t>(p[2]) << 8) |
	       static_cast<uint32_t>(p[3]);
}

static uint32_t pteg_base(uint32_t vsid, uint32_t page_index,
	                      uint32_t sdr1)
{
	const uint32_t htaborg = sdr1 & 0xffff0000u;
	const uint32_t htabmask = sdr1 & 0x1ffu;
	const uint32_t hash = (vsid ^ page_index) & 0x7ffffu;
	return (htaborg & 0xfe000000u)
	     | ((((htaborg & 0x01ff0000u) >> 16) |
	         ((hash >> 10) & htabmask)) << 16)
	     | ((hash & 0x3ffu) << 6);
}

static uint32_t install_pte(uint32_t ea, uint32_t vsid, uint32_t sdr1,
	                        uint32_t rpn, uint32_t attributes)
{
	const uint32_t page_index = (ea >> 12) & 0xffffu;
	const uint32_t base = pteg_base(vsid, page_index, sdr1);
	memset(low_ram + base, 0, 64);
	store_be32(low_ram + base,
	           0x80000000u | (vsid << 7) |
	               ((page_index >> 10) & 0x3fu));
	store_be32(low_ram + base + 4, (rpn << 12) | attributes);
	return base;
}

static void check_completed(const InstructionTransactionResult &result,
	                        TranslationRoute route, uint32_t opcode)
{
	if (result.status != InstructionTransactionStatus::Completed)
		fprintf(stderr, "unexpected live fetch status=%u reject=%u fault=%u ea=%08x captures=%u\n",
		        static_cast<unsigned>(result.status),
		        static_cast<unsigned>(result.reject),
		        static_cast<unsigned>(result.fault), result.fault_ea,
		        snapshot_captures);
	CHECK(result.status == InstructionTransactionStatus::Completed);
	CHECK(result.fault == InstructionFaultCause::None);
	CHECK(result.reject == InstructionRejectCause::None);
	CHECK(result.opcode == opcode);
	CHECK(result.candidate_present);
	CHECK(result.candidate.route == route);
	CHECK(result.candidate.common.storage == GuestStorage::Memory);
	CHECK(result.witness.authenticated());
	CHECK(result.witness.structural_validation() ==
	      WitnessValidation::StructurallyComplete);
}

struct FakeMmio {
	unsigned reads;
};

static uint64_t mmio_read(void *opaque, uint32_t, unsigned)
{
	FakeMmio *mmio = static_cast<FakeMmio *>(opaque);
	++mmio->reads;
	return 0xdeadbeefu;
}

static void mmio_write(void *, uint32_t, unsigned, uint64_t)
{
}

int main()
{
	typedef InstructionTransactionResult (*LiveEntry)(
		const InstructionFetchRequest &);
	CHECK((std::is_same<decltype(&guest_instruction_mmu_execute_live),
	                    LiveEntry>::value));
	CHECK((!std::is_constructible<
	       GuestDataMmuReadableMemorySpanReceipt, uint32_t, uint32_t,
	       GuestDataMmuMemoryKind, uint8_t, uint64_t, uint64_t>::value));
	GuestDataMmuReadableMemorySpanReceipt default_receipt;
	CHECK(!guest_data_mmu_live_readable_memory_span_current(&default_receipt));
	CHECK(!guest_data_mmu_live_read_be32_memory_span(
		&default_receipt, reinterpret_cast<uint32_t *>(low_ram)));

	arch_reset();
	InstructionTransactionResult result =
		guest_instruction_mmu_execute_live(request(0x120u));
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::BackendFailure);
	CHECK(!result.witness.authenticated());
	CHECK(guest_data_mmu_live_register_geometry(geometry()));
	GuestDataMmuReadableMemorySpanReceipt live_receipt;
	CHECK(guest_data_mmu_live_capture_readable_memory_span(
		0x120u, 4u, &live_receipt) ==
	      GuestDataMmuMemorySpanStatus::Resolved);
	CHECK(guest_data_mmu_live_readable_memory_span_current(&live_receipt));

	/* The CPU TLS snapshot is authority and PML is parity only. Neither an
	 * unavailable CPU scope nor a PML-only register value can reach backing. */
	arch_reset();
	pml_live_notify_msr(0x20u);
	result = guest_instruction_mmu_execute_live(request(0x120u));
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::SnapshotChanged);
	CHECK(!result.witness.authenticated());
	arch_reset();
	test_cpu_snapshot_available = false;
	result = guest_instruction_mmu_execute_live(request(0x120u));
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::BackendFailure);
	CHECK(!result.witness.authenticated());

	/* IR=0 exact RAM and ROM reads seal only after the third CPU/PML check. */
	arch_reset();
	store_be32(low_ram + 0x120, 0x7c0802a6u);
	result = guest_instruction_mmu_execute_live(request(0x120u));
	check_completed(result, TranslationRoute::RealModeIdentity, 0x7c0802a6u);
	CHECK(snapshot_captures == 3u);
	store_be32(rom + 0x40, 0x4e800020u);
	result = guest_instruction_mmu_execute_live(request(kRomBase + 0x40u));
	check_completed(result, TranslationRoute::RealModeIdentity, 0x4e800020u);

	result = guest_instruction_mmu_execute_live(request(0x08000000u));
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::BackingUnsupported);
	CHECK(!result.witness.authenticated());

	/* IBAT is the instruction route: an exact EA->ROM fetch never consults DBAT. */
	arch_reset();
	arch_notify_bat(528u, 0x80000002u);
	arch_notify_bat(529u, kRomBase | 2u);
	arch_notify_msr(0x20u);
	store_be32(rom + 0x100, 0x48000004u);
	result = guest_instruction_mmu_execute_live(request(0x80000100u));
	check_completed(result, TranslationRoute::Bat, 0x48000004u);
	CHECK(result.candidate.bat.instruction_bank);
	CHECK(result.candidate.common.resolved_pa == kRomBase + 0x100u);

	/* A PTE fetch reads its HTAB through RAM, sets R only in guest BE, then
	 * seals the exact final PTE route and the discontiguous main-RAM endpoint. */
	static const uint32_t ea = 0x10012120u;
	static const uint32_t vsid = 0x00123456u;
	static const uint32_t sdr1 = 0x00080000u;
	static const uint32_t rpn = 0x00010001u;
	const uint32_t pte_base = install_pte(ea, vsid, sdr1, rpn, 2u);
	store_be32(main_ram + 0x1120, 0x80630000u);
	arch_reset();
	arch_notify_sr(ea >> 28, vsid);
	arch_notify_sdr1(sdr1);
	arch_notify_msr(0x20u);
	result = guest_instruction_mmu_execute_live(request(ea));
	check_completed(result, TranslationRoute::Pte, 0x80630000u);
	CHECK(result.candidate.common.resolved_pa == kMainBase + 0x1120u);
	CHECK(result.candidate.pte.requested_rc_delta == 0x100u);
	CHECK(load_be32(low_ram + pte_base + 4) ==
	      ((rpn << 12) | 2u | 0x100u));
	CHECK((load_be32(low_ram + pte_base + 4) & 0x80u) == 0u);

	/* Matched-PTE protection owns the same R-only update before the fault. No
	 * endpoint is touched and no resolved witness is possible. */
	install_pte(ea, vsid, sdr1, rpn, 0u);
	arch_reset();
	arch_notify_sr(ea >> 28, vsid | 0x40000000u); /* supervisor Ks=1 */
	arch_notify_sdr1(sdr1);
	arch_notify_msr(0x20u);
	result = guest_instruction_mmu_execute_live(request(ea));
	CHECK(result.status == InstructionTransactionStatus::ArchitecturalFault);
	CHECK(result.fault == InstructionFaultCause::Protection);
	CHECK(!result.candidate_present);
	CHECK(!result.witness.authenticated());
	CHECK(load_be32(low_ram + pte_base + 4) ==
	      ((rpn << 12) | 0x100u));
	CHECK((load_be32(low_ram + pte_base + 4) & 0x80u) == 0u);

	/* A PTE-backed Guarded fetch also sets R before its ISI. This is distinct
	 * from a Guarded IBAT fault, which owns no PTE and therefore no R update. */
	install_pte(ea, vsid, sdr1, rpn, 2u | 0x8u);
	arch_reset();
	arch_notify_sr(ea >> 28, vsid);
	arch_notify_sdr1(sdr1);
	arch_notify_msr(0x20u);
	result = guest_instruction_mmu_execute_live(request(ea));
	CHECK(result.status == InstructionTransactionStatus::ArchitecturalFault);
	CHECK(result.fault == InstructionFaultCause::Guarded);
	CHECK(!result.candidate_present);
	CHECK(!result.witness.authenticated());
	CHECK(load_be32(low_ram + pte_base + 4) ==
	      ((rpn << 12) | 2u | 0x8u | 0x100u));
	CHECK((load_be32(low_ram + pte_base + 4) & 0x80u) == 0u);

	/* Replacing the selected PTE after the pure protection transaction with a
	 * different, still-denied RPN must not pass as the same fault. The private
	 * pre-walk binds exact slot/hash/key/RPN evidence across the R side effect. */
	install_pte(ea, vsid, sdr1, rpn, 0u);
	arch_reset();
	arch_notify_sr(ea >> 28, vsid | 0x40000000u);
	arch_notify_sdr1(sdr1);
	arch_notify_msr(0x20u);
	mutate_pte_at_capture = 3u;
	mutated_pte_bytes = low_ram + pte_base + 4;
	mutated_pte_value = ((rpn + 1u) << 12) | 0x100u;
	result = guest_instruction_mmu_execute_live(request(ea));
	CHECK(result.status == InstructionTransactionStatus::Fatal);
	CHECK(result.reject == InstructionRejectCause::PteChanged);
	CHECK(!result.candidate_present);
	CHECK(!result.witness.authenticated());
	CHECK(load_be32(low_ram + pte_base + 4) == mutated_pte_value);

	/* A final CPU-scope ABA after an R CAS is Fatal: the side effect occurred,
	 * but neither the opcode nor an authenticated witness escapes. */
	install_pte(ea, vsid, sdr1, rpn, 2u);
	arch_reset();
	arch_notify_sr(ea >> 28, vsid);
	arch_notify_sdr1(sdr1);
	arch_notify_msr(0x20u);
	mutate_scope_at_capture = 3u;
	result = guest_instruction_mmu_execute_live(request(ea));
	CHECK(result.status == InstructionTransactionStatus::Fatal);
	CHECK(result.reject == InstructionRejectCause::SnapshotChanged);
	CHECK(!result.candidate_present);
	CHECK(result.opcode == 0u);
	CHECK(!result.witness.authenticated());
	CHECK(load_be32(low_ram + pte_base + 4) ==
	      ((rpn << 12) | 2u | 0x100u));

	/* The same final drift on an idempotent real-mode read is a reject, not a
	 * forged completion; no guest side effect needs fatal retry suppression. */
	arch_reset();
	store_be32(low_ram + 0x180, 0x60000000u);
	mutate_msr_at_capture = 3u;
	result = guest_instruction_mmu_execute_live(request(0x180u));
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::SnapshotChanged);
	CHECK(result.opcode == 0u);
	CHECK(!result.witness.authenticated());

	/* Trapped MMIO wins over overlapping RAM, and apertures are rejected too.
	 * Neither route can dispatch a device read as an instruction fetch. */
	FakeMmio fake_mmio = {};
	MMIODevice device = {
		"ifetch-live-test", &fake_mmio, mmio_read, mmio_write, NULL
	};
	CHECK(MMIOBusRegister(
		0x00040000u, 0x10000u, MMIO_TRAPPED, &device));
	CHECK(MMIOBusRegister(
		0x00060000u, 0x100u, MMIO_APERTURE, &device));
	MMIOBusActivate();
	arch_reset();
	result = guest_instruction_mmu_execute_live(request(0x00040000u));
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::BackingUnsupported);
	CHECK(!result.witness.authenticated());
	result = guest_instruction_mmu_execute_live(request(0x00060000u));
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::BackingUnsupported);
	CHECK(!result.witness.authenticated());
	CHECK(fake_mmio.reads == 0u);

	/* A PTEG under MMIO is a backend failure, never a device read or a flat-RAM
	 * fallback through the overlapping registered low-memory extent. */
	arch_reset();
	arch_notify_sr(ea >> 28, vsid);
	arch_notify_sdr1(0x00040000u);
	arch_notify_msr(0x20u);
	result = guest_instruction_mmu_execute_live(request(ea));
	if (result.status != InstructionTransactionStatus::Rejected)
		fprintf(stderr, "PTEG-MMIO status=%u reject=%u fault=%u\n",
		        static_cast<unsigned>(result.status),
		        static_cast<unsigned>(result.reject),
		        static_cast<unsigned>(result.fault));
	CHECK(result.status == InstructionTransactionStatus::Rejected);
	CHECK(result.reject == InstructionRejectCause::BackendFailure);
	CHECK(!result.witness.authenticated());
	CHECK(fake_mmio.reads == 0u);

	guest_data_mmu_live_reset_geometry();
	printf("test_guest_instruction_mmu_live: PASS (%u checks)\n", n_pass);
	return 0;
}
