#include <assert.h>
#include <stdio.h>

#include "../../../shared/Unix/vde_reconnect.h"

int main()
{
	VdeReconnectPolicy policy;
	assert(!policy.pending());
	assert(policy.fail(UINT64_C(1000000)));
	assert(policy.attempt() == 1);
	assert(policy.due_us() == UINT64_C(1250000));
	assert(!policy.fail(UINT64_C(1100000)));
	assert(!policy.due(UINT64_C(1249999)));
	assert(policy.due(UINT64_C(1250000)));

	const uint64_t expected[] = {
		500000, 1000000, 2000000, 4000000, 5000000, 5000000
	};
	uint64_t now = policy.due_us();
	for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
		policy.retry_failed(now);
		assert(policy.due_us() == now + expected[i]);
		now = policy.due_us();
	}
	assert(policy.failed_state());

	policy.connected();
	assert(!policy.pending());
	assert(!policy.failed_state());
	assert(policy.attempt() == 0);

	policy.restart_now(UINT64_C(9000000));
	assert(policy.pending());
	assert(policy.attempt() == 1);
	assert(policy.due(UINT64_C(9000000)));
	puts("vde-reconnect-policy: PASS");
	return 0;
}
