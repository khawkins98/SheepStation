#include <assert.h>
#include <stdio.h>

#include "vde_reconnect.h"

int main()
{
	VdeReconnectPolicy policy;
	assert(!policy.pending());
	assert(!policy.failed_state());
	assert(policy.attempt() == 0);
	assert(!policy.due(UINT64_C(0)));

	/* First failure starts attempt 1 at 250 ms; duplicate fail() calls while a
	 * retry cycle is active must neither reset the deadline nor bump attempt. */
	assert(policy.fail(UINT64_C(1000000)));
	assert(policy.pending());
	assert(!policy.failed_state());
	assert(policy.attempt() == 1);
	assert(policy.due_us() == UINT64_C(1250000));
	assert(!policy.fail(UINT64_C(1100000)));
	assert(policy.attempt() == 1);
	assert(policy.due_us() == UINT64_C(1250000));
	assert(!policy.due(UINT64_C(1249999)));
	assert(policy.due(UINT64_C(1250000)));

	/* Exponential backoff schedule with 5 s ceiling; failed_state flips at attempt 6. */
	const uint64_t expected[] = {
		500000, 1000000, 2000000, 4000000, 5000000, 5000000
	};
	uint64_t now = policy.due_us();
	for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
		policy.retry_failed(now);
		assert(policy.attempt() == i + 2);
		assert(policy.due_us() == now + expected[i]);
		assert(policy.failed_state() == (policy.attempt() >= 6));
		assert(!policy.due(policy.due_us() - 1));
		assert(policy.due(policy.due_us()));
		now = policy.due_us();
	}
	assert(policy.failed_state());
	assert(VdeReconnectPolicy::delay_us(1) == UINT64_C(250000));
	assert(VdeReconnectPolicy::delay_us(5) == UINT64_C(4000000));
	assert(VdeReconnectPolicy::delay_us(6) == UINT64_C(5000000));
	assert(VdeReconnectPolicy::delay_us(20) == UINT64_C(5000000));

	/* Successful reconnect clears backoff and failed_state completely so a second
	 * independent link loss starts fresh at attempt 1 (250 ms), never sticky-failed. */
	policy.connected();
	assert(!policy.pending());
	assert(!policy.failed_state());
	assert(policy.attempt() == 0);
	assert(policy.due_us() == 0);
	assert(!policy.due(UINT64_C(99999999)));

	assert(policy.fail(UINT64_C(5000000)));
	assert(policy.pending());
	assert(!policy.failed_state());
	assert(policy.attempt() == 1);
	assert(policy.due_us() == UINT64_C(5250000));

	/* Escalate to failed_state again, then verify restart_now() drops stale
	 * backoff and schedules an immediate reopen for the new guest generation. */
	for (unsigned i = 0; i < 5; ++i)
		policy.retry_failed(policy.due_us());
	assert(policy.failed_state());
	policy.restart_now(UINT64_C(9000000));
	assert(policy.pending());
	assert(!policy.failed_state());
	assert(policy.attempt() == 1);
	assert(!policy.due(UINT64_C(8999999)));
	assert(policy.due(UINT64_C(9000000)));

	/* Negative control: duplicate fail() after restart_now() must not delay the
	 * immediate generation-boundary reopen. */
	assert(!policy.fail(UINT64_C(9000000)));
	assert(policy.due_us() == UINT64_C(9000000));

	puts("vde-reconnect-policy: PASS");
	return 0;
}
