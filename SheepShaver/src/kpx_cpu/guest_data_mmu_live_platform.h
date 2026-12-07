/*
 * Private platform contract for live guest-MMU CPU and physical authority.
 *
 * Physical coordinates are not inferred from RAMBase. NewWorld has a distinct
 * low-physical mapping plus the main RAM mapping, so platform initialization
 * registers the extents it actually acquired. This header is intentionally not
 * part of the public request API.
 */
#ifndef GUEST_DATA_MMU_LIVE_PLATFORM_H
#define GUEST_DATA_MMU_LIVE_PLATFORM_H

#include <stdint.h>
#include "paged_mmu.h"

namespace newsheep {
namespace nkdr {
namespace internal {

struct GuestDataMmuPhysicalExtent {
	GuestDataMmuPhysicalExtent()
		: present(false), base(0), size(0), host_base(0) {}
	GuestDataMmuPhysicalExtent(uint32_t base_, uint32_t size_,
	                           uintptr_t host_base_)
		: present(true), base(base_), size(size_), host_base(host_base_) {}
	bool present;
	uint32_t base;
	uint32_t size;
	uintptr_t host_base;
};

struct GuestDataMmuPhysicalGeometry {
	GuestDataMmuPhysicalGeometry() : ram_count(0), rom() {}
	GuestDataMmuPhysicalExtent ram[2];
	uint8_t ram_count;
	GuestDataMmuPhysicalExtent rom;
};

class GuestDataMmuWritableRamSpanReceipt;
class GuestDataMmuBe32RamWordReceipt;
class GuestDataMmuReadableMemorySpanReceipt;

/* DSI preflight currently needs at most 0xa0 bytes. Keep receipt admission
 * within one guest page so exact MMIO/aperture ownership checks stay bounded
 * even when an internal caller passes an adversarial uint32 length. */
static const uint32_t kGuestDataMmuWritableRamSpanMax = 0x1000u;

/* #1151 BC - NS_GDM_SPAN_ONCE, NewWorld-default-ON since the four-gate #1151
 * graduation (docs/newworld-boot/I1151-GATES-COMBINED.md); `=0` opts out.
 * Collapses the repeated
 * MMIO-ownership queries this file issues for one span inside a single
 * receipt operation.  Exported so the instruction lanes can drop their own
 * back-to-back revalidations under the same switch. */
bool guest_data_mmu_live_span_once_enabled(void);
uint64_t guest_data_mmu_live_span_query_count(void);

bool guest_data_mmu_live_capture_writable_ram_span(
	uint32_t pa, uint32_t length,
	GuestDataMmuWritableRamSpanReceipt *out_receipt);
bool guest_data_mmu_live_writable_ram_span_current(
	const GuestDataMmuWritableRamSpanReceipt *receipt);
bool guest_data_mmu_live_capture_be32_ram_word(
	uint32_t pa, GuestDataMmuBe32RamWordReceipt *out_receipt);
bool guest_data_mmu_live_be32_ram_word_current(
	const GuestDataMmuBe32RamWordReceipt *receipt);
/* Immediate PTE-walk read only. No receipt or host pointer escapes the call. */
bool guest_data_mmu_live_read_be32_ram_word_now(uint32_t pa,
	uint32_t *out_value);

enum class GuestDataMmuMemoryKind : uint8_t {
	Invalid = 0,
	Ram,
	Rom
};

enum class GuestDataMmuMemorySpanStatus : uint8_t {
	Resolved = 0,
	Unsupported,
	Failure
};

enum class GuestDataMmuBe32RamCasStatus : uint8_t {
	Exchanged = 0,
	Mismatch,
	Failure
};

/* Private instruction-fetch backing capabilities.  Classification can mint
 * only a registered RAM/ROM span; trapped MMIO and the wider MMIO aperture are
 * categorically rejected.  The read consumes the sealed span and returns one
 * logical guest-big-endian word without exposing its host address. */
GuestDataMmuMemorySpanStatus guest_data_mmu_live_capture_readable_memory_span(
	uint32_t pa, uint32_t length,
	GuestDataMmuReadableMemorySpanReceipt *out_receipt);
bool guest_data_mmu_live_readable_memory_span_current(
	const GuestDataMmuReadableMemorySpanReceipt *receipt);
bool guest_data_mmu_live_read_be32_memory_span(
	const GuestDataMmuReadableMemorySpanReceipt *receipt,
	uint32_t *out_value);
/* #2163: Contiguous physical span verification and batch opcode checking.
 * Checks that the sealed readable span is current around the loads and that
 * every 32-bit word in the span matches the corresponding expected opcode.
 * Host pointers never escape guest_data_mmu_live.cpp. */
bool guest_data_mmu_live_verify_readable_span_words(
	const GuestDataMmuReadableMemorySpanReceipt *receipt,
	const uint32_t *expected_opcodes,
	uint32_t count);
GuestDataMmuBe32RamCasStatus guest_data_mmu_live_compare_exchange_be32_ram_word(
	uint32_t pa, uint32_t expected, uint32_t desired,
	uint32_t *out_observed);

/* Private geometry capabilities for exception-delivery preflight.  They carry
 * guest coordinates only: no caller-supplied reader and no host pointer can be
 * retained or recovered.  Constructors are sealed so a default value is an
 * invalid output placeholder, while an authentic receipt remains cheaply
 * copyable across the bounded preflight/commit interval. */
class GuestDataMmuWritableRamSpanReceipt {
public:
	GuestDataMmuWritableRamSpanReceipt()
		: pa_(0), length_(0), extent_identity_(0), geometry_generation_(0),
		  seal_(0) {}

