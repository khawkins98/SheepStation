#ifndef NS_BOOTSTACK_RESOURCE_CONTRACT_H
#define NS_BOOTSTACK_RESOURCE_CONTRACT_H

#include <stdint.h>

enum NsBootStackMode {
	NS_BOOTSTACK_DISABLED = -1,
	NS_BOOTSTACK_LEGACY = 0,
	NS_BOOTSTACK_MOVEA = 1
};

static inline NsBootStackMode NsBootStackParseMode(const char *value)
{
	if (!value || !value[0] || value[1] || (value[0] != '0' && value[0] != '1'))
		return NS_BOOTSTACK_DISABLED;
	return value[0] == '1' ? NS_BOOTSTACK_MOVEA : NS_BOOTSTACK_LEGACY;
}

static inline void NsBootStackApplyTreatment(NsBootStackMode mode,
	uint32_t ram_base, uint32_t ram_size, uint32_t *a1, uint32_t *a7)
{
	if (!a1 || !a7) return;
	if (mode == NS_BOOTSTACK_MOVEA)
		*a7 = *a1;
	else
		*a1 = *a7 = ram_base + ram_size * 3u / 4u;
}

enum NsBootStackFailure {
	NS_BOOTSTACK_OK = 0,
	NS_BOOTSTACK_WRITER_MISSING,
	NS_BOOTSTACK_WRITER_AMBIGUOUS,
	NS_BOOTSTACK_CONSUMER_IDENTITY,
	NS_BOOTSTACK_NOT_POSTPUBLISH,
	NS_BOOTSTACK_DUPLICATE_CONSUMER,
	NS_BOOTSTACK_EA_DIFFERENT,
	NS_BOOTSTACK_EA_UNMEASURED,
	NS_BOOTSTACK_BACKING_UNMEASURED,
	NS_BOOTSTACK_HANDLE_SLOT_READ_UNMEASURED
};

enum NsBootStackHandleSlotJoin {
	NS_BOOTSTACK_HANDLE_SLOT_UNMEASURED = 0,
	NS_BOOTSTACK_HANDLE_SLOT_CONSUMER_BASE,
	NS_BOOTSTACK_HANDLE_SLOT_WRITER_BASE,
	NS_BOOTSTACK_HANDLE_SLOT_ELSEWHERE
};

enum NsBootStackEaJoin {
	NS_BOOTSTACK_EA_JOIN_UNMEASURED = 0,
	NS_BOOTSTACK_EA_JOIN_SAME,
	NS_BOOTSTACK_EA_JOIN_DIFFERENT
};

struct NsBootStackReceipt {
	uint32_t generation;
	uint32_t site;
	uint32_t resource_ea;
	uint32_t handle_ea;
	uint32_t match_offset;
	uint32_t header_size;
	NsBootStackEaJoin ea_join;
	NsBootStackHandleSlotJoin handle_slot_join;
	uint32_t handle_slot_value;
	uint16_t original[3];
	uint32_t candidates;
	uint32_t consumers;
	uint32_t pre_a1, pre_a7, post_a1, post_a7;
	NsBootStackFailure first_failure;
	bool complete;
};

/* One boot-3 patch records sampled producer coordinates for comparison with a
 * candidate consumer. Numerical EA equality is not continuous ownership or
 * shared-backing authority, so this slice never selects an experimental mode. */
class NsBootStackResourceContract {
public:
	NsBootStackResourceContract() : mode_(NS_BOOTSTACK_DISABLED), next_generation_(1),
		observed_(false), slot_completed_(false), observed_fault_pc_(0), entered_(false)
	{
		receipt_ = {};
	}

	void set_mode(NsBootStackMode mode) { mode_ = mode; }

	void writer(uint32_t type, int16_t id, uint32_t site,
	            uint32_t resource_ea, uint32_t handle_ea,
	            uint32_t match_offset, uint32_t header_size,
	            uint16_t w0, uint16_t w1, uint16_t w2)
	{
		/* match_offset identifies the third 16-bit word: four preceding bytes
		 * retain words 0/1 and two remaining bytes retain the patched word.
		 * This bounds the observer record only; CheckLoad's older scan is separate. */
		if (mode_ == NS_BOOTSTACK_DISABLED || type != UINT32_C(0x626f6f74) || id != 3 ||
		    w0 != 0x51c9u || w2 != 0x2e49u || match_offset < 4u ||
		    match_offset > header_size || header_size - match_offset < 2u)
			return;
		++receipt_.candidates;
		if (receipt_.candidates == 1) {
			receipt_.generation = next_generation_++;
			receipt_.site = site;
			receipt_.resource_ea = resource_ea;
			receipt_.handle_ea = handle_ea;
			receipt_.match_offset = match_offset;
			receipt_.header_size = header_size;
			receipt_.original[0] = w0;
			receipt_.original[1] = w1;
			receipt_.original[2] = w2;
		} else {
			fail(NS_BOOTSTACK_WRITER_AMBIGUOUS);
		}
	}

