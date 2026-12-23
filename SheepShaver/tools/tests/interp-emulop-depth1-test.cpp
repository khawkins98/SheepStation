/* Compiled unit fixture exercising SheepShaver/src/include/ns_interp_emulop_depth1.h.
 * Tests the actual depth-1 EmulOp bridge parser, kernel-checked host opcode fetch,
 * admission/opt-out states, histogram buckets, and non-Apple #else fallback. */
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "ns_interp_emulop_depth1.h"

extern "C" {
uint64_t ns_m18_natmem_emu_base = 0;
}
uint32_t ROMBase = 0x50000000u;

static inline bool ns_m18_interp_emulop_depth1_enabled(void)
{
	return ns_m18_interp_emulop_depth1_resolve(getenv("NS_M18_INTERP_EMULOP_DEPTH1"));
}

static inline bool ns_m18_interp_emulop_admit(int depth, uint32_t r24)
{
	return ns_m18_interp_emulop_depth1_admit_impl(depth, r24,
	                                              ns_m18_interp_emulop_depth1_enabled);
}

int main()
{
	/* 1. #1883 parse table: unset/empty -> ON default, "1" -> ON env,
	 *    "0" -> OFF env, anything else -> ON default-unrecognised-env. */
	{
		const char *src = "unset";
		assert(ns_m18_interp_emulop_depth1_parse(NULL, &src) == 1 && strcmp(src, "default") == 0);
		assert(ns_m18_interp_emulop_depth1_parse("", &src) == 1 && strcmp(src, "default") == 0);
		assert(ns_m18_interp_emulop_depth1_parse("1", &src) == 1 && strcmp(src, "env") == 0);
		assert(ns_m18_interp_emulop_depth1_parse("0", &src) == 0 && strcmp(src, "env") == 0);
		assert(ns_m18_interp_emulop_depth1_parse("00", &src) == 1 && strcmp(src, "default-unrecognised-env") == 0);
		assert(ns_m18_interp_emulop_depth1_parse("yes", &src) == 1 && strcmp(src, "default-unrecognised-env") == 0);
	}

	/* 2. Depth > 1 always passes through without consulting depth-1 witness/gate. */
	const uint64_t nest0 = s_interp_emulop_nested_arrivals;
	const uint64_t wit_before = s_interp_emulop_depth1_measure.witness_count();
	assert(ns_m18_interp_emulop_admit(2, 0x502fcf0au));
	assert(s_interp_emulop_nested_arrivals == nest0 + 1);
	assert(s_interp_emulop_depth1_measure.witness_count() == wit_before);

	static uint8_t ram[0x2000];
	memset(ram, 0, sizeof(ram));
	ram[0x1000] = 0xfe;
	ram[0x1001] = 0x73;

#ifdef NS_BRIDGE_TEST_FORCE_NONAPPLE
	/* Non-Apple #else branch must refuse even mapped memory without resolving gate. */
	ns_m18_natmem_emu_base = (uint64_t)(uintptr_t)ram;
	unsetenv("NS_M18_INTERP_EMULOP_DEPTH1");
	s_interp_emulop_depth1_state = -1;
	s_interp_emulop_depth1_source = "unresolved";
	const uint64_t unread0 = s_interp_emulop_depth1_refused_unreadable;
	const uint64_t wit0 = s_interp_emulop_depth1_measure.witness_count();
	assert(!ns_m18_interp_emulop_admit(1, 0x1002u));
	assert(s_interp_emulop_depth1_state < 0);
	assert(s_interp_emulop_depth1_refused_unreadable == unread0 + 1);
	assert(s_interp_emulop_depth1_measure.witness_count() == wit0 + 1);
	setenv("NS_M18_INTERP_EMULOP_DEPTH1", "1", 1);
	assert(!ns_m18_interp_emulop_admit(1, 0x1002u));
	assert(s_interp_emulop_depth1_state < 0);
	assert(s_interp_emulop_depth1_refused_unreadable == unread0 + 2);
	ns_m18_interp_emulop_depth1_summary();
	unsetenv("NS_M18_INTERP_EMULOP_DEPTH1");
#else
	/* (a) Unmapped fault PC 0x502fcf08 refused on gate OFF and gate ON; no deref. */
	const uint64_t unread0 = s_interp_emulop_depth1_refused_unreadable;
	const uint64_t wit0 = s_interp_emulop_depth1_measure.witness_count();
	const uint64_t gate_off0 = s_interp_emulop_depth1_refused;
	{
		uint16_t w = 0x1234u;
		assert(!ns_m18_host_read16(0, &w));
		assert(!ns_m18_host_read16(ns_m18_guest_host_addr(0x502fcf08u), &w));
		assert(w == 0x1234u);
	}
	setenv("NS_M18_INTERP_EMULOP_DEPTH1", "0", 1);
	s_interp_emulop_depth1_state = -1;
	assert(!ns_m18_interp_emulop_admit(1, 0x502fcf0au));
	assert(s_interp_emulop_depth1_refused_unreadable == unread0 + 1);
	assert(s_interp_emulop_depth1_refused == gate_off0);
	assert(s_interp_emulop_depth1_state < 0);
	assert(s_interp_emulop_depth1_measure.witness_count() == wit0 + 1);
	assert(s_interp_emulop_depth1_last_opc == 0xffffu);

	setenv("NS_M18_INTERP_EMULOP_DEPTH1", "1", 1);
	s_interp_emulop_depth1_state = -1;
	assert(!ns_m18_interp_emulop_admit(1, 0x502fcf0au));
	assert(s_interp_emulop_depth1_refused_unreadable == unread0 + 2);
	assert(ns_m18_interp_emulop_depth1_enabled());

	/* (b) Mapped fault PC holding fe73: ON=1 admits and updates fe73 histogram. */
	ns_m18_natmem_emu_base = (uint64_t)(uintptr_t)ram;
	const uint64_t fe73_0 = s_d1_hist_opc[0xfe73u - 0xfe40u];
	assert(ns_m18_interp_emulop_admit(1, 0x1002u));
	s_interp_emulop_depth1_measure.hit();
	assert(s_interp_emulop_depth1_last_opc == 0xfe73u);
	assert(s_d1_hist_opc[0xfe73u - 0xfe40u] == fe73_0 + 1);
	assert(s_interp_emulop_depth1_refused_unreadable == unread0 + 2);
	char rend[512];
	assert(s_interp_emulop_depth1_measure.render(rend, sizeof rend, "bridged") &&
	       strstr(rend, "bridged = 1 ") != NULL);

	/* (c) Unset env resolves ON via default (#1883). */
	unsetenv("NS_M18_INTERP_EMULOP_DEPTH1");
	s_interp_emulop_depth1_state = -1;
	s_interp_emulop_depth1_source = "unresolved";
	assert(ns_m18_interp_emulop_admit(1, 0x1002u));
	assert(s_interp_emulop_depth1_state == 1);
	assert(strcmp(s_interp_emulop_depth1_source, "default") == 0);

	/* (d) Explicit "0" opt-out refuses mapped fe73 via env. */
	setenv("NS_M18_INTERP_EMULOP_DEPTH1", "0", 1);
	s_interp_emulop_depth1_state = -1;
	const uint64_t gate_off1 = s_interp_emulop_depth1_refused;
	assert(!ns_m18_interp_emulop_admit(1, 0x1002u));
	assert(s_interp_emulop_depth1_state == 0);
	assert(strcmp(s_interp_emulop_depth1_source, "env") == 0);
	assert(s_interp_emulop_depth1_refused == gate_off1 + 1);

	ns_m18_interp_emulop_depth1_summary();
	unsetenv("NS_M18_INTERP_EMULOP_DEPTH1");
#endif
	printf("PASS\n");
	return 0;
}