	uint32_t pa() const { return pa_; }
	uint32_t length() const { return length_; }

private:
	GuestDataMmuWritableRamSpanReceipt(
		uint32_t pa, uint32_t length, uint8_t extent_identity,
		uint64_t geometry_generation, uint64_t seal)
		: pa_(pa), length_(length), extent_identity_(extent_identity),
		  geometry_generation_(geometry_generation), seal_(seal) {}

	friend bool guest_data_mmu_live_capture_writable_ram_span(
		uint32_t, uint32_t, GuestDataMmuWritableRamSpanReceipt *);
	friend bool guest_data_mmu_live_writable_ram_span_current(
		const GuestDataMmuWritableRamSpanReceipt *);
	friend bool guest_data_mmu_live_capture_be32_ram_word(
		uint32_t, GuestDataMmuBe32RamWordReceipt *);
	friend bool guest_data_mmu_live_be32_ram_word_current(
		const GuestDataMmuBe32RamWordReceipt *);

	uint32_t pa_;
	uint32_t length_;
	uint8_t extent_identity_;
	uint64_t geometry_generation_;
	uint64_t seal_;
};

class GuestDataMmuBe32RamWordReceipt {
public:
	GuestDataMmuBe32RamWordReceipt()
		: pa_(0), value_(0), span_(), seal_(0) {}

	uint32_t pa() const { return pa_; }
	uint32_t value() const { return value_; }
	const GuestDataMmuWritableRamSpanReceipt &span() const { return span_; }

private:
	GuestDataMmuBe32RamWordReceipt(
		uint32_t pa, uint32_t value,
		const GuestDataMmuWritableRamSpanReceipt &span, uint64_t seal)
		: pa_(pa), value_(value), span_(span), seal_(seal) {}

	friend bool guest_data_mmu_live_capture_be32_ram_word(
		uint32_t, GuestDataMmuBe32RamWordReceipt *);
	friend bool guest_data_mmu_live_be32_ram_word_current(
		const GuestDataMmuBe32RamWordReceipt *);

	uint32_t pa_;
	uint32_t value_;
	GuestDataMmuWritableRamSpanReceipt span_;
	uint64_t seal_;
};

class GuestDataMmuReadableMemorySpanReceipt {
public:
	GuestDataMmuReadableMemorySpanReceipt()
		: pa_(0), length_(0), kind_(GuestDataMmuMemoryKind::Invalid),
		  extent_identity_(0), geometry_generation_(0), seal_(0) {}

