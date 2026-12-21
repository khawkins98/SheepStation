/*
 *  test_sdl3_gamma_lut.cpp - Unit tests for presentation gamma LUT (WA-2).
 *
 *  Build/run standalone: see the machine Makefile (`make test_sdl3_gamma_lut`).
 */

#include "sdl3_gamma_lut.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond) do { \
	if (!(cond)) { \
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		failures++; \
	} \
} while (0)

static void fill_identity_16(uint16_t r[256], uint16_t g[256], uint16_t b[256])
{
	for (int i = 0; i < 256; ++i) {
		const uint16_t v = static_cast<uint16_t>(i << 8);
		r[i] = v;
		g[i] = v;
		b[i] = v;
	}
}

static void test_identity_fast_path_and_generation(void)
{
	Sdl3GammaLut lut = sdl3_gamma_lut_identity();
	CHECK(!lut.non_identity);
	CHECK(lut.generation == 0);
	for (int i = 0; i < 256; ++i) {
		CHECK(lut.r[i] == static_cast<uint8_t>(i));
		CHECK(lut.g[i] == static_cast<uint8_t>(i));
		CHECK(lut.b[i] == static_cast<uint8_t>(i));
	}

	uint16_t r[256], g[256], b[256];
	fill_identity_16(r, g, b);
	CHECK(!sdl3_gamma_lut_update(&lut, r, g, b));
	CHECK(!lut.non_identity);
	CHECK(lut.generation == 0);

	/* Identity row copy preserves pixels (both host-order and bswap). */
	const uint32_t src_host[3] = {0xaa112233u, 0x00445566u, 0xff778899u};
	uint32_t dst[3] = {0, 0, 0};
	sdl3_gamma_lut_apply_argb8888_row(dst, src_host, 3, lut, false);
	CHECK(memcmp(dst, src_host, sizeof(dst)) == 0);

	const uint32_t src_be[2] = {0x332211aau, 0x998877ffu};
	sdl3_gamma_lut_apply_argb8888_row(dst, src_be, 2, lut, true);
	CHECK(dst[0] == 0xaa112233u);
	CHECK(dst[1] == 0xff778899u);
}

static void test_non_identity_channels_alpha_and_indexed_path(void)
{
	Sdl3GammaLut lut = sdl3_gamma_lut_identity();
	uint16_t r[256], g[256], b[256];
	for (int i = 0; i < 256; ++i) {
		r[i] = static_cast<uint16_t>((i / 2) << 8);
		g[i] = static_cast<uint16_t>((255 - i) << 8);
		b[i] = static_cast<uint16_t>(((i < 128) ? (i * 2) : 255) << 8);
	}

	CHECK(sdl3_gamma_lut_update(&lut, r, g, b));
	CHECK(lut.non_identity);
	CHECK(lut.generation == 1);

	/* Repeating identical LUT must not bump generation. */
	CHECK(!sdl3_gamma_lut_update(&lut, r, g, b));
	CHECK(lut.generation == 1);

	/* Host-order ARGB8888 (8-bit indexed src != guest path) with 0xAA Seamless alpha. */
	const uint32_t indexed_src[4] = {
		0xaa402010u, /* A=0xAA, R=0x40->0x20, G=0x20->0xDF, B=0x10->0x20 */
		0x00808080u, /* A=0x00, R=0x80->0x40, G=0x80->0x7F, B=0x80->0xFF */
		0x55ff00ffu, /* A=0x55, R=0xFF->0x7F, G=0x00->0xFF, B=0xFF->0xFF */
		0xff000000u, /* A=0xFF, R=0x00->0x00, G=0x00->0xFF, B=0x00->0x00 */
	};
	uint32_t indexed_src_copy[4];
	memcpy(indexed_src_copy, indexed_src, sizeof(indexed_src));
	uint32_t dst[4] = {};
	sdl3_gamma_lut_apply_argb8888_row(dst, indexed_src, 4, lut, false);
	CHECK(dst[0] == 0xaa20df20u);
	CHECK(dst[1] == 0x00407fffu);
	CHECK(dst[2] == 0x557fffffu);
	CHECK(dst[3] == 0xff00ff00u);
	/* Source surface/VRAM must remain untouched. */
	CHECK(memcmp(indexed_src, indexed_src_copy, sizeof(indexed_src)) == 0);

	/* Big-endian guest word path (bswap_src == true, 32-bit guest_surface == host_surface). */
	const uint32_t be_src[2] = {0x102040aau, 0xff00ff55u};
	uint32_t be_dst[2] = {};
	sdl3_gamma_lut_apply_argb8888_row(be_dst, be_src, 2, lut, true);
	CHECK(be_dst[0] == 0xaa20df20u);
	CHECK(be_dst[1] == 0x557fffffu);

	/* ATI RGBA8888 -> ARGB8888 path. */
	const uint32_t ati_src[2] = {0x40201077u, 0xff00ff00u};
	uint32_t ati_dst[2] = {};
	sdl3_gamma_lut_apply_rgba8888_to_argb8888_row(ati_dst, ati_src, 2, lut);
	CHECK(ati_dst[0] == 0xff20df20u);
	CHECK(ati_dst[1] == 0xff7fffffu);

	/* In-place hardware cursor overlay path preserves cursor alpha. */
	uint32_t cursor[3] = {0x00102030u, 0xaa402010u, 0xff808080u};
	sdl3_gamma_lut_apply_argb8888_inplace(cursor, 3, lut);
	CHECK((cursor[0] & 0xff000000u) == 0x00000000u);
	CHECK(cursor[1] == 0xaa20df20u);
	CHECK(cursor[2] == 0xff407fffu);

	/* Returning to identity clears non_identity and bumps generation. */
	fill_identity_16(r, g, b);
	CHECK(sdl3_gamma_lut_update(&lut, r, g, b));
	CHECK(!lut.non_identity);
	CHECK(lut.generation == 2);
}

