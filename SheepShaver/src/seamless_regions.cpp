/*
 *  seamless_regions.cpp - Pure QuickDraw region rasteriser & VM-on-safe
 *  Layer-1 Window/Menu mask collector for opt-in seamless desktop cutout.
 *
 *  Provenance:
 *    - QuickDraw region rasteriser & Layer-1 (0x0A90 / 0x0B5C / 0x0BAA)
 *      algorithm adapted from ibraud/SheepRazor (Isaac Braud,
 *      GPL-2.0-or-later, SheepRazor/src/seamless/seamless.cpp).
 *    - Architectural design references only (Tier 1/2, zero code copied):
 *      mcbridet/Blue (AGPL-3.0) and chromasystemprofessional/Zac-OS-9
 *      (GPL-3.0).
 *    - Unlike SheepRazor's raw RAMBaseHost / ReadMacInt* reads, every guest
 *      memory access routes through SeamlessReadFn so discontiguous VM-on
 *      Coherent Memory pages translate safely without host OOB dereferences.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#include "seamless_regions.h"

#include <cstring>
#include <unordered_set>

void SeamlessRevealHold::Reset() {
	holding.store(false, std::memory_order_release);
	mirror_valid = false;
	prev_down = true;
}

bool SeamlessRevealHold::MirrorCurrent(const SeamlessRevealFrame &frame) const {
	return mirror_valid && frame.w > 0 && frame.h > 0 &&
	       mirror.w == frame.w && mirror.h == frame.h &&
	       mirror.gamma_gen == frame.gamma_gen && mirror.mode_gen == frame.mode_gen;
}

SeamlessRevealStep SeamlessRevealHold::BeforePresent(const SeamlessRevealInputs &in) {
	SeamlessRevealStep step = { false, false, false };
	const bool current = in.mirror_possible && MirrorCurrent(in.frame);
	const bool button_known = in.mirror_possible && in.frame_ok;
	const bool down = button_known && in.mouse_down;
	bool held = holding.load(std::memory_order_relaxed);
	if (held) {
		if (!down || !current) {
			// Release, or the frozen frame no longer describes this one. The
			// full repaint clears every revealed pixel and rebuilds the mirror.
			held = false;
			mirror_valid = false;
			step.released = true;
			step.force_full_rect = true;
		}
	} else if (down && !prev_down && current) {
		// No full repaint here: whatever the guest drew since the last
		// present is in this present's dirty rect.
		held = true;
		step.froze = true;
	}
	holding.store(held, std::memory_order_release);
	// A frame without a usable mask counts as "still down": a collection that
	// fails for one frame mid-drag must not look like a fresh press, which
	// would freeze a mirror that already holds the outline.
	prev_down = button_known ? in.mouse_down : true;
	if (!in.mirror_possible)
		mirror_valid = false;
	else if (!held && !MirrorCurrent(in.frame))
		step.force_full_rect = true; // one whole frame (re)builds the mirror
	return step;
}

bool SeamlessRevealHold::AfterConvert(const SeamlessRevealFrame &frame,
                                      bool rect_is_full_frame, bool rect_in_frame,
                                      bool *adopt) {
	if (adopt)
		*adopt = false;
	if (holding.load(std::memory_order_relaxed))
		return false;
	if (!rect_in_frame || frame.w <= 0 || frame.h <= 0) {
		mirror_valid = false;
		return false;
	}
	if (rect_is_full_frame) {
		mirror = frame;
		mirror_valid = true;
		if (adopt)
			*adopt = true;
		return true;
	}
	if (MirrorCurrent(frame))
		return true;
	mirror_valid = false;
	return false;
}

namespace seamless {

namespace {

static const uint32_t kLmLayerPtr   = 0x0A90u; // CurLayer
static const uint32_t kLmMBSaveLoc  = 0x0B5Cu; // Handle to Menu Manager save area
static const uint32_t kLmMBarHeight = 0x0BAAu; // Menu bar height (int16)
static const uint32_t kLmMBState    = 0x0172u; // Mouse button: bit 7 clear = down

// Classic Mac OS LayerRecord / WindowRecord offsets.
static const uint32_t kWrLayerMark  = 0x4Au; // uint16 0xDEAD distinguishes LayerRecord
static const uint32_t kWrKind       = 0x6Cu; // int16 windowKind (2 = dialogKind)
static const uint32_t kWrVisible    = 0x6Eu; // uint8 visible
static const uint32_t kWrStrucRgn   = 0x72u; // RgnHandle strucRgn
static const uint32_t kWrContRgn    = 0x76u; // RgnHandle contRgn
static const uint32_t kWrParent     = 0x82u; // LayerPeek parent (layers only)
static const uint32_t kWrNext       = 0x90u; // WindowPeek / LayerPeek nextWindow
static const uint32_t kWrFirstChild = 0x94u; // WindowPeek / LayerPeek subLayers/windows

static const uint32_t kMaxLayers  = 16u;
static const uint32_t kMaxWindows = 256u;
static const int      kMaxDepth   = 8;
static const uint32_t kMaxRgnSize = 65536u;

static inline uint16_t be_u16(const uint8_t *p) {
	return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

static inline int16_t be_i16(const uint8_t *p) {
	return static_cast<int16_t>(be_u16(p));
}

static inline uint32_t be_u32(const uint8_t *p) {
	return (static_cast<uint32_t>(p[0]) << 24) |
	       (static_cast<uint32_t>(p[1]) << 16) |
	       (static_cast<uint32_t>(p[2]) << 8)  |
	       static_cast<uint32_t>(p[3]);
}

struct GuestReader {
	SeamlessReadFn read_fn;
	void *opaque;

	bool read_u8(uint32_t ea, uint8_t *out) const {
		return read_fn(opaque, ea, out, 1);
	}

	bool read_u16(uint32_t ea, uint16_t *out) const {
		uint8_t b[2];
		if (!read_fn(opaque, ea, b, 2))
			return false;
		*out = be_u16(b);
		return true;
	}

	bool read_i16(uint32_t ea, int16_t *out) const {
		uint16_t v = 0;
		if (!read_u16(ea, &v))
			return false;
		*out = static_cast<int16_t>(v);
		return true;
	}

	bool read_u32(uint32_t ea, uint32_t *out) const {
		uint8_t b[4];
		if (!read_fn(opaque, ea, b, 4))
			return false;
		*out = be_u32(b);
		return true;
	}

	// Classic 31-bit clean Mac Toolbox pointers may carry flag bits in bit 31.
	bool read_ptr(uint32_t ea, uint32_t *out) const {
		uint32_t v = 0;
		if (!read_u32(ea, &v))
			return false;
		*out = v & 0x7FFFFFFFu;
		return true;
	}
};

static void emit_rows(const std::vector<int16_t> &xs, int y0, int y1,
                      int width, int height, SeamlessSpanFn span, void *ctx) {
	if (y0 < 0) y0 = 0;
	if (y1 > height) y1 = height;
	for (int y = y0; y < y1; ++y) {
		for (size_t i = 0; i + 1 < xs.size(); i += 2) {
			int x0 = xs[i];
			int x1 = xs[i + 1];
			if (x0 < 0) x0 = 0;
			if (x1 > width) x1 = width;
			if (x0 < x1)
				span(ctx, y, x0, x1);
		}
	}
}

struct MaskSpanCtx {
	uint8_t *mask;
	int width;
	int height;
};

static void fill_mask_span(void *ctx, int y, int x0, int x1) {
	MaskSpanCtx *m = static_cast<MaskSpanCtx *>(ctx);
	if (y < 0 || y >= m->height || x0 >= x1)
		return;
	if (x0 < 0) x0 = 0;
	if (x1 > m->width) x1 = m->width;
	if (x0 < x1) {
		std::memset(m->mask + static_cast<size_t>(y) * static_cast<size_t>(m->width) +
		                static_cast<size_t>(x0),
		            0xFF, static_cast<size_t>(x1 - x0));
	}
}

static void fill_mask_rect(MaskSpanCtx *m, int top, int left, int bottom, int right) {
	if (top < 0) top = 0;
	if (left < 0) left = 0;
	if (bottom > m->height) bottom = m->height;
	if (right > m->width) right = m->width;
	if (left >= right || top >= bottom)
		return;
	for (int y = top; y < bottom; ++y) {
		std::memset(m->mask + static_cast<size_t>(y) * static_cast<size_t>(m->width) +
		                static_cast<size_t>(left),
		            0xFF, static_cast<size_t>(right - left));
	}
}

static bool is_finder_desktop_window(const GuestReader &r, uint32_t win, int16_t win_kind,
                                     int top, int left, int bottom, int right,
                                     int screen_w, int screen_h) {
	if (win_kind == 2)
		return false; // Dialogs are never skipped as desktop backdrops.
	if (left > 0 || top > 40 || right < screen_w - 1 || bottom < screen_h - 1)
		return false;

	// A real zoomed document window has a title bar so contRgn.top > strucRgn.top;
	// Finder's desktop backdrop window has no title bar (contRgn == strucRgn or nil).
	uint32_t cont_h = 0;
	if (!r.read_ptr(win + kWrContRgn, &cont_h) || cont_h == 0)
		return true;
	uint32_t cont_p = 0;
	if (!r.read_ptr(cont_h, &cont_p) || cont_p == 0)
		return true;
	int16_t cont_top = 0;
	if (!r.read_i16(cont_p + 2, &cont_top))
		return true;
	return cont_top <= top + 2;
}

static void walk_layer_tree(const GuestReader &r, uint32_t rec, int depth,
                            int width, int height,
                            std::unordered_set<uint32_t> &visited,
                            MaskSpanCtx *mask_ctx, SeamlessMaskStats *stats) {
	std::vector<uint8_t> rgn_buf;
	while (rec != 0) {
		if (visited.find(rec) != visited.end()) {
			stats->refused++;
			break;
		}
		visited.insert(rec);

		uint16_t layer_mark = 0;
		uint8_t visible = 0;
		if (!r.read_u16(rec + kWrLayerMark, &layer_mark) ||
		    !r.read_u8(rec + kWrVisible, &visible)) {
			stats->refused++;
			break;
		}

		if (layer_mark == 0xDEADu) {
			if (stats->layers_visited >= kMaxLayers || depth >= kMaxDepth) {
				stats->refused++;
				break;
			}
			stats->layers_visited++;
			if (visible != 0) {
				uint32_t first_child = 0;
				if (!r.read_ptr(rec + kWrFirstChild, &first_child)) {
					stats->refused++;
				} else if (first_child != 0) {
					walk_layer_tree(r, first_child, depth + 1, width, height,
					                visited, mask_ctx, stats);
				}
			}
		} else {
			if (stats->windows_visited >= kMaxWindows) {
				stats->refused++;
				break;
			}
			stats->windows_visited++;
			if (visible != 0) {
				int16_t win_kind = 0;
				uint32_t struc_h = 0;
				if (!r.read_i16(rec + kWrKind, &win_kind) ||
				    !r.read_ptr(rec + kWrStrucRgn, &struc_h)) {
					stats->refused++;
				} else if (struc_h != 0) {
					uint32_t struc_p = 0;
					uint16_t rgn_size = 0;
					if (!r.read_ptr(struc_h, &struc_p)) {
						stats->refused++;
					} else if (struc_p != 0) {
						if (!r.read_u16(struc_p, &rgn_size) ||
						    static_cast<uint32_t>(rgn_size) < 10u ||
						    static_cast<uint32_t>(rgn_size) > kMaxRgnSize ||
						    (rgn_size & 1u) != 0u) {
							stats->refused++;
						} else {
							rgn_buf.resize(rgn_size);
							if (!r.read_fn(r.opaque, struc_p, &rgn_buf[0], rgn_size)) {
								stats->refused++;
							} else {
								const int top    = be_i16(&rgn_buf[2]);
								const int left   = be_i16(&rgn_buf[4]);
								const int bottom = be_i16(&rgn_buf[6]);
								const int right  = be_i16(&rgn_buf[8]);
								if (bottom > top && right > left &&
								    !is_finder_desktop_window(r, rec, win_kind,
								                              top, left, bottom, right,
								                              width, height)) {
									if (RasteriseRegion(&rgn_buf[0], rgn_buf.size(),
									                    width, height,
									                    fill_mask_span, mask_ctx)) {
										stats->windows_drawn++;
									} else {
										stats->refused++;
									}
								}
							}
						}
					}
				}
			}
		}

		uint32_t next_rec = 0;
		if (!r.read_ptr(rec + kWrNext, &next_rec)) {
			stats->refused++;
			break;
		}
		rec = next_rec;
	}
}

static void collect_open_menus(const GuestReader &r, int width, int height,
                               MaskSpanCtx *mask_ctx, SeamlessMaskStats *stats) {
	uint32_t h = 0;
	if (!r.read_ptr(kLmMBSaveLoc, &h)) {
		stats->refused++;
		return;
	}
	if (h == 0)
		return;

	uint32_t p = 0;
	if (!r.read_ptr(h, &p)) {
		stats->refused++;
		return;
	}
	if (p == 0)
		return;

	uint16_t last = 0;
	if (!r.read_u16(p, &last)) {
		stats->refused++;
		return;
	}
	if (last == 0)
		return;
	if (last < 28u || last > 28u * 16u || (last % 28u) != 0u)
		return;

	for (uint32_t off = 28u; off <= last; off += 28u) {
		uint8_t rb[8];
		if (!r.read_fn(r.opaque, p + off, rb, sizeof(rb))) {
			stats->refused++;
			break;
		}
		const int top    = be_i16(&rb[0]);
		const int left   = be_i16(&rb[2]);
		const int bottom = be_i16(&rb[4]);
		const int right  = be_i16(&rb[6]);
		if (bottom > top && right > left &&
		    top >= -64 && left >= -64 &&
		    bottom <= height + 64 && right <= width + 64) {
			fill_mask_rect(mask_ctx, top, left, bottom, right);
			stats->open_menu_active = 1;
		}
	}
}

} // namespace

bool RasteriseRegion(const uint8_t *rgn, size_t size, int width, int height,
                     SeamlessSpanFn span, void *ctx) {
	if (!rgn || !span || width <= 0 || height <= 0 || size < 10)
		return false;

	const size_t rgn_size = be_u16(rgn);
	if (rgn_size < 10 || rgn_size > kMaxRgnSize || rgn_size > size || (rgn_size & 1u) != 0)
		return false;

	const int top    = be_i16(rgn + 2);
	const int left   = be_i16(rgn + 4);
	const int bottom = be_i16(rgn + 6);
	const int right  = be_i16(rgn + 8);

	std::vector<int16_t> xs;
	if (rgn_size == 10) {
		if (bottom <= top || right <= left)
			return true;
		xs.push_back(static_cast<int16_t>(left));
		xs.push_back(static_cast<int16_t>(right));
		emit_rows(xs, top, bottom, width, height, span, ctx);
		return true;
	}

	size_t pos = 10;
	int band_y = 0;
	bool have_band = false;
	for (;;) {
		if (pos + 2 > rgn_size)
			return false;
		const int16_t y = be_i16(rgn + pos);
		pos += 2;
		if (y == 0x7FFF)
			break;
		if (have_band) {
			if (y < band_y)
				return false;
			if (bottom > top && right > left)
				emit_rows(xs, band_y, y, width, height, span, ctx);
		}
		for (;;) {
			if (pos + 2 > rgn_size)
				return false;
			const int16_t x = be_i16(rgn + pos);
			pos += 2;
			if (x == 0x7FFF)
				break;
			size_t i = 0;
			while (i < xs.size() && xs[i] < x)
				++i;
			if (i < xs.size() && xs[i] == x) {
				xs.erase(xs.begin() + static_cast<std::ptrdiff_t>(i));
			} else {
				if (xs.size() >= 4096)
					return false;
				xs.insert(xs.begin() + static_cast<std::ptrdiff_t>(i), x);
			}
		}
		if ((xs.size() & 1u) != 0)
			return false;
		band_y = y;
		have_band = true;
	}
	return xs.empty();
}

void ApplyMaskRectToARGB32(uint32_t *dst, int dst_pitch_bytes,
                           const uint8_t *mask, int mask_stride, int mask_height,
                           int rect_x, int rect_y, int rect_w, int rect_h) {
	if (!dst || !mask || rect_w <= 0 || rect_h <= 0 ||
	    mask_stride <= 0 || mask_height <= 0 ||
	    rect_x < 0 || rect_y < 0 ||
	    static_cast<int64_t>(rect_x) + rect_w > mask_stride ||
	    static_cast<int64_t>(rect_y) + rect_h > mask_height ||
	    dst_pitch_bytes < rect_w * 4) {
		return;
	}
	for (int y = 0; y < rect_h; ++y) {
		uint32_t *row = reinterpret_cast<uint32_t *>(
		    reinterpret_cast<uint8_t *>(dst) +
		    static_cast<size_t>(y) * static_cast<size_t>(dst_pitch_bytes));
		const uint8_t *mrow = mask +
		    static_cast<size_t>(rect_y + y) * static_cast<size_t>(mask_stride) +
		    static_cast<size_t>(rect_x);
		for (int x = 0; x < rect_w; ++x) {
			row[x] = mrow[x] ? (0xFF000000u | (row[x] & 0x00FFFFFFu)) : 0x00000000u;
		}
	}
}

void ApplyMaskRectWithBaselineToARGB32(uint32_t *dst, int dst_pitch_bytes,
                                       const uint8_t *mask, int mask_stride,
                                       int mask_height, const uint32_t *baseline,
                                       int rect_x, int rect_y, int rect_w, int rect_h,
                                       SeamlessRevealStats *out_stats) {
	if (out_stats)
		std::memset(out_stats, 0, sizeof(*out_stats));
	if (!baseline) {
		ApplyMaskRectToARGB32(dst, dst_pitch_bytes, mask, mask_stride, mask_height,
		                      rect_x, rect_y, rect_w, rect_h);
		return;
	}
	// Same refusal contract as ApplyMaskRectToARGB32: the baseline shares the
	// mask's geometry, so one bounds check covers both.
	if (!dst || !mask || rect_w <= 0 || rect_h <= 0 ||
	    mask_stride <= 0 || mask_height <= 0 ||
	    rect_x < 0 || rect_y < 0 ||
	    static_cast<int64_t>(rect_x) + rect_w > mask_stride ||
	    static_cast<int64_t>(rect_y) + rect_h > mask_height ||
	    dst_pitch_bytes < rect_w * 4) {
		return;
	}
	uint64_t revealed = 0;
	int min_x = rect_w, max_x = -1, min_y = rect_h, max_y = -1;
	for (int y = 0; y < rect_h; ++y) {
		uint32_t *row = reinterpret_cast<uint32_t *>(
		    reinterpret_cast<uint8_t *>(dst) +
		    static_cast<size_t>(y) * static_cast<size_t>(dst_pitch_bytes));
		const size_t off =
		    static_cast<size_t>(rect_y + y) * static_cast<size_t>(mask_stride) +
		    static_cast<size_t>(rect_x);
		const uint8_t *mrow = mask + off;
		const uint32_t *brow = baseline + off;
		for (int x = 0; x < rect_w; ++x) {
			// Alpha is excluded from the comparison: in the baseline it is the
			// eligibility flag, and in dst it is whatever the converter left.
			const bool reveal = !mrow[x] &&
			    (brow[x] & 0xFF000000u) != 0 &&
			    ((row[x] ^ brow[x]) & 0x00FFFFFFu) != 0;
			row[x] = (mrow[x] || reveal)
			    ? (0xFF000000u | (row[x] & 0x00FFFFFFu)) : 0x00000000u;
			if (reveal && out_stats) {
				++revealed;
				if (x < min_x) min_x = x;
				if (x > max_x) max_x = x;
				if (y < min_y) min_y = y;
				max_y = y;
			}
		}
	}
	if (out_stats && revealed != 0) {
		out_stats->pixels = revealed;
		out_stats->left = rect_x + min_x;
		out_stats->top = rect_y + min_y;
		out_stats->right = rect_x + max_x + 1;
		out_stats->bottom = rect_y + max_y + 1;
	}
}

void InitRevealBaseline(uint32_t *baseline, const uint8_t *mask, size_t pixels) {
	if (!baseline || !mask)
		return;
	for (size_t i = 0; i < pixels; ++i)
		baseline[i] = (baseline[i] & 0x00FFFFFFu) | (mask[i] ? 0u : 0xFF000000u);
}

void ExcludeMaskFromRevealBaseline(uint32_t *baseline, const uint8_t *mask,
                                   size_t pixels) {
	if (!baseline || !mask)
		return;
	for (size_t i = 0; i < pixels; ++i) {
		if (mask[i])
			baseline[i] &= 0x00FFFFFFu;
	}
}

void ApplyMaskToARGB32(uint32_t *argb, int pitch_bytes, int width, int height,
                       const uint8_t *mask) {
	ApplyMaskRectToARGB32(argb, pitch_bytes, mask, width, height, 0, 0, width, height);
}

bool CollectMask(int width, int height, SeamlessReadFn read_fn, void *opaque,
                 std::vector<uint8_t> *out_mask, SeamlessMaskStats *out_stats) {
	SeamlessMaskStats stats;
	std::memset(&stats, 0, sizeof(stats));
	stats.mbar_h = 20u;

	if (width <= 0 || height <= 0 || width > 8192 || height > 8192 ||
	    !read_fn || !out_mask) {
		stats.refused++;
		if (out_stats)
			*out_stats = stats;
		return false;
	}

	const GuestReader r = { read_fn, opaque };

	uint32_t rec = 0;
	uint16_t mark = 0;
	if (!r.read_ptr(kLmLayerPtr, &rec) || rec == 0 ||
	    !r.read_u16(rec + kWrLayerMark, &mark) || mark != 0xDEADu) {
		stats.refused++;
		if (out_stats)
			*out_stats = stats;
		return false;
	}

	// Climb to the root layer, guarding against cycles or corrupt parent pointers.
	std::unordered_set<uint32_t> climb_seen;
	climb_seen.insert(rec);
	for (uint32_t step = 0;; ++step) {
		uint32_t parent = 0;
		if (!r.read_ptr(rec + kWrParent, &parent) || step >= kMaxLayers) {
			stats.refused++;
			if (out_stats)
				*out_stats = stats;
			return false;
		}
		if (parent == 0)
			break;
		if (climb_seen.find(parent) != climb_seen.end()) {
			stats.refused++;
			if (out_stats)
				*out_stats = stats;
			return false;
		}
		uint16_t parent_mark = 0;
		if (!r.read_u16(parent + kWrLayerMark, &parent_mark) || parent_mark != 0xDEADu) {
			stats.refused++;
			if (out_stats)
				*out_stats = stats;
			return false;
		}
		climb_seen.insert(parent);
		rec = parent;
	}

	out_mask->assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0);
	MaskSpanCtx mask_ctx = { &(*out_mask)[0], width, height };

	std::unordered_set<uint32_t> visited;
	walk_layer_tree(r, rec, 0, width, height, visited, &mask_ctx, &stats);

	int16_t raw_mbar_h = 0;
	if (r.read_i16(kLmMBarHeight, &raw_mbar_h)) {
		if (raw_mbar_h <= 0)
			stats.mbar_h = 20u;
		else if (raw_mbar_h < 16)
			stats.mbar_h = 16u;
		else if (raw_mbar_h > 40)
			stats.mbar_h = 40u;
		else
			stats.mbar_h = static_cast<uint32_t>(raw_mbar_h);
	} else {
		stats.mbar_h = 20u;
		stats.refused++;
	}
	fill_mask_rect(&mask_ctx, 0, 0, static_cast<int>(stats.mbar_h), width);

	collect_open_menus(r, width, height, &mask_ctx, &stats);

	// MBState is written by the guest's own mouse service, so it reflects the
	// button the guest is acting on whatever host path injected the click.
	// Bit 7 set means up; an unreadable byte is reported as up so a reveal is
	// never armed on missing data.
	uint8_t mb_state = 0x80u;
	if (r.read_u8(kLmMBState, &mb_state))
		stats.mouse_down = (mb_state & 0x80u) ? 0u : 1u;

	uint64_t opaque_count = 0;
	const size_t total = out_mask->size();
	const uint8_t *mp = &(*out_mask)[0];
	for (size_t i = 0; i < total; ++i) {
		if (mp[i] != 0)
			++opaque_count;
	}
	stats.mask_pixels = opaque_count;

	if (out_stats)
		*out_stats = stats;
	return true;
}

uint64_t HashMask(const std::vector<uint8_t> &mask) {
	uint64_t h = 14695981039346656037ULL;
	const size_t n = mask.size();
	for (size_t i = 0; i < n; ++i) {
		h ^= mask[i];
		h *= 1099511628211ULL;
	}
	return h;
}

} // namespace seamless