	uint32_t pa() const { return pa_; }
	uint32_t length() const { return length_; }
	GuestDataMmuMemoryKind kind() const { return kind_; }
	// Observation of this already-captured fetch only, not task ownership or
	// new execution authority. In particular the seal remains private.
	uint8_t extent_identity() const { return extent_identity_; }
	uint64_t geometry_generation() const { return geometry_generation_; }

private:
	GuestDataMmuReadableMemorySpanReceipt(
		uint32_t pa, uint32_t length, GuestDataMmuMemoryKind kind,
		uint8_t extent_identity, uint64_t geometry_generation, uint64_t seal)
		: pa_(pa), length_(length), kind_(kind),
		  extent_identity_(extent_identity),
		  geometry_generation_(geometry_generation), seal_(seal) {}

	friend GuestDataMmuMemorySpanStatus
	guest_data_mmu_live_capture_readable_memory_span(
		uint32_t, uint32_t, GuestDataMmuReadableMemorySpanReceipt *);
	friend bool guest_data_mmu_live_readable_memory_span_current(
		const GuestDataMmuReadableMemorySpanReceipt *);
	friend bool guest_data_mmu_live_read_be32_memory_span(
		const GuestDataMmuReadableMemorySpanReceipt *, uint32_t *);
	friend bool guest_data_mmu_live_verify_readable_span_words(
		const GuestDataMmuReadableMemorySpanReceipt *,
		const uint32_t *, uint32_t);

	uint32_t pa_;
	uint32_t length_;
	GuestDataMmuMemoryKind kind_;
	uint8_t extent_identity_;
	uint64_t geometry_generation_;
	uint64_t seal_;
};

/* Private, non-installable CPU execution authority.  The live facade is linked
 * to this provider in production; standalone tests provide their own definition.
 * owner_cookie and scope_serial are opaque freshness evidence only.  A nested
 * execute() entry/exit changes the serial even when it restores identical
 * registers, so a capture cannot silently survive re-entrant guest execution. */
struct GuestDataMmuCpuSnapshot {
	GuestDataMmuCpuSnapshot()
		: state(), sprg0(0), sprg3(0), gpr1(0), link_register(0), pc(0),
		  owner_cookie(0), scope_serial(0) {}

	/* Exact exception-delivery freshness subset. Translation state remains in
	 * `state`; these named scalars deliberately avoid copying a CPU layout or
	 * exposing a general register array. */
	bool same_exception_delivery_state(
		const GuestDataMmuCpuSnapshot &other) const
	{
		return state.sdr1 == other.state.sdr1 &&
		       state.msr == other.state.msr &&
		       sprg0 == other.sprg0 && sprg3 == other.sprg3 &&
		       gpr1 == other.gpr1 && link_register == other.link_register &&
		       pc == other.pc && owner_cookie == other.owner_cookie &&
		       scope_serial == other.scope_serial;
	}

	paged_mmu_arch_state_t state;
	uint32_t sprg0;
	uint32_t sprg3;
	uint32_t gpr1;
	uint32_t link_register;
	uint32_t pc;
	uintptr_t owner_cookie;
	uint64_t scope_serial;
};

bool guest_data_mmu_live_capture_cpu_snapshot(
	GuestDataMmuCpuSnapshot *out_snapshot);
/* Observation-only identity check; never dereferences the supplied pointer. */
bool guest_data_mmu_live_matches_registers(const void *registers,
	uintptr_t expected_owner, uint64_t expected_scope);

/* Init thread only, before CPU execution. A second registration without the
 * matching teardown reset poisons the authority and fails closed. */
bool guest_data_mmu_live_register_geometry(
	const GuestDataMmuPhysicalGeometry &geometry);

/* Teardown only, after CPU execution has stopped and before mappings vanish. */
void guest_data_mmu_live_reset_geometry(void);

} // namespace internal
} // namespace nkdr
} // namespace newsheep

#endif /* GUEST_DATA_MMU_LIVE_PLATFORM_H */
