/* Focused live-authority adapter tests: real/PTE transactions, discontiguous
 * physical backing, strict MMIO precedence, R/C CAS, and final fail-closed seal. */
#include "guest_data_mmu_live.hpp"
#include "../../kpx_cpu/guest_data_mmu_live_platform.h"
#include "mmio_bus.h"
#include "ns_nk_copy_access.h"
#include "paged_mmu_live.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <type_traits>
#include <initializer_list>

using namespace newsheep::nkdr;
using namespace newsheep::nkdr::internal;

static unsigned n_pass;
#define CHECK(c) do { assert(c); ++n_pass; } while (0)

static const uint32_t kLowSize = 0x100000u;
static const uint32_t kMainBase = 0x10000000u;
static const uint32_t kMainSize = 0x20000u;
static const uint32_t kRomBase = 0x50000000u;
static const uint32_t kRomSize = 0x10000u;
alignas(8) static uint8_t low_ram[kLowSize];
alignas(8) static uint8_t main_ram[kMainSize];
alignas(8) static uint8_t rom[kRomSize];
/* #1620 T8: host bytes attested for the 0x00060000 test aperture. Deliberately
 * NOT the overlapping low_ram bytes, so a read that fell through to RAM fails. */
alignas(8) static uint8_t vram[0x100];

static GuestDataMmuCpuSnapshot test_cpu_snapshot;
static bool test_cpu_snapshot_available = true;
static unsigned c2_capture_count = 0, c2_drift_capture = 0;