	bool observe(uint32_t fault_pc, uint16_t opcode, bool postpublish)
	{
		if (mode_ == NS_BOOTSTACK_DISABLED)
			return false;
		if (receipt_.candidates == 0) {
			fail(NS_BOOTSTACK_WRITER_MISSING);
			return false;
		}
		if (receipt_.candidates != 1 || receipt_.first_failure != NS_BOOTSTACK_OK)
			return false;
		if (!postpublish) {
			fail(NS_BOOTSTACK_NOT_POSTPUBLISH);
			return false;
		}
		if (observed_ || entered_ || receipt_.consumers != 0) {
			fail(NS_BOOTSTACK_DUPLICATE_CONSUMER);
			return false;
		}
		uint64_t expected = (uint64_t)receipt_.resource_ea + receipt_.match_offset;
		if (expected > UINT32_MAX) {
			receipt_.ea_join = NS_BOOTSTACK_EA_JOIN_UNMEASURED;
			fail(NS_BOOTSTACK_EA_UNMEASURED);
			return false;
		}
		receipt_.ea_join = ((uint32_t)expected == fault_pc) ?
			NS_BOOTSTACK_EA_JOIN_SAME : NS_BOOTSTACK_EA_JOIN_DIFFERENT;
		if (opcode != 0xfe4cu) {
			fail(NS_BOOTSTACK_CONSUMER_IDENTITY);
			return false;
		}
		observed_ = true;
		slot_completed_ = false;
		observed_fault_pc_ = fault_pc;
		return true;
	}

	uint32_t handle_ea() const { return receipt_.handle_ea; }

	void handle_slot(bool measured, uint32_t value, uint32_t fault_pc)
	{
		if (!observed_ || receipt_.first_failure != NS_BOOTSTACK_OK) return;
		if (slot_completed_) {
			fail(NS_BOOTSTACK_DUPLICATE_CONSUMER);
			return;
		}
		slot_completed_ = true;
		if (fault_pc != observed_fault_pc_) {
			fail(NS_BOOTSTACK_CONSUMER_IDENTITY);
			return;
		}
		if (!measured || observed_fault_pc_ < receipt_.match_offset) {
			receipt_.handle_slot_join = NS_BOOTSTACK_HANDLE_SLOT_UNMEASURED;
			fail(NS_BOOTSTACK_HANDLE_SLOT_READ_UNMEASURED);
			return;
		}
		receipt_.handle_slot_value = value;
		const uint32_t consumer_base = observed_fault_pc_ - receipt_.match_offset;
		if (value == consumer_base)
			receipt_.handle_slot_join = NS_BOOTSTACK_HANDLE_SLOT_CONSUMER_BASE;
		else if (value == receipt_.resource_ea)
			receipt_.handle_slot_join = NS_BOOTSTACK_HANDLE_SLOT_WRITER_BASE;
		else
			receipt_.handle_slot_join = NS_BOOTSTACK_HANDLE_SLOT_ELSEWHERE;
		/* The sampled slot is diagnostic only. It never authorizes treatment. */
		fail(NS_BOOTSTACK_BACKING_UNMEASURED);
	}

	bool enter(uint32_t resume_pc, uint32_t a1, uint32_t a7,
	           NsBootStackMode *treatment)
	{
		if (treatment) *treatment = NS_BOOTSTACK_DISABLED;
		if (observed_ && !slot_completed_ && receipt_.first_failure == NS_BOOTSTACK_OK)
			fail(NS_BOOTSTACK_HANDLE_SLOT_READ_UNMEASURED);
		if (!observed_ || entered_ || receipt_.first_failure != NS_BOOTSTACK_OK ||
		    resume_pc != receipt_.site + 2u) {
			fail(NS_BOOTSTACK_CONSUMER_IDENTITY);
			return false;
		}
		observed_ = false;
		entered_ = true;
		receipt_.pre_a1 = a1;
		receipt_.pre_a7 = a7;
		if (treatment) *treatment = mode_;
		return true;
	}

	bool leave(uint32_t a1, uint32_t a7)
	{
		if (!entered_) return false;
		entered_ = false;
		++receipt_.consumers;
		receipt_.post_a1 = a1;
		receipt_.post_a7 = a7;
		receipt_.complete = receipt_.first_failure == NS_BOOTSTACK_OK &&
		                    receipt_.candidates == 1 && receipt_.consumers == 1;
		return true;
	}

	const NsBootStackReceipt &receipt() const { return receipt_; }

private:
	void fail(NsBootStackFailure failure)
	{
		receipt_.complete = false;
		if (receipt_.first_failure == NS_BOOTSTACK_OK)
			receipt_.first_failure = failure;
	}

	NsBootStackMode mode_;
	uint32_t next_generation_;
	bool observed_;
	bool slot_completed_;
	uint32_t observed_fault_pc_;
	bool entered_;
	NsBootStackReceipt receipt_;
};

#endif
