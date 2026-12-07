/*
 *  checkload_xlate_staging.h - CheckLoad XLATE staging transaction & ROM identity
 *
 *  Addresses GitHub issue #2938:
 *    1. Deferred hybrid-install publication: when a resource payload is staged
 *       into a temporary host buffer (because its guest pages map to
 *       non-adjacent physical frames under NS_M18_XLATE), ptch-420 hybrid
 *       installation must not publish its NSVMHybridInstall token or receipt
 *       until after copy-back to guest memory succeeds.  If copy-back fails or
 *       is refused, no install token or receipt is published and the pending
 *       attempt is rolled back (abandoned).  Un-staged direct guest resources
 *       preserve immediate publication.
 *    2. Guest ROM-range identity: when a resource is staged into a host vector,
 *       CheckLoad's ROM-range guard classifies the resource by its original
 *       guest address/span against [ROMBase, ROMBase + ROM_SIZE) rather than by
 *       the temporary host staging buffer's pointer.  Un-staged direct pointers
 *       retain the direct host-ROM check alongside guest-span classification.
 */
#ifndef CHECKLOAD_XLATE_STAGING_H
#define CHECKLOAD_XLATE_STAGING_H

#include <cstddef>
#include <cstdint>
#include <vector>

#include "vm_hybrid_install.h"

// True when the guest byte span [guest_ea, guest_ea + span_len) intersects
// [rom_base_guest, rom_base_guest + rom_size). A zero-length resource tests
// its 1-byte base address (matching ns_check_load_resolve's `size ? size : 1`).
inline bool checkload_guest_span_in_rom(uint32_t guest_ea, uint32_t size,
                                        uint32_t rom_base_guest,
                                        uint32_t rom_size)
{
	if (rom_size == 0)
		return false;
	const uint64_t span_len = (size != 0) ? static_cast<uint64_t>(size) : 1ULL;
	const uint64_t ea_start = static_cast<uint64_t>(guest_ea);
	const uint64_t ea_end = ea_start + span_len;
	const uint64_t rom_start = static_cast<uint64_t>(rom_base_guest);
	const uint64_t rom_end = rom_start + static_cast<uint64_t>(rom_size);
	return ea_start < rom_end && ea_end > rom_start;
}

// Direct (un-staged) host-pointer ROM guard: true when [p, p + span_len)
// intersects [rom_base_host, rom_base_host + rom_size). A zero-length payload
// tests its 1-byte base address (consistent with checkload_guest_span_in_rom).
// Subtraction-based bounds avoid uintptr_t addition overflow.
inline bool checkload_host_ptr_in_rom(const void *p, uint32_t payload_size,
                                      const void *rom_base_host,
                                      uint32_t rom_size)
{
	if (p == NULL || rom_base_host == NULL || rom_size == 0)
		return false;
	const uintptr_t addr = reinterpret_cast<uintptr_t>(p);
	const uintptr_t lo = reinterpret_cast<uintptr_t>(rom_base_host);
	const uintptr_t rom_bytes = static_cast<uintptr_t>(rom_size);
	const uintptr_t span_len =
		(payload_size != 0) ? static_cast<uintptr_t>(payload_size) : 1u;
	if (addr >= lo)
		return (addr - lo) < rom_bytes;
	return (lo - addr) < span_len;
}

// Execute the NSVMHybridInstall transition and notify receipt_fn with the
// captured before-state and before-token.
template <typename ReceiptFn>
inline void checkload_publish_hybrid_install(NSVMHybridInstall &install,
                                             int16_t id, uint64_t attempt,
                                             ReceiptFn receipt_fn)
{
	const unsigned before = install.state();
	const uint64_t old_token = install.token();
	install.installed(attempt);
	receipt_fn(id, attempt, before, old_token);
}

struct CheckLoadDeferredHybridInstall {
	bool pending;
	int16_t id;
	uint64_t attempt;

