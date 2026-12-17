/*
 * Clean-room Rage 128 Pro 2D/3D completion and shared CPU rasterizer oracle.
 * Technique / contract inspiration (zero code imported): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * src/optics/frontend.c, guest/antiochus/os9/main.c, rave.c, gl.c, PROTOCOL.md,
 * GPL-2.0-or-later):
 *   - Unified Rage 128 Pro CPU oracle matching the Metal compute pipeline
 *     byte-for-byte across texture addressing, filtering, combine, constant
 *     color, face culling, and flat-shading setup states.
 */
#include "ati_pm4_host_renderer.h"
#include "dev_ati_rage128_probe.h"

#include <math.h>
#include <string.h>
#include <limits.h>
#include <algorithm>
#include <new>
#include <stdexcept>
#include <vector>

bool AtiPM4MonoInvert(uint8_t *vram, size_t vram_size, uint32_t offset,
    uint32_t pitch_pixels, uint32_t bytes_per_pixel, uint32_t x, uint32_t y,
    uint32_t width, uint32_t height, uint32_t bitmap0, uint32_t bitmap1)
{
	/* #2660: the same Dn brush at 8 and 15/16 bpp. Dn inverts every bit of a
	 * selected pixel, so the operation is byte-width agnostic: only the stride
	 * and the pixel step change. */
	if (!vram || !width || !height ||
	    (bytes_per_pixel != 1u && bytes_per_pixel != 2u && bytes_per_pixel != 4u) ||
	    pitch_pixels > UINT32_MAX / 4u ||
	    (uint64_t)y + height > UINT32_MAX || (uint64_t)x + width > pitch_pixels)
		return false;
	const uint64_t pitch = (uint64_t)pitch_pixels * bytes_per_pixel;
	const uint64_t end = (uint64_t)offset + ((uint64_t)y + height - 1u) * pitch
	    + ((uint64_t)x + width) * bytes_per_pixel;
	if (end > vram_size) return false;
	for (uint32_t row = 0u; row < height; ++row) {
		const uint32_t gy = y + row;
		const uint32_t bits = (gy & 7u) < 4u ? bitmap0 : bitmap1;
		uint8_t *pixel = vram + offset + (uint64_t)gy * pitch +
		    (uint64_t)x * bytes_per_pixel;
		for (uint32_t col = 0u; col < width; ++col, pixel += bytes_per_pixel) {
			// XAA packs rows low-byte first; ATI GUI bit14=0 consumes each
			// byte MSB first. Screen-origin phase must survive split borders.
			const uint32_t bit = 8u * (gy & 3u) + 7u - ((x + col) & 7u);
			if ((bits >> bit) & 1u)
				for (unsigned byte = 0u; byte < bytes_per_pixel; ++byte)
					pixel[byte] ^= 0xffu;
		}
	}
	return true;
}

bool AtiPM4MonoInvert32(uint8_t *vram, size_t vram_size, uint32_t offset,
    uint32_t pitch_pixels, uint32_t x, uint32_t y, uint32_t width,
    uint32_t height, uint32_t bitmap0, uint32_t bitmap1)
{
	return AtiPM4MonoInvert(vram, vram_size, offset, pitch_pixels, 4u, x, y,
	                        width, height, bitmap0, bitmap1);
}

static_assert(ATI_PM4_HOST_CONTEXT_DWORDS == ATI_RAGE128_3D_CONTEXT_DWORDS,
	"owned host context must copy the complete parser context");
static_assert(ATI_PM4_HOST_TEXTURE_MIPS == ATI_RAGE128_TEXTURE_PAIR_MIPS,
	"owned host texture offsets must copy every parser mip");
static_assert(ATI_PM4_HOST_FOG_TABLE_ENTRIES == ATI_RAGE128_FOG_TABLE_ENTRIES,
	"owned host fog table must copy every hardware LUT entry");

bool AtiPM4HostOwnedRenderRequest::Assign(
	const AtiPM4HostRenderRequest *source)
{
	if (source == NULL || source->context == NULL ||
	    source->tex_offsets == NULL ||
	    (source->vertex_word_count != 0u && source->vertex_words == NULL))
		return false;
	std::vector<uint32_t> vertices;
	try {
		if (source->vertex_word_count != 0u)
			vertices.assign(source->vertex_words,
			    source->vertex_words + source->vertex_word_count);
	} catch (const std::bad_alloc &) {
		return false;
	} catch (const std::length_error &) {
		return false;
	}

	/* Publish only after allocation succeeds. A failed replacement must leave
	 * an already queued draw intact rather than partially changing its state. */
	format = source->format;
	control = source->control;
	vertex_words.swap(vertices);
	memcpy(context, source->context, sizeof(context));
	context_valid = source->context_valid;
	scale_3d_cntl = source->scale_3d_cntl;
	fpu_setup = source->fpu_setup;
	fpu_setup_valid = source->fpu_setup_valid;
	constant_color = source->constant_color;
	constant_color_valid = source->constant_color_valid;
	mc_src1_cntl = source->mc_src1_cntl;
	mc_src1_cntl_valid = source->mc_src1_cntl_valid;
	prim_tex_cntl = source->prim_tex_cntl;
	prim_tex_combine = source->prim_tex_combine;
	tex_size_pitch = source->tex_size_pitch;
	memcpy(tex_offsets, source->tex_offsets, sizeof(tex_offsets));
	tex_offset_valid = source->tex_offset_valid;
	fog_table_valid = source->fog_table_valid && source->fog_table != NULL;
	if (fog_table_valid)
		memcpy(fog_table, source->fog_table, sizeof(fog_table));
	else
		memset(fog_table, 0, sizeof(fog_table));
	vram = source->vram;
	vram_size = source->vram_size;
	framebuffer_width = source->framebuffer_width;
	framebuffer_height = source->framebuffer_height;
	return true;
}

AtiPM4HostRenderRequest AtiPM4HostOwnedRenderRequest::View(void) const
{
	AtiPM4HostRenderRequest view = {};
	view.format = format;
	view.control = control;
	view.vertex_words = vertex_words.empty() ? NULL : vertex_words.data();
	view.vertex_word_count = (uint32_t)vertex_words.size();
	view.context = context;
	view.context_valid = context_valid;
	view.scale_3d_cntl = scale_3d_cntl;
	view.fpu_setup = fpu_setup;
	view.fpu_setup_valid = fpu_setup_valid;
	view.constant_color = constant_color;
	view.constant_color_valid = constant_color_valid;
	view.mc_src1_cntl = mc_src1_cntl;
	view.mc_src1_cntl_valid = mc_src1_cntl_valid;
	view.prim_tex_cntl = prim_tex_cntl;
	view.prim_tex_combine = prim_tex_combine;
	view.tex_size_pitch = tex_size_pitch;
	view.tex_offsets = tex_offsets;
	view.tex_offset_valid = tex_offset_valid;
	view.fog_table = fog_table_valid ? fog_table : NULL;
	view.fog_table_valid = fog_table_valid;
	view.vram = vram;
	view.vram_size = vram_size;
	view.framebuffer_width = framebuffer_width;
	view.framebuffer_height = framebuffer_height;
	return view;
}

AtiPM4HostBackend AtiPM4HostBackendParse(const char *value, bool *valid)
{
	if (valid != NULL)
		*valid = true;
	if (value == NULL || *value == '\0')
		return AtiPM4HostBackendDefault();
	if (strcmp(value, "cpu") == 0)
		return ATI_PM4_HOST_BACKEND_CPU;
	if (strcmp(value, "auto") == 0)
		return ATI_PM4_HOST_BACKEND_AUTO;
	if (strcmp(value, "metal") == 0)
		return ATI_PM4_HOST_BACKEND_METAL;
	if (strcmp(value, "opengl") == 0 || strcmp(value, "gl") == 0)
		return ATI_PM4_HOST_BACKEND_OPENGL;
	if (valid != NULL)
		*valid = false;
	return ATI_PM4_HOST_BACKEND_CPU;
}

AtiPM4HostBackend AtiPM4HostBackendDefault(void)
{
	/* Availability, not the build host name, controls the default. This keeps a
	 * framework-capable Mac without a usable device on the complete CPU path. */
	return AtiPM4HostBackendAvailable(ATI_PM4_HOST_BACKEND_AUTO)
	    ? ATI_PM4_HOST_BACKEND_AUTO : ATI_PM4_HOST_BACKEND_CPU;
}

AtiPM4HostBackend AtiPM4HostBackendResolve(AtiPM4HostBackend requested)
{
	if (requested == ATI_PM4_HOST_BACKEND_CPU)
		return ATI_PM4_HOST_BACKEND_CPU;
	if (requested == ATI_PM4_HOST_BACKEND_AUTO) {
		/* Metal is the shipped and qualified automatic policy. OpenGL remains an
		 * explicit experiment until its own parity and lifecycle gates exist. */
		if (AtiPM4HostBackendAvailable(ATI_PM4_HOST_BACKEND_METAL))
			return ATI_PM4_HOST_BACKEND_METAL;
		return ATI_PM4_HOST_BACKEND_CPU;
	}
	return AtiPM4HostBackendAvailable(requested)
	    ? requested : ATI_PM4_HOST_BACKEND_CPU;
}

const char *AtiPM4HostBackendName(AtiPM4HostBackend backend)
{
	switch (backend) {
	case ATI_PM4_HOST_BACKEND_CPU: return "cpu";
	case ATI_PM4_HOST_BACKEND_AUTO: return "auto";
	case ATI_PM4_HOST_BACKEND_METAL: return "metal";
	case ATI_PM4_HOST_BACKEND_OPENGL: return "opengl";
	default: return "invalid";
	}
}

const char *AtiPM4HostPlatformName(AtiPM4HostBackend backend)
{
	return AtiPM4HostPlatformRendererName(backend);
}

bool AtiPM4HostBackendAvailable(AtiPM4HostBackend backend)
{
	if (backend == ATI_PM4_HOST_BACKEND_CPU)
		return true;
	if (backend == ATI_PM4_HOST_BACKEND_AUTO)
		return AtiPM4HostPlatformRendererAvailable(
		    ATI_PM4_HOST_BACKEND_METAL);
	return AtiPM4HostPlatformRendererAvailable(backend);
}