namespace newsheep {
namespace nkdr {
namespace internal {

bool guest_data_mmu_live_capture_cpu_snapshot(
	GuestDataMmuCpuSnapshot *out_snapshot)
{
	if (!out_snapshot || !test_cpu_snapshot_available)
		return false;
	if (c2_drift_capture && ++c2_capture_count == c2_drift_capture)
		++test_cpu_snapshot.scope_serial;
	*out_snapshot = test_cpu_snapshot;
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
	test_cpu_snapshot.owner_cookie = 0x43505531u;
	test_cpu_snapshot.scope_serial = next_serial != 0 ? next_serial : 1u;
	test_cpu_snapshot_available = true;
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

static DataAccessRequest request(uint32_t ea, AccessKind kind, uint8_t width,
	                             GuestByteOrder order, uint64_t store = 0)
{
	DataAccessRequest r;
	r.source = GuestAddress::claim_effective(
		ea, kind == AccessKind::DataWrite
			? AccessIntent::DataWrite : AccessIntent::DataRead);
	r.kind = kind;
	r.width = width;
	r.byte_order = order;
	r.fault_pc = 0x1000;
	r.store_value = store;
	return r;
}

static DataCompositeAccessRequest composite_request(
	uint32_t ea, AccessKind kind, uint8_t width, const uint8_t *bytes = 0)
{
	DataCompositeAccessRequest r;
	r.source = GuestAddress::claim_effective(
		ea, kind == AccessKind::DataWrite
			? AccessIntent::DataWrite : AccessIntent::DataRead);
	r.kind = kind;
	r.width = width;
	r.fault_pc = 0x1000;
	if (bytes)
		memcpy(r.bytes, bytes, width);
	return r;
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
	       (static_cast<uint32_t>(p[2]) << 8) | p[3];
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

struct FakeDevice {
	uint64_t value;
	uint64_t written;
	unsigned reads;
	unsigned writes;
	bool mutate_msr;
	bool mutate_cpu;
	bool mutate_scope;
	bool insert_earlier_pte;
	uint8_t *earlier_pte;
	uint32_t earlier_pte0;
	uint32_t earlier_pte1;
};

static uint64_t device_read(void *opaque, uint32_t, unsigned)
{
	FakeDevice *device = static_cast<FakeDevice *>(opaque);
	++device->reads;
	if (device->mutate_msr)
		pml_live_notify_msr(0x10u);
	if (device->mutate_cpu)
		test_cpu_snapshot.state.msr = 0x10u;
	if (device->mutate_scope)
		++test_cpu_snapshot.scope_serial;
	if (device->insert_earlier_pte) {
		store_be32(device->earlier_pte, device->earlier_pte0);
		store_be32(device->earlier_pte + 4, device->earlier_pte1);
	}
	return device->value;
}

static void device_write(void *opaque, uint32_t, unsigned, uint64_t value)
{
	FakeDevice *device = static_cast<FakeDevice *>(opaque);
	++device->writes;
	device->written = value;
}

static void check_completed(const DataTransactionResult &result)
{
	CHECK(result.status == DataTransactionStatus::Completed);
	CHECK(result.reject == DataRejectCause::None);
	CHECK(result.candidate_present);
	CHECK(result.witness.authenticated());
	CHECK(result.witness.structural_validation() ==
	      WitnessValidation::StructurallyComplete);
}

int main()
{
	/* Receipts are copyable evidence values, but callers cannot invoke their
	 * minting constructors. Default/fabricated placeholders fail closed. */
	CHECK((std::is_copy_constructible<
	       GuestDataMmuWritableRamSpanReceipt>::value));
	CHECK((std::is_copy_assignable<
	       GuestDataMmuWritableRamSpanReceipt>::value));
	CHECK((std::is_standard_layout<
	       GuestDataMmuWritableRamSpanReceipt>::value));
	CHECK((!std::is_constructible<
	       GuestDataMmuWritableRamSpanReceipt, uint32_t, uint32_t, uint8_t,
	       uint64_t, uint64_t>::value));
	CHECK((std::is_copy_constructible<
	       GuestDataMmuBe32RamWordReceipt>::value));
	CHECK((std::is_standard_layout<
	       GuestDataMmuBe32RamWordReceipt>::value));
	CHECK((!std::is_constructible<
	       GuestDataMmuBe32RamWordReceipt, uint32_t, uint32_t,
	       GuestDataMmuWritableRamSpanReceipt, uint64_t>::value));
	GuestDataMmuWritableRamSpanReceipt default_span;
	GuestDataMmuBe32RamWordReceipt default_word;
	CHECK(!guest_data_mmu_live_writable_ram_span_current(&default_span));
	CHECK(!guest_data_mmu_live_be32_ram_word_current(&default_word));
	CHECK(!guest_data_mmu_live_writable_ram_span_current(NULL));
	CHECK(!guest_data_mmu_live_be32_ram_word_current(NULL));
	CHECK(!guest_data_mmu_live_capture_writable_ram_span(0, 4, NULL));
	CHECK(!guest_data_mmu_live_capture_be32_ram_word(0, NULL));
	CHECK(!guest_data_mmu_live_read_be32_ram_word_now(0, NULL));

	/* The CPU-owned provider's exception-delivery subset is exact and closed.
	 * Every field needed by the later DSI adapter participates in freshness;
	 * the default cannot look like an authenticated execution scope. */
	GuestDataMmuCpuSnapshot boundary;
	CHECK(boundary.sprg0 == 0u && boundary.sprg3 == 0u &&
	      boundary.gpr1 == 0u && boundary.link_register == 0u &&
	      boundary.pc == 0u && boundary.owner_cookie == 0u &&
	      boundary.scope_serial == 0u);
	boundary.state.sdr1 = 0x1fe00000u;
	boundary.state.msr = 0x0000f072u;
	boundary.sprg0 = 0x1fdfe000u;
	boundary.sprg3 = 0x1fdfe360u;
	boundary.gpr1 = 0x1f71e1c0u;
	boundary.link_register = 0x68067e2cu;
	boundary.pc = 0x68067e28u;
	boundary.owner_cookie = 0x43505531u;
	boundary.scope_serial = 7u;
	GuestDataMmuCpuSnapshot changed = boundary;
	CHECK(boundary.same_exception_delivery_state(changed));
#define CHECK_BOUNDARY_CHANGE(field, value) do { \
	changed = boundary; changed.field = value; \
	CHECK(!boundary.same_exception_delivery_state(changed)); \
} while (0)
	CHECK_BOUNDARY_CHANGE(state.sdr1, 0x1ff00000u);
	CHECK_BOUNDARY_CHANGE(state.msr, 0x00001040u);
	CHECK_BOUNDARY_CHANGE(sprg0, 0x1fdff000u);
	CHECK_BOUNDARY_CHANGE(sprg3, 0x1fdfe420u);
	CHECK_BOUNDARY_CHANGE(gpr1, 0x1f71e1bcu);
	CHECK_BOUNDARY_CHANGE(link_register, 0x68067e30u);
	CHECK_BOUNDARY_CHANGE(pc, 0x68067e2cu);
	CHECK_BOUNDARY_CHANGE(owner_cookie, 0x43505532u);
	CHECK_BOUNDARY_CHANGE(scope_serial, 8u);
#undef CHECK_BOUNDARY_CHANGE

	memset(low_ram, 0, sizeof(low_ram));
	memset(main_ram, 0, sizeof(main_ram));
	memset(rom, 0, sizeof(rom));
	guest_data_mmu_live_reset_geometry();
	/* Host address zero is a valid REAL_ADDRESSING coordinate. Registration
	 * must preserve it without dereferencing it in this structural test. */
	GuestDataMmuPhysicalGeometry zero_host = geometry();
	zero_host.ram[0] = GuestDataMmuPhysicalExtent(0, kLowSize, 0);
	CHECK(guest_data_mmu_live_register_geometry(zero_host));
	GuestDataMmuWritableRamSpanReceipt zero_host_span;
	CHECK(guest_data_mmu_live_capture_writable_ram_span(
		0x100u, 0x20u, &zero_host_span));
	CHECK(zero_host_span.pa() == 0x100u && zero_host_span.length() == 0x20u);
	CHECK(guest_data_mmu_live_writable_ram_span_current(&zero_host_span));
	guest_data_mmu_live_reset_geometry();
	CHECK(guest_data_mmu_live_register_geometry(geometry()));

	/* Exact writable-RAM admission is confined to one registered extent and
	 * closes 32-bit coordinate overflow. A failed recapture invalidates rather
	 * than leaving an older valid receipt in the caller's output slot. */
	GuestDataMmuWritableRamSpanReceipt span;
	CHECK(guest_data_mmu_live_capture_writable_ram_span(0x200u, 0x20u, &span));
	CHECK(span.pa() == 0x200u && span.length() == 0x20u);
	CHECK(guest_data_mmu_live_writable_ram_span_current(&span));
	GuestDataMmuWritableRamSpanReceipt span_copy = span;
	CHECK(guest_data_mmu_live_writable_ram_span_current(&span_copy));
	GuestDataMmuWritableRamSpanReceipt fabricated_span = span_copy;
	reinterpret_cast<unsigned char *>(&fabricated_span)[0] ^= 1u;
	CHECK(!guest_data_mmu_live_writable_ram_span_current(&fabricated_span));
	CHECK(guest_data_mmu_live_capture_writable_ram_span(
		0x2000u, kGuestDataMmuWritableRamSpanMax, &span));
	CHECK(span.length() == kGuestDataMmuWritableRamSpanMax);
	CHECK(guest_data_mmu_live_writable_ram_span_current(&span));
	CHECK(!guest_data_mmu_live_capture_writable_ram_span(
		0x2000u, kGuestDataMmuWritableRamSpanMax + 1u, &span));
	CHECK(span.length() == 0u);
	CHECK(!guest_data_mmu_live_writable_ram_span_current(&span));
	CHECK(guest_data_mmu_live_capture_writable_ram_span(
		kLowSize - 4u, 4u, &span));
	CHECK(guest_data_mmu_live_writable_ram_span_current(&span));
	CHECK(!guest_data_mmu_live_capture_writable_ram_span(
		kLowSize - 3u, 4u, &span));
	CHECK(span.length() == 0u);
	CHECK(!guest_data_mmu_live_writable_ram_span_current(&span));
	CHECK(!guest_data_mmu_live_capture_writable_ram_span(0, 0, &span));
	CHECK(!guest_data_mmu_live_capture_writable_ram_span(
		0xfffffffeu, 4u, &span));
	CHECK(!guest_data_mmu_live_capture_writable_ram_span(
		0x08000000u, 4u, &span));
	CHECK(!guest_data_mmu_live_capture_writable_ram_span(
		kRomBase, 4u, &span));
	CHECK(!guest_data_mmu_live_capture_be32_ram_word(kRomBase, &default_word));
	CHECK(!guest_data_mmu_live_capture_be32_ram_word(
		kMainBase + 1u, &default_word));

	main_ram[0x100] = 0x12; main_ram[0x101] = 0x34;
	main_ram[0x102] = 0x56; main_ram[0x103] = 0x78;
	uint32_t immediate = 0;
	const uint64_t owner_queries_before = guest_data_mmu_live_span_query_count();
	CHECK(guest_data_mmu_live_read_be32_ram_word_now(
		kMainBase + 0x100u, &immediate));
	CHECK(immediate == 0x12345678u);
	CHECK(guest_data_mmu_live_span_query_count() - owner_queries_before == 1u);
	main_ram[0x103] = 0x79;
	CHECK(guest_data_mmu_live_read_be32_ram_word_now(
		kMainBase + 0x100u, &immediate));
	CHECK(immediate == 0x12345679u);
	main_ram[0x103] = 0x78;
	CHECK(!guest_data_mmu_live_read_be32_ram_word_now(
		kMainBase + 0x101u, &immediate));
	CHECK(!guest_data_mmu_live_read_be32_ram_word_now(kRomBase, &immediate));
	CHECK(!guest_data_mmu_live_read_be32_ram_word_now(
		0x08000000u, &immediate));
	GuestDataMmuBe32RamWordReceipt word;
	CHECK(guest_data_mmu_live_capture_be32_ram_word(
		kMainBase + 0x100u, &word));
	CHECK(word.pa() == kMainBase + 0x100u && word.value() == 0x12345678u);
	CHECK(word.span().pa() == word.pa() && word.span().length() == 4u);
	CHECK(guest_data_mmu_live_be32_ram_word_current(&word));
	GuestDataMmuBe32RamWordReceipt word_copy = word;
	CHECK(guest_data_mmu_live_be32_ram_word_current(&word_copy));
	GuestDataMmuBe32RamWordReceipt fabricated_word = word_copy;
	reinterpret_cast<unsigned char *>(&fabricated_word)[0] ^= 1u;
	CHECK(!guest_data_mmu_live_be32_ram_word_current(&fabricated_word));
	main_ram[0x103] = 0x79;
	CHECK(!guest_data_mmu_live_be32_ram_word_current(&word));
	CHECK(guest_data_mmu_live_writable_ram_span_current(&word.span()));
	main_ram[0x103] = 0x78;

	/* Reset/re-register changes geometry authority even if the extents are
	 * byte-identical. Neither copied span nor word evidence survives that ABA. */
	GuestDataMmuWritableRamSpanReceipt stale_span = word.span();
	GuestDataMmuBe32RamWordReceipt stale_word = word;
	guest_data_mmu_live_reset_geometry();
	CHECK(!guest_data_mmu_live_writable_ram_span_current(&stale_span));
	CHECK(!guest_data_mmu_live_be32_ram_word_current(&stale_word));
	CHECK(guest_data_mmu_live_register_geometry(geometry()));
	CHECK(!guest_data_mmu_live_writable_ram_span_current(&stale_span));
	CHECK(!guest_data_mmu_live_be32_ram_word_current(&stale_word));

	/* Adjacent RAM registrations are distinct backing identities: a request may
	 * end at either boundary but cannot splice a capability across both. */
	guest_data_mmu_live_reset_geometry();
	GuestDataMmuPhysicalGeometry adjacent = geometry();
	adjacent.ram[1].base = kLowSize;
	CHECK(guest_data_mmu_live_register_geometry(adjacent));
	CHECK(guest_data_mmu_live_capture_writable_ram_span(
		kLowSize - 4u, 4u, &span));
	CHECK(guest_data_mmu_live_capture_writable_ram_span(
		kLowSize, 4u, &span_copy));
	CHECK(!guest_data_mmu_live_capture_writable_ram_span(
		kLowSize - 2u, 4u, &span));
	guest_data_mmu_live_reset_geometry();
	CHECK(guest_data_mmu_live_register_geometry(geometry()));

	/* The PML shadow is corroboration, never a substitute for current CPU
	 * registers. A mismatch at admission fails before any endpoint operation. */
	arch_reset();
	pml_live_notify_msr(0x10u);
	DataTransactionResult result = guest_data_mmu_execute_live(
		request(0x120, AccessKind::DataRead, 2, GuestByteOrder::BigEndian));
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::SnapshotChanged);
	CHECK(!result.witness.authenticated());
	test_cpu_snapshot_available = false;
	result = guest_data_mmu_execute_live(
		request(0x120, AccessKind::DataRead, 2, GuestByteOrder::BigEndian));
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::BackendFailure);
	CHECK(!result.witness.authenticated());

	/* Real-mode transactions distinguish low RAM, main RAM, the real gap, and
	 * ROM. This is the geometry that a RAMBase-only backend gets wrong. */
	arch_reset();
	arch_notify_msr(0);
	low_ram[0x120] = 0x12; low_ram[0x121] = 0x34;
	result = guest_data_mmu_execute_live(
		request(0x120, AccessKind::DataRead, 2, GuestByteOrder::BigEndian));
	check_completed(result);
	CHECK(result.load_value == 0x1234u);
	CHECK(result.candidate.common.resolved_pa == 0x120u);

	result = guest_data_mmu_execute_live(request(
		kMainBase + 0x128, AccessKind::DataWrite, 4,
		GuestByteOrder::LittleEndian, 0x11223344u));
	check_completed(result);
	CHECK(main_ram[0x128] == 0x44 && main_ram[0x129] == 0x33 &&
	      main_ram[0x12a] == 0x22 && main_ram[0x12b] == 0x11);