	CheckLoadDeferredHybridInstall() : pending(false), id(0), attempt(0) {}
	void clear()
	{
		pending = false;
		id = 0;
		attempt = 0;
	}
};

class CheckLoadXlateStage {
	std::vector<uint8_t> buf_;
	uint32_t guest_ea_;
	uint32_t size_;
	bool live_;
	bool guest_in_rom_;
	CheckLoadDeferredHybridInstall deferred_hybrid_;

public:
	CheckLoadXlateStage()
		: guest_ea_(0), size_(0), live_(false), guest_in_rom_(false) {}

	bool live() const { return live_; }
	uint32_t guest_ea() const { return guest_ea_; }
	uint32_t size() const { return size_; }
	bool guest_in_rom() const { return live_ && guest_in_rom_; }
	bool has_deferred_hybrid() const { return deferred_hybrid_.pending; }
	const CheckLoadDeferredHybridInstall &deferred_hybrid() const
	{
		return deferred_hybrid_;
	}
	uint8_t *data() { return buf_.empty() ? NULL : &buf_[0]; }
	const uint8_t *data() const { return buf_.empty() ? NULL : &buf_[0]; }

	bool owns_pointer(const void *ptr) const
	{
		if (!live_ || buf_.empty() || ptr == NULL)
			return false;
		const uintptr_t p = reinterpret_cast<uintptr_t>(ptr);
		const uintptr_t base = reinterpret_cast<uintptr_t>(&buf_[0]);
		const uintptr_t end = base + buf_.size();
		return p >= base && p < end;
	}

	// Translate a pointer into the active staging buffer back to its guest
	// logical address; returns false if ptr is outside the active stage.
	bool host_to_guest_ea(const void *ptr, uint32_t *out_ea) const
	{
		if (!owns_pointer(ptr))
			return false;
		const uintptr_t off =
			reinterpret_cast<uintptr_t>(ptr) - reinterpret_cast<uintptr_t>(&buf_[0]);
		if (out_ea != NULL)
			*out_ea = guest_ea_ + static_cast<uint32_t>(off);
		return true;
	}

	// Classify whether `payload_host` targets guest ROM.
	// - When `payload_host` lies inside the active staging buffer, evaluate
	//   strictly by guest identity (staged guest span / guest_in_rom_ flag
	//   against [rom_base_guest, rom_base_guest + rom_size)), never by the
	//   temporary host staging vector's pointer address.
	// - When `payload_host` is un-staged (direct guest memory), check both the
	//   direct host span against [rom_base_host, rom_base_host + rom_size) and
	//   resource_ea against [rom_base_guest, rom_base_guest + rom_size).
	bool payload_in_rom(const void *payload_host, uint32_t payload_size,
	                    uint32_t resource_ea, bool has_resource_ea,
	                    uint32_t rom_base_guest, const void *rom_base_host,
	                    uint32_t rom_size) const
	{
		if (owns_pointer(payload_host)) {
			if (guest_in_rom_)
				return true;
			if (checkload_guest_span_in_rom(guest_ea_, size_, rom_base_guest, rom_size))
				return true;
			if (has_resource_ea &&
			    checkload_guest_span_in_rom(resource_ea, payload_size, rom_base_guest, rom_size))
				return true;
			return false;
		}
		if (checkload_host_ptr_in_rom(payload_host, payload_size, rom_base_host, rom_size))
			return true;
		if (has_resource_ea &&
		    checkload_guest_span_in_rom(resource_ea, payload_size, rom_base_guest, rom_size))
			return true;
		return false;
	}

	// Full reset of staging and deferred hybrid state without invoking
	// abandon_fn (used on VM hybrid install reset).
	void reset()
	{
		live_ = false;
		guest_ea_ = 0;
		size_ = 0;
		guest_in_rom_ = false;
		deferred_hybrid_.clear();
		buf_.clear();
	}

