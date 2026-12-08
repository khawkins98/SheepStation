#include "host_ext_input.hpp"
#include "../../../shared/include/native_pointer_trace.h"

thread_local NsNativePointerToken ns_native_pointer_token = {};

#include <limits.h>

namespace newsheep {

HostExtInputLatch::HostExtInputLatch()
	: producer_lock_(0), next_generation_(0), pending_generation_(0)
{
}

void HostExtInputLatch::lock_producers()
{
	while (__atomic_test_and_set(&producer_lock_, __ATOMIC_ACQUIRE)) { }
}

void HostExtInputLatch::unlock_producers()
{
	__atomic_clear(&producer_lock_, __ATOMIC_RELEASE);
}

HostExtInputReceipt HostExtInputLatch::assert_edge()
{
	/* Allocation and publication are one serialized producer operation. Without
	 * this lock, producer A can reserve generation N and pause, producer B can
	 * publish/consume N+1, then A can publish the older N (an authority ABA). */
	lock_producers();
	if (__atomic_load_n(&pending_generation_, __ATOMIC_RELAXED) != 0) {
		unlock_producers();
		return HostExtInputReceipt();
	}

	/* Reserve UINT64_MAX as a permanent exhaustion marker. CAS avoids wrapping
	 * back to generation 1, which would alias an ancient receipt. */
	uint64_t previous = __atomic_load_n(&next_generation_, __ATOMIC_RELAXED);
	for (;;) {
		if (previous == UINT64_MAX) {
			unlock_producers();
			return HostExtInputReceipt();
		}
		if (__atomic_compare_exchange_n(&next_generation_, &previous, previous + 1,
		                                false, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
			break;
	}
	const uint64_t generation = previous + 1;

	__atomic_store_n(&pending_generation_, generation, __ATOMIC_RELEASE);
	unlock_producers();
	return HostExtInputReceipt(generation);
}

HostExtInputReceipt HostExtInputLatch::acquire_pending() const
{
	return HostExtInputReceipt(
		__atomic_load_n(&pending_generation_, __ATOMIC_ACQUIRE));
}

bool HostExtInputLatch::consume(HostExtInputReceipt receipt)
{
	if (!receipt.valid())
		return false;
	uint64_t expected = receipt.generation;
	return __atomic_compare_exchange_n(&pending_generation_, &expected, 0,
	                                   false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

bool HostExtInputLatch::deassert()
{
	/* Serialize with allocation+publication so deassert has the same unambiguous
	 * before/after ordering as the original atomic exchange latch. */
	lock_producers();
	const bool was_pending =
		__atomic_exchange_n(&pending_generation_, 0, __ATOMIC_ACQ_REL) != 0;
	unlock_producers();
	return was_pending;
}

} // namespace newsheep