	low_ram[0x180] = 0x5a;
	arch_reset();
	arch_notify_bat(536u, 0x80000002u);
	arch_notify_bat(537u, 0x00000002u);
	arch_notify_msr(0x10u);
	result = guest_data_mmu_execute_live(request(
		0x80000180u, AccessKind::DataRead, 1, GuestByteOrder::BigEndian));
	check_completed(result);
	CHECK(result.load_value == 0x5au);
	CHECK(result.candidate.route == TranslationRoute::Bat);
	CHECK(result.candidate.bat.present && result.candidate.bat.pair == 0u);
	arch_reset();
	arch_notify_msr(0);

	result = guest_data_mmu_execute_live(request(
		0x08000000u, AccessKind::DataRead, 4, GuestByteOrder::BigEndian));
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::BackingUnsupported);
	CHECK(!result.witness.authenticated());

	rom[0x40] = 0xde; rom[0x41] = 0xad; rom[0x42] = 0xbe; rom[0x43] = 0xef;
	result = guest_data_mmu_execute_live(request(
		kRomBase + 0x40, AccessKind::DataRead, 4, GuestByteOrder::BigEndian));
	check_completed(result);
	CHECK(result.load_value == 0xdeadbeefu);
	result = guest_data_mmu_execute_live(request(
		kRomBase + 0x40, AccessKind::DataWrite, 4,
		GuestByteOrder::BigEndian, 0));
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::ReadOnly);
	CHECK(load_be32(rom + 0x40) == 0xdeadbeefu);

	/* One composite operation may be both unaligned and cross-page. Every byte
	 * is admitted before the first RAM store, then a read reconstructs the exact
	 * raw architectural span without imposing scalar byte order. */
	uint8_t composite_bytes[32] = {};
	for (unsigned i = 0; i < 16; ++i)
		composite_bytes[i] = static_cast<uint8_t>(0x80u + i);
	DataCompositeTransactionResult composite =
		guest_data_mmu_execute_composite_live(composite_request(
			0x0ff9u, AccessKind::DataWrite, 16, composite_bytes));
	CHECK(composite.status == DataTransactionStatus::Completed);
	for (unsigned i = 0; i < 16; ++i)
		CHECK(low_ram[0x0ff9u + i] == composite_bytes[i]);
	memset(composite_bytes, 0, sizeof(composite_bytes));
	composite = guest_data_mmu_execute_composite_live(composite_request(
		0x0ff9u, AccessKind::DataRead, 16));
	CHECK(composite.status == DataTransactionStatus::Completed);
	for (unsigned i = 0; i < 16; ++i)
		CHECK(composite.bytes[i] == static_cast<uint8_t>(0x80u + i));

	/* Translation maps an Effective page to the discontiguous main extent while
	 * the HTAB itself lives in low RAM. The live CAS changes raw guest-BE PTE1. */
	static const uint32_t ea = 0x10012120u;
	static const uint32_t vsid = 0x00123456u;
	static const uint32_t sdr1 = 0x00080000u;
	static const uint32_t rpn = 0x00010001u;
	const uint32_t page_index = (ea >> 12) & 0xffffu;
	const uint32_t pte_base = pteg_base(vsid, page_index, sdr1);
	store_be32(low_ram + pte_base,
	           0x80000000u | (vsid << 7) | ((page_index >> 10) & 0x3fu));
	store_be32(low_ram + pte_base + 4, (rpn << 12) | 2u);
	main_ram[0x1120] = 0xa1; main_ram[0x1121] = 0xb2;
	arch_reset();
	arch_notify_sr(ea >> 28, vsid);
	arch_notify_sdr1(sdr1);
	arch_notify_msr(0x10u);
	/* Native admission preflight is deliberately a read-only instant. A later
	 * transaction consumes EA again, including PTE changes with no PML epoch
	 * increment. These are declared mutation fixtures, not a guest retry. */
	{
		using newsheep::admission::EvaluationStatus;
		auto evaluated = guest_data_mmu_live_evaluate_span(ea, 16, VM_DATA_READ);
		CHECK(evaluated.status == EvaluationStatus::PermittedTranslation);
		CHECK(evaluated.ranges[0].walk.pa == kMainBase + 0x1120u);
		CHECK(load_be32(low_ram + pte_base + 4) == ((rpn << 12) | 2u));
		paged_mmu_arch_state_t before_state, after_state;
		/* A CPU-only register mutation leaves PML's generation unchanged.
		 * Exact parity, not the generation, must reject this incoherent input.
		 * No coherent state mutation without notify is claimed or introduced. */
		CHECK(pml_live_try_arch_state(&before_state));
		test_cpu_snapshot.state.sr[1] ^= 0x40000000u;
		CHECK(pml_live_try_arch_state(&after_state));
		CHECK(after_state.mapping_generation == before_state.mapping_generation);
		CHECK(guest_data_mmu_live_evaluate_span(ea, 16, VM_DATA_READ).status == EvaluationStatus::InvalidInput);
		test_cpu_snapshot.state.sr[1] ^= 0x40000000u;
		CHECK(guest_data_mmu_live_evaluate_span(ea, 16, VM_DATA_READ).status == EvaluationStatus::PermittedTranslation);
		CHECK(pml_live_try_arch_state(&before_state));
		for (unsigned i = 0; i < 16; ++i) main_ram[0x2120u + i] = uint8_t(0x17u + 19u * i);
		store_be32(low_ram + pte_base + 4, ((rpn + 1u) << 12) | 2u);
		CHECK(pml_live_try_arch_state(&after_state));
		CHECK(after_state.mapping_generation == before_state.mapping_generation);
		auto after = guest_data_mmu_execute_composite_live(composite_request(ea, AccessKind::DataRead, 16));
		CHECK(after.status == DataTransactionStatus::Completed);
		for (unsigned i = 0; i < 16; ++i) CHECK(after.bytes[i] == uint8_t(0x17u + 19u * i));
		CHECK(load_be32(low_ram + pte_base + 4) == (((rpn + 1u) << 12) | 0x102u));
		// A changed permission context must also be evaluated, never cached.
		arch_notify_sr(1, vsid | 0x40000000u);
		store_be32(low_ram + pte_base + 4, (rpn << 12));
		evaluated = guest_data_mmu_live_evaluate_span(ea, 16, VM_DATA_WRITE);
		CHECK(evaluated.status == EvaluationStatus::ArchitecturalFault);
		CHECK(load_be32(low_ram + pte_base + 4) == (rpn << 12)); // preflight does not set R
		// Missing CPU, incoherent PML and unavailable HTAB reader are distinct
		// from permitted identity; none can authorize an endpoint access.
		test_cpu_snapshot_available = false;
		CHECK(guest_data_mmu_live_evaluate_span(ea, 16, VM_DATA_READ).status == EvaluationStatus::InvalidInput);
		test_cpu_snapshot_available = true;
		pml_live_notify_msr(0);
		CHECK(guest_data_mmu_live_evaluate_span(ea, 16, VM_DATA_READ).status == EvaluationStatus::InvalidInput);
		arch_notify_msr(0x10u);
		arch_notify_sdr1(0x08000000u);
		CHECK(guest_data_mmu_live_evaluate_span(ea, 16, VM_DATA_READ).status == EvaluationStatus::ReaderFailure);
		arch_notify_sdr1(sdr1);
		arch_notify_sr(1, vsid);
		// A permitted translation can still lack backing. Evaluation is not a
		// PA capability, and the composite rejects before touching any byte.
		store_be32(low_ram + pte_base + 4, 0x08000002u);
		CHECK(guest_data_mmu_live_evaluate_span(ea, 16, VM_DATA_WRITE).status == EvaluationStatus::PermittedTranslation);
		after = guest_data_mmu_execute_composite_live(composite_request(ea, AccessKind::DataWrite, 16, composite_bytes));
		CHECK(after.status == DataTransactionStatus::Rejected);
		CHECK(after.reject == DataRejectCause::BackingUnsupported);
		CHECK(load_be32(low_ram + pte_base + 4) == 0x08000002u);
		store_be32(low_ram + pte_base + 4, (rpn << 12) | 2u);
	}
	/* A second-page miss must be discovered before the first mapped page gets
	 * either endpoint data or its staged R/C bits. */
	uint8_t cross_store[32];
	memset(cross_store, 0xe7, sizeof(cross_store));
	memset(main_ram + 0x1ff8u, 0x5a, 8);
	composite = guest_data_mmu_execute_composite_live(composite_request(
		(ea & ~0xfffu) + 0xff8u, AccessKind::DataWrite, 16, cross_store));
	CHECK(composite.status == DataTransactionStatus::ArchitecturalFault);
	CHECK(composite.fault_result.fault == DataFaultCause::TranslationMiss);
	CHECK(composite.fault_result.dar == (ea & ~0xfffu) + 0x1000u);
	CHECK(load_be32(low_ram + pte_base + 4) == ((rpn << 12) | 2u));
	for (unsigned i = 0; i < 8; ++i)
		CHECK(main_ram[0x1ff8u + i] == 0x5a);