	// Discard any active staged payload without copying back to guest memory.
	// Rolls back any deferred hybrid install attempt via abandon_fn.
	template <typename AbandonFn>
	void discard(AbandonFn abandon_fn)
	{
		const CheckLoadDeferredHybridInstall deferred = deferred_hybrid_;
		live_ = false;
		guest_ea_ = 0;
		size_ = 0;
		guest_in_rom_ = false;
		deferred_hybrid_.clear();
		buf_.clear();
		if (deferred.pending)
			abandon_fn(deferred.attempt);
	}

	// Copy [ea, ea + size) into the staging buffer using copy_in_fn(dst, ea, size).
	// Returns NULL if size == 0, if (refuse_rom && in_rom), or if copy_in_fn fails.
	// Any leftover live staging state is cleanly discarded first.
	template <typename CopyInFn, typename AbandonFn>
	uint8_t *begin_stage(uint32_t ea, uint32_t size,
	                     uint32_t rom_base_guest, uint32_t rom_size,
	                     bool refuse_rom,
	                     CopyInFn copy_in_fn,
	                     AbandonFn abandon_fn)
	{
		if (live_ || deferred_hybrid_.pending)
			discard(abandon_fn);
		if (size == 0)
			return NULL;
		const bool in_rom = checkload_guest_span_in_rom(ea, size, rom_base_guest, rom_size);
		if (refuse_rom && in_rom)
			return NULL;
		buf_.resize(size);
		if (!copy_in_fn(&buf_[0], ea, size)) {
			buf_.clear();
			return NULL;
		}
		guest_ea_ = ea;
		size_ = size;
		live_ = true;
		guest_in_rom_ = in_rom;
		deferred_hybrid_.clear();
		return &buf_[0];
	}

	// Record a successful ptch-420 hybrid patch:
	// - Un-staged direct guest payload: publish immediately via publish_fn.
	// - Staged payload: defer publication until commit() succeeds.
	// Returns true if published immediately, false if deferred.
	template <typename PublishFn>
	bool note_hybrid_patched(const void *payload_host, int16_t id,
	                         uint64_t attempt, PublishFn publish_fn)
	{
		if (owns_pointer(payload_host)) {
			deferred_hybrid_.pending = true;
			deferred_hybrid_.id = id;
			deferred_hybrid_.attempt = attempt;
			return false;
		}
		publish_fn(id, attempt);
		return true;
	}

	// Write the staged buffer back to guest memory via copy_back_fn(ea, src, size).
	// - No-op returning true when no stage is live and nothing is deferred.
	// - Refuses copy-back (returning false) when the staged guest span is in ROM
	//   or copy_back_fn returns false: clears all staging state and rolls back any
	//   deferred hybrid install via abandon_fn without calling publish_fn.
	// - On copy-back success: clears staging state and publishes any deferred
	//   hybrid install via publish_fn strictly AFTER copy_back_fn returns true.
	template <typename CopyBackFn, typename PublishFn, typename AbandonFn>
	bool commit(CopyBackFn copy_back_fn, PublishFn publish_fn,
	            AbandonFn abandon_fn)
	{
		if (!live_) {
			if (deferred_hybrid_.pending) {
				const uint64_t attempt = deferred_hybrid_.attempt;
				deferred_hybrid_.clear();
				abandon_fn(attempt);
				return false;
			}
			return true;
		}

		const uint32_t ea = guest_ea_;
		const uint32_t sz = size_;
		const bool in_rom = guest_in_rom_;
		const CheckLoadDeferredHybridInstall deferred = deferred_hybrid_;

		live_ = false;
		guest_ea_ = 0;
		size_ = 0;
		guest_in_rom_ = false;
		deferred_hybrid_.clear();

		bool ok = false;
		if (!in_rom && sz != 0 && buf_.size() >= sz)
			ok = copy_back_fn(ea, &buf_[0], sz);
		buf_.clear();

		if (!ok) {
			if (deferred.pending)
				abandon_fn(deferred.attempt);
			return false;
		}

		if (deferred.pending)
			publish_fn(deferred.id, deferred.attempt);
		return true;
	}
};

#endif
