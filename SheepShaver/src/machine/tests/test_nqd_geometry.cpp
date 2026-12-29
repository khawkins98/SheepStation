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

	// 8x4 fill-planner last-row asymmetry regression: require both per-row pitch
	// bounds and total-span checks so x=7, width=2 on an 8x4 surface is rejected
	// on row 0 (and interior rows) just like the last row, across 8/16/32-bit
	// depths and both positive and negative strides.
	static const int depths[] = { 8, 16, 32 };
	for (unsigned di = 0; di < sizeof(depths) / sizeof(depths[0]); ++di) {
		const int depth = depths[di];
		const int32_t bpp = NQDBytesPerPixelForDepth(depth);
		const int32_t stride = 8 * bpp;
		const uint32_t fb_size = (uint32_t)(4 * stride);
		const int32_t strides[2] = { stride, -stride };
		for (unsigned si = 0; si < 2; ++si) {
			const int32_t signed_stride = strides[si];
			NQDFillRectInput f84 = {};
			f84.dst_base = 0x3000;
			f84.dst_row_bytes = signed_stride;
			f84.dst_depth = depth;
			f84.width = 2;
			f84.height = 1;
			f84.ram_base = 0x0800;
			f84.ram_size = 0x1000;
			f84.framebuffer_base = 0x3000;
			f84.framebuffer_size = fb_size;
			for (int32_t row = 0; row < 4; ++row) {
				f84.dst_x = 7;
				f84.dst_y = row;
				CHECK(!NQDPlanFillRect(f84, &fp));
				f84.dst_x = 8;
				f84.width = 1;
				CHECK(!NQDPlanFillRect(f84, &fp));
				// In-row boundary spans (x=6,width=2 and x=7,width=1) remain valid on every row.
				f84.dst_x = 6;
				f84.width = 2;
				CHECK(NQDPlanFillRect(f84, &fp));
				f84.dst_x = 7;
				f84.width = 1;
				CHECK(NQDPlanFillRect(f84, &fp));
				f84.width = 2;
			}
			// Total-span check still rejects a valid-width row run that extends past row 3.
			f84.dst_x = 0;
			f84.dst_y = 3;
			f84.width = 8;
			f84.height = 2;
			CHECK(!NQDPlanFillRect(f84, &fp));
			// Out-of-row negative X (< -8 pixels) is rejected even when inside total RAM span.
			f84.dst_base = 0x1100;
			f84.dst_x = -9;
			f84.dst_y = 0;
			f84.width = 2;
			f84.height = 1;
			CHECK(!NQDPlanFillRect(f84, &fp));
		}
	}

	// Same-surface overlap traversal direction checks: downward scroll with
	// positive stride (or upward scroll with negative stride) would clobber
	// unread rows and must fail closed, while matching traversal and same-row
	// horizontal overlaps remain admitted.
	CHECK(NQDMakeBitBltPlans(0x3000, 0, 0, -32, 0x3000, 0, 1, -32, 4, 3, 4, &src, &dst));
	CHECK(NQDPlanOverlapTraversalSafe(src, dst));
	CHECK(NQDMakeBitBltPlans(0x3000, 0, 0, 32, 0x3000, 0, 1, 32, 4, 3, 4, &src, &dst));
	CHECK(!NQDPlanOverlapTraversalSafe(src, dst));
	CHECK(NQDMakeBitBltPlans(0x3000, 0, 1, 32, 0x3000, 0, 0, 32, 4, 3, 4, &src, &dst));
	CHECK(NQDPlanOverlapTraversalSafe(src, dst));
	CHECK(NQDMakeBitBltPlans(0x3000, 0, 1, -32, 0x3000, 0, 0, -32, 4, 3, 4, &src, &dst));
	CHECK(!NQDPlanOverlapTraversalSafe(src, dst));
	CHECK(NQDMakeBitBltPlans(0x3000, 0, 0, 32, 0x3000, 2, 0, 32, 4, 3, 4, &src, &dst));
	CHECK(NQDPlanOverlapTraversalSafe(src, dst));

	// QuickDraw 2D admission threshold contract (63, 64, 65 pixels) and mandatory
	// fallback contracts (patterns, 16-bit surfaces, colored srcXor / notSrcXor),
	// plus explicit mutant kills on the threshold boundary.
	{
		struct AreaCase { int32_t w; int32_t h; uint64_t area; NQDDeclineClass want; };
		static const AreaCase kAreaCases[] = {
			{ 9,  7, 63u, NQD_DECLINE_SMALL },
			{ 7,  9, 63u, NQD_DECLINE_SMALL },
			{ 8,  8, 64u, NQD_DECLINE_NONE  },
			{16,  4, 64u, NQD_DECLINE_NONE  },
			{13,  5, 65u, NQD_DECLINE_NONE  },
			{ 5, 13, 65u, NQD_DECLINE_NONE  },
		};
		for (unsigned i = 0; i < sizeof(kAreaCases) / sizeof(kAreaCases[0]); ++i) {
			uint64_t px = 0u;
			// Eligible 32-bit solid fill (patCopy fg=8 and bg=12).
			CHECK(NQDClassifyFillRectPolicy(16u, 32u, 3u, 8u, 1u, 8u, 8u,
				kAreaCases[i].w, kAreaCases[i].h, &px) == kAreaCases[i].want);
			CHECK(px == kAreaCases[i].area);
			CHECK(NQDClassifyFillRectPolicy(16u, 32u, 4u, 8u, 1u, 8u, 12u,
				kAreaCases[i].w, kAreaCases[i].h, &px) == kAreaCases[i].want);
			CHECK(px == kAreaCases[i].area);
			// Eligible 32-bit simple srcCopy BitBlt (transfer_mode=0).
			CHECK(NQDClassifyBitBltPolicy(16u, 32u, 3u, 8u, 16u, 32u, 3u, 8u,
				true, 1, 0, kAreaCases[i].w, kAreaCases[i].h,
				kAreaCases[i].w, kAreaCases[i].h, &px) == kAreaCases[i].want);
			CHECK(px == kAreaCases[i].area);
		}
		// Mutant kills: shifting threshold to 63 falsely admits 63 px;
		// shifting threshold to 65 falsely declines 64 px.
		uint64_t px = 0u;
		CHECK(NQDClassifyFillRectPolicy(16u, 32u, 3u, 8u, 1u, 8u, 8u, 9, 7, &px, 63u) == NQD_DECLINE_NONE);
		CHECK(NQDClassifyFillRectPolicy(16u, 32u, 3u, 8u, 1u, 8u, 8u, 8, 8, &px, 65u) == NQD_DECLINE_SMALL);
		CHECK(NQDClassifyBitBltPolicy(16u, 32u, 3u, 8u, 16u, 32u, 3u, 8u,
			true, 1, 0, 9, 7, 9, 7, &px, 63u) == NQD_DECLINE_NONE);
		CHECK(NQDClassifyBitBltPolicy(16u, 32u, 3u, 8u, 16u, 32u, 3u, 8u,
			true, 1, 0, 8, 8, 8, 8, &px, 65u) == NQD_DECLINE_SMALL);

		// Patterns (solid_pat == 0) MUST decline as SHAPE and report pixel area.
		CHECK(NQDClassifyFillRectPolicy(16u, 32u, 3u, 8u, 0u, 8u, 8u, 20, 15, &px) == NQD_DECLINE_SHAPE);
		CHECK(px == 300u);
		// Complex BitBlt shapes (!simple_shape or route_count <= 0) decline as SHAPE with area.
		CHECK(NQDClassifyBitBltPolicy(16u, 32u, 3u, 8u, 16u, 32u, 3u, 8u,
			false, 1, 0, 16, 12, 16, 12, &px) == NQD_DECLINE_SHAPE);
		CHECK(px == 192u);
		CHECK(NQDClassifyBitBltPolicy(16u, 32u, 3u, 8u, 16u, 32u, 3u, 8u,
			true, 0, 0, 10, 10, 10, 10, &px) == NQD_DECLINE_SHAPE);
		CHECK(px == 100u);

		// 16-bit surfaces (direct 16/5-bit or cross-depth 16<->32) MUST decline as DEPTH.
		CHECK(NQDClassifyFillRectPolicy(16u, 16u, 3u, 5u, 1u, 8u, 8u, 16, 16, &px) == NQD_DECLINE_DEPTH);
		CHECK(NQDClassifyBitBltPolicy(16u, 16u, 3u, 5u, 16u, 16u, 3u, 5u,
			true, 1, 0, 16, 16, 16, 16, &px) == NQD_DECLINE_DEPTH);
		CHECK(NQDClassifyBitBltPolicy(16u, 16u, 3u, 5u, 16u, 32u, 3u, 8u,
			true, 1, 0, 16, 16, 16, 16, &px) == NQD_DECLINE_DEPTH);
		CHECK(NQDClassifyBitBltPolicy(16u, 32u, 3u, 8u, 16u, 16u, 3u, 5u,
			true, 1, 0, 16, 16, 16, 16, &px) == NQD_DECLINE_DEPTH);

		// Colored srcXor (mode=2) and notSrcXor (mode=6) MUST decline (TRANSFER at 32-bit,
		// DEPTH at 16-bit), as must patXor (10) / notPatXor (14) fills.
		CHECK(NQDClassifyBitBltPolicy(16u, 32u, 3u, 8u, 16u, 32u, 3u, 8u,
			true, 1, 2, 16, 16, 16, 16, &px) == NQD_DECLINE_TRANSFER);
		CHECK(NQDClassifyBitBltPolicy(16u, 32u, 3u, 8u, 16u, 32u, 3u, 8u,
			true, 1, 6, 16, 16, 16, 16, &px) == NQD_DECLINE_TRANSFER);
		CHECK(NQDClassifyBitBltPolicy(16u, 16u, 3u, 5u, 16u, 16u, 3u, 5u,
			true, 1, 2, 16, 16, 16, 16, &px) == NQD_DECLINE_DEPTH);
		CHECK(NQDClassifyBitBltPolicy(16u, 16u, 3u, 5u, 16u, 16u, 3u, 5u,
			true, 1, 6, 16, 16, 16, 16, &px) == NQD_DECLINE_DEPTH);
		CHECK(NQDClassifyFillRectPolicy(16u, 32u, 3u, 8u, 1u, 10u, 10u, 16, 16, &px) == NQD_DECLINE_TRANSFER);
		CHECK(NQDClassifyFillRectPolicy(16u, 32u, 3u, 8u, 1u, 14u, 14u, 16, 16, &px) == NQD_DECLINE_TRANSFER);

		// Split shape-decline accounting by operation, pixel area, and elapsed time.
		NQDShapeDeclineProfile prof = {};
		NQDRecordShapeDecline(&prof, NQD_SHAPE_OP_FILLRECT, 300u, 125u);
		NQDRecordShapeDecline(&prof, NQD_SHAPE_OP_FILLRECT, 450u, 175u);
		NQDRecordShapeDecline(&prof, NQD_SHAPE_OP_BITBLT, 192u, 90u);
		NQDRecordShapeDecline(&prof, NQD_SHAPE_OP_OTHER, 0u, 40u);
		CHECK(prof.fillrect.count == 2u && prof.fillrect.pixels == 750u && prof.fillrect.time_ns == 300u);
		CHECK(prof.bitblt.count == 1u && prof.bitblt.pixels == 192u && prof.bitblt.time_ns == 90u);
		CHECK(prof.other.count == 1u && prof.other.pixels == 0u && prof.other.time_ns == 40u);
		CHECK(NQDShapeDeclineTotalCount(prof) == 4u);
		CHECK(NQDShapeDeclineTotalPixels(prof) == 942u);
		CHECK(NQDShapeDeclineTotalTimeNs(prof) == 430u);
		// Negative control: altering one bucket breaks conservation against prior total.
		NQDShapeDeclineProfile mutated = prof;
		mutated.bitblt.count += 1u;
		CHECK(NQDShapeDeclineTotalCount(mutated) != NQDShapeDeclineTotalCount(prof));
	}

	// 16-bit admission is opt-in, exact-format and same-depth only.
	{
		uint64_t px = 0u;
		CHECK(NQDDirectBytesPerPixel(16u, 32u, 3u, 8u, false) == 4);
		CHECK(NQDDirectBytesPerPixel(16u, 32u, 4u, 8u, true) == 4);
		CHECK(NQDDirectBytesPerPixel(16u, 16u, 3u, 5u, true) == 2);
		CHECK(NQDDirectBytesPerPixel(16u, 16u, 3u, 5u, false) == 0);
		CHECK(NQDDirectBytesPerPixel(16u, 16u, 3u, 6u, true) == 0);	// 5-6-5
		CHECK(NQDDirectBytesPerPixel(16u, 16u, 4u, 5u, true) == 0);
		CHECK(NQDDirectBytesPerPixel(0u, 8u, 1u, 8u, true) == 0);	// indexed
		CHECK(NQDDirectBytesPerPixel(0u, 16u, 3u, 5u, true) == 0);

		CHECK(NQDClassifyFillRectPolicy(16u, 16u, 3u, 5u, 1u, 8u, 8u, 8, 8, &px, 64u, true) == NQD_DECLINE_NONE);
		CHECK(NQDClassifyFillRectPolicy(16u, 16u, 3u, 5u, 1u, 8u, 8u, 9, 7, &px, 64u, true) == NQD_DECLINE_SMALL);
		CHECK(NQDClassifyFillRectPolicy(16u, 16u, 3u, 5u, 0u, 8u, 8u, 8, 8, &px, 64u, true) == NQD_DECLINE_SHAPE);
		CHECK(NQDClassifyFillRectPolicy(16u, 16u, 3u, 5u, 1u, 10u, 10u, 8, 8, &px, 64u, true) == NQD_DECLINE_TRANSFER);
		CHECK(NQDClassifyBitBltPolicy(16u, 16u, 3u, 5u, 16u, 16u, 3u, 5u,
			true, 1, 0, 8, 8, 8, 8, &px, 64u, true) == NQD_DECLINE_NONE);
		CHECK(NQDClassifyBitBltPolicy(16u, 16u, 3u, 5u, 16u, 32u, 3u, 8u,
			true, 1, 0, 8, 8, 8, 8, &px, 64u, true) == NQD_DECLINE_DEPTH);
		CHECK(NQDClassifyBitBltPolicy(16u, 32u, 3u, 8u, 16u, 16u, 3u, 5u,
			true, 1, 0, 8, 8, 8, 8, &px, 64u, true) == NQD_DECLINE_DEPTH);
		CHECK(NQDClassifyBitBltPolicy(16u, 32u, 3u, 8u, 16u, 32u, 4u, 8u,
			true, 1, 0, 8, 8, 8, 8, &px, 64u, true) == NQD_DECLINE_DEPTH);
		CHECK(NQDClassifyBitBltPolicy(16u, 16u, 3u, 5u, 16u, 16u, 3u, 5u,
			true, 1, 2, 8, 8, 8, 8, &px, 64u, true) == NQD_DECLINE_TRANSFER);

		CHECK(NQDSolidPenUsable(0x6f7b6f7bu, 2));
		CHECK(!NQDSolidPenUsable(0x6f7b7fffu, 2));
		CHECK(NQDSolidPenUsable(0x00336699u, 4));
	}

	// Solid spans write exactly the requested bytes at every start and width.
	{
		alignas(8) uint8_t buf[128];
		bool exact16 = true, exact32 = true;
		const uint8_t pen16[4] = { 0x6f, 0x7b, 0x6f, 0x7b };
		const uint8_t pen32[4] = { 0x00, 0x33, 0x66, 0x99 };
		uint32_t host16, host32;
		memcpy(&host16, pen16, 4);
		memcpy(&host32, pen32, 4);
		for (uint32_t start = 0; start < 8u; start += 2u) {
			for (uint32_t len = 0; len <= 80u; len += 2u) {
				memset(buf, 0xa5, sizeof(buf));
				NQDFillSolidSpan(buf + 16u + start, host16, len);
				for (uint32_t i = 0; i < sizeof(buf); ++i) {
					const bool in = i >= 16u + start && i < 16u + start + len;
					if (buf[i] != (in ? pen16[(i - 16u - start) & 1u] : 0xa5))
						exact16 = false;
				}
				if ((start | len) & 3u)
					continue;
				memset(buf, 0xa5, sizeof(buf));
				NQDFillSolidSpan(buf + 16u + start, host32, len);
				for (uint32_t i = 0; i < sizeof(buf); ++i) {
					const bool in = i >= 16u + start && i < 16u + start + len;
					if (buf[i] != (in ? pen32[(i - 16u - start) & 3u] : 0xa5))
						exact32 = false;
				}
			}
		}
		CHECK(exact16);
		CHECK(exact32);
	}

	// Patterned-fill breakdown classification, size bucket boundaries,
	// startup-vs-interaction delta subtraction, and mutant kills (Issue #205 S4).
	{
		// Pattern kind classification from accl_params+0x280.
		CHECK(NQDClassifyPatternKind(0u) == NQD_PAT_MONO_1BIT);
		CHECK(NQDClassifyPatternKind(1u) == NQD_PAT_COLOR_PIXPAT);
		CHECK(NQDClassifyPatternKind(2u) == NQD_PAT_RGB_DITHER);
		CHECK(NQDClassifyPatternKind(3u) == NQD_PAT_OTHER);
		CHECK(NQDClassifyPatternKind(0xffffffffu) == NQD_PAT_OTHER);
		CHECK(strcmp(NQDPatternKindName(NQD_PAT_MONO_1BIT), "mono_1bit") == 0);
		CHECK(strcmp(NQDPatternKindName(NQD_PAT_COLOR_PIXPAT), "color_pixpat") == 0);
		CHECK(strcmp(NQDPatternKindName(NQD_PAT_RGB_DITHER), "rgb_dither") == 0);
		CHECK(strcmp(NQDPatternKindName(NQD_PAT_OTHER), "other") == 0);

		// Transfer/pen mode classification: prefer pen_mode when in [8..15] so
		// QuickDraw's notPatCopy (t=8, p=12) and notPatXor (t=10, p=14) stay distinct.
		CHECK(NQDClassifyFillTransferMode(8u, 8u) == NQD_TMODE_PATCOPY);
		CHECK(NQDClassifyFillTransferMode(9u, 9u) == NQD_TMODE_PATOR);
		CHECK(NQDClassifyFillTransferMode(10u, 10u) == NQD_TMODE_PATXOR);
		CHECK(NQDClassifyFillTransferMode(11u, 11u) == NQD_TMODE_PATBIC);
		CHECK(NQDClassifyFillTransferMode(8u, 12u) == NQD_TMODE_NOTPATCOPY);
		CHECK(NQDClassifyFillTransferMode(9u, 13u) == NQD_TMODE_NOTPATOR);
		CHECK(NQDClassifyFillTransferMode(10u, 14u) == NQD_TMODE_NOTPATXOR);
		CHECK(NQDClassifyFillTransferMode(11u, 15u) == NQD_TMODE_NOTPATBIC);
		CHECK(NQDClassifyFillTransferMode(8u, 0u) == NQD_TMODE_PATCOPY);
		CHECK(NQDClassifyFillTransferMode(40u, 40u) == NQD_TMODE_OTHER);

		// Size bucket boundary checks (63/64, 1023/1024, 16383/16384).
		CHECK(NQDClassifyPixelSizeBucket(0u) == NQD_SIZE_TINY);
		CHECK(NQDClassifyPixelSizeBucket(63u) == NQD_SIZE_TINY);
		CHECK(NQDClassifyPixelSizeBucket(64u) == NQD_SIZE_SMALL);
		CHECK(NQDClassifyPixelSizeBucket(1023u) == NQD_SIZE_SMALL);
		CHECK(NQDClassifyPixelSizeBucket(1024u) == NQD_SIZE_MEDIUM);
		CHECK(NQDClassifyPixelSizeBucket(16383u) == NQD_SIZE_MEDIUM);
		CHECK(NQDClassifyPixelSizeBucket(16384u) == NQD_SIZE_LARGE);
		CHECK(NQDClassifyPixelSizeBucket(49152u) == NQD_SIZE_LARGE);

		// Startup vs. steady-state delta subtraction and conservation invariants.
		NQDPatternFillProfile startup = {};
		NQDRecordPatternFillDecline(&startup, 1u, 8u, 8u, 416u, 900u);   // Finder startup PixPat small
		NQDRecordPatternFillDecline(&startup, 0u, 10u, 14u, 352u, 700u); // Finder outline 1-bit notPatXor small
		NQDRecordSolidFillSample(&startup, true, 4096u);
		NQDRecordSolidFillSample(&startup, false, 36u);

		NQDPatternFillProfile end = startup;
		NQDRecordPatternFillDecline(&end, 0u, 8u, 8u, 49u, 500u);       // 1-bit patCopy tiny
		NQDRecordPatternFillDecline(&end, 0u, 8u, 8u, 49152u, 1200u);   // 1-bit patCopy large
		NQDRecordPatternFillDecline(&end, 1u, 8u, 8u, 49152u, 1100u);   // color PixPat patCopy large
		NQDRecordPatternFillDecline(&end, 2u, 8u, 8u, 4096u, 800u);     // rgb_dither patCopy medium
		NQDRecordSolidFillSample(&end, true, 49152u);

		NQDPatternFillProfile delta = {};
		CHECK(NQDPatternFillProfileDelta(startup, end, &delta));
		CHECK(NQDPatternFillTotalCount(delta) == 4u);
		CHECK(NQDPatternFillTotalPixels(delta) == 49u + 49152u + 49152u + 4096u);
		CHECK(NQDPatternFillTotalRejectNs(delta) == 500u + 1200u + 1100u + 800u);
		CHECK(delta.cells[NQD_PAT_MONO_1BIT][NQD_TMODE_PATCOPY][NQD_SIZE_TINY].count == 1u);
		CHECK(delta.cells[NQD_PAT_MONO_1BIT][NQD_TMODE_PATCOPY][NQD_SIZE_LARGE].count == 1u);
		CHECK(delta.cells[NQD_PAT_COLOR_PIXPAT][NQD_TMODE_PATCOPY][NQD_SIZE_LARGE].count == 1u);
		CHECK(delta.cells[NQD_PAT_RGB_DITHER][NQD_TMODE_PATCOPY][NQD_SIZE_MEDIUM].count == 1u);
		// Startup-only buckets subtract cleanly to zero in the interaction delta.
		CHECK(delta.cells[NQD_PAT_COLOR_PIXPAT][NQD_TMODE_PATCOPY][NQD_SIZE_SMALL].count == 0u);
		CHECK(delta.cells[NQD_PAT_MONO_1BIT][NQD_TMODE_NOTPATXOR][NQD_SIZE_SMALL].count == 0u);
		CHECK(delta.solid_admitted[NQD_SIZE_LARGE] == 1u);
		CHECK(delta.solid_admitted[NQD_SIZE_MEDIUM] == 0u);
		CHECK(delta.solid_declined[NQD_SIZE_TINY] == 0u);

		// Mutant kill: non-monotonic counter regression (after < before) MUST fail delta.
		NQDPatternFillProfile bad_after = end;
		bad_after.cells[NQD_PAT_COLOR_PIXPAT][NQD_TMODE_PATCOPY][NQD_SIZE_SMALL].count = 0u;
		CHECK(!NQDPatternFillProfileDelta(startup, bad_after, &delta));
		NQDPatternFillProfile bad_solid = end;
		bad_solid.solid_admitted[NQD_SIZE_MEDIUM] = 0u;
		CHECK(!NQDPatternFillProfileDelta(startup, bad_solid, &delta));
	}

	printf("test_nqd_geometry: RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
