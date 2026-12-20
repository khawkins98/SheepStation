/* Unit tests for the SDL-independent native Rage128 scanout conversion. */
#include "../../../shared/include/ati_scanout.h"
#include "../../../shared/include/vnc_pixel_order.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int checks;
#define CHECK(x) do { assert(x); ++checks; } while (0)

static void test_measured_descriptor_only(void)
{
	AtiScanoutDescriptor d = {800, 600, 0x700, 16, 16, 3, 5};
	CHECK(ati_scanout_is_measured_rgb555(d));
	d.pixel_size = 32;
	CHECK(!ati_scanout_is_measured_rgb555(d));
	d.pixel_size = 16;
	d.row_bytes = 1599;
	CHECK(!ati_scanout_is_measured_rgb555(d));

	d = (AtiScanoutDescriptor){800, 600, 0xd00, 16, 32, 3, 8};
	CHECK(ati_scanout_is_measured_xrgb8888(d));
	d.row_bytes = 3199;
	CHECK(!ati_scanout_is_measured_xrgb8888(d));
	d.row_bytes = 0xd00;
	d.component_size = 5;
	CHECK(!ati_scanout_is_measured_xrgb8888(d));

	d = (AtiScanoutDescriptor){1024, 768, 4096, 16, 32, 3, 8};
	CHECK(!ati_scanout_accept_xrgb8888(d, false, false));
	CHECK(ati_scanout_accept_xrgb8888(d, true, false));
	CHECK(ati_scanout_accept_xrgb8888(d, false, true));
	d.row_bytes = 3200;
	CHECK(!ati_scanout_accept_xrgb8888(d, false, true));

	d = (AtiScanoutDescriptor){1024, 768, 1024, 0, 8, 1, 8};
	CHECK(ati_scanout_is_measured_indexed8(d));
	d.pixel_type = 16;
	CHECK(!ati_scanout_is_measured_indexed8(d));
	d.pixel_type = 0;
	d.row_bytes = 1023;
	CHECK(!ati_scanout_is_measured_indexed8(d));
}

static void test_channel_order_at_present_seam(void)
{
	const uint8_t red[]   = {0x7c, 0x00};
	const uint8_t green[] = {0x03, 0xe0};
	const uint8_t blue[]  = {0x00, 0x1f};
	const uint8_t white[] = {0x7f, 0xff};
	const uint8_t black[] = {0x00, 0x00};
	/* VNC consumes the correctly-described RRGGBBAA surface. The explicit
	 * present seam then produces the texture's numeric AARRGGBB words. */
	const uint32_t surface_red = ati_rgb555_be_to_surface_rgba8888(red);
	const uint32_t surface_blue = ati_rgb555_be_to_surface_rgba8888(blue);
	CHECK(surface_red   == 0xff0000ffu);
	CHECK(ati_rgb555_be_to_surface_rgba8888(green) == 0x00ff00ffu);
	CHECK(surface_blue  == 0x0000ffffu);
	CHECK(ati_rgb555_be_to_surface_rgba8888(white) == 0xffffffffu);
	CHECK(ati_rgb555_be_to_surface_rgba8888(black) == 0x000000ffu);
	CHECK(ati_surface_rgba8888_to_argb8888(surface_red) == 0xffff0000u);
	CHECK(ati_surface_rgba8888_to_argb8888(surface_blue) == 0xff0000ffu);
	/* Pre-ATI guest words need the same outer-component exchange as native
	 * presentation; authentic ATI staging pixels must remain mask-faithful. */
	const VNCRgb legacy_blue = vnc_order_rgb(255, 0, 0,
		VNC_SOURCE_BIG_ENDIAN_GUEST_WORDS);
	CHECK(legacy_blue.red == 0 && legacy_blue.green == 0 && legacy_blue.blue == 255);
	const VNCRgb ati_blue = vnc_order_rgb(0, 0, 255, VNC_SOURCE_SURFACE_MASKS);
	CHECK(ati_blue.red == 0 && ati_blue.green == 0 && ati_blue.blue == 255);
}

