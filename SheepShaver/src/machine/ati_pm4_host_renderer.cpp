#include "ati_pm4_host_renderer.h"
#include "dev_ati_rage128_probe.h"

#include <string.h>
#include <new>
#include <stdexcept>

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
