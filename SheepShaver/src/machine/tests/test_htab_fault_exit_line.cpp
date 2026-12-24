/*
 *  test_htab_fault_exit_line.cpp -- the [HTAB-FAULT] exit line on UNARMED runs (#1605).
 *
 *  The defect: the dump was registered only inside the NS_M18_HTAB_FAULT armed branch,
 *  while dsi_prepared counts on every run. An unarmed run printed no line, and a campaign
 *  read that absence as "no DSIs" while the guest took ~1,275/s (#1603). Arming the knob
 *  to see the number changes the interrupt regime, so the only fix is to print unarmed.
 *
 *  Each case runs in a fresh child process (the line is printed by an atexit handler,
 *  and the gate state is a process-lifetime cache):
 *    unarmed-event    one DSI counted, gate never resolved -> line with dsi_prepared=1,
 *                     the three armed-only fields rendered UNARMED (never a printed 0)
 *    unarmed-noevent  nothing counted -> NO line (an absence, not a zero)
 *    armed            NS_M18_HTAB_FAULT=1 -> numeric line, as before
 *  ZERO RULE: the unarmed-event case asserts a non-zero dsi_prepared, so the suite
 *  cannot pass by printing a line that counted nothing.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <assert.h>
#include "paged_mmu_live.h"

static std::string run_child(const char *self, const char *mode)
{
	std::string cmd = std::string("NS_M18_HTAB_FAULT= '") + self + "' " + mode + " 2>&1";
	if (strcmp(mode, "armed") == 0)
		cmd = std::string("NS_M18_HTAB_FAULT=1 '") + self + "' " + mode + " 2>&1";
	FILE *p = popen(cmd.c_str(), "r");
	assert(p);
	std::string out;
	char buf[512];
	while (fgets(buf, sizeof buf, p)) out += buf;
	const int rc = pclose(p);
	assert(rc == 0);
	return out;
}

int main(int argc, char **argv)
{
	if (argc == 2) {
		/* child */
		if (strcmp(argv[1], "unarmed-event") == 0) {
			ns_m18_htab_fault_note(NS_M18_HTAB_FAULT_DSI);
			assert(ns_m18_htab_fault_cached_level() == -1); /* counting never resolves the gate */
		} else if (strcmp(argv[1], "armed") == 0) {
			assert(ns_m18_htab_fault_armed() == 1);
			ns_m18_htab_fault_note(NS_M18_HTAB_FAULT_DSI);
		}
		return 0;
	}

	std::string ev = run_child(argv[0], "unarmed-event");
	assert(ev.find("[HTAB-FAULT] armed=0 consulted=UNARMED rerouted=UNARMED dsi_prepared=1 ") != std::string::npos);
	assert(ev.find("packed_rerouted=UNARMED (gate UNRESOLVED)") != std::string::npos);
	assert(ev.find("consulted=0") == std::string::npos);
	assert(ev.find("[HTAB-FAULT] ARMED") == std::string::npos);

	std::string none = run_child(argv[0], "unarmed-noevent");
	assert(none.find("[HTAB-FAULT]") == std::string::npos);

	std::string armed = run_child(argv[0], "armed");
	assert(armed.find("[HTAB-FAULT] ARMED level=1") != std::string::npos);
	assert(armed.find("[HTAB-FAULT] armed=1 consulted=0 rerouted=0 dsi_prepared=1 ") != std::string::npos);
	/* registered once even though both arming and the event try to register */
	size_t first = armed.find("[HTAB-FAULT] armed=1");
	assert(armed.find("[HTAB-FAULT] armed=1", first + 1) == std::string::npos);

	printf("test_htab_fault_exit_line: PASS (unarmed prints UNARMED + real dsi_prepared; "
	       "no event -> no line; armed unchanged; registered once)\n");
	return 0;
}
