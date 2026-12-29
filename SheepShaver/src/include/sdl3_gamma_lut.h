#ifndef SDL3_GAMMA_LUT_H
#define SDL3_GAMMA_LUT_H

/*
 * Clean-room presentation gamma LUT applied on texture upload.
 *
 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * src/stand_window_macos.m, GPL-2.0-or-later):
 *   - Apply 256-entry RGB gamma LUT at host presentation time without mutating
 *     guest VRAM, refreshing full screen when the LUT generation changes.
 * Adapted independently to SheepStation's SDL3 copy_host_surface_rect_to_argb8888()
 * so both L5 IOSurface and SDL_LockTexture work uniformly with zero identity cost.
 */

#include <array>
#include <cmath>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct Sdl3GammaLut {
	uint8_t r[256];
	uint8_t g[256];
	uint8_t b[256];
	bool non_identity;
	uint64_t generation;
};

inline void sdl3_gamma_lut_init_identity(Sdl3GammaLut *lut)
{
	if (!lut)
		return;
	for (int i = 0; i < 256; ++i) {
		lut->r[i] = static_cast<uint8_t>(i);
		lut->g[i] = static_cast<uint8_t>(i);
		lut->b[i] = static_cast<uint8_t>(i);
	}
	lut->non_identity = false;
	lut->generation = 0;
}

inline Sdl3GammaLut sdl3_gamma_lut_identity(void)
{
	Sdl3GammaLut lut;
	sdl3_gamma_lut_init_identity(&lut);
	return lut;
}

inline const std::array<uint8_t, 256> &sdl3_rage128_output_curve()
{
	// The Rage 128 path presents guest pixels unchanged. This exponent undoes
	// the default Mac OS 9.2.2 gamma table to within one code value at every
	// level. Compose it at upload so the guest can still supply its own gamma
	// tables and fades.
	static const auto curve = [] {
		std::array<uint8_t, 256> values{};
		for (size_t i = 0; i < values.size(); ++i)
			values[i] = static_cast<uint8_t>(std::lround(255.0 * std::pow(i / 255.0, 1.44)));
		return values;
	}();
	return curve;
}

// palette_has_gamma: the source colors come from an indexed palette that already
// carries the guest ramp (video.cpp reapplies it when the guest changes gamma), so
// only the output curve is left to apply.
inline bool sdl3_gamma_lut_update(Sdl3GammaLut *lut,
                                  const uint16_t red[256],
                                  const uint16_t green[256],
                                  const uint16_t blue[256],
                                  bool match_rage128 = false,
                                  bool palette_has_gamma = false)
{
	if (!lut || !red || !green || !blue)
		return false;

	const auto output = [match_rage128, palette_has_gamma](uint16_t entry, int index) {
		const uint8_t level = static_cast<uint8_t>(palette_has_gamma ? index : entry >> 8);
		return match_rage128 ? sdl3_rage128_output_curve()[level] : level;
	};
	bool next_non_identity = false;
	bool changed = false;
	for (int i = 0; i < 256; ++i) {
		const uint8_t nr = output(red[i], i);
		const uint8_t ng = output(green[i], i);
		const uint8_t nb = output(blue[i], i);
		if (nr != static_cast<uint8_t>(i) ||
		    ng != static_cast<uint8_t>(i) ||
		    nb != static_cast<uint8_t>(i)) {
			next_non_identity = true;
		}
		if (lut->r[i] != nr || lut->g[i] != ng || lut->b[i] != nb) {
			changed = true;
			lut->r[i] = nr;
			lut->g[i] = ng;
			lut->b[i] = nb;
		}
	}
	if (lut->non_identity != next_non_identity) {
		changed = true;
		lut->non_identity = next_non_identity;
	}
	if (changed)
		lut->generation++;
	return changed;
}

