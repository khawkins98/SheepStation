#include "jit_sfx_queue_probe.h"

#include <assert.h>
#include <stdio.h>

int main()
{
	assert(!jit_sfx_queue_probe_env_enabled(NULL));
	assert(!jit_sfx_queue_probe_env_enabled(""));
	assert(!jit_sfx_queue_probe_env_enabled("0"));
	assert(!jit_sfx_queue_probe_env_enabled("yes"));
	assert(jit_sfx_queue_probe_env_enabled("1"));

	assert(jit_sfx_queue_probe_site_matches(0x7c0628aeu, 0x38a51f28u,
	                                       0x28000000u, 0x4182000cu));
	assert(!jit_sfx_queue_probe_site_matches(0x7c0629aeu, 0x38a51f28u,
	                                        0x28000000u, 0x4182000cu));
	assert(!jit_sfx_queue_probe_site_matches(0x7c0628aeu, 0x38a51f28u,
	                                        0x28000001u, 0x4182000cu));

	assert(jit_sfx_queue_probe_slot(0) == 0);
	assert(jit_sfx_queue_probe_slot(0x20) == 1);
	assert(jit_sfx_queue_probe_slot(0x2ba0) == 349);
	assert(jit_sfx_queue_probe_ea(0x40, 0x12300000) == 0x12341f68);
	assert(jit_sfx_queue_probe_r6(0x40, 0x12341f68) == 0x12300000);

	puts("jit-sfx-queue-probe: PASS");
	return 0;
}