	/* #1704 THE MIDDLE-BYTE CASE, via an unbacked second page.
	 *
	 * ⛔ READ THIS BEFORE CITING THIS TEST AS #1704 COVERAGE. It does NOT exercise
	 * either of the two ungated defences c1fe0052e added (the pre-flight that
	 * resolves every byte's host destination before the R/C CAS, and the two-pass
	 * commit that resolves all destinations before storing any). MEASURED by
	 * mutation on 2026-09-19: neutralising the pre-flight loop, and separately
	 * fusing the two-pass commit into a single store-as-you-resolve loop, BOTH
	 * leave this test passing at 449 checks.
	 *
	 * The reason is an ordering fact worth recording: a byte whose PTE resolves to
	 * an unbacked RPN is rejected in the per-byte prepare loop -- the
	 * `!candidate_present || endpoint.kind == Mmio` branch -- which runs BEFORE the
	 * pre-flight. So this route never reaches the commit stage at all. Reaching
	 * those defences needs a byte that PASSES that branch and still fails
	 * composite_store_host(), i.e. the #1704-gated attested-aperture path, which
	 * this fixture has no scaffolding for.
	 *
	 * What it DOES cover, and nothing else did: a composite write where an early
	 * byte resolves and a later byte does not is refused CLEANLY -- Rejected, not
	 * Fatal -- with no partial store and no R/C published. The existing cases fail
	 * on translation, or fail on byte 0.
	 *
	 * Built here by giving the second page a VALID PTE whose RPN points outside
	 * the registered main extent: translation succeeds for all 16 bytes, so the
	 * transaction runs past the fault and revalidation paths, and then bytes 8..15
	 * have no host backing while bytes 0..7 do.
	 *
	 * In plain terms: a 16-byte vector store whose first half can land and second
	 * half cannot. Without the pre-flight it would stamp R/C into the guest's PTE
	 * and then abort; without the two-pass commit it would write the first 8 bytes
	 * and then abort. Either way the guest is left holding a half-written vector
	 * and a dirtied page -- silent corruption, worse than the clean refusal. */
	{
		const uint32_t next_page_index = ((ea >> 12) & 0xffffu) + 1u;
		const uint32_t next_pte = pteg_base(vsid, next_page_index, sdr1);
		/* Valid PTE, unbacked RPN (0x08000000 is outside [kMainBase, +kMainSize)),
		 * matching the whole-span BackingUnsupported fixture used earlier. */
		store_be32(low_ram + next_pte,
		           0x80000000u | (vsid << 7) | ((next_page_index >> 10) & 0x3fu));
		store_be32(low_ram + next_pte + 4, 0x08000002u);
		/* Clear R and C on the FIRST page so "pre-flight did not publish" is a
		 * real observation rather than a value that was already set. */
		store_be32(low_ram + pte_base + 4, (rpn << 12) | 2u);
		memset(main_ram + 0x1ff8u, 0x5a, 8);
		uint8_t split_store[32];
		memset(split_store, 0xc4, sizeof(split_store));

		DataCompositeTransactionResult split =
			guest_data_mmu_execute_composite_live(composite_request(
				(ea & ~0xfffu) + 0xff8u, AccessKind::DataWrite, 16, split_store));

		/* A clean reject, NOT Fatal: Fatal here would mean the refusal happened
		 * after a side effect had already started. */
		CHECK(split.status == DataTransactionStatus::Rejected);
		CHECK(split.reject == DataRejectCause::BackingUnsupported);
		/* The two-pass commit: not one byte of the resolvable half landed. */
		for (unsigned i = 0; i < 8; ++i)
			CHECK(main_ram[0x1ff8u + i] == 0x5a);
		/* The pre-flight ordering: the first page's PTE still has neither R nor C.
		 * This is the assertion that fails if the pre-flight is removed -- the CAS
		 * would have published 0x180 before the commit loop discovered byte 8. */
		CHECK(load_be32(low_ram + pte_base + 4) == ((rpn << 12) | 2u));

		/* Withdraw the fixture PTE so later assertions see the original geometry;
		 * a leftover mapping here would silently change the cases below. */
		store_be32(low_ram + next_pte, 0);
		store_be32(low_ram + next_pte + 4, 0);
	}
	result = guest_data_mmu_execute_live(request(
		ea, AccessKind::DataRead, 2, GuestByteOrder::BigEndian));
	check_completed(result);
	CHECK(result.load_value == 0xa1b2u);
	CHECK(result.candidate.route == TranslationRoute::Pte);
	CHECK(result.candidate.common.resolved_pa == kMainBase + 0x1120u);
	CHECK(load_be32(low_ram + pte_base + 4) == ((rpn << 12) | 2u | 0x100u));

	result = guest_data_mmu_execute_live(request(
		ea, AccessKind::DataWrite, 2, GuestByteOrder::BigEndian, 0xc3d4));
	check_completed(result);
	CHECK(main_ram[0x1120] == 0xc3 && main_ram[0x1121] == 0xd4);
	CHECK(load_be32(low_ram + pte_base + 4) ==
	      ((rpn << 12) | 2u | 0x180u));

	/* A matched PTE protection fault performs the architecture-required R-only
	 * update before DSI, but neither C nor the guest data store may occur. */
	store_be32(low_ram + pte_base + 4, (rpn << 12));
	arch_notify_sr(ea >> 28, vsid | 0x40000000u);
	const uint16_t before_denied =
		(static_cast<uint16_t>(main_ram[0x1120]) << 8) | main_ram[0x1121];
	result = guest_data_mmu_execute_live(request(
		ea, AccessKind::DataWrite, 2, GuestByteOrder::BigEndian, 0x5566));
	CHECK(result.status == DataTransactionStatus::ArchitecturalFault);
	CHECK(result.fault == DataFaultCause::Protection);
	CHECK(result.store_fault);
	CHECK(!result.witness.authenticated());
	CHECK(load_be32(low_ram + pte_base + 4) == ((rpn << 12) | 0x100u));
	CHECK(((static_cast<uint16_t>(main_ram[0x1120]) << 8) |
	       main_ram[0x1121]) == before_denied);

