/* Standalone geometry/overlap gate for the production Native QuickDraw planner. */

#include "nqd_geometry.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int n_pass;
#define CHECK(c) do { assert(c); n_pass++; } while (0)

int main()
{
	NQDRowPlan p;

	CHECK(NQDMakeRowPlan(0x1000, 3, 2, 5, 4, 4, 64, &p));
	CHECK(p.first_addr == 0x108c);
	CHECK(p.row_step == 64);
	CHECK(p.width_bytes == 20 && p.row_count == 4);

	// Negative relative coordinates are valid when the signed result stays in range.
	CHECK(NQDMakeRowPlan(0x1000, -3, -1, 2, 2, 4, 64, &p));
	CHECK(p.first_addr == 0x0fb4);
	CHECK(p.row_step == 64);
	CHECK(!NQDMakeRowPlan(8, -3, 0, 2, 1, 4, 64, &p));
	CHECK(!NQDMakeRowPlan(0xfffffff8u, 1, 0, 2, 1, 4, 64, &p));

	// Negative row bytes select the bottom row first for backward overlap copies.
	CHECK(NQDMakeRowPlan(0x1000, -2, 1, 4, 3, 2, -32, &p));
	CHECK(p.first_addr == 0x105c);
	CHECK(p.row_step == -32);
	CHECK(p.width_bytes == 8 && p.row_count == 3);
	CHECK(!NQDMakeRowPlan(0x1000, 0, 0, 17, 1, 2, 32, &p));
	CHECK(!NQDMakeRowPlan(0x1000, 0, 0, 1, 0, 1, 32, &p));
	CHECK(!NQDMakeRowPlan(0x1000, 0, 0, 1, 1, 3, 32, &p));
	CHECK(!NQDMakeRowPlan(0x1000, 65536, 0, 1, 1, 1, 32, &p));

	uint8_t actual[256];
	uint8_t expected[256];
	for (int i = 0; i < 256; i++) actual[i] = expected[i] = (uint8_t)i;

	// Same-surface downward scroll: negative strides preserve rows that a
	// top-to-bottom series of memmoves would overwrite before reading.
	NQDRowPlan src, dst;
	CHECK(NQDMakeBitBltPlans(32, 0, 0, -16, 32, 0, 1, -16,
		8, 3, 1, &src, &dst));
	for (int row = 2; row >= 0; row--)
		memmove(expected + 32 + (row + 1) * 16, expected + 32 + row * 16, 8);
	CHECK(NQDCopyPlannedRows(actual + src.first_addr, actual + dst.first_addr, src, dst));
	CHECK(memcmp(actual, expected, sizeof(actual)) == 0);

	// Same-surface upward scroll: positive strides safely walk toward higher
	// source rows, including a negative X offset backed by valid storage.
	for (int i = 0; i < 256; i++) actual[i] = expected[i] = (uint8_t)(255 - i);
	CHECK(NQDMakeBitBltPlans(68, -4, 1, 16, 68, -4, 0, 16,
		8, 3, 1, &src, &dst));
	for (int row = 0; row < 3; row++)
		memmove(expected + 64 + row * 16, expected + 64 + (row + 1) * 16, 8);
	CHECK(NQDCopyPlannedRows(actual + src.first_addr, actual + dst.first_addr, src, dst));
	CHECK(memcmp(actual, expected, sizeof(actual)) == 0);

	// These are hook-fallback cases: opposite traversal or a wrapped guest span
	// must never install the native draw proc.
	CHECK(!NQDMakeBitBltPlans(64, 0, 0, 16, 64, 0, 0, -16,
		8, 1, 1, &src, &dst));
	CHECK(!NQDMakeBitBltPlans(4, -8, 0, 16, 64, 0, 0, 16,
		8, 1, 1, &src, &dst));
	CHECK(NQDMakeBitBltPlans(0x1000, -4, 0, 16, 0x1100, 0, 0, 16,
		8, 2, 1, &src, &dst));
	CHECK(NQDBitBltPlansWithinGuestRange(src, dst, 0x0800, 0x1000));
	CHECK(!NQDBitBltPlansWithinGuestRange(src, dst, 0x1000, 0x0200));
	CHECK(!NQDPlanWithinGuestRange(src, 0xfffffff0u, 32));

	NQDBitBltHookInput hook = {};
	hook.simple_shape = true;
	hook.transfer_mode = 0;
	hook.route_count = 1;
	hook.src_base = 0x1000;
	hook.src_row_bytes = -16;
	hook.src_x = -4;
	hook.src_y = 0;
	hook.src_depth = 8;
	hook.dst_base = 0x3000;
	hook.dst_row_bytes = -16;
	hook.dst_x = 0;
	hook.dst_y = 0;
	hook.dst_depth = 8;
	hook.width = 8;
	hook.height = 2;
	hook.ram_base = 0x0800;
	hook.ram_size = 0x1000;
	hook.framebuffer_base = 0x3000;
	hook.framebuffer_size = 0x0200;
	// RAM -> screen is the normal accelerated presentation path.
	CHECK(NQDPlanBitBltHook(hook, &src, &dst));
	// Screen -> screen is the same-surface scroll path; screen -> RAM must also
	// remain admitted for an isomorphic copy back into an offscreen PixMap.
	hook.src_base = 0x3004;
	CHECK(NQDPlanBitBltHook(hook, &src, &dst));
	hook.dst_base = 0x1000;
	CHECK(NQDPlanBitBltHook(hook, &src, &dst));
	// RED on origin/main: its uint32 base + signed offset wrapped this exact
	// 2 + (-4) case to guest 0xfffffffe and the hook had no mapped-storage gate.
	hook.src_base = 2; // signed negative X now falls outside RAM and framebuffer
	CHECK(!NQDPlanBitBltHook(hook, &src, &dst));
	hook.src_base = 0x1000;
	hook.dst_base = 0x3000;
	hook.src_depth = hook.dst_depth = 12;
	CHECK(!NQDPlanBitBltHook(hook, &src, &dst));
	hook.src_depth = hook.dst_depth = 8;
	hook.dst_row_bytes = 16;
	CHECK(!NQDPlanBitBltHook(hook, &src, &dst));

	// #2170: fill/invert write one destination span with the same storage gate.
	NQDFillRectInput fill = {};
	fill.dst_base = 0x3000;
	fill.dst_row_bytes = 16;
	fill.dst_x = 0;
	fill.dst_y = 0;
	fill.dst_depth = 8;
	fill.width = 8;
	fill.height = 2;
	fill.ram_base = 0x0800;
	fill.ram_size = 0x1000;
	fill.framebuffer_base = 0x3000;
	fill.framebuffer_size = 0x0200;
	NQDRowPlan fp;
	CHECK(NQDPlanFillRect(fill, &fp));            // on-screen fill: the normal path
	CHECK(fp.first_addr == 0x3000 && fp.row_step == 16 && fp.width_bytes == 8 && fp.row_count == 2);
	fill.dst_base = 0x1000;
	CHECK(NQDPlanFillRect(fill, &fp));            // offscreen PixMap in guest RAM
	fill.dst_depth = 32;
	fill.width = 4;
	CHECK(NQDPlanFillRect(fill, &fp) && fp.width_bytes == 16);
	// The old draw path wrote Mac2HostAddr(2 + (-4)) = guest 0xfffffffe: refuse it.
	fill.dst_depth = 8;
	fill.width = 8;
	fill.dst_base = 2;
	fill.dst_x = -4;
	CHECK(!NQDPlanFillRect(fill, &fp));
	// A base outside RAM and the framebuffer falls back to guest QuickDraw.
	fill.dst_x = 0;
	fill.dst_base = 0x5000;
	CHECK(!NQDPlanFillRect(fill, &fp));
	// A span that starts inside the framebuffer but runs past its end is refused.
	fill.dst_base = 0x3000;
	fill.height = 64;
	CHECK(!NQDPlanFillRect(fill, &fp));
	// Unsupported depth and zero rowBytes are refused rather than guessed.
	fill.height = 2;
	fill.dst_depth = 12;
	CHECK(!NQDPlanFillRect(fill, &fp));
	fill.dst_depth = 8;
	fill.dst_row_bytes = 0;
	CHECK(!NQDPlanFillRect(fill, &fp));

	printf("test_nqd_geometry: RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