static void test_scaling_and_padded_rows(void)
{
	/* 3x2 source with two bytes of padding per row, scaled to 2x2. Centre
	 * sampling selects source columns 0 and 2, proving the far edge is kept. */
	const uint8_t source[] = {
		0x7c,0x00, 0x03,0xe0, 0x00,0x1f, 0xaa,0xaa,
		0x00,0x00, 0x7f,0xff, 0x03,0xe0, 0xbb,0xbb
	};
	AtiScanoutDescriptor d = {3, 2, 8, 16, 16, 3, 5};
	uint32_t destination[6];
	memset(destination, 0xcc, sizeof(destination));
	ati_convert_rgb555_snapshot(source, d, destination, 2, 2, 12);
	CHECK(destination[0] == 0xff0000ffu);
	CHECK(destination[1] == 0x0000ffffu);
	CHECK(destination[3] == 0x000000ffu);
	CHECK(destination[4] == 0x00ff00ffu);
	CHECK(destination[2] == 0xccccccccu);
	CHECK(destination[5] == 0xccccccccu);
}

static void test_xrgb8888_and_padded_rows(void)
{
	const uint8_t red[]  = {0x00, 0xff, 0x00, 0x00};
	const uint8_t blue[] = {0x00, 0x00, 0x00, 0xff};
	CHECK(ati_xrgb8888_be_to_surface_rgba8888(red) == 0xff0000ffu);
	CHECK(ati_xrgb8888_be_to_surface_rgba8888(blue) == 0x0000ffffu);

	/* 3x2 source with four bytes of row padding, scaled to 2x2. */
	const uint8_t source[] = {
		0x00,0xff,0x00,0x00, 0x00,0x00,0xff,0x00, 0x00,0x00,0x00,0xff,
		0xaa,0xaa,0xaa,0xaa,
		0x00,0x00,0x00,0x00, 0x00,0xff,0xff,0xff, 0x00,0x00,0xff,0x00,
		0xbb,0xbb,0xbb,0xbb
	};
	AtiScanoutDescriptor d = {3, 2, 16, 16, 32, 3, 8};
	uint32_t destination[6];
	memset(destination, 0xcc, sizeof(destination));
	ati_convert_xrgb8888_snapshot(source, d, destination, 2, 2, 12);
	CHECK(destination[0] == 0xff0000ffu);
	CHECK(destination[1] == 0x0000ffffu);
	CHECK(destination[3] == 0x000000ffu);
	CHECK(destination[4] == 0x00ff00ffu);
	CHECK(destination[2] == 0xccccccccu);
	CHECK(destination[5] == 0xccccccccu);
}

static void test_indexed8_live_palette_and_padded_rows(void)
{
	uint32_t palette[256] = {};
	palette[1] = 0xff0000ffu;
	palette[2] = 0x00ff00ffu;
	palette[3] = 0x0000ffffu;
	palette[4] = 0xffffffffu;
	/* 3x2 source with one byte of padding, scaled to 2x2. The converter
	 * consumes the caller's guest-derived palette; it has no built-in colors. */
	const uint8_t source[] = {1, 2, 3, 0xaa, 4, 0, 2, 0xbb};
	AtiScanoutDescriptor d = {3, 2, 4, 0, 8, 1, 8};
	uint32_t destination[6];
	memset(destination, 0xcc, sizeof(destination));
	ati_convert_indexed8_snapshot(source, d, palette, destination, 2, 2, 12);
	CHECK(destination[0] == 0xff0000ffu);
	CHECK(destination[1] == 0x0000ffffu);
	CHECK(destination[3] == 0xffffffffu);
	CHECK(destination[4] == 0x00ff00ffu);
	CHECK(destination[2] == 0xccccccccu);
	CHECK(destination[5] == 0xccccccccu);
}

/* #2660: the host follows the guest's mode 1:1, but only within plausible
 * NDRV mode bounds, and the conversion at equal extents is the identity. */
