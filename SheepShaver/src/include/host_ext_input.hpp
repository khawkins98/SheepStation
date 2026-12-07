/* Typed cross-thread receipt for the host-device external-interrupt edge.
 *
 * The device thread publishes an opaque, monotonically increasing receipt.
 * Only the CPU thread may consume that exact receipt, after it has applied the
 * architectural exception transition.  The receipt identifies input; it does
 * not authorize a vector, guest address, or boundary-state transition.
 */
#ifndef HOST_EXT_INPUT_HPP
#define HOST_EXT_INPUT_HPP

#include <stdint.h>

namespace newsheep {

struct HostExtInputReceipt {
	uint64_t generation;

	HostExtInputReceipt() : generation(0) { }
	explicit HostExtInputReceipt(uint64_t value) : generation(value) { }
	bool valid() const { return generation != 0; }
};

class HostExtInputLatch {
public:
	HostExtInputLatch();

	/* Returns a valid receipt only for a fresh unarmed -> armed edge. */
	HostExtInputReceipt assert_edge();
	HostExtInputReceipt acquire_pending() const;
	/* Exact-match consume: stale and duplicate receipts fail closed. */
	bool consume(HostExtInputReceipt receipt);
	bool deassert();

private:
	void lock_producers();
	void unlock_producers();
	uint8_t producer_lock_;
	uint64_t next_generation_;
	uint64_t pending_generation_;
};

} // namespace newsheep

#endif
