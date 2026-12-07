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

int main(void)
{
	test_measured_descriptor_only();
	test_host_follows_guest_mode();
	test_vnc_pointer_is_staging_space();
	test_channel_order_at_present_seam();
	test_scaling_and_padded_rows();
	test_xrgb8888_and_padded_rows();
	test_indexed8_live_palette_and_padded_rows();
	printf("test_ati_scanout: %d checks passed\n", checks);
	return 0;
}
