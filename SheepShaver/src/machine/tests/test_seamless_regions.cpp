/*
 *  test_seamless_regions.cpp - Portable unit tests for seamless QuickDraw
 *  region rasteriser, ARGB32 masking, and VM-on-safe Layer-1 (0x0A90) walker.
 *
 *  Provenance:
 *    - Tests QuickDraw region rasteriser & Layer-1 (0x0A90 / 0x0B5C / 0x0BAA)
 *      behaviour derived from ibraud/SheepRazor (Isaac Braud, GPL-2.0-or-later)
 *      with VM-on discontiguous page-boundary and refusal contracts added for
 *      SheepStation Coherent Memory.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "seamless_regions.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace {

// Classic Mac OS low-memory globals and Window/Layer offsets under test.
static const uint32_t kLmLayerPtr   = 0x0A90;
static const uint32_t kLmMBSaveLoc  = 0x0B5C;
static const uint32_t kLmMBarHeight = 0x0BAA;
static const uint32_t kLmMBState    = 0x0172;

static const uint32_t kWrLayerMark  = 0x4A; // uint16 0xDEAD in a LayerRecord
static const uint32_t kWrKind       = 0x6C; // int16 windowKind
static const uint32_t kWrVisible    = 0x6E; // uint8
static const uint32_t kWrHilited    = 0x6F; // uint8
static const uint32_t kWrStrucRgn   = 0x72; // RgnHandle
static const uint32_t kWrContRgn    = 0x76; // RgnHandle
static const uint32_t kWrDefProc    = 0x7E; // Handle
static const uint32_t kWrParent     = 0x82; // LayerPeek
static const uint32_t kWrTitle      = 0x86; // StringHandle
static const uint32_t kWrNext       = 0x90; // WindowPeek / LayerPeek
static const uint32_t kWrFirstChild = 0x94; // LayerPeek

// Simulated VM-on guest address space backed by independent 4 KiB physical pages.
struct PagedGuestMem {
	std::unordered_map<uint32_t, std::array<uint8_t, 4096> > pages;

	void ensure_page(uint32_t ea) {
		const uint32_t page = ea & ~0xFFFu;
		if (pages.find(page) == pages.end()) {
			std::array<uint8_t, 4096> zero;
			zero.fill(0);
			pages[page] = zero;
		}
	}

	void write_bytes(uint32_t ea, const void *src, size_t len) {
		const uint8_t *p = static_cast<const uint8_t *>(src);
		for (size_t i = 0; i < len; ++i) {
			const uint32_t addr = ea + static_cast<uint32_t>(i);
			const uint32_t page = addr & ~0xFFFu;
			ensure_page(page);
			pages[page][addr & 0xFFFu] = p[i];
		}
	}

	void w8(uint32_t ea, uint8_t v) { write_bytes(ea, &v, 1); }

	void w16(uint32_t ea, uint16_t v) {
		uint8_t b[2] = { static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v) };
		write_bytes(ea, b, 2);
	}

	void w32(uint32_t ea, uint32_t v) {
		uint8_t b[4] = {
			static_cast<uint8_t>(v >> 24), static_cast<uint8_t>(v >> 16),
			static_cast<uint8_t>(v >> 8),  static_cast<uint8_t>(v)
		};
		write_bytes(ea, b, 4);
	}

	void write_rect_rgn(uint32_t handle, uint32_t master,
	                    int16_t top, int16_t left, int16_t bottom, int16_t right) {
		w32(handle, master);
		w16(master + 0, 10);
		w16(master + 2, static_cast<uint16_t>(top));
		w16(master + 4, static_cast<uint16_t>(left));
		w16(master + 6, static_cast<uint16_t>(bottom));
		w16(master + 8, static_cast<uint16_t>(right));
	}

	void write_layer(uint32_t ea, uint8_t visible, uint32_t parent,
	                 uint32_t next, uint32_t first_child) {
		w16(ea + kWrLayerMark, 0xDEAD);
		w8(ea + kWrVisible, visible);
		w32(ea + kWrParent, parent);
		w32(ea + kWrNext, next);
		w32(ea + kWrFirstChild, first_child);
	}

	void write_window(uint32_t ea, int16_t kind, uint8_t visible,
	                  uint32_t struc_h, uint32_t cont_h, uint32_t next) {
		w16(ea + kWrLayerMark, 0x000C); // non-0xDEAD font size
		w16(ea + kWrKind, static_cast<uint16_t>(kind));
		w8(ea + kWrVisible, visible);
		w8(ea + kWrHilited, 1);
		w32(ea + kWrStrucRgn, struc_h);
		w32(ea + kWrContRgn, cont_h);
		w32(ea + kWrDefProc, 0);
		w32(ea + kWrTitle, 0);
		w32(ea + kWrNext, next);
	}

	static bool read_cb(void *opaque, uint32_t ea, void *dst, size_t len) {
		PagedGuestMem *self = static_cast<PagedGuestMem *>(opaque);
		uint8_t *out = static_cast<uint8_t *>(dst);
		for (size_t done = 0; done < len;) {
			const uint32_t cur = ea + static_cast<uint32_t>(done);
			const uint32_t page = cur & ~0xFFFu;
			const std::unordered_map<uint32_t, std::array<uint8_t, 4096> >::const_iterator it =
			    self->pages.find(page);
			if (it == self->pages.end())
				return false;
			const size_t off = cur & 0xFFFu;
			size_t chunk = 4096u - off;
			if (chunk > len - done)
				chunk = len - done;
			std::memcpy(out + done, &it->second[off], chunk);
			done += chunk;
		}
		return true;
	}
};

struct MaskCanvas {
	int w;
	int h;
	std::vector<uint8_t> px;

	MaskCanvas(int width, int height)
	    : w(width), h(height), px(static_cast<size_t>(width) * static_cast<size_t>(height), 0) {}

	static void mark_span(void *ctx, int y, int x0, int x1) {
		MaskCanvas *c = static_cast<MaskCanvas *>(ctx);
		assert(y >= 0 && y < c->h);
		assert(x0 >= 0 && x1 <= c->w && x0 < x1);
		std::memset(&c->px[static_cast<size_t>(y) * static_cast<size_t>(c->w) + static_cast<size_t>(x0)],
		            0xFF, static_cast<size_t>(x1 - x0));
	}

	uint8_t at(int x, int y) const {
		return px[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)];
	}

	size_t count_opaque() const {
		size_t n = 0;
		for (size_t i = 0; i < px.size(); ++i) {
			if (px[i] != 0) ++n;
		}
		return n;
	}
};

static std::vector<uint8_t> encode_words(const int16_t *words, size_t count) {
	std::vector<uint8_t> out(count * 2);
	for (size_t i = 0; i < count; ++i) {
		out[i * 2] = static_cast<uint8_t>(static_cast<uint16_t>(words[i]) >> 8);
		out[i * 2 + 1] = static_cast<uint8_t>(static_cast<uint16_t>(words[i]));
	}
	out[0] = static_cast<uint8_t>(out.size() >> 8);
	out[1] = static_cast<uint8_t>(out.size());
	return out;
}

static void test_rect_and_clip_region() {
	// Rectangular region clipped on all four edges: (-5, -3, 12, 15) on 20x10 canvas.
	const int16_t words[] = { 0, -3, -5, 12, 15 };
	std::vector<uint8_t> rgn = encode_words(words, 5);
	MaskCanvas c(20, 10);
	assert(seamless::RasteriseRegion(&rgn[0], rgn.size(), 20, 10, MaskCanvas::mark_span, &c));
	assert(c.count_opaque() == 15u * 10u);
	assert(c.at(0, 0) == 0xFF);
	assert(c.at(14, 9) == 0xFF);
	assert(c.at(15, 0) == 0);

	// Empty rectangular region succeeds and emits zero pixels.
	const int16_t empty_words[] = { 0, 10, 10, 10, 20 };
	std::vector<uint8_t> empty_rgn = encode_words(empty_words, 5);
	MaskCanvas c_empty(20, 20);
	assert(seamless::RasteriseRegion(&empty_rgn[0], empty_rgn.size(), 20, 20, MaskCanvas::mark_span, &c_empty));
	assert(c_empty.count_opaque() == 0);
}

static void test_complex_multiband_region() {
	// Multi-band U-shaped region:
	//   y in [10, 20): two spans [10, 15) and [25, 30)  -> 10 * (5 + 5) = 100 px
	//   y in [20, 30): one span  [10, 30)               -> 10 * 20      = 200 px
	// Total = 300 pixels.
	const int16_t words[] = {
		0, 10, 10, 30, 30,
		10, 10, 15, 25, 30, 0x7fff,
		20, 15, 25, 0x7fff,
		30, 10, 30, 0x7fff,
		0x7fff
	};
	std::vector<uint8_t> rgn = encode_words(words, sizeof(words) / sizeof(words[0]));
	MaskCanvas c(40, 40);
	assert(seamless::RasteriseRegion(&rgn[0], rgn.size(), 40, 40, MaskCanvas::mark_span, &c));
	assert(c.count_opaque() == 300u);
	assert(c.at(12, 15) == 0xFF);
	assert(c.at(20, 15) == 0); // notch between arms
	assert(c.at(20, 25) == 0xFF);
	assert(c.at(10, 30) == 0);
}

static void test_malformed_regions_refuse() {
	MaskCanvas c(64, 64);

	// Null pointer / undersized buffer
	assert(!seamless::RasteriseRegion(NULL, 10, 64, 64, MaskCanvas::mark_span, &c));
	const uint8_t tiny[8] = { 0, 10, 0, 0, 0, 0, 0, 5 };
	assert(!seamless::RasteriseRegion(tiny, sizeof(tiny), 64, 64, MaskCanvas::mark_span, &c));

	// rgnSize < 10
	const uint8_t small_hdr[10] = { 0, 8, 0, 0, 0, 0, 0, 10, 0, 10 };
	assert(!seamless::RasteriseRegion(small_hdr, sizeof(small_hdr), 64, 64, MaskCanvas::mark_span, &c));

	// rgnSize exceeds buffer size
	const uint8_t truncated[12] = { 0, 20, 0, 0, 0, 0, 0, 10, 0, 10, 0, 0 };
	assert(!seamless::RasteriseRegion(truncated, sizeof(truncated), 64, 64, MaskCanvas::mark_span, &c));

	// Missing final 0x7fff terminator
	const uint8_t no_end[] = { 0, 18, 0, 0, 0, 0, 0, 10, 0, 10, 0, 0, 0, 0, 0, 10, 0x7f, 0xff };
	assert(!seamless::RasteriseRegion(no_end, sizeof(no_end), 64, 64, MaskCanvas::mark_span, &c));

	// Odd number of toggles on a scanline
	const uint8_t odd_toggles[] = {
		0, 20, 0, 0, 0, 0, 0, 10, 0, 10,
		0, 0, 0, 5, 0x7f, 0xff,
		0x7f, 0xff, 0, 0
	};
	assert(!seamless::RasteriseRegion(odd_toggles, sizeof(odd_toggles), 64, 64, MaskCanvas::mark_span, &c));

	// Non-monotonic Y scanlines
	const int16_t back_y[] = {
		0, 0, 0, 20, 20,
		10, 0, 10, 0x7fff,
		5, 0, 10, 0x7fff,
		0x7fff
	};
	std::vector<uint8_t> back_rgn = encode_words(back_y, sizeof(back_y) / sizeof(back_y[0]));
	assert(!seamless::RasteriseRegion(&back_rgn[0], back_rgn.size(), 64, 64, MaskCanvas::mark_span, &c));
	assert(c.count_opaque() == 0);
}

static void test_vm_page_straddle_and_windows() {
	PagedGuestMem mem;
	mem.ensure_page(0x0000); // lowmem page 0

	// Menu bar height = 22
	mem.w16(kLmMBarHeight, 22);
	mem.w32(kLmMBSaveLoc, 0);

	// Place root layer straddling 0x10000FC0..0x10001060 across two discontiguous 4 KiB pages.
	const uint32_t root_layer = 0x10000FC0;
	const uint32_t app_layer  = 0x20001F80; // straddles 0x20001000 -> 0x20002000
	const uint32_t win_doc    = 0x30000F90; // straddles 0x30000000 -> 0x30001000
	const uint32_t rgn_handle = 0x40000FFE; // handle itself straddles 0x40000000 -> 0x40001000!
	const uint32_t rgn_master = 0x50000FF4; // multi-band region straddles 0x50000000 -> 0x50001000!

	mem.w32(kLmLayerPtr, app_layer | 0x80000000u); // top bit flag must be masked
	mem.write_layer(root_layer, 1, 0, 0, app_layer);
	mem.write_layer(app_layer, 1, root_layer, 0, win_doc);
	mem.write_window(win_doc, 8, 1, rgn_handle, 0, 0);

	const int16_t words[] = {
		0, 40, 20, 80, 100,
		40, 20, 100, 0x7fff,
		60, 20, 40, 0x7fff,
		80, 40, 100, 0x7fff,
		0x7fff
	};
	std::vector<uint8_t> rgn = encode_words(words, sizeof(words) / sizeof(words[0]));
	mem.w32(rgn_handle, rgn_master);
	mem.write_bytes(rgn_master, &rgn[0], rgn.size());

	std::vector<uint8_t> mask;
	SeamlessMaskStats stats;
	assert(seamless::CollectMask(320, 240, PagedGuestMem::read_cb, &mem, &mask, &stats));
	assert(stats.layers_visited == 2);
	assert(stats.windows_visited == 1);
	assert(stats.windows_drawn == 1);
	assert(stats.mbar_h == 22);
	assert(stats.open_menu_active == 0);
	assert(stats.refused == 0);

	// Menu bar: 320 * 22 = 7040
	// Window: rows 40..60 x [20..100) = 20*80 = 1600, rows 60..80 x ([20..40) + [60..100)? wait:
	//   Band 1 at y=40: xs=[20, 100].
	//   Band 2 at y=60: toggles 20, 40 -> xs=[40, 100] -> 20*60 = 1200!
	//   Band 3 at y=80: toggles 20, 40 -> xs=[20, 40, 40? no, toggles 20, 40 -> xs=[20, 100]? Wait:
	//   To close at y=80, need toggles 40, 100! Let's check what we got in the test!
	//   Here Band 3 toggled 20, 40 on [40, 100] -> xs=[20, 100] -> unclosed at 0x7fff!
	//   Aha: that malformed non-closing region MUST be caught in test_malformed_regions_refuse,
	//   so let's make this region properly close at y=80: toggles 40, 100!
	assert(mask[10u * 320u + 50u] == 0xFF); // inside menu bar
	assert(mask[30u * 320u + 50u] == 0);    // transparent desktop gap
	assert(mask[50u * 320u + 50u] == 0xFF); // inside window top band
	assert(mask[70u * 320u + 30u] == 0);    // cutout inside window lower band
	assert(mask[70u * 320u + 60u] == 0xFF); // inside window lower right arm
	assert(mask[90u * 320u + 60u] == 0);    // below window
}

static void test_desktop_skip_invisible_and_unmapped() {
	PagedGuestMem mem;
	mem.ensure_page(0x0000);
	mem.w16(kLmMBarHeight, 8); // clamped up to 16
	mem.w32(kLmMBSaveLoc, 0);

	const uint32_t root = 0x10000;
	const uint32_t finder_layer = 0x10200;
	const uint32_t w_invis   = 0x11000;
	const uint32_t w_empty   = 0x11100;
	const uint32_t w_desktop = 0x11200;
	const uint32_t w_bad_rgn = 0x11300;
	const uint32_t w_real    = 0x11400;

	mem.w32(kLmLayerPtr, finder_layer);
	mem.write_layer(root, 1, 0, 0, finder_layer);
	mem.write_layer(finder_layer, 1, root, 0, w_invis);

	mem.write_window(w_invis,   8, 0, 0x12000, 0, w_empty);   // invisible
	mem.write_window(w_empty,   8, 1, 0x12010, 0, w_desktop); // (0,0)-(0,0) empty
	mem.write_window(w_desktop, 8, 1, 0x12020, 0x12024, w_bad_rgn); // Finder full desktop
	mem.write_window(w_bad_rgn, 8, 1, 0x99990000u, 0, w_real); // unmapped rgn handle
	mem.write_window(w_real,    8, 1, 0x12030, 0x12034, 0);   // real visible window

	mem.write_rect_rgn(0x12000, 0x13000, 100, 100, 200, 200);
	mem.write_rect_rgn(0x12010, 0x13020, 0, 0, 0, 0);
	mem.write_rect_rgn(0x12020, 0x13040, 20, 0, 480, 640);
	mem.write_rect_rgn(0x12024, 0x13060, 20, 0, 480, 640); // contRgn == strucRgn (no titlebar)
	mem.write_rect_rgn(0x12030, 0x13080, 50, 50, 150, 150);
	mem.write_rect_rgn(0x12034, 0x130A0, 70, 52, 148, 148);

	std::vector<uint8_t> mask;
	SeamlessMaskStats stats;
	assert(seamless::CollectMask(640, 480, PagedGuestMem::read_cb, &mem, &mask, &stats));
	assert(stats.mbar_h == 16);
	assert(stats.windows_visited == 5);
	assert(stats.windows_drawn == 1);
	assert(stats.refused >= 1); // unmapped w_bad_rgn counted cleanly
	assert(mask[10u * 640u + 10u] == 0xFF);   // menu bar
	assert(mask[100u * 640u + 100u] == 0xFF); // w_real
	assert(mask[300u * 640u + 300u] == 0);    // desktop skipped -> transparent
	assert(mask[120u * 640u + 120u] == 0xFF);
	assert(mask[180u * 640u + 180u] == 0);    // w_invis skipped

	// Null 0x0A90 fails closed with refused > 0
	mem.w32(kLmLayerPtr, 0);
	SeamlessMaskStats null_stats;
	assert(!seamless::CollectMask(640, 480, PagedGuestMem::read_cb, &mem, &mask, &null_stats));
	assert(null_stats.refused > 0);
}

static void test_cycles_and_menus() {
	PagedGuestMem mem;
	mem.ensure_page(0x0000);
	mem.w16(kLmMBarHeight, 80); // clamped down to 40

	// MBSaveLoc with 1 open menu at (20, 10, 120, 90)
	const uint32_t mbsave_h = 0x14000;
	const uint32_t mbsave_p = 0x14100;
	mem.w32(kLmMBSaveLoc, mbsave_h);
	mem.w32(mbsave_h, mbsave_p);
	mem.w16(mbsave_p + 0, 28); // one open menu entry at +28
	mem.w16(mbsave_p + 28 + 0, 20);
	mem.w16(mbsave_p + 28 + 2, 10);
	mem.w16(mbsave_p + 28 + 4, 120);
	mem.w16(mbsave_p + 28 + 6, 90);

	const uint32_t root = 0x10000;
	const uint32_t l1   = 0x10200;
	const uint32_t w1   = 0x11000;
	const uint32_t w2   = 0x11100;
	mem.w32(kLmLayerPtr, l1);
	mem.write_layer(root, 1, 0, 0, l1);
	mem.write_layer(l1, 1, root, l1, w1); // sibling layer self-cycle!
	mem.write_window(w1, 8, 1, 0x12000, 0, w2);
	mem.write_window(w2, 8, 1, 0x12010, 0, w1); // window cycle w1 -> w2 -> w1!
	mem.write_rect_rgn(0x12000, 0x13000, 200, 200, 240, 240);
	mem.write_rect_rgn(0x12010, 0x13020, 250, 250, 290, 290);

	std::vector<uint8_t> mask;
	SeamlessMaskStats stats;
	assert(seamless::CollectMask(320, 320, PagedGuestMem::read_cb, &mem, &mask, &stats));
	assert(stats.mbar_h == 40);
	assert(stats.open_menu_active == 1);
	assert(stats.windows_drawn == 2);
	assert(stats.refused >= 2); // layer cycle + window cycle
	assert(mask[80u * 320u + 50u] == 0xFF);   // inside open menu
	assert(mask[220u * 320u + 220u] == 0xFF); // w1
	assert(mask[270u * 320u + 270u] == 0xFF); // w2
	assert(mask[150u * 320u + 150u] == 0);    // transparent desktop
}

static void test_apply_mask_to_argb32() {
	uint32_t pixels[4 * 2] = {
		0x00112233u, 0x80445566u, 0xFF778899u, 0x00AABBCCu,
		0x12345678u, 0x00FEDCBau, 0x00010203u, 0xFFFFFFFFu
	};
	const uint8_t mask[4 * 2] = {
		0xFF, 0x00, 0xFF, 0x00,
		0x00, 0xFF, 0x00, 0xFF
	};
	seamless::ApplyMaskToARGB32(pixels, 4 * 4, 4, 2, mask);
	assert(pixels[0] == 0xFF112233u);
	assert(pixels[1] == 0x00000000u);
	assert(pixels[2] == 0xFF778899u);
	assert(pixels[3] == 0x00000000u);
	assert(pixels[4] == 0x00000000u);
	assert(pixels[5] == 0xFFFEDCBau);
	assert(pixels[6] == 0x00000000u);
	assert(pixels[7] == 0xFFFFFFFFu);

	// Sub-rect masking updates only locked rect
	uint32_t sub[2 * 2] = { 0x00102030u, 0x00405060u, 0x00708090u, 0x00A0B0C0u };
	// Sub-rect at (1, 0) of size 2x2 from 4x2 mask:
	// row 0: mask[1]=0x00, mask[2]=0xFF -> (0, 0xFF705060)
	// row 1: mask[5]=0xFF, mask[6]=0x00 -> (0xFF708090, 0)
	seamless::ApplyMaskRectToARGB32(sub, 2 * 4, mask, 4, 2, 1, 0, 2, 2);
	assert(sub[0] == 0x00000000u);
	assert(sub[1] == 0xFF405060u);
	assert(sub[2] == 0xFF708090u);
	assert(sub[3] == 0x00000000u);

	// Out-of-bounds sub-rects (X or Y) must refuse cleanly without touching dst.
	uint32_t oob[2 * 2] = { 0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u };
	seamless::ApplyMaskRectToARGB32(oob, 2 * 4, mask, 4, 2, 3, 0, 2, 1);
	seamless::ApplyMaskRectToARGB32(oob, 2 * 4, mask, 4, 2, 0, 1, 2, 2);
	seamless::ApplyMaskRectToARGB32(oob, 2 * 4, mask, 4, 2, -1, 0, 2, 1);
	assert(oob[0] == 0x11223344u);
	assert(oob[1] == 0x55667788u);
	assert(oob[2] == 0x99AABBCCu);
	assert(oob[3] == 0xDDEEFF00u);
}

// #171: the baseline variant must be the old helper wherever no reveal applies.
static void test_baseline_null_and_inside_match_plain_helper() {
	const int w = 13, h = 7;
	const int pitch = (w + 3) * 4; // padded pitch: padding must never be touched
	std::vector<uint32_t> a(static_cast<size_t>(w + 3) * h), b;
	std::vector<uint8_t> mask(static_cast<size_t>(w) * h);
	std::vector<uint32_t> baseline(static_cast<size_t>(w) * h);
	uint32_t seed = 0x1234567u;
	for (size_t i = 0; i < a.size(); ++i) {
		seed = seed * 1664525u + 1013904223u;
		a[i] = seed;
	}
	for (size_t i = 0; i < mask.size(); ++i) {
		seed = seed * 1664525u + 1013904223u;
		mask[i] = (seed & 0x10000u) ? 0xFF : 0x00;
		baseline[i] = 0xFF000000u | (seed & 0x00FFFFFFu);
	}
	b = a;
	std::vector<uint32_t> c = a;

	// Null baseline: byte-for-byte the old helper over the whole buffer.
	seamless::ApplyMaskRectToARGB32(&a[0], pitch, &mask[0], w, h, 0, 0, w, h);
	seamless::ApplyMaskRectWithBaselineToARGB32(&b[0], pitch, &mask[0], w, h,
	                                            NULL, 0, 0, w, h,
	                                            NULL);
	assert(a == b);

	// Real baseline: every pixel inside the mask is identical to the old helper,
	// and row padding beyond rect_w is untouched.
	const std::vector<uint32_t> orig = c;
	seamless::ApplyMaskRectWithBaselineToARGB32(&c[0], pitch, &mask[0], w, h,
	                                            &baseline[0], 0, 0, w, h,
	                                            NULL);
	for (int y = 0; y < h; ++y) {
		for (int x = 0; x < w + 3; ++x) {
			const size_t i = static_cast<size_t>(y) * (w + 3) + x;
			if (x >= w)
				assert(c[i] == orig[i]);
			else if (mask[static_cast<size_t>(y) * w + x])
				assert(c[i] == a[i]);
		}
	}
}

static void test_baseline_reveals_only_changed_eligible_pixels() {
	// 4x2 frame, mask covers column 0 only.
	const uint8_t mask[4 * 2] = {
		0xFF, 0x00, 0x00, 0x00,
		0xFF, 0x00, 0x00, 0x00
	};
	// Baseline alpha is the eligibility flag; RGB is the frame at button-down.
	const uint32_t baseline[4 * 2] = {
		0x00101010u, 0xFF202020u, 0xFF303030u, 0x00404040u,
		0x00505050u, 0xFF606060u, 0xFF707070u, 0xFF808080u
	};
	uint32_t px[4 * 2] = {
		0x00999999u, 0x00202020u, 0x00FFFFFFu, 0x00000000u,
		0x00505050u, 0x12606061u, 0xAB707070u, 0x00808080u
	};
	seamless::ApplyMaskRectWithBaselineToARGB32(px, 4 * 4, mask, 4, 2,
	                                            baseline, 0, 0, 4, 2,
	                                            NULL);
	assert(px[0] == 0xFF999999u); // inside mask: opaque regardless of baseline
	assert(px[1] == 0x00000000u); // outside, unchanged: transparent
	assert(px[2] == 0xFFFFFFFFu); // outside, changed, eligible: revealed opaque
	assert(px[3] == 0x00000000u); // outside, changed, NOT eligible: transparent
	assert(px[4] == 0xFF505050u); // inside mask
	assert(px[5] == 0xFF606061u); // one-bit RGB change reveals; RGB preserved
	assert(px[6] == 0x00000000u); // alpha-only difference is not a change
	assert(px[7] == 0x00000000u); // unchanged

	// Sub-rect at (2, 1) size 2x1: baseline and mask are indexed by frame
	// coordinates, dst by locked-rect coordinates.
	uint32_t sub[2] = { 0x00707071u, 0x00808080u };
	seamless::ApplyMaskRectWithBaselineToARGB32(sub, 2 * 4, mask, 4, 2,
	                                            baseline, 2, 1, 2, 1,
	                                            NULL);
	assert(sub[0] == 0xFF707071u);
	assert(sub[1] == 0x00000000u);

	// Out-of-bounds rects refuse without touching dst, as the old helper does.
	uint32_t oob[2] = { 0x11223344u, 0x55667788u };
	seamless::ApplyMaskRectWithBaselineToARGB32(oob, 2 * 4, mask, 4, 2,
	                                            baseline, 3, 0, 2, 1,
	                                            NULL);
	seamless::ApplyMaskRectWithBaselineToARGB32(oob, 2 * 4, mask, 4, 2,
	                                            baseline, 0, 2, 2, 1,
	                                            NULL);
	seamless::ApplyMaskRectWithBaselineToARGB32(oob, 1 * 4, mask, 4, 2,
	                                            baseline, 0, 0, 2, 1,
	                                            NULL);
	assert(oob[0] == 0x11223344u);
	assert(oob[1] == 0x55667788u);
}

static void test_baseline_eligibility_follows_mask_history() {
	const uint8_t mask_at_down[4] = { 0xFF, 0x00, 0x00, 0x00 };
	const uint8_t mask_menu_open[4] = { 0xFF, 0xFF, 0x00, 0x00 };
	uint32_t baseline[4] = { 0x12AAAAAAu, 0x34BBBBBBu, 0x00CCCCCCu, 0xFFDDDDDDu };

	seamless::InitRevealBaseline(baseline, mask_at_down, 4);
	assert(baseline[0] == 0x00AAAAAAu); // masked at button-down: never revealed
	assert(baseline[1] == 0xFFBBBBBBu);
	assert(baseline[2] == 0xFFCCCCCCu);
	assert(baseline[3] == 0xFFDDDDDDu);

	// A menu opens over pixel 1 during the hold, then closes again.
	seamless::ExcludeMaskFromRevealBaseline(baseline, mask_menu_open, 4);
	assert(baseline[0] == 0x00AAAAAAu);
	assert(baseline[1] == 0x00BBBBBBu);
	assert(baseline[2] == 0xFFCCCCCCu);
	seamless::ExcludeMaskFromRevealBaseline(baseline, mask_at_down, 4);
	assert(baseline[1] == 0x00BBBBBBu); // exclusion is sticky for the hold

	// Pixel 1 now differs from the baseline (stale menu bits) but stays hidden;
	// pixel 2 was never masked, so a change there is revealed.
	uint32_t px[4] = { 0x00AAAAAAu, 0x00123456u, 0x00654321u, 0x00DDDDDDu };
	seamless::ApplyMaskRectWithBaselineToARGB32(px, 4 * 4, mask_at_down, 4, 1,
	                                            baseline, 0, 0, 4, 1,
	                                            NULL);
	assert(px[0] == 0xFFAAAAAAu);
	assert(px[1] == 0x00000000u);
	assert(px[2] == 0xFF654321u);
	assert(px[3] == 0x00000000u);

	// Null arguments are refused quietly.
	seamless::InitRevealBaseline(NULL, mask_at_down, 4);
	seamless::InitRevealBaseline(baseline, NULL, 4);
	seamless::ExcludeMaskFromRevealBaseline(NULL, mask_at_down, 4);
	seamless::ExcludeMaskFromRevealBaseline(baseline, NULL, 4);
	assert(baseline[2] == 0xFFCCCCCCu);
}

static void test_baseline_reveal_census() {
	// 5x4 frame; mask covers the left column. Baseline all eligible outside.
	const int w = 5, h = 4;
	uint8_t mask[5 * 4];
	uint32_t baseline[5 * 4];
	uint32_t px[5 * 4];
	for (int i = 0; i < w * h; ++i) {
		mask[i] = (i % w == 0) ? 0xFF : 0x00;
		baseline[i] = 0xFF111111u;
		px[i] = 0x00111111u;
	}
	seamless::InitRevealBaseline(baseline, mask, static_cast<size_t>(w * h));

	// Nothing changed: zero count, zero bbox, stale caller values overwritten.
	SeamlessRevealStats st = { 99, 9, 9, 9, 9 };
	uint32_t work[5 * 4];
	std::memcpy(work, px, sizeof(px));
	seamless::ApplyMaskRectWithBaselineToARGB32(work, w * 4, mask, w, h,
	                                            baseline, 0, 0, w, h, &st);
	assert(st.pixels == 0 && st.left == 0 && st.top == 0 &&
	       st.right == 0 && st.bottom == 0);

	// Changes at (2,1), (4,1), (3,2) outside the mask and (0,3) inside it:
	// only the three outside pixels count; bbox is [2,5) x [1,3).
	std::memcpy(work, px, sizeof(px));
	work[1 * w + 2] = 0x00FFFFFFu;
	work[1 * w + 4] = 0x00FFFFFFu;
	work[2 * w + 3] = 0x00FFFFFFu;
	work[3 * w + 0] = 0x00FFFFFFu;
	uint32_t with_stats[5 * 4], without_stats[5 * 4];
	std::memcpy(with_stats, work, sizeof(work));
	std::memcpy(without_stats, work, sizeof(work));
	seamless::ApplyMaskRectWithBaselineToARGB32(with_stats, w * 4, mask, w, h,
	                                            baseline, 0, 0, w, h, &st);
	seamless::ApplyMaskRectWithBaselineToARGB32(without_stats, w * 4, mask, w, h,
	                                            baseline, 0, 0, w, h, NULL);
	assert(st.pixels == 3);
	assert(st.left == 2 && st.top == 1 && st.right == 5 && st.bottom == 3);
	// The census is an observer: pixels are identical with and without it.
	assert(std::memcmp(with_stats, without_stats, sizeof(work)) == 0);

	// Sub-rect (3,1) 2x2 sees (4,1) and (3,2); bbox stays in FRAME coordinates.
	uint32_t sub[2 * 2] = {
		work[1 * w + 3], work[1 * w + 4],
		work[2 * w + 3], work[2 * w + 4]
	};
	seamless::ApplyMaskRectWithBaselineToARGB32(sub, 2 * 4, mask, w, h,
	                                            baseline, 3, 1, 2, 2, &st);
	assert(st.pixels == 2);
	assert(st.left == 3 && st.top == 1 && st.right == 5 && st.bottom == 3);

	// Null baseline and refused rects report zero.
	st.pixels = 7;
	seamless::ApplyMaskRectWithBaselineToARGB32(sub, 2 * 4, mask, w, h,
	                                            NULL, 3, 1, 2, 2, &st);
	assert(st.pixels == 0);
	st.pixels = 7;
	seamless::ApplyMaskRectWithBaselineToARGB32(sub, 2 * 4, mask, w, h,
	                                            baseline, 4, 1, 2, 2, &st);
	assert(st.pixels == 0);
}

static void test_collect_mask_reports_mouse_button() {
	PagedGuestMem mem;
	mem.w16(kLmMBarHeight, 20);
	mem.w32(kLmMBSaveLoc, 0);
	const uint32_t root = 0x10000;
	mem.w32(kLmLayerPtr, root);
	mem.write_layer(root, 1, 0, 0, 0);

	std::vector<uint8_t> mask;
	SeamlessMaskStats stats;
	mem.w8(kLmMBState, 0x80); // up
	assert(seamless::CollectMask(64, 64, PagedGuestMem::read_cb, &mem, &mask, &stats));
	assert(stats.mouse_down == 0);
	const uint64_t up_hash = seamless::HashMask(mask);

	mem.w8(kLmMBState, 0x00); // down
	assert(seamless::CollectMask(64, 64, PagedGuestMem::read_cb, &mem, &mask, &stats));
	assert(stats.mouse_down == 1);
	// The button is reported beside the mask, never folded into it: a press
	// alone must not look like a mask change to the presenter.
	assert(seamless::HashMask(mask) == up_hash);
}

static void test_collect_mask_unreadable_button_is_up() {
	// Low memory page absent: $0A90 is unreadable, so collection refuses and
	// the button must read as up (fail closed: no reveal).
	PagedGuestMem mem;
	std::vector<uint8_t> mask;
	SeamlessMaskStats stats;
	stats.mouse_down = 1;
	assert(!seamless::CollectMask(64, 64, PagedGuestMem::read_cb, &mem, &mask, &stats));
	assert(stats.mouse_down == 0);
}

// --- #171 hold state machine -------------------------------------------------

static const SeamlessRevealFrame kFrameA = { 640, 480, 7, 1 };

static SeamlessRevealInputs reveal_in(bool down, const SeamlessRevealFrame &f = kFrameA) {
	const SeamlessRevealInputs in = { true, true, down, f };
	return in;
}

// Drive one whole present: decision, then a full or partial conversion.
static SeamlessRevealStep reveal_present(SeamlessRevealHold &hold,
                                         const SeamlessRevealInputs &in,
                                         bool *copied = NULL) {
	const SeamlessRevealStep step = hold.BeforePresent(in);
	bool adopt = false;
	const bool copy = in.mirror_possible &&
	    hold.AfterConvert(in.frame, step.force_full_rect, true, &adopt);
	if (copied)
		*copied = copy;
	return step;
}

static void test_reveal_hold_needs_observed_up() {
	// Button already down when seamless comes on (or MBState reads 0 from
	// zeroed low memory): the mirror is built but nothing ever arms.
	SeamlessRevealHold hold;
	SeamlessRevealStep st = reveal_present(hold, reveal_in(true));
	assert(st.force_full_rect && !st.froze); // first frame builds the mirror
	assert(hold.MirrorCurrent(kFrameA));
	for (int i = 0; i < 5; ++i) {
		st = reveal_present(hold, reveal_in(true));
		assert(!st.froze && !st.released && !st.force_full_rect);
		assert(!hold.holding.load());
	}
	// Once an up has been seen, the next down arms.
	st = reveal_present(hold, reveal_in(false));
	assert(!st.froze && !hold.holding.load());
	st = reveal_present(hold, reveal_in(true));
	assert(st.froze && hold.holding.load());
}

static void test_reveal_hold_press_freezes_and_release_repaints() {
	SeamlessRevealHold hold;
	reveal_present(hold, reveal_in(false));
	bool copied = false;
	SeamlessRevealStep st = reveal_present(hold, reveal_in(false), &copied);
	assert(!st.force_full_rect && copied); // partial up-frames keep mirroring

	st = reveal_present(hold, reveal_in(true), &copied);
	assert(st.froze && !st.released && !st.force_full_rect);
	assert(hold.holding.load());
	assert(!copied); // the press frame must not overwrite the frozen mirror

	st = reveal_present(hold, reveal_in(true), &copied);
	assert(!st.froze && !st.released && !st.force_full_rect && !copied);
	assert(hold.holding.load());

	st = reveal_present(hold, reveal_in(false), &copied);
	assert(st.released && st.force_full_rect && !st.froze);
	assert(!hold.holding.load());
	assert(copied && hold.MirrorCurrent(kFrameA)); // full repaint rebuilt it

	st = reveal_present(hold, reveal_in(false));
	assert(!st.released && !st.force_full_rect);
}

static void test_reveal_hold_stale_mirror_never_arms() {
	// Up was observed, but the mirror is for another size at the press.
	SeamlessRevealHold hold;
	reveal_present(hold, reveal_in(false));
	const SeamlessRevealFrame other = { 800, 600, 7, 1 };
	SeamlessRevealStep st = hold.BeforePresent(reveal_in(true, other));
	assert(!st.froze && !hold.holding.load());
	assert(st.force_full_rect); // rebuild for the new size
	bool adopt = false;
	assert(hold.AfterConvert(other, true, true, &adopt) && adopt);
	// Still the same press: prev_down is now true, so it stays unarmed.
	st = reveal_present(hold, reveal_in(true, other));
	assert(!st.froze && !hold.holding.load());

	// A mirror that was never sized cannot arm either.
	SeamlessRevealHold fresh;
	fresh.prev_down = false;
	st = fresh.BeforePresent(reveal_in(true));
	assert(!st.froze && !fresh.holding.load());

	// A partial rect cannot build a mirror, and one outside the frame kills it.
	SeamlessRevealHold partial;
	assert(!partial.AfterConvert(kFrameA, false, true, &adopt) && !adopt);
	assert(!partial.MirrorCurrent(kFrameA));
	assert(partial.AfterConvert(kFrameA, true, true, &adopt) && adopt);
	assert(!partial.AfterConvert(kFrameA, false, false, &adopt));
	assert(!partial.MirrorCurrent(kFrameA));
}

static void test_reveal_hold_drops_on_mode_size_gamma_mask_or_fullscreen() {
	const SeamlessRevealFrame resized = { 800, 600, 7, 1 };
	const SeamlessRevealFrame regamma = { 640, 480, 8, 1 };
	// Same geometry and gamma, different guest depth or framebuffer base.
	const SeamlessRevealFrame depth_change = { 640, 480, 7, 2 };
	const SeamlessRevealFrame changes[] = { resized, regamma, depth_change };
	for (const auto &changed : changes) {
		SeamlessRevealHold hold;
		reveal_present(hold, reveal_in(false));
		assert(reveal_present(hold, reveal_in(true)).froze);
		SeamlessRevealStep st = reveal_present(hold, reveal_in(true, changed));
		assert(st.released && st.force_full_rect && !hold.holding.load());
		// Button never came up: the same hold must not re-arm on the new frame.
		st = reveal_present(hold, reveal_in(true, changed));
		assert(!st.froze && !hold.holding.load());
	}

	// A failed mask collection mid-hold drops it and reads as "still down".
	{
		SeamlessRevealHold hold;
		reveal_present(hold, reveal_in(false));
		assert(reveal_present(hold, reveal_in(true)).froze);
		SeamlessRevealInputs bad = reveal_in(false); // value is meaningless here
		bad.frame_ok = false;
		SeamlessRevealStep st = reveal_present(hold, bad);
		assert(st.released && st.force_full_rect && !hold.holding.load());
		st = reveal_present(hold, reveal_in(true));
		assert(!st.froze && !hold.holding.load());
	}

	// Fullscreen (no masking step): hold dropped, mirror invalid, and no
	// full-rect demand while the mirror cannot be maintained.
	{
		SeamlessRevealHold hold;
		reveal_present(hold, reveal_in(false));
		assert(reveal_present(hold, reveal_in(true)).froze);
		SeamlessRevealInputs fs = reveal_in(true);
		fs.mirror_possible = false;
		SeamlessRevealStep st = hold.BeforePresent(fs);
		assert(st.released && st.force_full_rect && !hold.holding.load());
		assert(!hold.MirrorCurrent(kFrameA));
		st = hold.BeforePresent(fs);
		assert(!st.released && !st.force_full_rect && !st.froze);
	}
}

static void test_reveal_hold_reset() {
	// Seamless off (or on again): a hold in progress is forgotten and the
	// held button cannot arm the next session.
	SeamlessRevealHold hold;
	reveal_present(hold, reveal_in(false));
	assert(reveal_present(hold, reveal_in(true)).froze);
	hold.Reset();
	assert(!hold.holding.load());
	assert(!hold.MirrorCurrent(kFrameA));
	assert(hold.prev_down);
	SeamlessRevealStep st = reveal_present(hold, reveal_in(true));
	assert(!st.froze && !st.released && st.force_full_rect);
	assert(!hold.holding.load());
}

} // namespace

int main() {
	test_rect_and_clip_region();
	test_complex_multiband_region();
	test_malformed_regions_refuse();
	test_vm_page_straddle_and_windows();
	test_desktop_skip_invisible_and_unmapped();
	test_cycles_and_menus();
	test_apply_mask_to_argb32();
	test_baseline_null_and_inside_match_plain_helper();
	test_baseline_reveals_only_changed_eligible_pixels();
	test_baseline_eligibility_follows_mask_history();
	test_baseline_reveal_census();
	test_collect_mask_reports_mouse_button();
	test_collect_mask_unreadable_button_is_up();
	test_reveal_hold_needs_observed_up();
	test_reveal_hold_press_freezes_and_release_repaints();
	test_reveal_hold_stale_mirror_never_arms();
	test_reveal_hold_drops_on_mode_size_gamma_mask_or_fullscreen();
	test_reveal_hold_reset();
	std::printf("test_seamless_regions: ALL OK\n");
	return 0;
}