bool AtiPM4HostDeferredQueueEnabled(AtiPM4HostBackend backend,
                                    const char *override_value)
{
	/* The queue is useful only when its preflight can hand work to a real host
	 * renderer. Keeping availability here means an explicit/stale opt-in cannot
	 * turn a dummy/Linux build into a partial asynchronous backend. */
	if (!AtiPM4HostBackendAvailable(backend) ||
	    !AtiPM4HostPlatformDeferredQueueSupported(backend))
		return false;
	if (override_value == NULL)
		return true;
	return *override_value != '\0' && strcmp(override_value, "0") != 0;
}

const char *AtiPM4HostFallbackReasonName(AtiPM4HostFallbackReason reason)
{
	static const char *const names[ATI_PM4_HOST_FALLBACK_COUNT] = {
	    "none", "backend", "unavailable", "input", "context", "topology",
	    "format", "vertex-shape", "state", "setup", "dst-format", "dst-surface",
	    "scissor", "vertex", "resource", "command"
	};
	return (unsigned)reason < ATI_PM4_HOST_FALLBACK_COUNT ? names[reason] : "invalid";
}

uint32_t AtiPM4HostUnsupportedStateMask(const AtiPM4HostRenderRequest *request)
{
	if (request == NULL || request->context == NULL)
		return 0u;
	const uint32_t texture_cntl = request->context[ATI_RAGE128_CTX_TEX_CNTL];
	uint32_t mask = 0u;
	if ((texture_cntl & 0x00000003u) != 0u)
		mask |= ATI_PM4_HOST_STATE_DEPTH;
	if ((texture_cntl & 0x00000010u) != 0u)
		mask |= ATI_PM4_HOST_STATE_TEXTURE;
	if ((texture_cntl & 0x00000200u) != 0u)
		mask |= ATI_PM4_HOST_STATE_BLEND;
	if ((request->prim_tex_cntl & (1u << 14u)) == 0u)
		mask |= ATI_PM4_HOST_STATE_PERSPECTIVE;
	return mask;
}

AtiPM4HostRenderOutcome AtiPM4HostRender(
	AtiPM4HostBackend backend, const AtiPM4HostRenderRequest *request,
	AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_NONE;
	if (backend == ATI_PM4_HOST_BACKEND_CPU) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_BACKEND;
		return ATI_PM4_HOST_RENDER_FALLBACK;
	}
	if (request == NULL) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_INPUT;
		return ATI_PM4_HOST_RENDER_FALLBACK;
	}
	return AtiPM4HostPlatformRender(backend, request, reason);
}

AtiPM4HostRenderOutcome AtiPM4HostRenderBatch(
	AtiPM4HostBackend backend, const AtiPM4HostRenderRequest *const *requests,
	size_t request_count, AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_NONE;
	if (backend == ATI_PM4_HOST_BACKEND_CPU) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_BACKEND;
		return ATI_PM4_HOST_RENDER_FALLBACK;
	}
	if (requests == NULL || request_count < 2u) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_INPUT;
		return ATI_PM4_HOST_RENDER_FALLBACK;
	}
	for (size_t i = 0u; i < request_count; ++i) {
		if (requests[i] == NULL) {
			if (reason != NULL)
				*reason = ATI_PM4_HOST_FALLBACK_INPUT;
			return ATI_PM4_HOST_RENDER_FALLBACK;
		}
	}
	return AtiPM4HostPlatformRenderBatch(
	    backend, requests, request_count, reason);
}

AtiPM4HostRenderOutcome AtiPM4HostRenderCommands(
	AtiPM4HostBackend backend, const AtiPM4HostCommand *commands,
	size_t command_count, AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_NONE;
	if (backend == ATI_PM4_HOST_BACKEND_CPU) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_BACKEND;
		return ATI_PM4_HOST_RENDER_FALLBACK;
	}
	if (commands == NULL || command_count < 2u) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_INPUT;
		return ATI_PM4_HOST_RENDER_FALLBACK;
	}
	for (size_t i = 0u; i < command_count; ++i) {
		if ((commands[i].kind == ATI_PM4_HOST_COMMAND_DRAW &&
		     commands[i].draw == NULL) ||
		    (commands[i].kind != ATI_PM4_HOST_COMMAND_DRAW &&
		     commands[i].kind != ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16 &&
		     commands[i].kind != ATI_PM4_HOST_COMMAND_DEPTH_CLEAR)) {
			if (reason != NULL)
				*reason = ATI_PM4_HOST_FALLBACK_INPUT;
			return ATI_PM4_HOST_RENDER_FALLBACK;
		}
	}
	return AtiPM4HostPlatformRenderCommands(
	    backend, commands, command_count, reason);
}

AtiPM4HostSubmitOutcome AtiPM4HostSubmitCommands(
	AtiPM4HostBackend backend, const AtiPM4HostCommand *commands,
	size_t command_count, AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_NONE;
	if (backend == ATI_PM4_HOST_BACKEND_CPU) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_BACKEND;
		return ATI_PM4_HOST_SUBMIT_FALLBACK;
	}
	if (commands == NULL || command_count < 2u) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_INPUT;
		return ATI_PM4_HOST_SUBMIT_FALLBACK;
	}
	for (size_t i = 0u; i < command_count; ++i) {
		if ((commands[i].kind == ATI_PM4_HOST_COMMAND_DRAW &&
		     commands[i].draw == NULL) ||
		    (commands[i].kind != ATI_PM4_HOST_COMMAND_DRAW &&
		     commands[i].kind != ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16 &&
		     commands[i].kind != ATI_PM4_HOST_COMMAND_DEPTH_CLEAR)) {
			if (reason != NULL)
				*reason = ATI_PM4_HOST_FALLBACK_INPUT;
			return ATI_PM4_HOST_SUBMIT_FALLBACK;
		}
	}
	return AtiPM4HostPlatformSubmitCommands(
	    backend, commands, command_count, reason);
}

AtiPM4HostSubmitOutcome AtiPM4HostAppendCommands(
	AtiPM4HostBackend backend, const AtiPM4HostCommand *commands,
	size_t command_count, AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_NONE;
	if (backend == ATI_PM4_HOST_BACKEND_CPU) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_BACKEND;
		return ATI_PM4_HOST_SUBMIT_FALLBACK;
	}
	if (commands == NULL || command_count < 2u) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_INPUT;
		return ATI_PM4_HOST_SUBMIT_FALLBACK;
	}
	for (size_t i = 0u; i < command_count; ++i) {
		if ((commands[i].kind == ATI_PM4_HOST_COMMAND_DRAW &&
		     commands[i].draw == NULL) ||
		    (commands[i].kind != ATI_PM4_HOST_COMMAND_DRAW &&
		     commands[i].kind != ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16 &&
		     commands[i].kind != ATI_PM4_HOST_COMMAND_DEPTH_CLEAR)) {
			if (reason != NULL)
				*reason = ATI_PM4_HOST_FALLBACK_INPUT;
			return ATI_PM4_HOST_SUBMIT_FALLBACK;
		}
	}
	return AtiPM4HostPlatformAppendCommands(
	    backend, commands, command_count, reason);
}

AtiPM4HostRenderOutcome AtiPM4HostRetireCommands(
	AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_NONE;
	return AtiPM4HostPlatformRetireCommands(reason);
}

AtiPM4HostPreflightOutcome AtiPM4HostPreflight(
	AtiPM4HostBackend backend, const AtiPM4HostRenderRequest *request,
	AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_NONE;
	if (backend == ATI_PM4_HOST_BACKEND_CPU) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_BACKEND;
		return ATI_PM4_HOST_PREFLIGHT_FALLBACK;
	}
	if (request == NULL) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_INPUT;
		return ATI_PM4_HOST_PREFLIGHT_FALLBACK;
	}
	return AtiPM4HostPlatformPreflight(backend, request, reason);
}

bool AtiPM4HostReset(AtiPM4HostBackend backend)
{
	return backend == ATI_PM4_HOST_BACKEND_CPU || AtiPM4HostPlatformReset(backend);
}

void AtiPM4HostShutdown(void)
{
	AtiPM4HostPlatformShutdown();
}

