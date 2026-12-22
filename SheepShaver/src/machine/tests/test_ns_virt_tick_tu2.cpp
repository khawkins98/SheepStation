/* Second translation unit for test_ns_virt_tick (#1950).  The emulator arms the virtual tick
 * in main_unix.cpp and counts in ppc-cpu.cpp / ppc-jit.cpp; if ns_virt_tick_state() ever
 * regains internal linkage each TU sees its own copy and an armed boot counts nothing (the
 * first build did exactly that).  test_ns_virt_tick compares this TU's view with its own. */
#include "ns_virt_tick.h"

ns_virt_tick_rt *ns_virt_tick_test_state_from_tu2(void)
{
	return ns_virt_tick_state();
}

bool ns_virt_tick_test_armed_from_tu2(void)
{
	return ns_virt_tick_armed();
}
