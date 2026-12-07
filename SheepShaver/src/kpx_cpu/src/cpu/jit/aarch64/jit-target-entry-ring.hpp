#ifndef NS_JIT_TARGET_ENTRY_RING_HPP
#define NS_JIT_TARGET_ENTRY_RING_HPP

#include <stdint.h>

// The emulation thread owns writes; the fatal handler reads on that same thread.
// Keep only register values captured before the guest block body. In particular,
// the fatal handler must never follow a possibly corrupt guest pointer.
struct jit_target_entry_record {
	uint32_t pc;
	uint32_t r3;
	uint32_t lr;
	uint32_t r1;
	uint32_t r2;
};

class jit_target_entry_ring {
public:
	static constexpr uint32_t capacity = 16;

	void append(const jit_target_entry_record &record) {
		records_[total_ % capacity] = record;
		++total_;
	}

	uint64_t total() const { return total_; }
	uint32_t size() const { return total_ < capacity ? (uint32_t)total_ : capacity; }
	uint64_t overwritten() const { return total_ > capacity ? total_ - capacity : 0; }

	// Oldest retained record is index zero, even after wrapping.
	jit_target_entry_record at(uint32_t index) const {
		return records_[(total_ - size() + index) % capacity];
	}

private:
	jit_target_entry_record records_[capacity] = {};
	uint64_t total_ = 0;
};

#endif
