#include "ns_m18_bomb_frame.h"
#include <assert.h>
#include <stdio.h>

int main()
{
	NsM18BombFrame f = {};
	/* The archived #1151 frame's bytes are an independent positive witness. */
	assert(ns_m18_bomb_frame_decode(0x00000047u, 0x601e0010u, true, &f));
	assert(f.sr == 0 && f.pc == 0x0047601eu && f.format_vector == 0x0010u);
	/* An unreadable frame, another vector, or another format is not a fault PC. */
	assert(!ns_m18_bomb_frame_decode(0x00000047u, 0x601e0010u, false, &f));
	assert(!ns_m18_bomb_frame_decode(0x00000047u, 0x601e000cu, true, &f));
	assert(!ns_m18_bomb_frame_decode(0x00000047u, 0x601e1010u, true, &f));
	assert(!ns_m18_bomb_frame_decode(0x00000047u, 0x601e0010u, true, NULL));
	puts("test_ns_m18_bomb_frame: PASS");
}