inline uint32_t sdl3_gamma_lut_bswap32(uint32_t v)
{
#if defined(__GNUC__) || defined(__clang__)
	return __builtin_bswap32(v);
#else
	return ((v & 0x000000ffu) << 24) |
	       ((v & 0x0000ff00u) << 8) |
	       ((v & 0x00ff0000u) >> 8) |
	       ((v & 0xff000000u) >> 24);
#endif
}

inline uint32_t sdl3_gamma_lut_apply_argb8888_pixel(uint32_t px, const Sdl3GammaLut &lut)
{
	if (!lut.non_identity)
		return px;
	return (px & 0xff000000u) |
	       (static_cast<uint32_t>(lut.r[(px >> 16) & 0xffu]) << 16) |
	       (static_cast<uint32_t>(lut.g[(px >> 8) & 0xffu]) << 8) |
	       static_cast<uint32_t>(lut.b[px & 0xffu]);
}

inline void sdl3_gamma_lut_apply_argb8888_row(uint32_t * __restrict dst,
                                              const uint32_t * __restrict src,
                                              int count,
                                              const Sdl3GammaLut &lut,
                                              bool bswap_src)
{
	if (!dst || !src || count <= 0)
		return;
	if (!lut.non_identity) {
		if (bswap_src) {
			for (int x = 0; x < count; ++x)
				dst[x] = sdl3_gamma_lut_bswap32(src[x]);
		} else if (dst != src) {
			memcpy(dst, src, static_cast<size_t>(count) * sizeof(uint32_t));
		}
		return;
	}
	if (bswap_src) {
		for (int x = 0; x < count; ++x) {
			const uint32_t px = sdl3_gamma_lut_bswap32(src[x]);
			dst[x] = (px & 0xff000000u) |
			         (static_cast<uint32_t>(lut.r[(px >> 16) & 0xffu]) << 16) |
			         (static_cast<uint32_t>(lut.g[(px >> 8) & 0xffu]) << 8) |
			         static_cast<uint32_t>(lut.b[px & 0xffu]);
		}
	} else {
		for (int x = 0; x < count; ++x) {
			const uint32_t px = src[x];
			dst[x] = (px & 0xff000000u) |
			         (static_cast<uint32_t>(lut.r[(px >> 16) & 0xffu]) << 16) |
			         (static_cast<uint32_t>(lut.g[(px >> 8) & 0xffu]) << 8) |
			         static_cast<uint32_t>(lut.b[px & 0xffu]);
		}
	}
}

inline void sdl3_gamma_lut_apply_argb8888_inplace(uint32_t *pixels,
                                                  int count,
                                                  const Sdl3GammaLut &lut)
{
	if (!pixels || count <= 0 || !lut.non_identity)
		return;
	for (int x = 0; x < count; ++x) {
		const uint32_t px = pixels[x];
		pixels[x] = (px & 0xff000000u) |
		            (static_cast<uint32_t>(lut.r[(px >> 16) & 0xffu]) << 16) |
		            (static_cast<uint32_t>(lut.g[(px >> 8) & 0xffu]) << 8) |
		            static_cast<uint32_t>(lut.b[px & 0xffu]);
	}
}

inline void sdl3_gamma_lut_apply_rgba8888_to_argb8888_row(uint32_t * __restrict dst,
                                                          const uint32_t * __restrict src,
                                                          int count,
                                                          const Sdl3GammaLut &lut)
{
	if (!dst || !src || count <= 0)
		return;
	if (!lut.non_identity) {
		for (int x = 0; x < count; ++x)
			dst[x] = 0xff000000u | (src[x] >> 8);
		return;
	}
	for (int x = 0; x < count; ++x) {
		const uint32_t rgba = src[x];
		dst[x] = 0xff000000u |
		         (static_cast<uint32_t>(lut.r[(rgba >> 24) & 0xffu]) << 16) |
		         (static_cast<uint32_t>(lut.g[(rgba >> 16) & 0xffu]) << 8) |
		         static_cast<uint32_t>(lut.b[(rgba >> 8) & 0xffu]);
	}
}

#endif /* SDL3_GAMMA_LUT_H */