namespace {

static inline float cpu_word_float(uint32_t word)
{
	float value;
	memcpy(&value, &word, sizeof(value));
	return value;
}

static inline uint8_t cpu_color_component(float value)
{
	if (value <= 0.0f)
		return 0u;
	if (value >= 1.0f)
		return 255u;
	return (uint8_t)(value * 255.0f + 0.5f);
}

static inline float cpu_clampf(float value, float lo, float hi)
{
	return value < lo ? lo : (value > hi ? hi : value);
}

static inline uint32_t cpu_channel(uint32_t color, uint32_t shift)
{
	return (color >> shift) & 255u;
}

static inline float cpu_canonical_edge(float ax, float ay, float bx, float by,
                                       float sx, float sy)
{
	if (ay < by || (ay == by && ax <= bx))
		return (bx - ax) * (sy - ay) - (by - ay) * (sx - ax);
	return -((ax - bx) * (sy - by) - (ay - by) * (sx - bx));
}

static inline uint32_t cpu_combine_texture(uint32_t combine, uint32_t texture,
                                           uint32_t fragment_color,
                                           uint32_t constant_color)
{
	uint32_t out = fragment_color;
	(void)AtiRage128CombineTextureWithConstant(
	    combine, texture, fragment_color, constant_color, &out);
	return out;
}

static inline uint32_t cpu_lerp_rgba(uint32_t first, uint32_t second,
                                     float blend)
{
	blend = cpu_clampf(blend, 0.0f, 1.0f);
	uint32_t out = 0u;
	for (uint32_t shift = 0u; shift < 32u; shift += 8u) {
		const float a = (float)cpu_channel(first, shift);
		const float b = (float)cpu_channel(second, shift);
		out |= (uint32_t)(a + (b - a) * blend + 0.5f) << shift;
	}
	return out;
}

static inline uint32_t cpu_decode_texel(const uint8_t *texel, uint32_t format)
{
	if (format == 3u || format == 4u) {
		const uint16_t packed = (uint16_t)(texel[0] |
		    ((uint16_t)texel[1] << 8u));
		const uint32_t green_mask = format == 4u ? 0x3fu : 0x1fu;
		const uint32_t red_shift = format == 4u ? 11u : 10u;
		const uint8_t r = (uint8_t)(((packed >> red_shift) & 0x1fu) * 255u / 31u);
		const uint8_t g = (uint8_t)(((packed >> 5u) & green_mask) * 255u /
		                            green_mask);
		const uint8_t b = (uint8_t)((packed & 0x1fu) * 255u / 31u);
		const uint8_t a = format == 3u && (packed & 0x8000u) == 0u ? 0u : 255u;
		return ((uint32_t)a << 24u) | ((uint32_t)r << 16u) |
		       ((uint32_t)g << 8u) | b;
	}
	return (uint32_t)texel[0] | ((uint32_t)texel[1] << 8u) |
	       ((uint32_t)texel[2] << 16u) | ((uint32_t)texel[3] << 24u);
}

static inline bool cpu_alpha_compare(uint32_t function, uint32_t alpha,
                                     uint32_t ref)
{
	switch (function) {
	case 1u: return alpha < ref;
	case 2u: return alpha <= ref;
	case 3u: return alpha == ref;
	case 4u: return alpha >= ref;
	case 5u: return alpha > ref;
	case 6u: return alpha != ref;
	case 7u: return true;
	default: return false;
	}
}

static inline uint32_t cpu_blend_factor_value(uint32_t factor, uint32_t s,
                                              uint32_t d, uint32_t sa,
                                              uint32_t da, bool is_alpha)
{
	switch (factor) {
	case 0u: return 0u;
	case 1u: return 255u;
	case 2u: return s;
	case 3u: return 255u - s;
	case 4u: return sa;
	case 5u: return 255u - sa;
	case 6u: return da;
	case 7u: return 255u - da;
	case 8u: return d;
	case 9u: return 255u - d;
	case 10u:
		if (is_alpha)
			return 255u;
		return sa < (255u - da) ? sa : (255u - da);
	default: return 0u;
	}
}

static inline uint32_t cpu_blend_pixel(uint32_t state, uint32_t source,
                                       uint32_t destination)
{
	const uint32_t src_factor = (state >> 16u) & 0x0fu;
	const uint32_t dst_factor = (state >> 20u) & 0x0fu;
	const uint32_t sa = cpu_channel(source, 24u);
	const uint32_t da = cpu_channel(destination, 24u);
	uint32_t out = 0u;
	for (uint32_t shift = 0u; shift < 32u; shift += 8u) {
		const uint32_t s = cpu_channel(source, shift);
		const uint32_t d = cpu_channel(destination, shift);
		const bool is_alpha = shift == 24u;
		const uint32_t sf = cpu_blend_factor_value(src_factor, s, d, sa, da, is_alpha);
		const uint32_t df = cpu_blend_factor_value(dst_factor, s, d, sa, da, is_alpha);
		const uint32_t value = std::min(255u, (s * sf + d * df) / 255u);
		out |= value << shift;
	}
	return out;
}

static inline bool cpu_depth_compare(uint32_t function, uint32_t source,
                                     uint32_t stored)
{
	switch (function) {
	case 1u: return source < stored;
	case 2u: return source <= stored;
	case 3u: return source == stored;
	case 4u: return source >= stored;
	case 5u: return source > stored;
	case 6u: return source != stored;
	case 7u: return true;
	default: return false;
	}
}

static inline float cpu_lookup_fog_table(const uint8_t *fog_table, float z)
{
	const float clamped = cpu_clampf(z, 0.0f, 1.0f);
	const float pos = clamped * 255.0f;
	const uint32_t idx0 = (uint32_t)pos;
	const uint32_t idx1 = idx0 < 255u ? idx0 + 1u : 255u;
	const float frac = pos - (float)idx0;
	const float v0 = (float)fog_table[idx0];
	const float v1 = (float)fog_table[idx1];
	return (v0 + (v1 - v0) * frac) / 255.0f;
}

static inline uint32_t cpu_apply_fog(uint32_t color, uint32_t fog_color,
                                     float fog_factor)
{
	const float f = cpu_clampf(fog_factor, 0.0f, 1.0f);
	uint32_t out = color & 0xff000000u;
	for (uint32_t shift = 0u; shift < 24u; shift += 8u) {
		const float cv = (float)((color >> shift) & 0xffu);
		const float fv = (float)((fog_color >> shift) & 0xffu);
		const uint32_t mixed = (uint32_t)(cpu_clampf(fv + (cv - fv) * f, 0.0f, 255.0f) + 0.5f);
		out |= mixed << shift;
	}
	return out;
}

struct CpuVertexPreflight {
	int32_t staging_left, staging_top, staging_right, staging_bottom;
	bool all_culled;
};

struct CpuResourcePreflight {
	uint32_t texture_width, texture_height;
	uint32_t texture_cntl, misc_3d_state, z_func;
	uint32_t z_offset, z_pitch_pixels, z_bytes, z_mask;
	bool z_test_enabled, z_write_enabled, z_tiled, texture_trilinear, texture_bilinear;
	uint32_t mip_base;
	uint32_t mip_offsets[ATI_RAGE128_TEXTURE_PAIR_MIPS];
	uint32_t mip_widths[ATI_RAGE128_TEXTURE_PAIR_MIPS];
	uint32_t mip_heights[ATI_RAGE128_TEXTURE_PAIR_MIPS];
	uint32_t tex_format, texel_bytes;
	size_t raw_texture_size;
};

struct CpuRenderPreflight {
	uint32_t vc_format, dwords_per_vertex, vertex_count;
	bool full_texture_state, tex_enabled;
	uint32_t pixel_bytes, dst_pitch_pixels;
	uint32_t render_width, render_height;
	size_t dst_byte_offset, destination_surface_size;
	uint32_t sc_top_left, sc_bottom_right;
	CpuVertexPreflight vertex;
	CpuResourcePreflight resource;
};

static bool cpu_preflight_vertices(const AtiPM4HostRenderRequest *request,
	uint32_t vc_format, uint32_t dwords_per_vertex, bool full_texture_state,
	uint32_t render_width, uint32_t render_height,
	uint32_t sc_top_left, uint32_t sc_bottom_right,
	CpuVertexPreflight *preflight)
{
	const uint32_t vertex_count =
	    request->vertex_word_count / dwords_per_vertex;
	preflight->staging_left = INT32_MAX;
	preflight->staging_top = INT32_MAX;
	preflight->staging_right = -1;
	preflight->staging_bottom = -1;
	preflight->all_culled = false;
	bool clipped_any = false;
	for (uint32_t i = 0u; i + 2u < vertex_count; i += 3u) {
		float x[3], y[3];
		for (uint32_t j = 0u; j < 3u; ++j) {
			const uint32_t *words = request->vertex_words +
			    (i + j) * dwords_per_vertex;
			x[j] = cpu_word_float(words[0]);
			y[j] = cpu_word_float(words[1]);
			if (!isfinite(x[j]) || !isfinite(y[j]))
				return false;
		}
		const float area = (x[1] - x[0]) * (y[2] - y[0]) -
		                   (y[1] - y[0]) * (x[2] - x[0]);
		if (!isfinite(area))
			return false;
		if (AtiRage128TriangleCulled(request->fpu_setup, area))
			continue;
		int32_t left, right, top, bottom;
		if (!AtiRage128ClipTriangleScissor(
		        fminf(x[0], fminf(x[1], x[2])),
		        fmaxf(x[0], fmaxf(x[1], x[2])),
		        fminf(y[0], fminf(y[1], y[2])),
		        fmaxf(y[0], fmaxf(y[1], y[2])),
		        render_width, render_height,
		        sc_top_left, sc_bottom_right, &left, &right, &top, &bottom)) {
			clipped_any = true;
			continue;
		}
		if (left < preflight->staging_left) preflight->staging_left = left;
		if (right > preflight->staging_right) preflight->staging_right = right;
		if (top < preflight->staging_top) preflight->staging_top = top;
		if (bottom > preflight->staging_bottom) preflight->staging_bottom = bottom;
	}
	if (preflight->staging_right < preflight->staging_left ||
	    preflight->staging_bottom < preflight->staging_top) {
		preflight->all_culled = !clipped_any;
		if (clipped_any)
			return true;
	}

	for (uint32_t i = 0u; i + 2u < vertex_count; i += 3u) {
		float x[3], y[3], u[3], v[3], rhw[3];
		for (uint32_t j = 0u; j < 3u; ++j) {
			const uint32_t *words = request->vertex_words +
			    (i + j) * dwords_per_vertex;
			x[j] = cpu_word_float(words[0]);
			y[j] = cpu_word_float(words[1]);
			const float z = cpu_word_float(words[2]);
			float f_val = 1.0f;
			float components[4];
			const float *component_ptr = NULL;
			uint32_t component_count = 0u;
			if (vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST) {
				rhw[j] = cpu_word_float(words[3]);
				for (unsigned component = 0u; component < 4u; ++component)
					components[component] = cpu_word_float(words[4u + component]);
				u[j] = cpu_word_float(words[8]);
				v[j] = cpu_word_float(words[9]);
				component_ptr = components;
				component_count = 4u;
			} else if (vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG_ST) {
				rhw[j] = cpu_word_float(words[3]);
				for (unsigned component = 0u; component < 4u; ++component)
					components[component] = cpu_word_float(words[4u + component]);
				f_val = cpu_word_float(words[8]);
				u[j] = cpu_word_float(words[9]);
				v[j] = cpu_word_float(words[10]);
				component_ptr = components;
				component_count = 4u;
			} else if (vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG) {
				rhw[j] = 1.0f;
				for (unsigned component = 0u; component < 4u; ++component)
					components[component] = cpu_word_float(words[3u + component]);
				f_val = cpu_word_float(words[7]);
				u[j] = 0.0f;
				v[j] = 0.0f;
				component_ptr = components;
				component_count = 4u;
			} else if (vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA) {
				rhw[j] = 1.0f;
				for (unsigned component = 0u; component < 4u; ++component)
					components[component] = cpu_word_float(words[3u + component]);
				u[j] = 0.0f;
				v[j] = 0.0f;
				component_ptr = components;
				component_count = 4u;
			} else {
				rhw[j] = cpu_word_float(words[3]);
				u[j] = cpu_word_float(words[5]);
				v[j] = cpu_word_float(words[6]);
			}
			if (AtiRage128Vertex3DRejectMask(x[j], y[j], z, rhw[j],
			        u[j], v[j], component_ptr, component_count) != 0u ||
			    !AtiRage128FloatFinite(f_val))
				return false;
			if (full_texture_state &&
			    (!(rhw[j] > 0.0f) || !(rhw[j] < 1048576.0f) ||
			     !(u[j] / rhw[j] > -1048576.0f) ||
			     !(u[j] / rhw[j] < 1048576.0f) ||
			     !(v[j] / rhw[j] > -1048576.0f) ||
			     !(v[j] / rhw[j] < 1048576.0f)))
				return false;
		}
		const float area = (x[1] - x[0]) * (y[2] - y[0]) -
		                   (y[1] - y[0]) * (x[2] - x[0]);
		if (!isfinite(area))
			return false;
		if (AtiRage128TriangleCulled(request->fpu_setup, area))
			continue;
		const float inv_area = 1.0f / area;
		const float dl0dx = -(y[2] - y[1]) * inv_area;
		const float dl1dx = -(y[0] - y[2]) * inv_area;
		const float dl2dx = -(y[1] - y[0]) * inv_area;
		const float dl0dy = (x[2] - x[1]) * inv_area;
		const float dl1dy = (x[0] - x[2]) * inv_area;
		const float dl2dy = (x[1] - x[0]) * inv_area;
		if (!isfinite(inv_area) ||
		    !isfinite(dl0dx * u[0] + dl1dx * u[1] + dl2dx * u[2]) ||
		    !isfinite(dl0dy * u[0] + dl1dy * u[1] + dl2dy * u[2]) ||
		    !isfinite(dl0dx * v[0] + dl1dx * v[1] + dl2dx * v[2]) ||
		    !isfinite(dl0dy * v[0] + dl1dy * v[1] + dl2dy * v[2]) ||
		    !isfinite(dl0dx * rhw[0] + dl1dx * rhw[1] + dl2dx * rhw[2]) ||
		    !isfinite(dl0dy * rhw[0] + dl1dy * rhw[1] + dl2dy * rhw[2]))
			return false;
	}
	return true;
}

static bool cpu_preflight_resource_ranges(
	const AtiPM4HostRenderRequest *request, bool full_texture_state,
	uint32_t render_width, uint32_t render_height,
	int32_t staging_left, int32_t staging_top,
	int32_t staging_right, int32_t staging_bottom, size_t dst_byte_offset,
	size_t destination_surface_size, CpuResourcePreflight *preflight)
{
	*preflight = CpuResourcePreflight{};
	preflight->texture_width = 1u;
	preflight->texture_height = 1u;
	if (!AtiRage128Scale3DStateSupported(request->scale_3d_cntl))
		return false;
	preflight->texture_cntl = request->context[ATI_RAGE128_CTX_TEX_CNTL];
	preflight->misc_3d_state = request->context[ATI_RAGE128_CTX_MISC_3D_STATE];
	if (!AtiRage128BlendStateSupported(preflight->texture_cntl,
	        preflight->misc_3d_state))
		return false;
	if ((preflight->texture_cntl & ATI_RAGE128_TEX_CNTL_FOG_EN) != 0u &&
	    (preflight->misc_3d_state & ATI_RAGE128_MISC_FOG_TABLE) != 0u &&
	    (!request->fog_table_valid || request->fog_table == NULL))
		return false;
	if (!full_texture_state)
		return true;

	preflight->z_test_enabled = (preflight->texture_cntl & 1u) != 0u;
	preflight->z_write_enabled = (preflight->texture_cntl & 2u) != 0u;
	const bool tex_enabled =
	    (preflight->texture_cntl & ATI_RAGE128_TEX_CNTL_TEXTURE_EN) != 0u;
	const uint32_t z_pitch_reg = request->context[ATI_RAGE128_CTX_Z_PITCH];
	const uint32_t z_sten_cntl = request->context[ATI_RAGE128_CTX_Z_STEN_CNTL];
	preflight->z_offset = request->context[ATI_RAGE128_CTX_Z_OFFSET];
	preflight->z_pitch_pixels = (z_pitch_reg & 0xffffu) * 8u;
	preflight->z_tiled = (z_pitch_reg & 0x00010000u) != 0u;
	const uint32_t sc_tl = request->context[ATI_RAGE128_CTX_SC_TOP_LEFT];
	const uint32_t sc_br = request->context[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT];
	const uint32_t z_sc_left = sc_tl & 0x3fffu;
	const uint32_t z_sc_top = (sc_tl >> 16u) & 0x3fffu;
	const uint32_t z_sc_right = sc_br & 0x3fffu;
	const uint32_t z_sc_bottom = (sc_br >> 16u) & 0x3fffu;
	if ((!preflight->z_test_enabled && !preflight->z_write_enabled) ||
	    !AtiRage128DecodeZState(z_sten_cntl, &preflight->z_func, NULL,
	        &preflight->z_bytes, &preflight->z_mask) ||
	    !AtiRage128ZSurfaceFitsScissor(preflight->z_offset,
	        preflight->z_pitch_pixels, preflight->z_bytes, preflight->z_tiled,
	        z_sc_left, z_sc_top, z_sc_right, z_sc_bottom,
	        request->vram_size))
		return false;

	uint64_t texture_min = UINT64_MAX, texture_max = 0u;
	if (tex_enabled) {
		const int filter_mode = AtiRage128TexFilterDecode(request->prim_tex_cntl);
		preflight->tex_format = (request->prim_tex_cntl >> 16u) & 0xfu;
		preflight->texel_bytes =
		    preflight->tex_format == 3u || preflight->tex_format == 4u ? 2u :
		    preflight->tex_format == 6u ? 4u : 0u;
		preflight->texture_trilinear = filter_mode == 2;
		preflight->texture_bilinear = filter_mode == 1;
		AtiRage128LargestMipSelection largest_mip = {};
		if (request->tex_offsets == NULL ||
		    filter_mode < 0 ||
		    !AtiRage128TexAddressModeSupported(request->prim_tex_cntl) ||
		    preflight->texel_bytes == 0u ||
		    (request->prim_tex_cntl & (1u << 14u)) != 0u ||
		    !AtiRage128CombineSupported(request->prim_tex_combine) ||
		    !AtiRage128SelectLargestMip(request->tex_size_pitch,
		        request->tex_offset_valid, &largest_mip) ||
		    (request->tex_offsets[largest_mip.index] >> 30u) == 1u)
			return false;

		preflight->texture_width = largest_mip.width;
		preflight->texture_height = largest_mip.height;
		const uint32_t pitch_exp = request->tex_size_pitch & 0x0fu;
		const uint32_t largest_exp = (request->tex_size_pitch >> 4u) & 0x0fu;
		const uint32_t height_exp = (request->tex_size_pitch >> 8u) & 0x0fu;
		const uint32_t min_exp = (request->tex_size_pitch >> 12u) & 0x0fu;
		preflight->mip_base = largest_exp - min_exp;
		const uint32_t last_level = preflight->texture_trilinear
		    ? preflight->mip_base : 0u;
		for (uint32_t level = 0u; level <= last_level; ++level) {
			const uint32_t index = preflight->mip_base - level;
			if ((request->tex_offset_valid & (1u << index)) == 0u ||
			    (request->tex_offsets[index] >> 30u) == 1u)
				return false;
			const uint32_t width = 1u << (pitch_exp > level
			    ? pitch_exp - level : 0u);
			const uint32_t height = 1u << (height_exp > level
			    ? height_exp - level : 0u);
			preflight->mip_offsets[index] =
			    (uint32_t)(preflight->raw_texture_size / preflight->texel_bytes);
			preflight->mip_widths[index] = width;
			preflight->mip_heights[index] = height;
			preflight->raw_texture_size +=
			    (size_t)width * height * preflight->texel_bytes;
			const uint32_t encoded_offset = request->tex_offsets[index];
			const uint32_t mode = encoded_offset >> 30u;
			const uint64_t base = encoded_offset & 0x03ffffffu;
			const uint32_t row_bytes = width * preflight->texel_bytes;
			for (uint32_t y = 0u; y < height; ++y) {
				for (uint32_t x_bytes = 0u; x_bytes < row_bytes;) {
					const uint32_t chunk = mode == 0u ? row_bytes :
					    std::min(64u - (x_bytes % 64u), row_bytes - x_bytes);
					const uint64_t relative = mode == 0u
					    ? (uint64_t)y * row_bytes + x_bytes
					    : AtiRage128TiledByteOffset(row_bytes, x_bytes, y);
					if (UINT64_MAX - base < relative)
						return false;
					const uint64_t address = base + relative;
					if (address > request->vram_size ||
					    chunk > request->vram_size - address)
						return false;
					if (address < texture_min) texture_min = address;
					if (address + chunk > texture_max) texture_max = address + chunk;
					x_bytes += chunk;
				}
			}
		}
	}

	uint64_t depth_min = UINT64_MAX, depth_max = 0u;
	const uint32_t z_bytes = preflight->z_bytes;
	const uint32_t z_pitch_bytes = preflight->z_pitch_pixels * z_bytes;
	const uint32_t row_begin = (uint32_t)staging_left * z_bytes;
	const uint32_t row_end = ((uint32_t)staging_right + 1u) * z_bytes;
	const uint32_t row_bytes = row_end - row_begin;
	for (int32_t y = staging_top; y <= staging_bottom; ++y) {
		if (!preflight->z_tiled) {
			const uint64_t relative =
			    (uint64_t)(uint32_t)y * z_pitch_bytes + row_begin;
			if ((uint64_t)preflight->z_offset > request->vram_size ||
			    relative > request->vram_size - preflight->z_offset ||
			    row_bytes > request->vram_size - preflight->z_offset - relative)
				return false;
			const uint64_t address = (uint64_t)preflight->z_offset + relative;
			if (address < depth_min) depth_min = address;
			if (address + row_bytes > depth_max) depth_max = address + row_bytes;
			continue;
		}
		for (uint32_t x_bytes = row_begin; x_bytes < row_end;) {
			const uint32_t chunk =
			    std::min(64u - (x_bytes % 64u), row_end - x_bytes);
			const uint64_t relative = AtiRage128TiledByteOffset(
			    z_pitch_bytes, x_bytes, (uint32_t)y);
			if ((uint64_t)preflight->z_offset > request->vram_size ||
			    relative > request->vram_size - preflight->z_offset ||
			    chunk > request->vram_size - preflight->z_offset - relative)
				return false;
			const uint64_t address = (uint64_t)preflight->z_offset + relative;
			if (address < depth_min) depth_min = address;
			if (address + chunk > depth_max) depth_max = address + chunk;
			x_bytes += chunk;
		}
	}
	const uint64_t color_begin = dst_byte_offset;
	const uint64_t color_end = dst_byte_offset + destination_surface_size;
	auto overlaps = [](uint64_t a_begin, uint64_t a_end,
	                   uint64_t b_begin, uint64_t b_end) {
		return a_begin < b_end && b_begin < a_end;
	};
	return (!tex_enabled ||
	        (!overlaps(texture_min, texture_max, color_begin, color_end) &&
	         !overlaps(texture_min, texture_max, depth_min, depth_max))) &&
	       !overlaps(depth_min, depth_max, color_begin, color_end);
}

static AtiPM4HostFallbackReason cpu_preflight_render(
	const AtiPM4HostRenderRequest *request, CpuRenderPreflight *preflight)
{
	*preflight = CpuRenderPreflight{};
	if (request == NULL || request->vram == NULL || request->context == NULL ||
	    request->vertex_words == NULL)
		return ATI_PM4_HOST_FALLBACK_INPUT;
	if (!request->fpu_setup_valid ||
	    !AtiRage128FpuSetupStateSupported(request->fpu_setup))
		return ATI_PM4_HOST_FALLBACK_SETUP;
	const bool tex_requested_pre =
	    (request->context[ATI_RAGE128_CTX_TEX_CNTL] &
	     ATI_RAGE128_TEX_CNTL_TEXTURE_EN) != 0u;
	if (!request->constant_color_valid ||
	    (tex_requested_pre &&
	     !AtiRage128CombineIgnoresConstantColor(request->prim_tex_combine) &&
	     !AtiRage128CombineSupported(request->prim_tex_combine)))
		return ATI_PM4_HOST_FALLBACK_STATE;
	if (!request->mc_src1_cntl_valid ||
	    AtiRage128SecondaryTextureEnabled(request->mc_src1_cntl))
		return ATI_PM4_HOST_FALLBACK_STATE;
	if (!AtiRage128ContextReady(request->context, request->context_valid))
		return ATI_PM4_HOST_FALLBACK_CONTEXT;
	if (!AtiRage128IsTriangleListControl(request->control))
		return ATI_PM4_HOST_FALLBACK_TOPOLOGY;

	preflight->vc_format = request->format & 0xffu;
	preflight->dwords_per_vertex =
	    preflight->vc_format == ATI_RAGE128_681_VC_FORMAT_ALPHA_ST ? 7u :
	    preflight->vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST ? 10u :
	    AtiRage128VCFormatDwords(preflight->vc_format);
	if (preflight->dwords_per_vertex == 0u)
		return ATI_PM4_HOST_FALLBACK_FORMAT;
	if (request->vertex_word_count < preflight->dwords_per_vertex * 3u ||
	    request->vertex_word_count % preflight->dwords_per_vertex != 0u)
		return ATI_PM4_HOST_FALLBACK_VERTEX_SHAPE;

	const uint32_t state_mask = AtiPM4HostUnsupportedStateMask(request);
	const bool has_depth = (state_mask & ATI_PM4_HOST_STATE_DEPTH) != 0u;
	const bool has_texture = (state_mask & ATI_PM4_HOST_STATE_TEXTURE) != 0u;
	const bool has_perspective = (state_mask & ATI_PM4_HOST_STATE_PERSPECTIVE) != 0u;
	preflight->tex_enabled = has_texture;
	preflight->full_texture_state = has_depth && has_perspective;
	if (state_mask != 0u && !preflight->full_texture_state)
		return ATI_PM4_HOST_FALLBACK_STATE;

	const uint32_t dst_pitch_offset =
	    request->context[ATI_RAGE128_CTX_DST_PITCH_OFFSET];
	const uint32_t gui_master_cntl =
	    request->context[ATI_RAGE128_CTX_GUI_MASTER_CNTL];
	const uint32_t dst_datatype = (gui_master_cntl >> 8u) & 0x0fu;
	preflight->pixel_bytes =
	    dst_datatype == 3u ? 2u : dst_datatype == 6u ? 4u : 0u;
	if (preflight->pixel_bytes == 0u)
		return ATI_PM4_HOST_FALLBACK_DST_FORMAT;

	preflight->sc_top_left = request->context[ATI_RAGE128_CTX_SC_TOP_LEFT];
	preflight->sc_bottom_right = request->context[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT];
	const uint32_t sc_left = preflight->sc_top_left & 0x3fffu;
	const uint32_t sc_top = (preflight->sc_top_left >> 16u) & 0x3fffu;
	const uint32_t sc_right = preflight->sc_bottom_right & 0x3fffu;
	const uint32_t sc_bottom = (preflight->sc_bottom_right >> 16u) & 0x3fffu;
	if (sc_left > sc_right || sc_top > sc_bottom)
		return ATI_PM4_HOST_FALLBACK_SCISSOR;
	preflight->render_width = sc_right + 1u;
	preflight->render_height = sc_bottom + 1u;

	preflight->dst_byte_offset =
	    (size_t)(dst_pitch_offset & 0x001fffffu) * 32u;
	preflight->dst_pitch_pixels =
	    ((dst_pitch_offset >> 21u) & 0x03ffu) * 8u;
	const uint64_t dst_surface_bytes =
	    (uint64_t)preflight->dst_pitch_pixels * preflight->pixel_bytes *
	    preflight->render_height;
	preflight->destination_surface_size = (size_t)dst_surface_bytes;
	if (preflight->dst_pitch_pixels == 0u ||
	    sc_right >= preflight->dst_pitch_pixels ||
	    preflight->dst_byte_offset > request->vram_size ||
	    dst_surface_bytes > request->vram_size - preflight->dst_byte_offset)
		return ATI_PM4_HOST_FALLBACK_DST_SURFACE;

	preflight->vertex_count =
	    request->vertex_word_count / preflight->dwords_per_vertex;
	if (!cpu_preflight_vertices(request, preflight->vc_format,
	        preflight->dwords_per_vertex, preflight->full_texture_state,
	        preflight->render_width, preflight->render_height,
	        preflight->sc_top_left, preflight->sc_bottom_right,
	        &preflight->vertex))
		return ATI_PM4_HOST_FALLBACK_VERTEX;

	if (preflight->vertex.all_culled) {
		if (!cpu_preflight_resource_ranges(request,
		        preflight->full_texture_state, preflight->render_width,
		        preflight->render_height, 0, 0, 0, 0,
		        preflight->dst_byte_offset, preflight->destination_surface_size,
		        &preflight->resource))
			return ATI_PM4_HOST_FALLBACK_STATE;
		return ATI_PM4_HOST_FALLBACK_NONE;
	}
	if (preflight->vertex.staging_right < preflight->vertex.staging_left ||
	    preflight->vertex.staging_bottom < preflight->vertex.staging_top)
		return ATI_PM4_HOST_FALLBACK_SCISSOR;
	if (!cpu_preflight_resource_ranges(request, preflight->full_texture_state,
	        preflight->render_width, preflight->render_height,
	        preflight->vertex.staging_left, preflight->vertex.staging_top,
	        preflight->vertex.staging_right, preflight->vertex.staging_bottom,
	        preflight->dst_byte_offset, preflight->destination_surface_size,
	        &preflight->resource))
		return ATI_PM4_HOST_FALLBACK_STATE;
	return ATI_PM4_HOST_FALLBACK_NONE;
}

static bool cpu_normalize_depth_clear(const AtiPM4HostCommand &cmd,
	AtiPM4HostDepthClearRequest *out)
{
	if (cmd.kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR) {
		*out = cmd.depth_clear;
		return true;
	}
	if (cmd.kind == ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16) {
		out->vram = cmd.depth_clear16.vram;
		out->vram_size = cmd.depth_clear16.vram_size;
		out->byte_offset = cmd.depth_clear16.byte_offset;
		out->pitch_pixels = cmd.depth_clear16.pitch_pixels;
		out->bytes_per_pixel = 2u;
		out->tiled = cmd.depth_clear16.tiled;
		out->x = cmd.depth_clear16.x;
		out->y = cmd.depth_clear16.y;
		out->width = cmd.depth_clear16.width;
		out->height = cmd.depth_clear16.height;
		out->depth = cmd.depth_clear16.depth;
		return true;
	}
	return false;
}

static uint32_t cpu_sample_bilinear(const uint32_t *texture,
	const CpuResourcePreflight &res, uint32_t mip, uint32_t clamp_s,
	uint32_t clamp_t, float u, float v)
{
	const uint32_t width = res.mip_widths[mip];
	const uint32_t height = res.mip_heights[mip];
	const float sx = u * (float)width - 0.5f;
	const float sy = v * (float)height - 0.5f;
	const int32_t x0 = (int32_t)floorf(sx);
	const int32_t y0 = (int32_t)floorf(sy);
	const float fx = sx - (float)x0;
	const float fy = sy - (float)y0;
	uint32_t samples[2][2];
	for (uint32_t dy = 0u; dy < 2u; ++dy) {
		for (uint32_t dx = 0u; dx < 2u; ++dx) {
			const uint32_t x = AtiRage128TexelIndex(
			    x0 + (int32_t)dx, width, clamp_s);
			const uint32_t y = AtiRage128TexelIndex(
			    y0 + (int32_t)dy, height, clamp_t);
			samples[dy][dx] = texture[res.mip_offsets[mip] + y * width + x];
		}
	}
	return cpu_lerp_rgba(cpu_lerp_rgba(samples[0][0], samples[0][1], fx),
	                     cpu_lerp_rgba(samples[1][0], samples[1][1], fx), fy);
}

static bool cpu_decode_texture(const AtiPM4HostRenderRequest *request,
	const CpuResourcePreflight &res, std::vector<uint32_t> *out)
{
	const uint32_t texel_bytes = res.texel_bytes;
	if (texel_bytes == 0u || res.raw_texture_size % texel_bytes != 0u)
		return false;
	const size_t texel_count = res.raw_texture_size / texel_bytes;
	try {
		out->resize(texel_count);
	} catch (...) {
		return false;
	}
	const uint32_t last_level = res.texture_trilinear ? res.mip_base : 0u;
	for (uint32_t level = 0u; level <= last_level; ++level) {
		const uint32_t index = res.mip_base - level;
		const uint32_t width = res.mip_widths[index];
		const uint32_t height = res.mip_heights[index];
		const uint32_t encoded_offset = request->tex_offsets[index];
		const uint32_t mode = encoded_offset >> 30u;
		const uint64_t base = encoded_offset & 0x03ffffffu;
		const uint32_t row_bytes = width * texel_bytes;
		const size_t logical_texel_base = res.mip_offsets[index];
		for (uint32_t y = 0u; y < height; ++y) {
			for (uint32_t x_bytes = 0u; x_bytes < row_bytes;) {
				const uint32_t chunk = mode == 0u ? row_bytes :
				    std::min(64u - (x_bytes % 64u), row_bytes - x_bytes);
				const uint64_t relative = mode == 0u
				    ? (uint64_t)y * row_bytes + x_bytes
				    : AtiRage128TiledByteOffset(row_bytes, x_bytes, y);
				const uint8_t *source = request->vram + base + relative;
				const uint32_t texels_in_chunk = chunk / texel_bytes;
				const size_t logical_texel = logical_texel_base +
				    (size_t)y * width + (x_bytes / texel_bytes);
				for (uint32_t t = 0u; t < texels_in_chunk; ++t) {
					(*out)[logical_texel + t] = cpu_decode_texel(
					    source + (size_t)t * texel_bytes, res.tex_format);
				}
				x_bytes += chunk;
			}
		}
	}
	return true;
}

static inline uint64_t cpu_z_byte_offset(const CpuResourcePreflight &res,
	uint32_t px, uint32_t py)
{
	if (!res.z_tiled)
		return (uint64_t)res.z_offset +
		       ((uint64_t)py * res.z_pitch_pixels + px) * res.z_bytes;
	return (uint64_t)res.z_offset +
	       AtiRage128TiledByteOffset(
	           res.z_pitch_pixels * res.z_bytes, px * res.z_bytes, py);
}

static void cpu_execute_depth_clear(const AtiPM4HostDepthClearRequest &clear)
{
	const uint32_t pitch_bytes = clear.pitch_pixels * clear.bytes_per_pixel;
	for (uint32_t gy = 0u; gy < clear.height; ++gy) {
		const uint32_t py = clear.y + gy;
		for (uint32_t gx = 0u; gx < clear.width; ++gx) {
			const uint32_t px = clear.x + gx;
			const uint64_t rel = !clear.tiled
			    ? ((uint64_t)py * clear.pitch_pixels + px) * clear.bytes_per_pixel
			    : AtiRage128TiledByteOffset(
			          pitch_bytes, px * clear.bytes_per_pixel, py);
			uint8_t *dst = clear.vram + clear.byte_offset + rel;
			if (clear.bytes_per_pixel == 4u) {
				dst[0] = (uint8_t)(clear.depth >> 24u);
				dst[1] = (uint8_t)(clear.depth >> 16u);
				dst[2] = (uint8_t)(clear.depth >> 8u);
				dst[3] = (uint8_t)(clear.depth);
			} else {
				dst[0] = (uint8_t)(clear.depth);
				dst[1] = (uint8_t)(clear.depth >> 8u);
			}
		}
	}
}

static bool cpu_execute_draw(const AtiPM4HostRenderRequest *request,
	const CpuRenderPreflight &preflight,
	const std::vector<uint32_t> *decoded_texture)
{
	if (preflight.vertex.all_culled)
		return true;
	const uint32_t vc_format = preflight.vc_format;
	const uint32_t dwords_per_vertex = preflight.dwords_per_vertex;
	const uint32_t vertex_count = preflight.vertex_count;
	const uint32_t texture_cntl = request->context[ATI_RAGE128_CTX_TEX_CNTL];
	const uint32_t misc_3d_state = request->context[ATI_RAGE128_CTX_MISC_3D_STATE];
	const uint32_t texture_combine = request->prim_tex_combine;
	const uint32_t scale_3d_cntl = request->scale_3d_cntl;
	const uint32_t fog_color = request->context[ATI_RAGE128_CTX_FOG_COLOR];
	const uint32_t clamp_s = (request->prim_tex_cntl >> 8u) & 3u;
	const uint32_t clamp_t = (request->prim_tex_cntl >> 11u) & 3u;
	const uint32_t constant_color = request->constant_color;
	const uint32_t fpu_setup = request->fpu_setup;
	const CpuResourcePreflight &res = preflight.resource;
	const uint32_t texture_filter = res.texture_trilinear ? 5u
	    : (res.texture_bilinear ? 1u : 0u);
	const float lod_bias =
	    (float)(int8_t)(request->prim_tex_cntl >> 24u) / 16.0f;
	const bool draw_tex_enabled =
	    (texture_cntl & ATI_RAGE128_TEX_CNTL_TEXTURE_EN) != 0u;
	const bool draw_alpha_enabled =
	    (texture_cntl & ATI_RAGE128_TEX_CNTL_ALPHA_EN) != 0u;
	const bool draw_fog_enabled =
	    (texture_cntl & ATI_RAGE128_TEX_CNTL_FOG_EN) != 0u;
	const bool draw_cutout_enabled =
	    res.tex_format == 3u &&
	    (texture_cntl & ATI_RAGE128_TEX_CNTL_TEX_ALPHA_CUTOUT) != 0u;
	const bool draw_alpha_test_enabled =
	    (texture_cntl & ATI_RAGE128_TEX_CNTL_ALPHA_TEST_EN) != 0u;
	const bool draw_fog_table_enabled = draw_fog_enabled &&
	    (misc_3d_state & ATI_RAGE128_MISC_FOG_TABLE) != 0u;
	const uint32_t flags =
	    (draw_tex_enabled ? 1u : 0u) |
	    (preflight.full_texture_state ? 2u : 0u) |
	    (preflight.full_texture_state && res.z_test_enabled ? 4u : 0u) |
	    (preflight.full_texture_state && res.z_write_enabled ? 8u : 0u) |
	    (draw_alpha_enabled ? 16u : 0u) |
	    (draw_fog_enabled ? 32u : 0u) |
	    (draw_cutout_enabled ? 64u : 0u) |
	    (draw_alpha_test_enabled ? 128u : 0u) |
	    (draw_fog_table_enabled ? 256u : 0u);
	const uint32_t *texture =
	    (decoded_texture != NULL && !decoded_texture->empty())
	    ? decoded_texture->data() : NULL;
	if (draw_tex_enabled && texture == NULL)
		return false;

	for (uint32_t i = 0u; i + 2u < vertex_count; i += 3u) {
		float x[3], y[3], z[3], rhw[3], u[3], v[3], f[3];
		uint32_t color_v[3];
		for (uint32_t j = 0u; j < 3u; ++j) {
			const uint32_t *words = request->vertex_words +
			    (i + j) * dwords_per_vertex;
			x[j] = cpu_word_float(words[0]);
			y[j] = cpu_word_float(words[1]);
			z[j] = cpu_word_float(words[2]);
			f[j] = 1.0f;
			float components[4];
			if (vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST ||
			    vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG_ST ||
			    vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG ||
			    vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA) {
				if (vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST) {
					rhw[j] = cpu_word_float(words[3]);
					for (unsigned c = 0u; c < 4u; ++c)
						components[c] = cpu_word_float(words[4u + c]);
					u[j] = cpu_word_float(words[8]);
					v[j] = cpu_word_float(words[9]);
				} else if (vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG_ST) {
					rhw[j] = cpu_word_float(words[3]);
					for (unsigned c = 0u; c < 4u; ++c)
						components[c] = cpu_word_float(words[4u + c]);
					f[j] = cpu_word_float(words[8]);
					u[j] = cpu_word_float(words[9]);
					v[j] = cpu_word_float(words[10]);
				} else if (vc_format == ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG) {
					rhw[j] = 1.0f;
					for (unsigned c = 0u; c < 4u; ++c)
						components[c] = cpu_word_float(words[3u + c]);
					f[j] = cpu_word_float(words[7]);
					u[j] = 0.0f;
					v[j] = 0.0f;
				} else {
					rhw[j] = 1.0f;
					for (unsigned c = 0u; c < 4u; ++c)
						components[c] = cpu_word_float(words[3u + c]);
					u[j] = 0.0f;
					v[j] = 0.0f;
				}
				const uint8_t b = cpu_color_component(components[0]);
				const uint8_t g = cpu_color_component(components[1]);
				const uint8_t r = cpu_color_component(components[2]);
				const uint8_t a = cpu_color_component(components[3]);
				color_v[j] = ((uint32_t)a << 24u) | ((uint32_t)r << 16u) |
				             ((uint32_t)g << 8u) | b;
			} else {
				rhw[j] = cpu_word_float(words[3]);
				color_v[j] = words[4];
				u[j] = cpu_word_float(words[5]);
				v[j] = cpu_word_float(words[6]);
			}
		}

		const float area = (x[1] - x[0]) * (y[2] - y[0]) -
		                   (y[1] - y[0]) * (x[2] - x[0]);
		if (!isfinite(area) || AtiRage128TriangleCulled(fpu_setup, area))
			continue;
		const float inv_area = 1.0f / area;
		const float dl0dx = -(y[2] - y[1]) * inv_area;
		const float dl1dx = -(y[0] - y[2]) * inv_area;
		const float dl2dx = -(y[1] - y[0]) * inv_area;
		const float dl0dy = (x[2] - x[1]) * inv_area;
		const float dl1dy = (x[0] - x[2]) * inv_area;
		const float dl2dy = (x[1] - x[0]) * inv_area;
		const float dsdx = dl0dx * u[0] + dl1dx * u[1] + dl2dx * u[2];
		const float dsdy = dl0dy * u[0] + dl1dy * u[1] + dl2dy * u[2];
		const float dtdx = dl0dx * v[0] + dl1dx * v[1] + dl2dx * v[2];
		const float dtdy = dl0dy * v[0] + dl1dy * v[1] + dl2dy * v[2];
		const float drdx = dl0dx * rhw[0] + dl1dx * rhw[1] + dl2dx * rhw[2];
		const float drdy = dl0dy * rhw[0] + dl1dy * rhw[1] + dl2dy * rhw[2];

		int32_t clipped_min_x, clipped_max_x, clipped_min_y, clipped_max_y;
		if (!AtiRage128ClipTriangleScissor(
		        fminf(x[0], fminf(x[1], x[2])),
		        fmaxf(x[0], fmaxf(x[1], x[2])),
		        fminf(y[0], fminf(y[1], y[2])),
		        fmaxf(y[0], fmaxf(y[1], y[2])),
		        preflight.render_width, preflight.render_height,
		        preflight.sc_top_left, preflight.sc_bottom_right,
		        &clipped_min_x, &clipped_max_x,
		        &clipped_min_y, &clipped_max_y))
			continue;

		for (int32_t py = clipped_min_y; py <= clipped_max_y; ++py) {
			const float sample_y = (float)py + 0.5f;
			for (int32_t px = clipped_min_x; px <= clipped_max_x; ++px) {
				const float sample_x = (float)px + 0.5f;
				const float w0 = cpu_canonical_edge(
				    x[1], y[1], x[2], y[2], sample_x, sample_y);
				const float w1 = cpu_canonical_edge(
				    x[2], y[2], x[0], y[0], sample_x, sample_y);
				const float w2 = cpu_canonical_edge(
				    x[0], y[0], x[1], y[1], sample_x, sample_y);
				if (!((w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) ||
				      (w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f)))
					continue;
				if (area == 0.0f)
					continue;
				if (area > 0.0f && (fpu_setup & 0x60u) == 0u)
					continue;
				if (area < 0.0f && (fpu_setup & 0x6000u) == 0u)
					continue;
				const float l0 = w0 * inv_area;
				const float l1 = w1 * inv_area;
				const float l2 = w2 * inv_area;

				float z_val = 0.0f;
				uint32_t fragment_z = 0u;
				bool write_depth = false;
				if ((flags & (2u | 256u)) != 0u) {
					z_val = l0 * z[0] + l1 * z[1] + l2 * z[2];
					if (!isfinite(z_val))
						continue;
				}
				if ((flags & 2u) != 0u) {
					fragment_z = z_val <= 0.0f ? 0u :
					    (z_val >= 1.0f ? res.z_mask
					                   : (uint32_t)(z_val * (float)res.z_mask));
					if ((flags & 4u) != 0u) {
						const uint64_t z_addr = cpu_z_byte_offset(
						    res, (uint32_t)px, (uint32_t)py);
						const uint8_t *zb = request->vram + z_addr;
						uint32_t stored_z = 0u;
						if (res.z_bytes == 4u) {
							stored_z = (((uint32_t)zb[0] << 24u) |
							            ((uint32_t)zb[1] << 16u) |
							            ((uint32_t)zb[2] << 8u) |
							            (uint32_t)zb[3]) & res.z_mask;
						} else {
							stored_z = ((uint32_t)zb[0] |
							            ((uint32_t)zb[1] << 8u)) & res.z_mask;
						}
						if (!cpu_depth_compare(res.z_func, fragment_z, stored_z))
							continue;
					}
					write_depth = (flags & 8u) != 0u;
				}

				const uint32_t color_mode = (fpu_setup >> 2u) & 3u;
				uint32_t r, g, b, a;
				if (color_mode == 3u) {
					r = (uint32_t)(cpu_clampf(
					    l0 * (float)cpu_channel(color_v[0], 16u) +
					    l1 * (float)cpu_channel(color_v[1], 16u) +
					    l2 * (float)cpu_channel(color_v[2], 16u),
					    0.0f, 255.0f) + 0.5f);
					g = (uint32_t)(cpu_clampf(
					    l0 * (float)cpu_channel(color_v[0], 8u) +
					    l1 * (float)cpu_channel(color_v[1], 8u) +
					    l2 * (float)cpu_channel(color_v[2], 8u),
					    0.0f, 255.0f) + 0.5f);
					b = (uint32_t)(cpu_clampf(
					    l0 * (float)cpu_channel(color_v[0], 0u) +
					    l1 * (float)cpu_channel(color_v[1], 0u) +
					    l2 * (float)cpu_channel(color_v[2], 0u),
					    0.0f, 255.0f) + 0.5f);
				} else {
					const uint32_t flat_c = color_mode == 1u ? color_v[1]
					    : (color_mode == 2u ? color_v[2] : color_v[0]);
					r = cpu_channel(flat_c, 16u);
					g = cpu_channel(flat_c, 8u);
					b = cpu_channel(flat_c, 0u);
				}
				if ((fpu_setup & 0x100u) != 0u) {
					a = (uint32_t)(cpu_clampf(
					    l0 * (float)cpu_channel(color_v[0], 24u) +
					    l1 * (float)cpu_channel(color_v[1], 24u) +
					    l2 * (float)cpu_channel(color_v[2], 24u),
					    0.0f, 255.0f) + 0.5f);
				} else {
					const uint32_t flat_a = color_mode == 1u ? color_v[1]
					    : (color_mode == 2u ? color_v[2] : color_v[0]);
					a = cpu_channel(flat_a, 24u);
				}
				uint32_t color = (a << 24u) | (r << 16u) | (g << 8u) | b;

				if ((flags & 1u) != 0u) {
					const float rhw_p = l0 * rhw[0] + l1 * rhw[1] + l2 * rhw[2];
					const float supplied_s = l0 * u[0] + l1 * u[1] + l2 * u[2];
					const float supplied_t = l0 * v[0] + l1 * v[1] + l2 * v[2];
					if (!isfinite(rhw_p) || !isfinite(supplied_s) ||
					    !isfinite(supplied_t) || !(rhw_p > 0.0f) ||
					    !(rhw_p < 1048576.0f))
						continue;
					const float tu = supplied_s / rhw_p;
					const float tv = supplied_t / rhw_p;
					if (!isfinite(tu) || !isfinite(tv) ||
					    fabsf(tu) >= 1048576.0f || fabsf(tv) >= 1048576.0f)
						continue;
					uint32_t texture_color = 0u;
					if (texture_filter == 0u) {
						const uint32_t tx = AtiRage128TexelIndex(
						    (int32_t)floorf(tu * (float)res.texture_width),
						    res.texture_width, clamp_s);
						const uint32_t ty = AtiRage128TexelIndex(
						    (int32_t)floorf(tv * (float)res.texture_height),
						    res.texture_height, clamp_t);
						texture_color = texture[ty * res.texture_width + tx];
					} else if (texture_filter == 1u || texture_filter == 2u) {
						texture_color = cpu_sample_bilinear(
						    texture, res, res.mip_base, clamp_s, clamp_t,
						    tu, tv);
					} else {
						const float rr = rhw_p * rhw_p;
						if (!(rr > 0.000000000001f))
							continue;
						const float dudx = (dsdx * rhw_p - supplied_s * drdx) / rr;
						const float dudy = (dsdy * rhw_p - supplied_s * drdy) / rr;
						const float dvdx = (dtdx * rhw_p - supplied_t * drdx) / rr;
						const float dvdy = (dtdy * rhw_p - supplied_t * drdy) / rr;
						const float rho_x = sqrtf(
						    (dudx * (float)res.texture_width) *
						    (dudx * (float)res.texture_width) +
						    (dvdx * (float)res.texture_height) *
						    (dvdx * (float)res.texture_height));
						const float rho_y = sqrtf(
						    (dudy * (float)res.texture_width) *
						    (dudy * (float)res.texture_width) +
						    (dvdy * (float)res.texture_height) *
						    (dvdy * (float)res.texture_height));
						const float max_rho = rho_x > rho_y ? rho_x : rho_y;
						const float lambda = log2f(max_rho > 0.00000001f
						    ? max_rho : 0.00000001f) + lod_bias;
						if (!isfinite(lambda))
							continue;
						const float clamped = cpu_clampf(
						    lambda, 0.0f, (float)res.mip_base);
						const uint32_t first_level = (uint32_t)clamped;
						const uint32_t second_level =
						    lambda > 0.0f && first_level < res.mip_base
						    ? first_level + 1u : first_level;
						const uint32_t first = cpu_sample_bilinear(
						    texture, res, res.mip_base - first_level,
						    clamp_s, clamp_t, tu, tv);
						const uint32_t second = cpu_sample_bilinear(
						    texture, res, res.mip_base - second_level,
						    clamp_s, clamp_t, tu, tv);
						texture_color = lambda <= 0.0f ? first :
						    cpu_lerp_rgba(first, second,
						        clamped - (float)first_level);
					}
					if ((flags & 64u) != 0u &&
					    cpu_channel(texture_color, 24u) == 0u)
						continue;
					if ((scale_3d_cntl & 0x40000000u) == 0u)
						texture_color |= 0xff000000u;
					color = cpu_combine_texture(
					    texture_combine, texture_color, color, constant_color);
				}

				if ((flags & 32u) != 0u) {
					const float fog_factor = (flags & 256u) != 0u
					    ? cpu_lookup_fog_table(request->fog_table, z_val)
					    : (l0 * f[0] + l1 * f[1] + l2 * f[2]);
					if (!isfinite(fog_factor))
						continue;
					color = cpu_apply_fog(color, fog_color, fog_factor);
				}
				if ((flags & 128u) != 0u &&
				    !cpu_alpha_compare((misc_3d_state >> 24u) & 7u,
				                       cpu_channel(color, 24u),
				                       misc_3d_state & 0xffu))
					continue;

				uint8_t *dst = request->vram + preflight.dst_byte_offset +
				    ((size_t)(uint32_t)py * preflight.dst_pitch_pixels +
				     (uint32_t)px) * preflight.pixel_bytes;
				if ((flags & 16u) != 0u) {
					uint32_t destination = 0u;
					if (preflight.pixel_bytes == 4u) {
						destination = ((uint32_t)dst[0] << 24u) |
						    ((uint32_t)dst[1] << 16u) |
						    ((uint32_t)dst[2] << 8u) | (uint32_t)dst[3];
					} else {
						const uint32_t old = ((uint32_t)dst[0] << 8u) |
						                     (uint32_t)dst[1];
						destination = ((old & 0x8000u) != 0u ? 0xff000000u : 0u) |
						    ((((old >> 10u) & 31u) * 255u / 31u) << 16u) |
						    ((((old >> 5u) & 31u) * 255u / 31u) << 8u) |
						    (((old & 31u) * 255u / 31u));
					}
					color = cpu_blend_pixel(misc_3d_state & 0x00ff3000u,
					                        color, destination);
				}

				if (write_depth) {
					const uint64_t z_addr = cpu_z_byte_offset(
					    res, (uint32_t)px, (uint32_t)py);
					uint8_t *zb = request->vram + z_addr;
					if (res.z_bytes == 4u) {
						zb[0] = (uint8_t)(fragment_z >> 24u);
						zb[1] = (uint8_t)(fragment_z >> 16u);
						zb[2] = (uint8_t)(fragment_z >> 8u);
						zb[3] = (uint8_t)(fragment_z);
					} else {
						zb[0] = (uint8_t)(fragment_z);
						zb[1] = (uint8_t)(fragment_z >> 8u);
					}
				}

				if (preflight.pixel_bytes == 4u) {
					dst[0] = 0u;
					dst[1] = (uint8_t)(color >> 16u);
					dst[2] = (uint8_t)(color >> 8u);
					dst[3] = (uint8_t)(color);
				} else {
					const uint32_t packed =
					    ((cpu_channel(color, 16u) >> 3u) << 10u) |
					    ((cpu_channel(color, 8u) >> 3u) << 5u) |
					    (cpu_channel(color, 0u) >> 3u);
					dst[0] = (uint8_t)(packed >> 8u);
					dst[1] = (uint8_t)(packed);
				}
			}
		}
	}
	return true;
}

}  // namespace