	/* Trapped MMIO precedes overlapping RAM and preserves architectural byte
	 * order. A device callback that changes PML after the read makes the facade
	 * return Fatal without authenticating the already-observed side effect. */
	FakeDevice device = {};
	device.value = 0x11223344u;
	MMIODevice mmio = { "live-test", &device, device_read, device_write, NULL };
	CHECK(MMIOBusRegister(0x00040000u, 0x10000u, MMIO_TRAPPED, &mmio));
	CHECK(MMIOBusRegister(0x00060000u, 0x100u, MMIO_APERTURE, &mmio));
	MMIOBusActivate();
	CHECK(!guest_data_mmu_live_capture_writable_ram_span(
		0x00040000u, 4u, &span));
	CHECK(!guest_data_mmu_live_capture_writable_ram_span(
		0x0003ffffu, 2u, &span));
	CHECK(!guest_data_mmu_live_capture_be32_ram_word(
		0x00040000u, &word));
	CHECK(!guest_data_mmu_live_read_be32_ram_word_now(
		0x00040000u, &immediate));
	CHECK(!guest_data_mmu_live_capture_writable_ram_span(
		0x00060000u, 4u, &span));
	CHECK(!guest_data_mmu_live_capture_be32_ram_word(
		0x00060000u, &word));
	CHECK(!guest_data_mmu_live_read_be32_ram_word_now(
		0x00060000u, &immediate));
	/* An HTAB placed in a device-owned range is not read through MMIO and is not
	 * allowed to fall through to the overlapping low-RAM host bytes. */
	arch_reset();
	arch_notify_sr(ea >> 28, vsid);
	arch_notify_sdr1(0x00040000u);
	arch_notify_msr(0x10u);
	result = guest_data_mmu_execute_live(request(
		ea, AccessKind::DataRead, 4, GuestByteOrder::BigEndian));
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::BackendFailure);
	CHECK(device.reads == 0 && device.writes == 0);
	arch_reset();
	arch_notify_msr(0);
	result = guest_data_mmu_execute_live(request(
		0x00060000u, AccessKind::DataRead, 4, GuestByteOrder::BigEndian));
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::BackingUnsupported);
	CHECK(device.reads == 0 && device.writes == 0);

	/* #1620 T8, NS_M18_DATA_TXN_HOST_APERTURE. Gate on alone is not enough: an
	 * aperture without a host-backing attestation stays BackingUnsupported. */
	guest_data_mmu_live_host_aperture_gate_for_test(1);
	result = guest_data_mmu_execute_live(request(
		0x00060008u, AccessKind::DataRead, 4, GuestByteOrder::BigEndian));
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::BackingUnsupported);
	/* Attestation rules: inside one registered aperture, not over trapped MMIO,
	 * once per aperture. */
	CHECK(!MMIOApertureSetHostBacking(0x00040000u, 4u, vram));
	CHECK(!MMIOApertureSetHostBacking(0x000600f0u, 0x20u, vram));
	CHECK(MMIOApertureSetHostBacking(0x00060000u, 0x100u, vram));
	CHECK(!MMIOApertureSetHostBacking(0x00060000u, 0x100u, vram));
	store_be32(vram + 8, 0xcafef00du);
	store_be32(low_ram + 0x60008u, 0x0badbeefu);
	store_be32(low_ram + 0x6000cu, 0x01020304u);
	result = guest_data_mmu_execute_live(request(
		0x00060008u, AccessKind::DataRead, 4, GuestByteOrder::BigEndian));
	check_completed(result);
	CHECK(result.load_value == 0xcafef00du);
	CHECK(result.candidate.common.storage == GuestStorage::Memory);
	result = guest_data_mmu_execute_live(request(
		0x00060008u, AccessKind::DataRead, 2, GuestByteOrder::LittleEndian));
	check_completed(result);
	CHECK(result.load_value == 0xfecau);
	result = guest_data_mmu_execute_live(request(
		0x0006000cu, AccessKind::DataWrite, 4, GuestByteOrder::BigEndian,
		0x11223344u));
	check_completed(result);
	CHECK(vram[12] == 0x11 && vram[13] == 0x22 && vram[14] == 0x33 &&
	      vram[15] == 0x44);
	CHECK(low_ram[0x6000c] == 0x01 && low_ram[0x6000f] == 0x04);
	/* A span crossing the attested edge is not backed. */
	result = guest_data_mmu_execute_live(request(
		0x000600feu, AccessKind::DataRead, 4, GuestByteOrder::BigEndian));
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::BackingUnsupported);
	/* #1653: a composite (16-byte vector) READ of an attested aperture completes
	 * and returns the ATTESTED HOST bytes. vram[8..15] and the overlapping
	 * low_ram[0x60008..0x6000f] were deliberately seeded with different values
	 * above, so a read that fell through to RAM would fail this check rather than
	 * pass by coincidence. */
	{
		const DataCompositeTransactionResult ap_read =
			guest_data_mmu_execute_composite_live(composite_request(
				0x00060000u, AccessKind::DataRead, 16));
		CHECK(ap_read.status == DataTransactionStatus::Completed);
		for (unsigned i = 0; i < 16; ++i)
			CHECK(ap_read.bytes[i] == vram[i]);
		CHECK(ap_read.bytes[8] == 0xca && ap_read.bytes[11] == 0x0d);
		CHECK(ap_read.bytes[12] == 0x11 && ap_read.bytes[15] == 0x44);
		CHECK(low_ram[0x60008] == 0x0b);   /* the RAM alias is NOT what we read */
	}
	/* #1704: with the composite-write sub-gate OFF (the =0 opt-out; the default
	 * is ON since #1883, so it is disarmed explicitly here rather than relying
	 * on the environment), a composite WRITE to the same attested aperture still
	 * refuses, and refuses before any byte moves. The T8 gate is on for this
	 * check, so it is the SUB-gate doing the refusing, not the absence of
	 * attestation. */
	guest_data_mmu_live_composite_aperture_write_gate_for_test(0);
	uint8_t ap_bytes[32];
	for (unsigned i = 0; i < 16; ++i)
		ap_bytes[i] = static_cast<uint8_t>(0xe0u + i);
	{
		const DataCompositeTransactionResult ap_write =
			guest_data_mmu_execute_composite_live(composite_request(
				0x00060000u, AccessKind::DataWrite, 16, ap_bytes));
		CHECK(ap_write.status == DataTransactionStatus::Rejected);
		CHECK(ap_write.reject == DataRejectCause::BackingUnsupported);
		CHECK(vram[8] == 0xca && vram[12] == 0x11);   /* untouched */
		CHECK(low_ram[0x60000] != 0xe0);
	}
	{
		/* A composite decomposes into one single-byte transaction per byte, so the
		 * admitted 16-byte read adds 16 reads; the refused write adds classifieds
		 * but no writes. */
		uint64_t classified = 0, reads = 0, writes = 0;
		guest_data_mmu_live_host_aperture_counts(&classified, &reads, &writes);
		CHECK(reads == 2 + 16 && writes == 1);
		CHECK(classified >= 3 + 16);
	}
	/* #1704: arm NS_M18_COMPOSITE_APERTURE_WRITES and the SAME composite write
	 * completes, landing every byte in the ATTESTED HOST buffer. The overlapping
	 * low_ram alias must stay untouched -- a commit that fell through to RAM would
	 * "pass" the vram check only if the two buffers were the same object, and they
	 * are not. This is the #1704 stvx case: 16-byte AltiVec vector store into the
	 * framebuffer aperture. */
	{
		guest_data_mmu_live_composite_aperture_write_gate_for_test(1);
		const DataCompositeTransactionResult ap_write =
			guest_data_mmu_execute_composite_live(composite_request(
				0x00060000u, AccessKind::DataWrite, 16, ap_bytes));
		CHECK(ap_write.status == DataTransactionStatus::Completed);
		for (unsigned i = 0; i < 16; ++i)
			CHECK(vram[i] == static_cast<uint8_t>(0xe0u + i));
		/* The RAM alias underneath the aperture is NOT what we wrote. */
		CHECK(low_ram[0x60000] != 0xe0 && low_ram[0x6000f] == 0x04);
		uint64_t classified = 0, reads = 0, writes = 0;
		guest_data_mmu_live_host_aperture_counts(&classified, &reads, &writes);
		/* One `writes` per byte, counted in the executor's commit loop. */
		CHECK(writes == 1 + 16);
		/* Read it back through the composite READ path: the bytes really landed in
		 * the buffer the reader resolves, not merely somewhere. */
		const DataCompositeTransactionResult ap_read =
			guest_data_mmu_execute_composite_live(composite_request(
				0x00060000u, AccessKind::DataRead, 16));
		CHECK(ap_read.status == DataTransactionStatus::Completed);
		for (unsigned i = 0; i < 16; ++i)
			CHECK(ap_read.bytes[i] == static_cast<uint8_t>(0xe0u + i));
	}
	/* #1704 late-resolution regression. The normal aperture write above proves
	 * the happy path, but it cannot reach the ordering defence: every destination
	 * remains resolvable. Here a PTE maps the same EA page to the attested aperture
	 * and the test hook refuses the ninth pre-flight destination resolution.
	 *
	 * Before pre-flight, each of 16 staged bytes classifies, revalidates, and
	 * stages (48 host-span calls), then the complete set revalidates (16): 64.
	 * Eight pre-flight resolutions succeed; call 73 is byte 8's pre-flight
	 * resolution and fails. Thus preparation accepted every byte and the failure
	 * is genuinely in `composite_store_host()` before any R/C CAS or byte store.
	 * This does not model a production geometry change; it pins the ordering
	 * invariant that makes such a clean rejection possible. */
	{
		const uint32_t aperture_ea = ea & ~0xfffu;
		const uint32_t saved_pte0 = load_be32(low_ram + pte_base);
		const uint32_t saved_pte1 = load_be32(low_ram + pte_base + 4);
		const uint32_t aperture_rpn = 0x60u;
		const uint32_t aperture_pte1 = (aperture_rpn << 12) | 2u;
		uint8_t late_bytes[32];
		uint8_t saved_vram[16];
		memset(late_bytes, 0xd6, sizeof(late_bytes));
		memcpy(saved_vram, vram, sizeof(saved_vram));
		memset(vram, 0x5a, 16);

		arch_reset();
		arch_notify_sr(aperture_ea >> 28, vsid);
		arch_notify_sdr1(sdr1);
		arch_notify_msr(0x10u);
		store_be32(low_ram + pte_base,
		           0x80000000u | (vsid << 7) |
		               ((page_index >> 10) & 0x3fu));
		store_be32(low_ram + pte_base + 4, aperture_pte1);
		MMIOApertureHostSpanFailAfterForTest(72u);

		const DataCompositeTransactionResult late =
			guest_data_mmu_execute_composite_live(composite_request(
				aperture_ea, AccessKind::DataWrite, 16, late_bytes));
		CHECK(late.status == DataTransactionStatus::Rejected);
		CHECK(late.reject == DataRejectCause::BackingUnsupported);
		CHECK(MMIOApertureHostSpanCallsForTest() == 73u);
		for (unsigned i = 0; i < 16; ++i)
			CHECK(vram[i] == 0x5a);
		CHECK(load_be32(low_ram + pte_base + 4) == aperture_pte1);

		MMIOApertureHostSpanFailAfterForTest(~0u);
		store_be32(low_ram + pte_base, saved_pte0);
		store_be32(low_ram + pte_base + 4, saved_pte1);
		memcpy(vram, saved_vram, sizeof(saved_vram));
		arch_reset();
		arch_notify_msr(0);
	}
	/* #1704: attestation itself is NOT widened while the sub-gate is armed. A
	 * scalar write straddling the attested edge still refuses, and a composite
	 * write over TRAPPED MMIO still refuses -- the sub-gate only decides whether
	 * an already-attested aperture destination may be a composite write endpoint.
	 * (An edge-straddle has no composite analogue: a composite classifies one
	 * byte at a time, so each byte is wholly inside or wholly outside.) */
	{
		const uint8_t before_fe = vram[0xfe];
		result = guest_data_mmu_execute_live(request(
			0x000600feu, AccessKind::DataWrite, 4, GuestByteOrder::BigEndian,
			0xdeadbeefu));
		CHECK(result.status == DataTransactionStatus::Rejected);
		CHECK(result.reject == DataRejectCause::BackingUnsupported);
		CHECK(vram[0xfe] == before_fe);
		const DataCompositeTransactionResult trapped =
			guest_data_mmu_execute_composite_live(composite_request(
				0x00040000u, AccessKind::DataWrite, 16, ap_bytes));
		CHECK(trapped.status != DataTransactionStatus::Completed);
		CHECK(device.writes == 0);
	}
	/* #1704: disarming the sub-gate under a still-armed T8 gate restores the
	 * refusal exactly -- the widening is inside its own gate, not beside it. */
	{
		guest_data_mmu_live_composite_aperture_write_gate_for_test(0);
		const DataCompositeTransactionResult ap_off =
			guest_data_mmu_execute_composite_live(composite_request(
				0x00060000u, AccessKind::DataWrite, 16, ap_bytes));
		CHECK(ap_off.status == DataTransactionStatus::Rejected);
		CHECK(ap_off.reject == DataRejectCause::BackingUnsupported);
		CHECK(vram[0] == 0xe0);   /* still the previous write, not re-written */
	}
	/* #1704: an ordinary registered-RAM composite write is unaffected by the
	 * sub-gate in either position -- the pre-flight and two-pass commit are not
	 * gated, and must not have changed RAM behaviour. */
	{
		uint8_t ram_bytes[32];
		for (unsigned i = 0; i < 16; ++i)
			ram_bytes[i] = static_cast<uint8_t>(0x50u + i);
		const DataCompositeTransactionResult ram_write =
			guest_data_mmu_execute_composite_live(composite_request(
				0x00050000u, AccessKind::DataWrite, 16, ram_bytes));
		CHECK(ram_write.status == DataTransactionStatus::Completed);
		for (unsigned i = 0; i < 16; ++i)
			CHECK(low_ram[0x50000 + i] == static_cast<uint8_t>(0x50u + i));
	}
	CHECK(device.reads == 0 && device.writes == 0);
	/* Gate off again: the same attested aperture is rejected exactly as before. */
	guest_data_mmu_live_host_aperture_gate_for_test(0);
	result = guest_data_mmu_execute_live(request(
		0x00060008u, AccessKind::DataRead, 4, GuestByteOrder::BigEndian));
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::BackingUnsupported);
	{
		/* #1653: the composite read widening is inside the gate, not beside it. */
		const DataCompositeTransactionResult ap_off =
			guest_data_mmu_execute_composite_live(composite_request(
				0x00060000u, AccessKind::DataRead, 16));
		CHECK(ap_off.status == DataTransactionStatus::Rejected);
		CHECK(ap_off.reject == DataRejectCause::BackingUnsupported);
	}

	/* The operation initially selects slot 1. The MMIO read inserts an otherwise
	 * identical matching PTE in earlier slot 0 without touching the PML register
	 * generation. A PTE0/PTE1 readback of slot 1 alone would forge authority; the
	 * final full walk must observe the precedence change and refuse the seal. */
	memset(low_ram + pte_base, 0, 64);
	const uint32_t pte0_value =
		0x80000000u | (vsid << 7) | ((page_index >> 10) & 0x3fu);
	const uint32_t mmio_pte1 = (0x40u << 12) | 2u;
	store_be32(low_ram + pte_base + 8, pte0_value);
	store_be32(low_ram + pte_base + 12, mmio_pte1);
	device.insert_earlier_pte = true;
	device.earlier_pte = low_ram + pte_base;
	device.earlier_pte0 = pte0_value;
	device.earlier_pte1 = mmio_pte1 | 0x100u;
	arch_reset();
	arch_notify_sr(ea >> 28, vsid);
	arch_notify_sdr1(sdr1);
	arch_notify_msr(0x10u);
	result = guest_data_mmu_execute_live(request(
		ea, AccessKind::DataRead, 4, GuestByteOrder::BigEndian));
	CHECK(device.reads == 1);
	CHECK(result.status == DataTransactionStatus::Fatal);
	CHECK(result.reject == DataRejectCause::RouteChanged);
	CHECK(!result.candidate_present);
	CHECK(!result.witness.authenticated());

	device.insert_earlier_pte = false;
	device.reads = 0;

	arch_reset();
	arch_notify_msr(0);
	composite = guest_data_mmu_execute_composite_live(composite_request(
		0x00040000u, AccessKind::DataRead, 16));
	CHECK(composite.status == DataTransactionStatus::Rejected);
	CHECK(composite.reject == DataRejectCause::BackingUnsupported);
	CHECK(device.reads == 0 && device.writes == 0);
	result = guest_data_mmu_execute_live(request(
		0x00040000u, AccessKind::DataRead, 4, GuestByteOrder::LittleEndian));
	check_completed(result);
	CHECK(result.load_value == 0x44332211u);
	CHECK(device.reads == 1);
	CHECK(result.candidate.common.storage == GuestStorage::Mmio);

	result = guest_data_mmu_execute_live(request(
		0x00040004u, AccessKind::DataWrite, 4,
		GuestByteOrder::LittleEndian, 0xa1b2c3d4u));
	check_completed(result);
	CHECK(device.writes == 1);
	CHECK(device.written == 0xd4c3b2a1u);

	device.mutate_msr = true;
	result = guest_data_mmu_execute_live(request(
		0x00040008u, AccessKind::DataRead, 4, GuestByteOrder::BigEndian));
	CHECK(device.reads == 2);
	CHECK(result.status == DataTransactionStatus::Fatal);
	CHECK(result.reject == DataRejectCause::SnapshotChanged);
	CHECK(!result.candidate_present);
	CHECK(!result.witness.authenticated());

	/* Conversely, a callback that changes the actual CPU snapshot while leaving
	 * PML untouched must also fail after the one observed MMIO read. */
	device.mutate_msr = false;
	device.mutate_cpu = true;
	arch_reset();
	arch_notify_msr(0);
	result = guest_data_mmu_execute_live(request(
		0x0004000cu, AccessKind::DataRead, 4, GuestByteOrder::BigEndian));
	CHECK(device.reads == 3);
	CHECK(result.status == DataTransactionStatus::Fatal);
	CHECK(result.reject == DataRejectCause::SnapshotChanged);
	CHECK(!result.candidate_present);
	CHECK(!result.witness.authenticated());
	device.mutate_cpu = false;

	/* Re-entrant execute entry/exit is authority-changing even if it restores
	 * byte-identical registers and PML. Its opaque scope serial closes that ABA. */
	device.mutate_scope = true;
	arch_reset();
	arch_notify_msr(0);
	result = guest_data_mmu_execute_live(request(
		0x00040010u, AccessKind::DataRead, 4, GuestByteOrder::BigEndian));
	CHECK(device.reads == 4);
	CHECK(result.status == DataTransactionStatus::Fatal);
	CHECK(result.reject == DataRejectCause::SnapshotChanged);
	CHECK(!result.candidate_present);
	CHECK(!result.witness.authenticated());
	device.mutate_scope = false;

	/* A duplicate registration is never silently accepted. It poisons the
	 * authority until teardown performs an explicit reset. */
	CHECK(!guest_data_mmu_live_register_geometry(geometry()));
	CHECK(!guest_data_mmu_live_read_be32_ram_word_now(
		kMainBase + 0x100u, &immediate));
	result = guest_data_mmu_execute_live(request(
		0x120, AccessKind::DataRead, 2, GuestByteOrder::BigEndian));
	CHECK(result.status == DataTransactionStatus::Rejected);
	CHECK(result.reject == DataRejectCause::BackendFailure);
	guest_data_mmu_live_reset_geometry();
	GuestDataMmuPhysicalGeometry overlap = geometry();
	overlap.ram[1].base = 0x00080000u;
	CHECK(!guest_data_mmu_live_register_geometry(overlap));
	CHECK(!guest_data_mmu_live_register_geometry(geometry()));
	guest_data_mmu_live_reset_geometry();
	CHECK(guest_data_mmu_live_register_geometry(geometry()));

	/*
	 * #1170 Task-1a: guest_data_mmu_live_capture_htab_pte_fingerprint() /
	 * guest_data_mmu_live_htab_pte_mapping_changed() (see
	 * guest_data_mmu_live.hpp's HtabPteFingerprint doc comment, design doc
	 * docs/planning/newsheep/2026-09-06-1170-fault-chain-design.md S3/S7).
	 * This exercises the REAL capture function (not hand-built structs)
	 * against a real synthetic HTAB in this fixture's low_ram, through the
	 * exact same paged_mmu_walk_data()/live_read_phys_be32 path a live boot
	 * uses -- the closest a non-booting test can come to design doc S7's
	 * "verified against a real nested-fault-then-retry boot trace" bar (a
	 * genuine VM-on boot reaching this condition is gated on #1151, per the
	 * design doc's own closed Task-1.0-replacement finding: VM-off never
	 * faults on a page whose PTE was never installed in a way this fixture
	 * cannot equally reproduce with real PTE bytes and a real HTAB walk).
	 */
	{
		static const uint32_t fp_ea = 0x10014120u;
		static const uint32_t fp_vsid = 0x00654321u;
		static const uint32_t fp_sdr1 = 0x00080000u;
		static const uint32_t fp_rpn = 0x00010004u;
		const uint32_t fp_page_index = (fp_ea >> 12) & 0xffffu;
		const uint32_t fp_pte_base = pteg_base(fp_vsid, fp_page_index, fp_sdr1);

		/* No PTE installed yet: a real HTAB slot exists (this fixture's
		 * low_ram), but its bytes are zero -- V=0, a genuine miss, not a
		 * fabricated one. */
		memset(low_ram + fp_pte_base, 0, 8);
		arch_reset();
		arch_notify_sr(fp_ea >> 28, fp_vsid);
		arch_notify_sdr1(fp_sdr1);
		arch_notify_msr(0x10u);

		HtabPteFingerprint fp_before;
		CHECK(guest_data_mmu_live_capture_htab_pte_fingerprint(
			fp_ea, /*write_access=*/false, &fp_before));
		CHECK(fp_before.valid);
		CHECK(fp_before.status == PAGED_MMU_DATA_TRANSLATION_MISS);
		CHECK(fp_before.pte_slot == 0xffu);

		/* "Retry without guest mapping production": re-capturing against the
		 * SAME still-unmapped HTAB slot must compare as unchanged -- this is
		 * design doc S3's exact stop signal, reproduced with a second real
		 * walk against the same real (still all-zero) HTAB bytes. */
		HtabPteFingerprint fp_retry_no_production;
		CHECK(guest_data_mmu_live_capture_htab_pte_fingerprint(
			fp_ea, /*write_access=*/false, &fp_retry_no_production));
		CHECK(guest_data_mmu_live_htab_pte_mapping_changed(
			fp_before, fp_retry_no_production) ==
			FingerprintComparisonResult::Unchanged);

		/* Now perform the guest-mapping-production step a real PutPTE would:
		 * install a valid, real PTE in the same HTAB slot this fixture's own
		 * paged_mmu_walk_data() call will consult. */
		store_be32(low_ram + fp_pte_base,
		           0x80000000u | (fp_vsid << 7) | ((fp_page_index >> 10) & 0x3fu));
		store_be32(low_ram + fp_pte_base + 4, (fp_rpn << 12) | 2u);

		HtabPteFingerprint fp_after;
		CHECK(guest_data_mmu_live_capture_htab_pte_fingerprint(
			fp_ea, /*write_access=*/false, &fp_after));
		CHECK(fp_after.valid);
		CHECK(fp_after.status == PAGED_MMU_DATA_RESOLVED_PTE);
		CHECK(fp_after.pte_slot != 0xffu);
		CHECK(fp_after.pte0_address == fp_pte_base);
		CHECK(fp_after.pte1_address == fp_pte_base + 4u);
		CHECK(fp_after.pte1 == ((fp_rpn << 12) | 2u));

		/* The primitive's whole purpose: this transition (miss -> a real,
		 * freshly-installed PTE) MUST report Changed. */
		CHECK(guest_data_mmu_live_htab_pte_mapping_changed(fp_before, fp_after) ==
			FingerprintComparisonResult::Changed);

		/* And a second observation of that same now-resolved PTE (a
		 * legitimate nested retry against a mapping that already resolved)
		 * must report Unchanged, not a false "still changing" signal. */
		HtabPteFingerprint fp_after_again;
		CHECK(guest_data_mmu_live_capture_htab_pte_fingerprint(
			fp_ea, /*write_access=*/false, &fp_after_again));
		CHECK(guest_data_mmu_live_htab_pte_mapping_changed(fp_after, fp_after_again) ==
			FingerprintComparisonResult::Unchanged);

		/* Off the CPU thread (capture_cpu_snapshot fails): the fingerprint
		 * itself must report failure, never a fabricated miss/resolve. */
		test_cpu_snapshot_available = false;
		HtabPteFingerprint fp_uncapturable;
		CHECK(!guest_data_mmu_live_capture_htab_pte_fingerprint(
			fp_ea, false, &fp_uncapturable));
		CHECK(!fp_uncapturable.valid);
		test_cpu_snapshot_available = true;
	}

	/*
	 * BLOCK-verdict fix (independent architecture review, 2026-09-06): a
	 * walk that fails on its OWN terms (PAGED_MMU_DATA_BACKEND_FAILURE --
	 * the CPU snapshot capture succeeds, but paged_mmu_walk_data()'s own
	 * physical read cannot be serviced, e.g. the computed HTAB slot lands
	 * outside every registered RAM extent) used to still set `valid = true`
	 * unconditionally, making this indistinguishable from a genuine
	 * TranslationMiss once compared by
	 * guest_data_mmu_live_htab_pte_mapping_changed() -- the exact gap the
	 * fix above closes. This reproduces that failure mode directly (not
	 * via the CPU-snapshot-unavailable path already covered above) and
	 * confirms both `valid` and the fail-closed comparison now report it
	 * honestly.
	 */
	{
		static const uint32_t bf_ea = 0x20000000u;
		static const uint32_t bf_vsid = 0x00001111u;
		/* htaborg=0x00500000 places every PTEG this SDR1/VSID/EA combination
		 * can select in [0x500000, 0x50ffc0] -- outside both registered RAM
		 * extents ([0, kLowSize) and [kMainBase, kMainBase+kMainSize)), so
		 * ram_extent_for_span() inside live_read_phys_be32() fails and
		 * paged_mmu_walk_data() reports PAGED_MMU_DATA_BACKEND_FAILURE. */
		static const uint32_t bf_sdr1 = 0x00500000u;
		arch_reset();
		arch_notify_sr(bf_ea >> 28, bf_vsid);
		arch_notify_sdr1(bf_sdr1);
		arch_notify_msr(0x10u);

		HtabPteFingerprint fp_backend_failure;
		CHECK(guest_data_mmu_live_capture_htab_pte_fingerprint(
			bf_ea, /*write_access=*/false, &fp_backend_failure));
		CHECK(fp_backend_failure.status == PAGED_MMU_DATA_BACKEND_FAILURE);
		CHECK(!fp_backend_failure.valid);

		/* Fail-closed rule: a pair including an invalid (walk-failed)
		 * fingerprint must report IndeterminateFailure, never Unchanged
		 * (silently manufacturing "this is fine") and never Changed either
		 * (silently manufacturing "this is a real, verified change") -- an
		 * unverifiable comparison must be reported as exactly that, not
		 * folded into either real verdict (design doc S3/S4; BLOCK-verdict
		 * fix, independent architecture review follow-up, 2026-09-06). */
		HtabPteFingerprint fp_backend_failure_again;
		CHECK(guest_data_mmu_live_capture_htab_pte_fingerprint(
			bf_ea, /*write_access=*/false, &fp_backend_failure_again));
		CHECK(!fp_backend_failure_again.valid);
		CHECK(guest_data_mmu_live_htab_pte_mapping_changed(
			fp_backend_failure, fp_backend_failure_again) ==
			FingerprintComparisonResult::IndeterminateFailure);
	}

	/*
	 * Point 5 (independent architecture review follow-up, 2026-09-06): the
	 * low-level fingerprint-comparison primitive reporting
	 * IndeterminateFailure honestly (proven above) is necessary but not
	 * sufficient -- the actual bug Codex's follow-up pass flagged was that
	 * NsNkCopyAccessRetryRequiresStop() (ns_nk_copy_access.h), the REAL
	 * caller wired into on_rfi()'s stop decision, could not previously tell
	 * an IndeterminateFailure apart from a genuine Changed result (both fed
	 * in as the same `mapping_changed=true`) and so never stopped on it.
	 * This exercises that actual caller, not just the primitive underneath
	 * it, end to end: an IndeterminateFailure classification must make
	 * NsNkCopyAccessRetryRequiresStop() return true (stop), exactly like an
	 * Unchanged classification does, while a real Changed classification
	 * must not.
	 */
	{
		CHECK(NsNkCopyAccessRetryRequiresStop(
			NsNkFingerprintComparison::IndeterminateFailure));
		CHECK(NsNkCopyAccessRetryRequiresStop(NsNkFingerprintComparison::Unchanged));
		CHECK(!NsNkCopyAccessRetryRequiresStop(NsNkFingerprintComparison::Changed, true, true, true));
	}

	/* C2 exercises the real non-installing query with Ks0/Kp1/PP0. Every
	 * setup write precedes the query; no PTE/CPU mutation rescues its answer. */
	{
		arch_reset();
		memset(low_ram, 0, sizeof(low_ram));
		const uint32_t c2ea = 0x20012130u, vsid = 0x12345u, sdr1 = 0x80000u;
		const uint32_t page = (c2ea >> 12) & 0xffffu;
		const uint32_t slot = pteg_base(vsid, page, sdr1);
		store_be32(low_ram + slot, 0x80000000u | (vsid << 7) | (page >> 10));
		store_be32(low_ram + slot + 4, kMainBase);
		arch_notify_sr(c2ea >> 28, vsid | 0x20000000u);
		arch_notify_sdr1(sdr1);
		arch_notify_msr(0x4010u);
		const auto owner = test_cpu_snapshot.owner_cookie;
		for (bool write : {false, true}) {
			CHECK(guest_data_mmu_live_proposed_access(c2ea, 16, write, 0x4010u, owner) == ProposedAccessStatus::Denied);
			CHECK(guest_data_mmu_live_proposed_access(c2ea, 16, write, 0x10u, owner) == ProposedAccessStatus::Permitted);
			CHECK(load_be32(low_ram + slot + 4) == kMainBase);
			CHECK(test_cpu_snapshot.state.msr == 0x4010u);
		}
		// A real changed fingerprint still cannot authorize a denied store.
		store_be32(low_ram + slot + 4, kMainBase | 3u);
		CHECK(guest_data_mmu_live_proposed_access(c2ea, 16, true, 0x4010u, owner) == ProposedAccessStatus::Denied);
		CHECK(guest_data_mmu_live_proposed_access(c2ea, 16, false, 0x4010u, owner) == ProposedAccessStatus::Permitted);
		CHECK(guest_data_mmu_live_proposed_access(c2ea, 16, false, 0x4010u, owner + 1) == ProposedAccessStatus::StateChanged);
		test_cpu_snapshot.state.sr[2] ^= 1;
		CHECK(guest_data_mmu_live_proposed_access(c2ea, 16, false, 0x10u, owner) == ProposedAccessStatus::StateChanged);
		test_cpu_snapshot.state.sr[2] ^= 1;
		c2_capture_count = 0; c2_drift_capture = 2;
		CHECK(guest_data_mmu_live_proposed_access(c2ea, 16, false, 0x10u, owner) == ProposedAccessStatus::StateChanged);
		c2_drift_capture = 0;
		arch_notify_sdr1(0x500000u);
		CHECK(guest_data_mmu_live_proposed_access(c2ea, 16, true, 0x10u, owner) == ProposedAccessStatus::Unavailable);
		test_cpu_snapshot_available = false;
		CHECK(guest_data_mmu_live_proposed_access(c2ea, 16, true, 0x10u, owner) == ProposedAccessStatus::Unavailable);
		test_cpu_snapshot_available = true;
		for (bool write : {false, true}) {
			CHECK(guest_data_mmu_live_proposed_access(kMainBase + kMainSize - 8, 8, write, 0, owner) == ProposedAccessStatus::Permitted);
			CHECK(guest_data_mmu_live_proposed_access(kMainBase + kMainSize - 8, 16, write, 0, owner) == ProposedAccessStatus::UnsupportedBacking);
		}
		CHECK(guest_data_mmu_live_proposed_access(c2ea, 0, true, 0x10u, owner) == ProposedAccessStatus::Invalid);
	}

	/* 32-bit EA wrap across 0xffffffff -> 0x00000000: default callers keep
	 * AddressOverflow; wrap_32bit callers commit atomically across SR[15]->SR[0]
	 * or fault cleanly with zero partial byte/PTE side effects. */
	{
		arch_reset();
		memset(low_ram, 0, sizeof(low_ram));
		memset(main_ram, 0, sizeof(main_ram));
		static const uint32_t sdr1 = 0x00080000u;
		static const uint32_t ea = 0xfffffffeu;
		static const uint32_t vsid_hi = 0x00150001u;
		static const uint32_t vsid_lo = 0x00000002u;
		static const uint32_t page_hi = 0xffffu;
		static const uint32_t page_lo = 0x0000u;
		static const uint32_t rpn_hi = kMainBase >> 12;
		static const uint32_t rpn_lo = (kMainBase + 0x1000u) >> 12;
		const uint32_t pte_hi = pteg_base(vsid_hi, page_hi, sdr1);
		const uint32_t pte_lo = pteg_base(vsid_lo, page_lo, sdr1);
		assert(pte_hi != pte_lo);
		store_be32(low_ram + pte_hi,
		           0x80000000u | (vsid_hi << 7) | ((page_hi >> 10) & 0x3fu));
		store_be32(low_ram + pte_hi + 4, (rpn_hi << 12) | 2u);
		store_be32(low_ram + pte_lo,
		           0x80000000u | (vsid_lo << 7) | ((page_lo >> 10) & 0x3fu));
		store_be32(low_ram + pte_lo + 4, (rpn_lo << 12) | 2u);
		arch_notify_sr(15u, vsid_hi);
		arch_notify_sr(0u, vsid_lo);
		arch_notify_sdr1(sdr1);
		arch_notify_msr(0x10u);

		const uint8_t init_bytes[4] = {0x11u, 0x22u, 0x33u, 0x44u};
		DataCompositeTransactionResult no_wrap =
			guest_data_mmu_execute_composite_live(
				composite_request(ea, AccessKind::DataWrite, 4, init_bytes));
		CHECK(no_wrap.status == DataTransactionStatus::Rejected);
		CHECK(no_wrap.reject == DataRejectCause::AddressOverflow);

		DataCompositeAccessRequest wrap_write =
			composite_request(ea, AccessKind::DataWrite, 4, init_bytes);
		wrap_write.wrap_32bit = true;
		DataCompositeTransactionResult wrapped =
			guest_data_mmu_execute_composite_live(wrap_write);
		CHECK(wrapped.status == DataTransactionStatus::Completed);
		CHECK(main_ram[0x0ffeu] == 0x11u && main_ram[0x0fffu] == 0x22u);
		CHECK(main_ram[0x1000u] == 0x33u && main_ram[0x1001u] == 0x44u);

		DataCompositeAccessRequest wrap_read =
			composite_request(ea, AccessKind::DataRead, 4);
		wrap_read.wrap_32bit = true;
		wrapped = guest_data_mmu_execute_composite_live(wrap_read);
		CHECK(wrapped.status == DataTransactionStatus::Completed);
		for (unsigned i = 0; i < 4; ++i)
			CHECK(wrapped.bytes[i] == init_bytes[i]);

		/* Tail page unmapped: reset high-page PTE R/C to 0, ensure fault on
		 * 0x00000000 leaves high-page memory and R/C bits untouched. */
		store_be32(low_ram + pte_hi + 4, (rpn_hi << 12) | 2u);
		store_be32(low_ram + pte_lo, 0u);
		store_be32(low_ram + pte_lo + 4, 0u);
		const uint8_t fault_bytes[4] = {0xaau, 0xbbu, 0xccu, 0xddu};
		wrap_write = composite_request(ea, AccessKind::DataWrite, 4, fault_bytes);
		wrap_write.wrap_32bit = true;
		wrapped = guest_data_mmu_execute_composite_live(wrap_write);
		CHECK(wrapped.status == DataTransactionStatus::ArchitecturalFault);
		CHECK(wrapped.fault_result.dar == 0x00000000u);
		CHECK(wrapped.fault_result.store_fault);
		CHECK(main_ram[0x0ffeu] == 0x11u && main_ram[0x0fffu] == 0x22u);
		CHECK(load_be32(low_ram + pte_hi + 4) == ((rpn_hi << 12) | 2u));

		/* Head page unmapped, tail page mapped with R/C=0: fault on 0xfffffffe
		 * leaves tail-page memory and R/C bits untouched. */
		store_be32(low_ram + pte_hi, 0u);
		store_be32(low_ram + pte_hi + 4, 0u);
		store_be32(low_ram + pte_lo,
		           0x80000000u | (vsid_lo << 7) | ((page_lo >> 10) & 0x3fu));
		store_be32(low_ram + pte_lo + 4, (rpn_lo << 12) | 2u);
		wrap_write = composite_request(ea, AccessKind::DataWrite, 4, fault_bytes);
		wrap_write.wrap_32bit = true;
		wrapped = guest_data_mmu_execute_composite_live(wrap_write);
		CHECK(wrapped.status == DataTransactionStatus::ArchitecturalFault);
		CHECK(wrapped.fault_result.dar == 0xfffffffeu);
		CHECK(wrapped.fault_result.store_fault);
		CHECK(main_ram[0x1000u] == 0x33u && main_ram[0x1001u] == 0x44u);
		CHECK(load_be32(low_ram + pte_lo + 4) == ((rpn_lo << 12) | 2u));
	}
	guest_data_mmu_live_reset_geometry();

	printf("test_guest_data_mmu_live: PASS (%u checks)\n", n_pass);
	return 0;
}