static void test_host_follows_guest_mode(void)
{
	CHECK(ati_scanout_host_should_follow(640, 480, 800, 600));
	CHECK(ati_scanout_host_should_follow(1024, 768, 800, 600));
	CHECK(ati_scanout_host_should_follow(1152, 870, 640, 480));
	CHECK(ati_scanout_host_should_follow(1600, 1200, 800, 600));
	CHECK(!ati_scanout_host_should_follow(800, 600, 800, 600));
	/* The early 32x32 RAM PixMap and torn records are not display modes. */
	CHECK(!ati_scanout_host_should_follow(32, 32, 800, 600));
	CHECK(!ati_scanout_host_should_follow(0, 600, 800, 600));
	CHECK(!ati_scanout_host_should_follow(800, -1, 800, 600));
	CHECK(!ati_scanout_host_should_follow(8192, 600, 800, 600));

	/* 1:1 conversion copies every source pixel exactly once, no doubling. */
	const uint8_t source[] = {
		0x00, 0x11, 0x22, 0x33, 0x00, 0x44, 0x55, 0x66, 0xee, 0xee, 0xee, 0xee,
		0x00, 0x77, 0x88, 0x99, 0x00, 0xaa, 0xbb, 0xcc, 0xee, 0xee, 0xee, 0xee,
	};
	AtiScanoutDescriptor d = {2, 2, 12, 16, 32, 3, 8};
	uint32_t destination[4];
	ati_convert_xrgb8888_snapshot(source, d, destination, 2, 2, 8);
	CHECK(destination[0] == 0x112233ffu);
	CHECK(destination[1] == 0x445566ffu);
	CHECK(destination[2] == 0x778899ffu);
	CHECK(destination[3] == 0xaabbccffu);
}

/* #2660: after the surface follows a 640x480 guest, a VNC point is already a
 * staging pixel. Golden's Continue target (515,384) must reach the guest as
 * (515,384); the window -> render conversion against a hidden 800x600 window
 * delivered (412,307). Host window motion still needs that conversion. */
static void test_vnc_pointer_is_staging_space(void)
{
	CHECK(!ati_pointer_needs_window_to_render(ATI_POINTER_STAGING_PIXELS));
	CHECK(ati_pointer_needs_window_to_render(ATI_POINTER_WINDOW_POINTS));

	/* Followed surface: staging == guest, the host -> guest map is identity. */
	CHECK(ati_map_display_axis(515, 640, 640) == 515);
	CHECK(ati_map_display_axis(384, 480, 480) == 384);
	/* Fallback (NS_ATI_HOST_FOLLOW_GUEST=0): 800x600 staging, 640x480 guest. */
	CHECK(ati_map_display_axis(799, 800, 640) == 639);
	CHECK(ati_map_display_axis(0, 800, 640) == 0);
	CHECK(ati_map_display_axis(400, 800, 640) == 320);
	/* Out-of-range input clamps instead of escaping the screen. */
	CHECK(ati_map_display_axis(-5, 640, 640) == 0);
	CHECK(ati_map_display_axis(900, 640, 640) == 639);
}

/* Verify 1:1 NEON/scalar fast paths match the scalar per-pixel reference
 * bit-for-bit across all 65,536 RGB555 values, odd/unaligned widths, non-zero
 * xRGB alpha bytes, indexed8 palettes, and RGBA8888 -> ARGB8888 presentation. */