static void test_fade_to_black_and_bounds(void)
{
	Sdl3GammaLut lut = sdl3_gamma_lut_identity();
	uint16_t zero[256];
	memset(zero, 0, sizeof(zero));

	CHECK(sdl3_gamma_lut_update(&lut, zero, zero, zero));
	CHECK(lut.non_identity);
	CHECK(lut.generation == 1);

	const uint32_t src = 0xaaff8040u;
	CHECK(sdl3_gamma_lut_apply_argb8888_pixel(src, lut) == 0xaa000000u);

	/* Null / zero-count guards must not crash. */
	CHECK(!sdl3_gamma_lut_update(NULL, zero, zero, zero));
	sdl3_gamma_lut_apply_argb8888_row(NULL, &src, 1, lut, false);
	sdl3_gamma_lut_apply_argb8888_inplace(NULL, 1, lut);
	sdl3_gamma_lut_apply_rgba8888_to_argb8888_row(NULL, &src, 1, lut);
}

static void test_rage128_output_curve(void)
{
	Sdl3GammaLut lut = sdl3_gamma_lut_identity();
	uint16_t r[256], g[256], b[256];
	fill_identity_16(r, g, b);
	r[99] = g[99] = 136 << 8;
	b[156] = 184 << 8;

	const uint32_t wallpaper = 0xaa63639cu;
	CHECK(sdl3_gamma_lut_update(&lut, r, g, b));
	CHECK(sdl3_gamma_lut_apply_argb8888_pixel(wallpaper, lut) == 0xaa8888b8u);
	CHECK(sdl3_gamma_lut_update(&lut, r, g, b, true));
	CHECK(sdl3_gamma_lut_apply_argb8888_pixel(wallpaper, lut) == wallpaper);
	CHECK(!sdl3_gamma_lut_update(&lut, r, g, b, true));
	CHECK(sdl3_gamma_lut_apply_argb8888_pixel(0xaa0000ffu, lut) == 0xaa0000ffu);

	r[99] = 0;
	CHECK(sdl3_gamma_lut_update(&lut, r, g, b, true));
	CHECK(sdl3_gamma_lut_apply_argb8888_pixel(wallpaper, lut) == 0xaa00639cu);
	CHECK(sdl3_gamma_lut_update(&lut, r, g, b));
	CHECK(sdl3_gamma_lut_apply_argb8888_pixel(wallpaper, lut) == 0xaa0088b8u);
}

int main(void)
{
	test_identity_fast_path_and_generation();
	test_non_identity_channels_alpha_and_indexed_path();
	test_fade_to_black_and_bounds();
	test_rage128_output_curve();

	if (failures) {
		printf("test_sdl3_gamma_lut: %d FAILURE(S)\n", failures);
		return 1;
	}
	printf("test_sdl3_gamma_lut: all tests passed\n");
	return 0;
}
