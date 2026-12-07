#include "Unix/boot_ladder_state.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static NsBootLadderSnapshot snapshot(uint32_t ticks)
{
	NsBootLadderSnapshot s = {};
	s.ticks = ticks;
	s.boot_drive = 8;
	s.def_vcb_ptr = 0x10203040u;
	s.vector_64 = 0x50001234u;
	s.vbl_6e4 = 0x10002000u;
	strcpy(s.cur_ap_name, "Finder");
	return s;
}

int main()
{
	const uint8_t be16[2] = { 0x80, 0x23 };
	const uint8_t be32[4] = { 0x12, 0x34, 0x56, 0x78 };
	assert(ns_boot_ladder_be16(be16) == 0x8023u);
	assert(ns_boot_ladder_be32(be32) == 0x12345678u);

	uint8_t pascal[32] = { 6, 'F', 'i', 'n', '\n', 0x80, 'r' };
	char name[32];
	ns_boot_ladder_sanitize_pascal(pascal, name);
	assert(!strcmp(name, "Fin??r"));
	pascal[0] = 2; pascal[1] = '"'; pascal[2] = '\\';
	ns_boot_ladder_sanitize_pascal(pascal, name);
	assert(!strcmp(name, "??"));
	pascal[0] = 32;
	ns_boot_ladder_sanitize_pascal(pascal, name);
	assert(!strcmp(name, ""));

	NsBootLadderState state;
	assert(state.cadence_due(0.25));
	assert(!state.cadence_due(0.75));
	assert(state.cadence_due(1.25));
	assert(state.cadence_due(0.10)); /* a reset clock starts a new interval */
	NsBootLadderSnapshot a = snapshot(60);
	assert(state.observe(a, true) == NS_BOOT_LADDER_ALL);
	assert(state.observe(a, true) == 0);
	NsBootLadderSnapshot b = a;
	b.ticks = 120;
	b.boot_drive = 0x8023u;
	assert(state.observe(b, true) ==
	       (NS_BOOT_LADDER_TICKS | NS_BOOT_LADDER_BOOT_DRIVE));
	strcpy(b.cur_ap_name, "Mac OS Install");
	assert(state.observe(b, true) == NS_BOOT_LADDER_CUR_AP_NAME);
	assert(state.observe(b, false) == 0);
	assert(state.samples == 5 && state.changes == 3 && state.unreadable == 1);
	assert(state.last.boot_drive == 0x8023u);
	for (uint64_t i = 0; i < NS_BOOT_LADDER_LINE_CAP; ++i)
		assert(state.admit_line(NS_BOOT_LADDER_TICKS));
	assert(!state.admit_line(NS_BOOT_LADDER_TICKS));
	assert(!state.admit_line(0));
	assert(state.emitted == NS_BOOT_LADDER_LINE_CAP && state.suppressed == 1);
	NsBootLadderSnapshot final = b;
	final.def_vcb_ptr = 0x55667788u;
	assert(state.observe(final, true) == NS_BOOT_LADDER_DEF_VCB);
	assert(state.last.def_vcb_ptr == 0x55667788u); /* final state survives cap */

	puts("boot-ladder-state: PASS");
	return 0;
}