static void test_1to1_conversion_parity(void)
{
	/* Exhaustive 16-bit RGB555 domain (65,536 inputs -> 256x256 padded rows). */
	{
		const int w = 256, h = 256, rb = w * 2 + 6;
		std::vector<uint8_t> src((size_t)rb * (size_t)h, 0xa5u);
		for (int y = 0; y < h; ++y) {
			uint8_t *row = src.data() + (size_t)y * (size_t)rb;
			for (int x = 0; x < w; ++x) {
				const uint16_t v = (uint16_t)(y * w + x);
				row[x * 2 + 0] = (uint8_t)(v >> 8);
				row[x * 2 + 1] = (uint8_t)(v & 0xffu);
			}
		}
		AtiScanoutDescriptor d = {w, h, rb, 16, 16, 3, 5};
		std::vector<uint32_t> dst((size_t)(w + 3) * (size_t)h, 0xdeadbeefu);
		const int pitch = (w + 3) * 4;
		ati_convert_rgb555_snapshot(src.data(), d, dst.data(), w, h, pitch);
		for (int y = 0; y < h; ++y) {
			const uint8_t *srow = src.data() + (size_t)y * (size_t)rb;
			const uint32_t *drow = dst.data() + (size_t)y * (size_t)(w + 3);
			for (int x = 0; x < w; ++x)
				CHECK(drow[x] == ati_rgb555_be_to_surface_rgba8888(srow + x * 2));
			CHECK(drow[w] == 0xdeadbeefu);
		}
	}

	/* Odd and SIMD-boundary widths for RGB555, xRGB8888, indexed8, and present seam. */
	uint32_t palette[256];
	for (int i = 0; i < 256; ++i)
		palette[i] = ((uint32_t)i << 24) | ((uint32_t)(255 - i) << 16) |
		             ((uint32_t)((i * 37) & 0xff) << 8) | 0xffu;

	const int widths[] = {1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 65};
	for (size_t wi = 0; wi < sizeof(widths) / sizeof(widths[0]); ++wi) {
		const int w = widths[wi], h = 3;
		/* RGB555 */
		{
			const int rb = w * 2 + 5;
			std::vector<uint8_t> src((size_t)rb * (size_t)h, 0xeeu);
			for (int y = 0; y < h; ++y)
				for (int x = 0; x < w; ++x) {
					const uint16_t v = (uint16_t)((x * 257 + y * 997 + wi * 31) & 0xffffu);
					src[(size_t)y * rb + x * 2 + 0] = (uint8_t)(v >> 8);
					src[(size_t)y * rb + x * 2 + 1] = (uint8_t)(v & 0xffu);
				}
			AtiScanoutDescriptor d = {w, h, rb, 16, 16, 3, 5};
			std::vector<uint32_t> dst((size_t)(w + 2) * (size_t)h, 0x55555555u);
			ati_convert_rgb555_snapshot(src.data(), d, dst.data(), w, h, (w + 2) * 4);
			for (int y = 0; y < h; ++y) {
				for (int x = 0; x < w; ++x)
					CHECK(dst[(size_t)y * (w + 2) + x] ==
					      ati_rgb555_be_to_surface_rgba8888(&src[(size_t)y * rb + x * 2]));
				CHECK(dst[(size_t)y * (w + 2) + w] == 0x55555555u);
			}
		}
		/* xRGB8888 with non-zero X bytes + present-seam RGBA8888 -> ARGB8888 */
		{
			const int rb = w * 4 + 8;
			std::vector<uint8_t> src((size_t)rb * (size_t)h, 0x77u);
			for (int y = 0; y < h; ++y)
				for (int x = 0; x < w; ++x) {
					uint8_t *p = &src[(size_t)y * rb + x * 4];
					p[0] = (uint8_t)((x * 13 + y * 7) & 0xffu);
					p[1] = (uint8_t)((x * 29 + 1) & 0xffu);
					p[2] = (uint8_t)((x * 53 + y * 19) & 0xffu);
					p[3] = (uint8_t)((x * 97 + y * 41) & 0xffu);
				}
			AtiScanoutDescriptor d = {w, h, rb, 16, 32, 3, 8};
			std::vector<uint32_t> dst((size_t)(w + 2) * (size_t)h, 0x66666666u);
			ati_convert_xrgb8888_snapshot(src.data(), d, dst.data(), w, h, (w + 2) * 4);
			std::vector<uint32_t> tex((size_t)w + 1u, 0x99999999u);
			for (int y = 0; y < h; ++y) {
				const uint32_t *drow = &dst[(size_t)y * (w + 2)];
				for (int x = 0; x < w; ++x)
					CHECK(drow[x] ==
					      ati_xrgb8888_be_to_surface_rgba8888(&src[(size_t)y * rb + x * 4]));
				CHECK(drow[w] == 0x66666666u);
				ati_convert_surface_rgba8888_to_argb8888_row(drow, tex.data(), w);
				for (int x = 0; x < w; ++x)
					CHECK(tex[(size_t)x] == ati_surface_rgba8888_to_argb8888(drow[x]));
				CHECK(tex[(size_t)w] == 0x99999999u);
			}
		}
		/* indexed8 */
		{
			const int rb = w + 3;
			std::vector<uint8_t> src((size_t)rb * (size_t)h, 0xffu);
			for (int y = 0; y < h; ++y)
				for (int x = 0; x < w; ++x)
					src[(size_t)y * rb + x] = (uint8_t)((x * 17 + y * 43 + wi) & 0xffu);
			AtiScanoutDescriptor d = {w, h, rb, 0, 8, 1, 8};
			std::vector<uint32_t> dst((size_t)(w + 2) * (size_t)h, 0x44444444u);
			ati_convert_indexed8_snapshot(src.data(), d, palette, dst.data(), w, h, (w + 2) * 4);
			for (int y = 0; y < h; ++y) {
				for (int x = 0; x < w; ++x)
					CHECK(dst[(size_t)y * (w + 2) + x] == palette[src[(size_t)y * rb + x]]);
				CHECK(dst[(size_t)y * (w + 2) + w] == 0x44444444u);
			}
		}
	}
}