AtiPM4HostRenderOutcome AtiPM4HostRenderCpuOracle(
	const AtiPM4HostRenderRequest *request,
	AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_NONE;
	CpuRenderPreflight preflight;
	const AtiPM4HostFallbackReason pre_reason =
	    cpu_preflight_render(request, &preflight);
	if (pre_reason != ATI_PM4_HOST_FALLBACK_NONE) {
		if (reason != NULL)
			*reason = pre_reason;
		return ATI_PM4_HOST_RENDER_FALLBACK;
	}
	if (preflight.vertex.all_culled)
		return ATI_PM4_HOST_RENDER_HANDLED;
	std::vector<uint32_t> decoded_texture;
	if (preflight.tex_enabled &&
	    !cpu_decode_texture(request, preflight.resource, &decoded_texture)) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_RESOURCE;
		return ATI_PM4_HOST_RENDER_FALLBACK;
	}
	if (!cpu_execute_draw(request, preflight,
	        preflight.tex_enabled ? &decoded_texture : NULL)) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_RESOURCE;
		return ATI_PM4_HOST_RENDER_FALLBACK;
	}
	return ATI_PM4_HOST_RENDER_HANDLED;
}

AtiPM4HostRenderOutcome AtiPM4HostRenderCommandsCpuOracle(
	const AtiPM4HostCommand *commands, size_t command_count,
	AtiPM4HostFallbackReason *reason)
{
	if (reason != NULL)
		*reason = ATI_PM4_HOST_FALLBACK_NONE;
	if (commands == NULL || command_count < 2u) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_INPUT;
		return ATI_PM4_HOST_RENDER_FALLBACK;
	}

	std::vector<CpuRenderPreflight> preflights(command_count);
	std::vector<std::vector<uint32_t> > textures(command_count);
	bool have_first_draw = false;
	CpuRenderPreflight first_draw_preflight = {};
	const AtiPM4HostRenderRequest *first_draw = NULL;

	for (size_t i = 0u; i < command_count; ++i) {
		if (commands[i].kind == ATI_PM4_HOST_COMMAND_DRAW) {
			const AtiPM4HostFallbackReason r = cpu_preflight_render(
			    commands[i].draw, &preflights[i]);
			if (r != ATI_PM4_HOST_FALLBACK_NONE) {
				if (reason != NULL)
					*reason = r;
				return ATI_PM4_HOST_RENDER_FALLBACK;
			}
			if (!have_first_draw) {
				have_first_draw = true;
				first_draw_preflight = preflights[i];
				first_draw = commands[i].draw;
			}
			if (!preflights[i].vertex.all_culled && preflights[i].tex_enabled &&
			    !cpu_decode_texture(commands[i].draw, preflights[i].resource,
			        &textures[i])) {
				if (reason != NULL)
					*reason = ATI_PM4_HOST_FALLBACK_RESOURCE;
				return ATI_PM4_HOST_RENDER_FALLBACK;
			}
		} else if (commands[i].kind != ATI_PM4_HOST_COMMAND_DEPTH_CLEAR &&
		           commands[i].kind != ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16) {
			if (reason != NULL)
				*reason = ATI_PM4_HOST_FALLBACK_INPUT;
			return ATI_PM4_HOST_RENDER_FALLBACK;
		}
	}

	if (!have_first_draw) {
		if (reason != NULL)
			*reason = ATI_PM4_HOST_FALLBACK_INPUT;
		return ATI_PM4_HOST_RENDER_FALLBACK;
	}

	for (size_t i = 0u; i < command_count; ++i) {
		if (commands[i].kind == ATI_PM4_HOST_COMMAND_DRAW)
			continue;
		AtiPM4HostDepthClearRequest clear = {};
		if (!cpu_normalize_depth_clear(commands[i], &clear)) {
			if (reason != NULL)
				*reason = ATI_PM4_HOST_FALLBACK_INPUT;
			return ATI_PM4_HOST_RENDER_FALLBACK;
		}
		const uint32_t sc_left = first_draw_preflight.sc_top_left & 0x3fffu;
		const uint32_t sc_top =
		    (first_draw_preflight.sc_top_left >> 16u) & 0x3fffu;
		const uint32_t sc_right = first_draw_preflight.sc_bottom_right & 0x3fffu;
		const uint32_t sc_bottom =
		    (first_draw_preflight.sc_bottom_right >> 16u) & 0x3fffu;
		const bool z_window_biased = first_draw_preflight.resource.z_bytes != 0u &&
		    first_draw_preflight.resource.z_pitch_pixels <
		    first_draw_preflight.render_width;
		const uint32_t min_x = z_window_biased ? sc_left : 0u;
		const uint32_t min_y = z_window_biased ? sc_top : 0u;
		const uint32_t max_w = z_window_biased
		    ? (sc_right + 1u) : first_draw_preflight.render_width;
		const uint32_t max_h = z_window_biased
		    ? (sc_bottom + 1u) : first_draw_preflight.render_height;
		if (!first_draw_preflight.full_texture_state ||
		    clear.vram != first_draw->vram ||
		    clear.vram_size != first_draw->vram_size ||
		    clear.tiled != first_draw_preflight.resource.z_tiled ||
		    clear.bytes_per_pixel != first_draw_preflight.resource.z_bytes ||
		    clear.byte_offset != first_draw_preflight.resource.z_offset ||
		    clear.pitch_pixels != first_draw_preflight.resource.z_pitch_pixels ||
		    clear.width == 0u || clear.height == 0u ||
		    (uint32_t)clear.x < min_x || (uint32_t)clear.y < min_y ||
		    (uint32_t)clear.x + clear.width > max_w ||
		    (uint32_t)clear.y + clear.height > max_h ||
		    (clear.bytes_per_pixel == 2u
		        ? (clear.depth != 0xffffu && clear.depth != 0x0000u)
		        : (clear.depth != 0xffffffffu && clear.depth != 0x00ffffffu &&
		           clear.depth != 0x00000000u))) {
			if (reason != NULL)
				*reason = ATI_PM4_HOST_FALLBACK_STATE;
			return ATI_PM4_HOST_RENDER_FALLBACK;
		}
		if (!AtiRage128ZSurfaceFitsScissor(clear.byte_offset, clear.pitch_pixels,
		        clear.bytes_per_pixel, clear.tiled,
		        z_window_biased ? sc_left : 0u,
		        z_window_biased ? sc_top : 0u,
		        max_w - 1u, max_h - 1u, clear.vram_size)) {
			if (reason != NULL)
				*reason = ATI_PM4_HOST_FALLBACK_STATE;
			return ATI_PM4_HOST_RENDER_FALLBACK;
		}
	}

	for (size_t i = 0u; i < command_count; ++i) {
		if (commands[i].kind == ATI_PM4_HOST_COMMAND_DRAW) {
			if (!cpu_execute_draw(commands[i].draw, preflights[i],
			        preflights[i].tex_enabled ? &textures[i] : NULL)) {
				if (reason != NULL)
					*reason = ATI_PM4_HOST_FALLBACK_RESOURCE;
				return ATI_PM4_HOST_RENDER_FALLBACK;
			}
		} else {
			AtiPM4HostDepthClearRequest clear = {};
			(void)cpu_normalize_depth_clear(commands[i], &clear);
			cpu_execute_depth_clear(clear);
		}
	}
	return ATI_PM4_HOST_RENDER_HANDLED;
}