/* Verify dirty-row detection, partial snapshot copy, tight SDL_Rect bounds,
 * padding-byte immunity, and bit-exact equivalence with full-frame conversion
 * for both 1:1 and scaled modes across 8/16/32 bpp. */
static void test_dirty_rect_and_incremental_conversion(void)
{
	/* 1:1 xRGB8888 with row padding */
	{
		const int w = 97, h = 24, rb = w * 4 + 16;
		std::vector<uint8_t> live((size_t)rb * (size_t)h, 0x10u);
		std::vector<uint8_t> snap = live;
		AtiScanoutDescriptor d = {w, h, rb, 16, 32, 3, 8};
		std::vector<uint32_t> surface((size_t)w * (size_t)h, 0u);
		std::vector<uint32_t> reference((size_t)w * (size_t)h, 0u);
		ati_convert_xrgb8888_snapshot(snap.data(), d, surface.data(), w, h, w * 4);

		/* Mutating only row padding must report completely unchanged. */
		live[(size_t)3 * rb + w * 4 + 5] = 0xfe;
		CHECK(ati_find_first_dirty_row(live.data(), snap.data(), w, h, rb, 4) == -1);

		/* Single pixel edit at (71, 13) -> tight 1x1 dirty rect. */
		live[(size_t)13 * rb + 71 * 4 + 1] = 0xab;
		live[(size_t)13 * rb + 71 * 4 + 2] = 0xcd;
		live[(size_t)13 * rb + 71 * 4 + 3] = 0xef;
		const int first_y = ati_find_first_dirty_row(live.data(), snap.data(), w, h, rb, 4);
		CHECK(first_y == 13);
		std::vector<AtiRowSpan> spans((size_t)h);
		AtiDirtyRect src_dirty = {};
		CHECK(ati_snapshot_diff_and_copy_rows(live.data(), snap.data(), w, h, rb, 4,
		                                      first_y, spans.data(), &src_dirty));
		CHECK(src_dirty.x == 71 && src_dirty.y == 13 &&
		      src_dirty.w == 1 && src_dirty.h == 1);
		const AtiDirtyRect dst_dirty = ati_convert_xrgb8888_dirty_spans(
		    snap.data(), d, spans.data(), src_dirty, surface.data(), w, h, w * 4);
		CHECK(dst_dirty.x == 71 && dst_dirty.y == 13 &&
		      dst_dirty.w == 1 && dst_dirty.h == 1);
		ati_convert_xrgb8888_snapshot(live.data(), d, reference.data(), w, h, w * 4);
		CHECK(memcmp(surface.data(), reference.data(), surface.size() * 4) == 0);
		CHECK(ati_find_first_dirty_row(live.data(), snap.data(), w, h, rb, 4) == -1);

		/* Disjoint multi-row edits -> exact bounding box, clean middle rows skipped. */
		live[(size_t)4 * rb + 9 * 4 + 2] = 0x99;
		live[(size_t)19 * rb + 83 * 4 + 3] = 0x42;
		const int fy2 = ati_find_first_dirty_row(live.data(), snap.data(), w, h, rb, 4);
		CHECK(fy2 == 4);
		CHECK(ati_snapshot_diff_and_copy_rows(live.data(), snap.data(), w, h, rb, 4,
		                                      fy2, spans.data(), &src_dirty));
		CHECK(src_dirty.x == 9 && src_dirty.y == 4 &&
		      src_dirty.w == 75 && src_dirty.h == 16);
		CHECK(spans[10].x0 == 0 && spans[10].x1 == 0);
		const AtiDirtyRect dst_dirty2 = ati_convert_xrgb8888_dirty_spans(
		    snap.data(), d, spans.data(), src_dirty, surface.data(), w, h, w * 4);
		CHECK(dst_dirty2.x == 9 && dst_dirty2.y == 4 &&
		      dst_dirty2.w == 75 && dst_dirty2.h == 16);
		ati_convert_xrgb8888_snapshot(live.data(), d, reference.data(), w, h, w * 4);
		CHECK(memcmp(surface.data(), reference.data(), surface.size() * 4) == 0);
	}

	/* 1:1 RGB555 dirty spans */
	{
		const int w = 65, h = 12, rb = w * 2 + 4;
		std::vector<uint8_t> live((size_t)rb * (size_t)h, 0x00u);
		std::vector<uint8_t> snap = live;
		AtiScanoutDescriptor d = {w, h, rb, 16, 16, 3, 5};
		std::vector<uint32_t> surface((size_t)w * (size_t)h, 0u);
		std::vector<uint32_t> reference((size_t)w * (size_t)h, 0u);
		ati_convert_rgb555_snapshot(snap.data(), d, surface.data(), w, h, w * 4);

		for (int x = 10; x < 31; ++x) {
			live[(size_t)5 * rb + x * 2 + 0] = 0x7c;
			live[(size_t)5 * rb + x * 2 + 1] = (uint8_t)(x & 0x1f);
		}
		std::vector<AtiRowSpan> spans((size_t)h);
		AtiDirtyRect src_dirty = {};
		const int fy = ati_find_first_dirty_row(live.data(), snap.data(), w, h, rb, 2);
		CHECK(fy == 5);
		CHECK(ati_snapshot_diff_and_copy_rows(live.data(), snap.data(), w, h, rb, 2,
		                                      fy, spans.data(), &src_dirty));
		CHECK(src_dirty.x == 10 && src_dirty.y == 5 &&
		      src_dirty.w == 21 && src_dirty.h == 1);
		const AtiDirtyRect dst_dirty = ati_convert_rgb555_dirty_spans(
		    snap.data(), d, spans.data(), src_dirty, surface.data(), w, h, w * 4);
		CHECK(dst_dirty.x == 10 && dst_dirty.y == 5 &&
		      dst_dirty.w == 21 && dst_dirty.h == 1);
		ati_convert_rgb555_snapshot(live.data(), d, reference.data(), w, h, w * 4);
		CHECK(memcmp(surface.data(), reference.data(), surface.size() * 4) == 0);
	}

	/* Scaled indexed8 (80x60 -> 64x48): dirty spans match full-frame scaled conversion */
	{
		const int sw = 80, sh = 60, rb = sw + 4, dw = 64, dh = 48;
		uint32_t palette[256];
		for (int i = 0; i < 256; ++i)
			palette[i] = ((uint32_t)i << 24) | 0x002244ffu;
		std::vector<uint8_t> live((size_t)rb * (size_t)sh, 1u);
		std::vector<uint8_t> snap = live;
		AtiScanoutDescriptor d = {sw, sh, rb, 0, 8, 1, 8};
		std::vector<uint32_t> surface((size_t)dw * (size_t)dh, 0u);
		std::vector<uint32_t> reference((size_t)dw * (size_t)dh, 0u);
		ati_convert_indexed8_snapshot(snap.data(), d, palette, surface.data(), dw, dh, dw * 4);

		for (int x = 0; x < sw; ++x)
			live[(size_t)30 * rb + x] = (uint8_t)((x + 5) & 0xffu);
		std::vector<AtiRowSpan> spans((size_t)sh);
		AtiDirtyRect src_dirty = {};
		const int fy = ati_find_first_dirty_row(live.data(), snap.data(), sw, sh, rb, 1);
		CHECK(fy == 30);
		CHECK(ati_snapshot_diff_and_copy_rows(live.data(), snap.data(), sw, sh, rb, 1,
		                                      fy, spans.data(), &src_dirty));
		const AtiDirtyRect dst_dirty = ati_convert_indexed8_dirty_spans(
		    snap.data(), d, palette, spans.data(), src_dirty, surface.data(), dw, dh, dw * 4);
		CHECK(dst_dirty.w == dw && dst_dirty.h > 0 && dst_dirty.h <= 2);
		ati_convert_indexed8_snapshot(live.data(), d, palette, reference.data(), dw, dh, dw * 4);
		CHECK(memcmp(surface.data(), reference.data(), surface.size() * 4) == 0);
	}
}

int main(void)
{
	test_measured_descriptor_only();
	test_host_follows_guest_mode();
	test_vnc_pointer_is_staging_space();
	test_channel_order_at_present_seam();
	test_scaling_and_padded_rows();
	test_xrgb8888_and_padded_rows();
	test_indexed8_live_palette_and_padded_rows();
	test_1to1_conversion_parity();
	test_dirty_rect_and_incremental_conversion();
	printf("test_ati_scanout: %d checks passed\n", checks);
	return 0;
}
