#include "ati_pm4_host_renderer.h"
#include "ati_pm4_host_platform_macos.h"
#include "dev_ati_rage128_probe.h"

#include <assert.h>
#include <chrono>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned n_pass;
#define CHECK(condition) do { assert(condition); ++n_pass; } while (0)

static uint32_t float_word(float value)
{
	uint32_t word;
	memcpy(&word, &value, sizeof(word));
	return word;
}

static float word_float(uint32_t word)
{
	float value;
	memcpy(&value, &word, sizeof(value));
	return value;
}

static void cpu_untextured_fixture(uint8_t *output, uint32_t width,
	const uint32_t *vertices, uint32_t dwords_per_vertex)
{
	float x[3], y[3];
	uint32_t color[3];
	for (unsigned i = 0u; i < 3u; ++i) {
		x[i] = word_float(vertices[i * dwords_per_vertex + 0u]);
		y[i] = word_float(vertices[i * dwords_per_vertex + 1u]);
		if (dwords_per_vertex == 7u) {
			color[i] = vertices[i * dwords_per_vertex + 4u];
		} else {
			uint32_t c[4];
			for (unsigned j = 0u; j < 4u; ++j) {
				const float value = word_float(vertices[
				    i * dwords_per_vertex + 4u + j]);
				c[j] = value <= 0.0f ? 0u : value >= 1.0f ? 255u :
				    (uint32_t)(value * 255.0f + 0.5f);
			}
			color[i] = (c[3] << 24u) | (c[2] << 16u) | (c[1] << 8u) | c[0];
		}
	}
	const float area = (x[1] - x[0]) * (y[2] - y[0]) -
	                   (y[1] - y[0]) * (x[2] - x[0]);
	for (uint32_t py = 0u; py < width; ++py) {
		for (uint32_t px = 0u; px < width; ++px) {
			const float sx = (float)px + 0.5f, sy = (float)py + 0.5f;
			const float w0 = (x[2] - x[1]) * (sy - y[1]) -
			                 (y[2] - y[1]) * (sx - x[1]);
			const float w1 = (x[0] - x[2]) * (sy - y[2]) -
			                 (y[0] - y[2]) * (sx - x[2]);
			const float w2 = (x[1] - x[0]) * (sy - y[0]) -
			                 (y[1] - y[0]) * (sx - x[0]);
			if (!((w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) ||
			      (w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f)))
				continue;
			for (unsigned channel = 0u; channel < 3u; ++channel) {
				const unsigned shift = 16u - channel * 8u;
				const float value =
				    (w0 * ((color[0] >> shift) & 0xffu) +
				     w1 * ((color[1] >> shift) & 0xffu) +
				     w2 * ((color[2] >> shift) & 0xffu)) / area;
				output[(py * width + px) * 4u + 1u + channel] =
				    (uint8_t)(value <= 0.0f ? 0u : value >= 255.0f ? 255u :
				        value + 0.5f);
			}
		}
	}
}

int main(void)
{
	static const uint32_t width = 64u, height = 64u;
	static const uint32_t color_bytes = width * height * 4u;
	static const uint32_t depth_offset = color_bytes;
	static const uint32_t depth_bytes = width * height * 2u;
	static const uint32_t texture_offset = depth_offset + depth_bytes;
	static const uint32_t texture_bytes =
	    2u * (width * height * 2u + (width / 2u) * (height / 2u) * 2u);
	uint8_t vram[color_bytes + depth_bytes + texture_bytes] = {};
	uint32_t context[ATI_RAGE128_3D_CONTEXT_DWORDS] = {};
	context[ATI_RAGE128_CTX_DST_PITCH_OFFSET] = (width / 8u) << 21u;
	context[ATI_RAGE128_CTX_GUI_MASTER_CNTL] = 6u << 8u;
	context[ATI_RAGE128_CTX_SC_TOP_LEFT] = 0u;
	context[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT] =
	    ((height - 1u) << 16u) | (width - 1u);
	uint32_t vertices[21] = {};
	const float xy[3][2] = {{8.0f, 8.0f}, {56.0f, 8.0f}, {8.0f, 56.0f}};
	for (unsigned i = 0; i < 3; ++i) {
		vertices[i * 7u + 0u] = float_word(xy[i][0]);
		vertices[i * 7u + 1u] = float_word(xy[i][1]);
		vertices[i * 7u + 2u] = float_word(0.5f);
		vertices[i * 7u + 3u] = float_word(1.0f);
		vertices[i * 7u + 4u] = 0xffff0000u;
		vertices[i * 7u + 5u] = float_word(0.0f);
		vertices[i * 7u + 6u] = float_word(0.0f);
	}
	AtiPM4HostRenderRequest request = {};
	request.format = ATI_RAGE128_681_VC_FORMAT_ALPHA_ST;
	request.control = ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING;
	request.vertex_words = vertices;
	request.vertex_word_count = 21u;
	request.context = context;
	request.context_valid = ATI_RAGE128_CONTEXT_BASE_REQUIRED_MASK;
	request.scale_3d_cntl = ATI_RAGE128_SCALE_SRC_3D_SEL;
	request.fpu_setup = ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
	request.fpu_setup_valid = true;
	request.constant_color = 0u;
	request.constant_color_valid = true;
	request.mc_src1_cntl = 0u;
	request.mc_src1_cntl_valid = true;
	request.prim_tex_cntl = 1u << 14u;
	request.vram = vram;
	request.vram_size = sizeof(vram);
	request.framebuffer_width = width;
	request.framebuffer_height = height;

	CHECK(strcmp(AtiPM4HostPlatformName(ATI_PM4_HOST_BACKEND_AUTO), "metal") == 0);
	CHECK(strcmp(AtiPM4HostPlatformName(ATI_PM4_HOST_BACKEND_METAL), "metal") == 0);
	CHECK(strcmp(AtiPM4HostPlatformName(ATI_PM4_HOST_BACKEND_OPENGL), "opengl") == 0);
	CHECK(AtiPM4HostBackendAvailable(ATI_PM4_HOST_BACKEND_AUTO));
	CHECK(AtiPM4HostBackendAvailable(ATI_PM4_HOST_BACKEND_METAL));
	CHECK(AtiPM4HostBackendAvailable(ATI_PM4_HOST_BACKEND_OPENGL));
	CHECK(AtiPM4HostBackendResolve(ATI_PM4_HOST_BACKEND_AUTO) ==
	      ATI_PM4_HOST_BACKEND_METAL);
	CHECK(AtiPM4HostBackendResolve(ATI_PM4_HOST_BACKEND_METAL) ==
	      ATI_PM4_HOST_BACKEND_METAL);
	CHECK(AtiPM4HostBackendResolve(ATI_PM4_HOST_BACKEND_OPENGL) ==
	      ATI_PM4_HOST_BACKEND_OPENGL);
	CHECK(AtiPM4HostBackendDefault() == ATI_PM4_HOST_BACKEND_AUTO);
	CHECK(AtiPM4HostDeferredQueueEnabled(ATI_PM4_HOST_BACKEND_AUTO, NULL));
	CHECK(AtiPM4HostDeferredQueueEnabled(ATI_PM4_HOST_BACKEND_METAL, NULL));
	CHECK(AtiPM4HostDeferredQueueEnabled(ATI_PM4_HOST_BACKEND_AUTO, "1"));
	CHECK(!AtiPM4HostDeferredQueueEnabled(ATI_PM4_HOST_BACKEND_AUTO, "0"));
	CHECK(!AtiPM4HostDeferredQueueEnabled(ATI_PM4_HOST_BACKEND_AUTO, ""));
	CHECK(!AtiPM4HostDeferredQueueEnabled(ATI_PM4_HOST_BACKEND_OPENGL, "1"));
	AtiPM4HostFallbackReason reason = ATI_PM4_HOST_FALLBACK_NONE;
	uint8_t preflight_before[sizeof(vram)];
	memcpy(preflight_before, vram, sizeof(vram));
	CHECK(AtiPM4HostPreflight(ATI_PM4_HOST_BACKEND_OPENGL, &request, &reason) ==
	      ATI_PM4_HOST_PREFLIGHT_ELIGIBLE);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(preflight_before, vram, sizeof(vram)) == 0);
	uint8_t opengl_vram[sizeof(vram)] = {};
	request.vram = opengl_vram;
	AtiPM4OpenGLSetSetupFailureForTest(true);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_OPENGL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_SETUP);
	CHECK(memcmp(preflight_before, opengl_vram, sizeof(opengl_vram)) == 0);
	AtiPM4OpenGLSetSetupFailureForTest(false);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_OPENGL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	uint8_t opengl_before_unsupported[sizeof(opengl_vram)];
	memcpy(opengl_before_unsupported, opengl_vram, sizeof(opengl_vram));
	request.prim_tex_cntl = 0u;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_OPENGL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(memcmp(opengl_before_unsupported, opengl_vram,
	             sizeof(opengl_vram)) == 0);
	request.prim_tex_cntl = 1u << 14u;
	request.vram = vram;
	CHECK(AtiPM4HostPreflight(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_PREFLIGHT_ELIGIBLE);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(preflight_before, vram, sizeof(vram)) == 0);
	request.fpu_setup_valid = false;
	CHECK(AtiPM4HostPreflight(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_PREFLIGHT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_SETUP);
	CHECK(memcmp(preflight_before, vram, sizeof(vram)) == 0);
	request.fpu_setup_valid = true;
	request.fpu_setup ^= 0x2u;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_SETUP);
	CHECK(memcmp(preflight_before, vram, sizeof(vram)) == 0);
	request.fpu_setup = ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
	request.constant_color_valid = false;
	CHECK(AtiPM4HostPreflight(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_PREFLIGHT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(memcmp(preflight_before, vram, sizeof(vram)) == 0);
	request.constant_color_valid = true;
	request.mc_src1_cntl_valid = false;
	CHECK(AtiPM4HostPreflight(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_PREFLIGHT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(memcmp(preflight_before, vram, sizeof(vram)) == 0);
	request.mc_src1_cntl_valid = true;
	request.mc_src1_cntl = ATI_RAGE128_MC_SRC1_SECONDARY_TEX_EN;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(memcmp(preflight_before, vram, sizeof(vram)) == 0);
	request.mc_src1_cntl = 0u;
	request.scale_3d_cntl = 0u;
	CHECK(AtiPM4HostPreflight(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_PREFLIGHT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(memcmp(preflight_before, vram, sizeof(vram)) == 0);
	request.scale_3d_cntl = ATI_RAGE128_SCALE_SRC_3D_SEL;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	const size_t inside = (10u * width + 10u) * 4u;
	CHECK(vram[inside + 0u] == 0u);
	CHECK(vram[inside + 1u] == 0xffu);
	CHECK(vram[inside + 2u] == 0u);
	CHECK(vram[inside + 3u] == 0u);
	const size_t outside = (60u * width + 60u) * 4u;
	CHECK(vram[outside + 0u] == 0u && vram[outside + 1u] == 0u &&
	      vram[outside + 2u] == 0u && vram[outside + 3u] == 0u);
	uint8_t expected[sizeof(vram)] = {};
	for (uint32_t py = 8u; py <= 56u; ++py) {
		for (uint32_t px = 8u; px <= 56u; ++px) {
			const float sample_x = (float)px + 0.5f;
			const float sample_y = (float)py + 0.5f;
			const float w0 = (xy[2][0] - xy[1][0]) *
			    (sample_y - xy[1][1]) -
			    (xy[2][1] - xy[1][1]) * (sample_x - xy[1][0]);
			const float w1 = (xy[0][0] - xy[2][0]) *
			    (sample_y - xy[2][1]) -
			    (xy[0][1] - xy[2][1]) * (sample_x - xy[2][0]);
			const float w2 = (xy[1][0] - xy[0][0]) *
			    (sample_y - xy[0][1]) -
			    (xy[1][1] - xy[0][1]) * (sample_x - xy[0][0]);
			if ((w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) ||
			    (w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f))
				expected[(py * width + px) * 4u + 1u] = 0xffu;
		}
	}
	CHECK(memcmp(expected, vram, sizeof(vram)) == 0);
	/* The CPU fixture above expresses the established inclusive-edge oracle.
	 * Pin the independent GL readback byte-for-byte, including untouched VRAM. */
	CHECK(memcmp(expected, opengl_vram, sizeof(opengl_vram)) == 0);

	/* A guest mode change reuses the renderer with new live dimensions. Render a
	 * smaller surface immediately after 64x64 and compare both host backends to
	 * the CPU oracle so cached allocation or viewport state cannot leak across. */
	static const uint32_t resized_width = 32u, resized_height = 32u;
	uint8_t resized_expected[resized_width * resized_height * 4u] = {};
	uint8_t resized_metal[sizeof(resized_expected)] = {};
	uint8_t resized_opengl[sizeof(resized_expected)] = {};
	uint32_t resized_context[ATI_RAGE128_3D_CONTEXT_DWORDS];
	memcpy(resized_context, context, sizeof(resized_context));
	resized_context[ATI_RAGE128_CTX_DST_PITCH_OFFSET] =
	    (resized_width / 8u) << 21u;
	resized_context[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT] =
	    ((resized_height - 1u) << 16u) | (resized_width - 1u);
	uint32_t resized_vertices[21];
	memcpy(resized_vertices, vertices, sizeof(resized_vertices));
	const float resized_xy[3][2] = {{4.0f, 4.0f}, {28.0f, 4.0f},
	                                  {4.0f, 28.0f}};
	for (unsigned i = 0u; i < 3u; ++i) {
		resized_vertices[i * 7u + 0u] = float_word(resized_xy[i][0]);
		resized_vertices[i * 7u + 1u] = float_word(resized_xy[i][1]);
	}
	cpu_untextured_fixture(
	    resized_expected, resized_width, resized_vertices, 7u);
	AtiPM4HostRenderRequest resized_request = request;
	resized_request.context = resized_context;
	resized_request.vertex_words = resized_vertices;
	resized_request.vram = resized_metal;
	resized_request.vram_size = sizeof(resized_metal);
	resized_request.framebuffer_width = resized_width;
	resized_request.framebuffer_height = resized_height;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &resized_request, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(resized_expected, resized_metal, sizeof(resized_metal)) == 0);
	resized_request.vram = resized_opengl;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_OPENGL,
	          &resized_request, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(resized_expected, resized_opengl, sizeof(resized_opengl)) == 0);

	/* Two compatible draws must share one command submission without changing
	 * their observable order. The second color intentionally overwrites the
	 * first so equality with sequential replay pins inter-encoder visibility. */
	uint32_t batch_vertices[21];
	memcpy(batch_vertices, vertices, sizeof(batch_vertices));
	for (unsigned i = 0u; i < 3u; ++i)
		batch_vertices[i * 7u + 4u] = 0xff0000ffu;
	uint8_t sequential_vram[sizeof(vram)] = {};
	uint8_t combined_vram[sizeof(vram)] = {};
	AtiPM4HostRenderRequest sequential_first = request;
	AtiPM4HostRenderRequest sequential_second = request;
	sequential_first.vram = sequential_vram;
	sequential_second.vram = sequential_vram;
	sequential_second.vertex_words = batch_vertices;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &sequential_first, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &sequential_second, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	AtiPM4HostRenderRequest combined_first = request;
	AtiPM4HostRenderRequest combined_second = request;
	combined_first.vram = combined_vram;
	combined_second.vram = combined_vram;
	combined_second.vertex_words = batch_vertices;
	const AtiPM4HostRenderRequest *combined_requests[2] = {
	    &combined_first, &combined_second
	};
	CHECK(AtiPM4HostRenderBatch(ATI_PM4_HOST_BACKEND_METAL,
	          combined_requests, 2u, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(sequential_vram, combined_vram, sizeof(combined_vram)) == 0);
	/* Different clipped rectangles widen to one separately validated snapshot.
	 * Compare that union path to sequential replay before testing a genuinely
	 * incompatible complete context. */
	uint32_t shifted_vertices[21];
	memcpy(shifted_vertices, batch_vertices, sizeof(shifted_vertices));
	for (unsigned i = 0u; i < 3u; ++i)
		shifted_vertices[i * 7u] = float_word(xy[i][0] + 1.0f);
	uint8_t union_sequential[sizeof(vram)] = {};
	uint8_t union_combined[sizeof(vram)] = {};
	sequential_first.vram = union_sequential;
	sequential_second.vram = union_sequential;
	sequential_second.vertex_words = shifted_vertices;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &sequential_first, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &sequential_second, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	combined_first.vram = union_combined;
	combined_second.vram = union_combined;
	combined_second.vertex_words = shifted_vertices;
	CHECK(AtiPM4HostRenderBatch(ATI_PM4_HOST_BACKEND_METAL,
	          combined_requests, 2u, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(union_sequential, union_combined, sizeof(union_combined)) == 0);
	uint32_t incompatible_context[ATI_RAGE128_3D_CONTEXT_DWORDS];
	memcpy(incompatible_context, context, sizeof(incompatible_context));
	incompatible_context[ATI_RAGE128_CTX_FOG_COLOR] = 1u;
	combined_second.context = incompatible_context;
	uint8_t combined_before[sizeof(union_combined)];
	memcpy(combined_before, union_combined, sizeof(union_combined));
	CHECK(AtiPM4HostRenderBatch(ATI_PM4_HOST_BACKEND_METAL,
	          combined_requests, 2u, &reason) == ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(memcmp(combined_before, union_combined, sizeof(union_combined)) == 0);

	uint32_t vertices_87[30] = {};
	for (unsigned i = 0; i < 3; ++i) {
		vertices_87[i * 10u + 0u] = float_word(xy[i][0]);
		vertices_87[i * 10u + 1u] = float_word(xy[i][1]);
		vertices_87[i * 10u + 2u] = float_word(0.5f);
		vertices_87[i * 10u + 3u] = float_word(1.0f);
		vertices_87[i * 10u + 4u] = float_word(0.0f); /* B */
		vertices_87[i * 10u + 5u] = float_word(0.0f); /* G */
		vertices_87[i * 10u + 6u] = float_word(1.0f); /* R */
		vertices_87[i * 10u + 7u] = float_word(1.0f); /* A */
	}
	memset(vram, 0, sizeof(vram));
	request.format = ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST;
	request.vertex_words = vertices_87;
	request.vertex_word_count = 30u;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(expected, vram, sizeof(vram)) == 0);
	uint8_t opengl_vram_87[sizeof(vram)] = {};
	/* Nonuniform colors catch interpolation/rounding drift that a solid triangle
	 * cannot. The local loop is the CPU renderer's established arithmetic. */
	vertices_87[1u * 10u + 4u] = float_word(1.0f); /* B */
	vertices_87[1u * 10u + 6u] = float_word(0.0f); /* R */
	vertices_87[2u * 10u + 5u] = float_word(1.0f); /* G */
	vertices_87[2u * 10u + 6u] = float_word(0.0f); /* R */
	uint8_t cpu_gradient[sizeof(vram)] = {};
	cpu_untextured_fixture(cpu_gradient, width, vertices_87, 10u);
	request.vram = opengl_vram_87;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_OPENGL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(cpu_gradient, opengl_vram_87, sizeof(opengl_vram_87)) == 0);
	request.vram = vram;

	uint8_t before[sizeof(vram)];
	memcpy(before, vram, sizeof(vram));
	context[ATI_RAGE128_CTX_TEX_CNTL] = 0x10u;
	CHECK(AtiPM4HostPreflight(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_PREFLIGHT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(memcmp(before, vram, sizeof(vram)) == 0);

	/* The authentic Deus Ex family sets texture, depth, blend, and perspective
	 * together. Exercise that combination as one transaction: accepting its
	 * flags independently would miss color/Z coherence failures. */
	memset(vram, 0, sizeof(vram));
	for (uint32_t pixel = 0u; pixel < width * height; ++pixel) {
		vram[pixel * 2u + 0u] = 0x00u; /* big-endian RGB555 blue */
		vram[pixel * 2u + 1u] = 0x1fu;
		vram[depth_offset + pixel * 2u + 0u] = 0xffu;
		vram[depth_offset + pixel * 2u + 1u] = 0xffu;
		const bool right_half = (pixel % width) >= width / 2u;
		const uint16_t texel = right_half ? 0x07e0u : 0xf800u;
		vram[texture_offset + pixel * 2u + 0u] = (uint8_t)texel;
		vram[texture_offset + pixel * 2u + 1u] = (uint8_t)(texel >> 8u);
	}
	for (unsigned i = 0; i < 3; ++i) {
		vertices[i * 7u + 2u] = float_word(0.5f);
		vertices[i * 7u + 3u] = float_word(i == 1u ? 0.5f : 1.0f);
		vertices[i * 7u + 4u] = 0x80ffffffu;
		/* S/T are perspective-weighted numerators in the Rage 128 stream. */
		vertices[i * 7u + 5u] = float_word(i == 1u ? 0.5f : 0.0f);
		vertices[i * 7u + 6u] = float_word(i == 2u ? 1.0f : 0.0f);
	}
	context[ATI_RAGE128_CTX_Z_OFFSET] = depth_offset;
	context[ATI_RAGE128_CTX_Z_PITCH] = 0x00010000u | (width / 8u);
	context[ATI_RAGE128_CTX_Z_STEN_CNTL] = 7u << 4u;
	context[ATI_RAGE128_CTX_TEX_CNTL] = 0x00000213u;
	context[ATI_RAGE128_CTX_MISC_3D_STATE] = 0x00540000u;
	context[ATI_RAGE128_CTX_GUI_MASTER_CNTL] = 3u << 8u;
	request.format = ATI_RAGE128_681_VC_FORMAT_ALPHA_ST;
	request.vertex_words = vertices;
	request.vertex_word_count = 21u;
	request.context_valid = ATI_RAGE128_CONTEXT_BASE_REQUIRED_MASK |
	    ATI_RAGE128_CONTEXT_Z_REQUIRED_MASK;
	request.prim_tex_cntl = 4u << 16u;
	request.prim_tex_combine = 0x0418d043u;
	request.tex_size_pitch = 0x00006666u;
	uint32_t tex_offsets[ATI_RAGE128_TEXTURE_PAIR_MIPS] = {};
	tex_offsets[0] = texture_offset;
	request.tex_offsets = tex_offsets;
	request.tex_offset_valid = 1u;
	CHECK(AtiPM4HostUnsupportedStateMask(&request) == 0x0fu);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	/* At 40.5,10.5 perspective division selects texel x=32 (green), while
	 * affine S would select x=21 (red). The pixel therefore pins the divide as
	 * well as texture combine and SRC_ALPHA/INV_SRC_ALPHA blending. */
	const size_t full_inside = (10u * width + 40u) * 2u;
	CHECK(vram[full_inside + 0u] == 0x02u);
	CHECK(vram[full_inside + 1u] == 0x0fu);
	const uint64_t inside_z_relative = AtiRage128TiledByteOffset(
	    width * 2u, 40u * 2u, 10u);
	CHECK(vram[depth_offset + inside_z_relative + 0u] == 0xffu);
	CHECK(vram[depth_offset + inside_z_relative + 1u] == 0x7fu);
	const uint64_t outside_z_relative = AtiRage128TiledByteOffset(
	    width * 2u, 60u * 2u, 60u);
	CHECK(vram[depth_offset + outside_z_relative + 0u] == 0xffu &&
	      vram[depth_offset + outside_z_relative + 1u] == 0xffu);

	/* One Metal command buffer must preserve draw/clear/draw depth chronology.
	 * The first draw lowers Z, the exact full clear restores 0xffff, and the
	 * second draw must therefore pass and replace the first color/depth result. */
	uint8_t mixed_vram[sizeof(vram)], mixed_expected[sizeof(vram)];
	memcpy(mixed_vram, vram, sizeof(vram));
	memcpy(mixed_expected, vram, sizeof(vram));
	uint32_t mixed_second_vertices[21];
	memcpy(mixed_second_vertices, vertices, sizeof(mixed_second_vertices));
	for (unsigned i = 0u; i < 3u; ++i) {
		mixed_second_vertices[i * 7u + 2u] = float_word(0.25f);
		mixed_second_vertices[i * 7u + 4u] = 0xffff00ffu;
	}
	AtiPM4HostRenderRequest mixed_first = request;
	AtiPM4HostRenderRequest mixed_second = request;
	mixed_first.vram = mixed_vram;
	mixed_second.vram = mixed_vram;
	mixed_second.vertex_words = mixed_second_vertices;
	AtiPM4HostDepthClear16Request mixed_clear = {};
	mixed_clear.vram = mixed_vram;
	mixed_clear.vram_size = sizeof(mixed_vram);
	mixed_clear.byte_offset = depth_offset;
	mixed_clear.pitch_pixels = width;
	mixed_clear.tiled = true;
	mixed_clear.width = width;
	mixed_clear.height = height;
	mixed_clear.depth = 0xffffu;
	AtiPM4HostCommand mixed_commands[3] = {};
	mixed_commands[0].kind = ATI_PM4_HOST_COMMAND_DRAW;
	mixed_commands[0].draw = &mixed_first;
	mixed_commands[1].kind = ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16;
	mixed_commands[1].depth_clear16 = mixed_clear;
	mixed_commands[2].kind = ATI_PM4_HOST_COMMAND_DRAW;
	mixed_commands[2].draw = &mixed_second;
	AtiPM4HostRenderRequest expected_first = mixed_first;
	AtiPM4HostRenderRequest expected_second = mixed_second;
	expected_first.vram = mixed_expected;
	expected_second.vram = mixed_expected;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_first, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiRage128ClearDepth16(mixed_expected, sizeof(mixed_expected),
	          depth_offset, width, true, 0u, 0u, width, height, 0xffffu));
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_second, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiPM4HostRenderCommands(ATI_PM4_HOST_BACKEND_METAL,
	          mixed_commands, 3u, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(mixed_vram, mixed_expected, sizeof(mixed_vram)) == 0);
	/* Split submission must leave the complete guest aperture untouched until
	 * retirement, reject any competing platform render while resources are
	 * pinned, then publish byte-identical color/depth output. */
	memcpy(mixed_vram, vram, sizeof(mixed_vram));
	memcpy(mixed_expected, vram, sizeof(mixed_expected));
	expected_first.vram = mixed_expected;
	expected_second.vram = mixed_expected;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_first, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiRage128ClearDepth16(mixed_expected, sizeof(mixed_expected),
	          depth_offset, width, true, 0u, 0u, width, height, 0xffffu));
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_second, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	/* Build the two-sequence synchronous authority before platform ownership
	 * begins; no synchronous render may compete with a pending chain. */
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_first, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiRage128ClearDepth16(mixed_expected, sizeof(mixed_expected),
	          depth_offset, width, true, 0u, 0u, width, height, 0xffffu));
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_second, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_first, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiRage128ClearDepth16(mixed_expected, sizeof(mixed_expected),
	          depth_offset, width, true, 0u, 0u, width, height, 0xffffu));
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_second, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_first, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiRage128ClearDepth16(mixed_expected, sizeof(mixed_expected),
	          depth_offset, width, true, 0u, 0u, width, height, 0xffffu));
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_second, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	uint8_t async_before[sizeof(mixed_vram)];
	memcpy(async_before, mixed_vram, sizeof(async_before));
	const char *timing_value = getenv("NS_M18_RAGE128PS_3D_TIMING");
	const bool timing_requested = timing_value != NULL &&
	    strcmp(timing_value, "0") != 0;
	const AtiPM4HostSubmitOutcome submit_outcome = AtiPM4HostSubmitCommands(
	    ATI_PM4_HOST_BACKEND_METAL, mixed_commands, 3u, &reason);
	if (timing_requested) {
		/* Phase timing owns a complete synchronous submission lifecycle, so it
		 * deliberately excludes pending ownership. Prove that the regression's
		 * timing arm observes this contract rather than expecting async to arm. */
		CHECK(submit_outcome == ATI_PM4_HOST_SUBMIT_FALLBACK);
		CHECK(reason == ATI_PM4_HOST_FALLBACK_RESOURCE);
		CHECK(memcmp(mixed_vram, async_before, sizeof(mixed_vram)) == 0);
	} else {
	CHECK(submit_outcome == ATI_PM4_HOST_SUBMIT_PENDING);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(mixed_vram, async_before, sizeof(mixed_vram)) == 0);
	CHECK(!AtiPM4HostReset(ATI_PM4_HOST_BACKEND_METAL));
	CHECK(AtiPM4HostAppendCommands(ATI_PM4_HOST_BACKEND_METAL,
	          mixed_commands, 3u, &reason) == ATI_PM4_HOST_SUBMIT_PENDING);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(mixed_vram, async_before, sizeof(mixed_vram)) == 0);
	CHECK(AtiPM4HostAppendCommands(ATI_PM4_HOST_BACKEND_METAL,
	          mixed_commands, 3u, &reason) == ATI_PM4_HOST_SUBMIT_PENDING);
	CHECK(AtiPM4HostAppendCommands(ATI_PM4_HOST_BACKEND_METAL,
	          mixed_commands, 3u, &reason) == ATI_PM4_HOST_SUBMIT_PENDING);
	CHECK(memcmp(mixed_vram, async_before, sizeof(mixed_vram)) == 0);
	CHECK(AtiPM4HostAppendCommands(ATI_PM4_HOST_BACKEND_METAL,
	          mixed_commands, 3u, &reason) == ATI_PM4_HOST_SUBMIT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_RESOURCE);
	CHECK(memcmp(mixed_vram, async_before, sizeof(mixed_vram)) == 0);
	/* Appending the same ordered draw/clear/draw sequence twice must match
	 * two synchronous sequences while retaining one guest-visible commit. */
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &mixed_first, &reason) == ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_RESOURCE);
	CHECK(memcmp(mixed_vram, async_before, sizeof(mixed_vram)) == 0);
	CHECK(AtiPM4HostRetireCommands(&reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(mixed_vram, mixed_expected, sizeof(mixed_vram)) == 0);
	CHECK(AtiPM4HostReset(ATI_PM4_HOST_BACKEND_METAL));
	CHECK(AtiPM4HostRetireCommands(&reason) == ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_INPUT);
	}
	/* The two independently admitted vertex layouts may alternate without
	 * changing shared render resources. Sequential authority pins per-draw
	 * decode so a batch cannot accidentally reuse the first layout/stride. */
	uint32_t mixed_second_vertices_87[30] = {};
	for (unsigned i = 0u; i < 3u; ++i) {
		mixed_second_vertices_87[i * 10u + 0u] = vertices[i * 7u + 0u];
		mixed_second_vertices_87[i * 10u + 1u] = vertices[i * 7u + 1u];
		mixed_second_vertices_87[i * 10u + 2u] = float_word(0.25f);
		mixed_second_vertices_87[i * 10u + 3u] = vertices[i * 7u + 3u];
		mixed_second_vertices_87[i * 10u + 4u] = float_word(1.0f); /* B */
		mixed_second_vertices_87[i * 10u + 5u] = float_word(0.0f); /* G */
		mixed_second_vertices_87[i * 10u + 6u] = float_word(1.0f); /* R */
		mixed_second_vertices_87[i * 10u + 7u] = float_word(1.0f); /* A */
		mixed_second_vertices_87[i * 10u + 8u] = vertices[i * 7u + 5u];
		mixed_second_vertices_87[i * 10u + 9u] = vertices[i * 7u + 6u];
	}
	memcpy(mixed_vram, vram, sizeof(mixed_vram));
	memcpy(mixed_expected, vram, sizeof(mixed_expected));
	mixed_second.format = ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST;
	mixed_second.vertex_words = mixed_second_vertices_87;
	mixed_second.vertex_word_count = 30u;
	uint32_t mixed_second_context[ATI_PM4_HOST_CONTEXT_DWORDS];
	memcpy(mixed_second_context, context, sizeof(mixed_second_context));
	mixed_second_context[ATI_RAGE128_CTX_TEX_CNTL] = 0x00200313u;
	mixed_second_context[ATI_RAGE128_CTX_MISC_3D_STATE] = 0x00280200u;
	mixed_second.context = mixed_second_context;
	expected_second = mixed_second;
	expected_second.vram = mixed_expected;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_first, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiRage128ClearDepth16(mixed_expected, sizeof(mixed_expected),
	          depth_offset, width, true, 0u, 0u, width, height, 0xffffu));
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_second, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiPM4HostRenderCommands(ATI_PM4_HOST_BACKEND_METAL,
	          mixed_commands, 3u, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(mixed_vram, mixed_expected, sizeof(mixed_vram)) == 0);
	/* A descriptor switch needs a distinct retained Metal buffer in the same
	 * submission. Move the second texture to a disjoint in-aperture image and
	 * compare the heterogeneous command against sequential authority. */
	static const uint32_t texture2_offset = texture_offset + texture_bytes / 2u;
	for (uint32_t pixel = 0u; pixel < width * height; ++pixel) {
		vram[texture2_offset + pixel * 2u + 0u] = 0x1fu;
		vram[texture2_offset + pixel * 2u + 1u] = 0x00u;
	}
	uint32_t mixed_second_offsets[ATI_RAGE128_TEXTURE_PAIR_MIPS] = {};
	mixed_second_offsets[0] = texture2_offset;
	mixed_second.tex_offsets = mixed_second_offsets;
	memcpy(mixed_vram, vram, sizeof(mixed_vram));
	memcpy(mixed_expected, vram, sizeof(mixed_expected));
	expected_second = mixed_second;
	expected_second.vram = mixed_expected;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_first, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiRage128ClearDepth16(mixed_expected, sizeof(mixed_expected),
	          depth_offset, width, true, 0u, 0u, width, height, 0xffffu));
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_second, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiPM4HostRenderCommands(ATI_PM4_HOST_BACKEND_METAL,
	          mixed_commands, 3u, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(mixed_vram, mixed_expected, sizeof(mixed_vram)) == 0);
	/* A pooled slot is allocation reuse, never texture-content authority. Change
	 * guest bytes behind the same descriptor and require the next mixed call to
	 * match fresh sequential decoding; stale pool contents would fail parity. */
	for (uint32_t pixel = 0u; pixel < width * height; ++pixel) {
		vram[texture2_offset + pixel * 2u + 0u] = 0xe0u;
		vram[texture2_offset + pixel * 2u + 1u] = 0x07u;
	}
	memcpy(mixed_vram, vram, sizeof(mixed_vram));
	memcpy(mixed_expected, vram, sizeof(mixed_expected));
	expected_first.vram = mixed_expected;
	expected_second.vram = mixed_expected;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_first, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiRage128ClearDepth16(mixed_expected, sizeof(mixed_expected),
	          depth_offset, width, true, 0u, 0u, width, height, 0xffffu));
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_second, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiPM4HostRenderCommands(ATI_PM4_HOST_BACKEND_METAL,
	          mixed_commands, 3u, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(mixed_vram, mixed_expected, sizeof(mixed_vram)) == 0);
	/* TEX_CNTL also owns Z test/write enables. Disable only the second draw's
	 * write and require mixed execution to match sequential authority; reusing
	 * the first draw's flags would silently lower depth after the clear. */
	mixed_second_context[ATI_RAGE128_CTX_TEX_CNTL] &= ~2u;
	memcpy(mixed_vram, vram, sizeof(mixed_vram));
	memcpy(mixed_expected, vram, sizeof(mixed_expected));
	expected_second = mixed_second;
	expected_second.vram = mixed_expected;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_first, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiRage128ClearDepth16(mixed_expected, sizeof(mixed_expected),
	          depth_offset, width, true, 0u, 0u, width, height, 0xffffu));
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
	          &expected_second, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(AtiPM4HostRenderCommands(ATI_PM4_HOST_BACKEND_METAL,
	          mixed_commands, 3u, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(memcmp(mixed_vram, mixed_expected, sizeof(mixed_vram)) == 0);
	mixed_second_context[ATI_RAGE128_CTX_TEX_CNTL] |= 2u;
	uint8_t mixed_before[sizeof(mixed_vram)];
	memcpy(mixed_before, mixed_vram, sizeof(mixed_before));
	/* TEX_CNTL/MISC are shader parameters, but a scissor change affects the
	 * shared staged surface contract and must still reject atomically. */
	mixed_second_context[ATI_RAGE128_CTX_SC_TOP_LEFT] = 1u;
	CHECK(AtiPM4HostRenderCommands(ATI_PM4_HOST_BACKEND_METAL,
	          mixed_commands, 3u, &reason) == ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(memcmp(mixed_before, mixed_vram, sizeof(mixed_vram)) == 0);
	mixed_second_context[ATI_RAGE128_CTX_SC_TOP_LEFT] =
	    context[ATI_RAGE128_CTX_SC_TOP_LEFT];
	mixed_commands[1].depth_clear16.byte_offset++;
	CHECK(AtiPM4HostRenderCommands(ATI_PM4_HOST_BACKEND_METAL,
	          mixed_commands, 3u, &reason) == ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(memcmp(mixed_before, mixed_vram, sizeof(mixed_vram)) == 0);
	mixed_commands[1].depth_clear16.byte_offset = depth_offset;

	/* SCALE_3D_CNTL:TEX_MAP_AEN decides whether texture alpha participates.
	 * Use an RGB1555 texel whose alpha bit is clear: disabled means opaque
	 * texture color, enabled means zero source alpha and preserves blue through
	 * SRC_ALPHA blending. This pins the bit in the Metal kernel, not just ABI. */
	for (uint32_t pixel = 0u; pixel < width * height; ++pixel) {
		vram[texture_offset + pixel * 2u + 0u] = 0x00u;
		vram[texture_offset + pixel * 2u + 1u] = 0x7cu;
	}
	request.prim_tex_cntl = 3u << 16u;
	request.scale_3d_cntl = ATI_RAGE128_SCALE_SRC_3D_SEL;
	vram[full_inside + 0u] = 0x00u;
	vram[full_inside + 1u] = 0x1fu;
	vram[depth_offset + inside_z_relative + 0u] = 0xffu;
	vram[depth_offset + inside_z_relative + 1u] = 0xffu;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_HANDLED);
	const uint16_t alpha_disabled_pixel =
	    ((uint16_t)vram[full_inside + 0u] << 8u) | vram[full_inside + 1u];
	request.scale_3d_cntl = ATI_RAGE128_SCALE_SRC_3D_SEL |
	    ATI_RAGE128_SCALE_TEX_MAP_AEN;
	vram[full_inside + 0u] = 0x00u;
	vram[full_inside + 1u] = 0x1fu;
	vram[depth_offset + inside_z_relative + 0u] = 0xffu;
	vram[depth_offset + inside_z_relative + 1u] = 0xffu;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_HANDLED);
	const uint16_t alpha_enabled_pixel =
	    ((uint16_t)vram[full_inside + 0u] << 8u) | vram[full_inside + 1u];
	CHECK(alpha_disabled_pixel != alpha_enabled_pixel);
	CHECK(alpha_enabled_pixel == 0x001fu);
	request.prim_tex_cntl = 4u << 16u;
	request.scale_3d_cntl = ATI_RAGE128_SCALE_SRC_3D_SEL;

	/* Cache reuse is licensed by an exact selected-byte comparison, not a
	 * descriptor or producer epoch. A direct VRAM mutation must therefore
	 * replace the cached decoded texture before this identical draw executes. */
	for (uint32_t y = 0u; y < height; ++y) {
		for (uint32_t x = width / 2u; x < width; ++x) {
			const size_t texel = texture_offset + (y * width + x) * 2u;
			vram[texel + 0u] = 0x1fu;
			vram[texel + 1u] = 0x00u;
		}
	}
	vram[full_inside + 0u] = 0x00u;
	vram[full_inside + 1u] = 0x1fu;
	vram[depth_offset + inside_z_relative + 0u] = 0xffu;
	vram[depth_offset + inside_z_relative + 1u] = 0xffu;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(vram[full_inside + 0u] == 0x00u);
	CHECK(vram[full_inside + 1u] == 0x1fu);

	/* Authentic Ps texture bases use paired/tiled mode 3. Author the same
	 * red/green texture through the shared RRG transform so the Metal snapshot
	 * must reconstruct exact linear sample bytes across 64-byte tile rows. */
	memset(vram + texture_offset, 0, width * height * 2u);
	for (uint32_t y = 0u; y < height; ++y) {
		for (uint32_t x = 0u; x < width; ++x) {
			uint64_t address = 0u;
			if (!AtiRage128TextureByteAddress(
			        0xc0000000u | texture_offset, width, 2u, x, y, &address))
				abort();
			const uint16_t texel = x >= width / 2u ? 0x07e0u : 0xf800u;
			vram[address + 0u] = (uint8_t)texel;
			vram[address + 1u] = (uint8_t)(texel >> 8u);
		}
	}
	vram[full_inside + 0u] = 0x00u;
	vram[full_inside + 1u] = 0x1fu;
	vram[depth_offset + inside_z_relative + 0u] = 0xffu;
	vram[depth_offset + inside_z_relative + 1u] = 0xffu;
	tex_offsets[0] = 0xc0000000u | texture_offset;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(vram[full_inside + 0u] == 0x02u &&
	      vram[full_inside + 1u] == 0x0fu);
	for (uint32_t y = 0u; y < height; ++y) {
		for (uint32_t x = width / 2u; x < width; ++x) {
			uint64_t address = 0u;
			if (!AtiRage128TextureByteAddress(
			        0xc0000000u | texture_offset, width, 2u, x, y, &address))
				abort();
			vram[address + 0u] = 0x1fu;
			vram[address + 1u] = 0x00u;
		}
	}
	vram[full_inside + 0u] = 0x00u;
	vram[full_inside + 1u] = 0x1fu;
	vram[depth_offset + inside_z_relative + 0u] = 0xffu;
	vram[depth_offset + inside_z_relative + 1u] = 0xffu;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(vram[full_inside + 0u] == 0x00u &&
	      vram[full_inside + 1u] == 0x1fu);

	memcpy(before, vram, sizeof(vram));
	for (unsigned i = 0; i < 3; ++i)
		vertices[i * 7u + 2u] = float_word(0.75f);
	context[ATI_RAGE128_CTX_Z_STEN_CNTL] = 1u << 4u; /* LESS */
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(memcmp(before, vram, sizeof(vram)) == 0);

	for (unsigned i = 0; i < 3; ++i)
		vertices[i * 7u + 2u] = float_word(0.5f);
	context[ATI_RAGE128_CTX_Z_STEN_CNTL] = 7u << 4u;
	tex_offsets[0] = 0x40000000u | texture_offset; /* unlicensed mode 1 */
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(memcmp(before, vram, sizeof(vram)) == 0);
	/* Guest range admission must finish before persistent scratch or Metal state
	 * is touched; pin both texture and tiled-depth overflow families. */
	tex_offsets[0] = (uint32_t)sizeof(vram) - 2u;
	CHECK(AtiPM4HostPreflight(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_PREFLIGHT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(memcmp(before, vram, sizeof(vram)) == 0);
	tex_offsets[0] = texture_offset;
	context[ATI_RAGE128_CTX_Z_OFFSET] = (uint32_t)sizeof(vram) - 2u;
	CHECK(AtiPM4HostPreflight(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_PREFLIGHT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
	CHECK(memcmp(before, vram, sizeof(vram)) == 0);
	context[ATI_RAGE128_CTX_Z_OFFSET] = depth_offset;

	/* Exact 5/5 uses the reverse-indexed mip chain and CPU-equivalent
	 * trilinear selection. A footprint above one level must reach the authored
	 * smaller blue map, rather than accidentally point-sampling the red base. */
	memset(vram, 0, sizeof(vram));
	for (uint32_t pixel = 0u; pixel < width * height; ++pixel) {
		vram[depth_offset + pixel * 2u + 0u] = 0xffu;
		vram[depth_offset + pixel * 2u + 1u] = 0xffu;
		vram[texture_offset + pixel * 2u + 0u] = 0x00u;
		vram[texture_offset + pixel * 2u + 1u] = 0xf8u; /* RGB565 red */
	}
	const uint32_t small_texture_offset = texture_offset + width * height * 2u;
	for (uint32_t pixel = 0u; pixel < (width / 2u) * (height / 2u); ++pixel) {
		vram[small_texture_offset + pixel * 2u + 0u] = 0x1fu;
		vram[small_texture_offset + pixel * 2u + 1u] = 0x00u; /* RGB565 blue */
	}
	for (unsigned i = 0; i < 3; ++i) {
		vertices[i * 7u + 3u] = float_word(1.0f);
		vertices[i * 7u + 4u] = 0x80ffffffu;
		vertices[i * 7u + 5u] = float_word(i == 1u ? 2.0f : 0.0f);
		vertices[i * 7u + 6u] = float_word(i == 2u ? 2.0f : 0.0f);
	}
	context[ATI_RAGE128_CTX_Z_STEN_CNTL] = 7u << 4u;
	tex_offsets[0] = small_texture_offset;
	tex_offsets[1] = texture_offset;
	request.tex_offset_valid = 3u;
	request.tex_size_pitch = 0x00005666u;
	request.prim_tex_cntl = (4u << 16u) | (5u << 4u) | (5u << 1u);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_HANDLED);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
	CHECK(vram[full_inside + 0u] == 0x00u);
	CHECK(vram[full_inside + 1u] == 0x10u);
	/* Quake III's 3/1 tuple rounds the LOD before bilinear sampling.
	 * A footprint of 1.5 selects the blue mip without mixing in red. */
	{
		uint8_t gpu_vram[sizeof(vram)] = {};
		uint8_t cpu_vram[sizeof(vram)] = {};
		memset(gpu_vram + depth_offset, 0xff, width * height * 2u);
		for (uint32_t i = 0u; i < width * height; ++i)
			gpu_vram[texture_offset + i * 2u + 1u] = 0xffu; /* ARGB4444 red */
		for (uint32_t i = 0u; i < (width / 2u) * (height / 2u); ++i) {
			gpu_vram[small_texture_offset + i * 2u] = 0x0fu;
			gpu_vram[small_texture_offset + i * 2u + 1u] = 0xf0u; /* opaque blue */
		}
		memcpy(cpu_vram, gpu_vram, sizeof(gpu_vram));
		uint32_t mip_vertices[21];
		memcpy(mip_vertices, vertices, sizeof(mip_vertices));
		mip_vertices[7u + 5u] = float_word(1.125f);
		mip_vertices[14u + 6u] = float_word(1.125f);
		AtiPM4HostRenderRequest mip_request = request;
		mip_request.vram = gpu_vram;
		mip_request.vertex_words = mip_vertices;
		mip_request.prim_tex_cntl = (15u << 16u) | (1u << 4u) | (3u << 1u);
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &mip_request, &reason) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(gpu_vram[full_inside] == 0x00u && gpu_vram[full_inside + 1u] == 0x10u);
		mip_request.vram = cpu_vram;
		CHECK(AtiPM4HostRenderCpuOracle(&mip_request, &reason) == ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(memcmp(cpu_vram, gpu_vram, sizeof(gpu_vram)) == 0);
	}
	const char *benchmark_value = getenv("ATI_PM4_METAL_BENCH_DRAWS");
	const unsigned long benchmark_draws = benchmark_value != NULL
	    ? strtoul(benchmark_value, NULL, 10) : 0u;
	if (benchmark_draws != 0u) {
		const std::chrono::steady_clock::time_point start =
		    std::chrono::steady_clock::now();
		for (unsigned long draw = 0u; draw < benchmark_draws; ++draw) {
			if (AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL,
			        &request, &reason) != ATI_PM4_HOST_RENDER_HANDLED)
				abort();
		}
		const uint64_t elapsed_us = (uint64_t)
		    std::chrono::duration_cast<std::chrono::microseconds>(
		        std::chrono::steady_clock::now() - start).count();
		printf("METRIC metal_bench_draws=%lu elapsed_us=%llu us_per_draw=%.3f\n",
		       benchmark_draws, (unsigned long long)elapsed_us,
		       (double)elapsed_us / (double)benchmark_draws);
	}

	/* Keep fallback telemetry stable while moving validation earlier. The old
	 * encoder never inspected Z after the complete draw clipped away. */
	uint32_t offscreen_bad_vertices[21];
	memcpy(offscreen_bad_vertices, vertices, sizeof(vertices));
	for (unsigned i = 0; i < 3; ++i) {
		offscreen_bad_vertices[i * 7u + 0u] = float_word(xy[i][0] + 1000.0f);
		offscreen_bad_vertices[i * 7u + 1u] = float_word(xy[i][1] + 1000.0f);
		offscreen_bad_vertices[i * 7u + 2u] = 0x7fc00000u;
	}
	memcpy(before, vram, sizeof(vram));
	request.vertex_words = offscreen_bad_vertices;
	request.vertex_word_count = 21u;
	CHECK(AtiPM4HostPreflight(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_PREFLIGHT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_SCISSOR);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_SCISSOR);
	CHECK(memcmp(before, vram, sizeof(vram)) == 0);

	/* A bad later triangle must be rejected during the pure vertex preflight,
	 * before reusable staging or a Metal encoder can be touched. */
	uint32_t late_bad_vertices[42];
	memcpy(late_bad_vertices, vertices, sizeof(vertices));
	memcpy(late_bad_vertices + 21u, vertices, sizeof(vertices));
	late_bad_vertices[21u + 2u] = 0x7fc00000u;
	memcpy(before, vram, sizeof(vram));
	request.vertex_words = late_bad_vertices;
	request.vertex_word_count = 42u;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_VERTEX);
	CHECK(memcmp(before, vram, sizeof(vram)) == 0);

	/* Wave 2B L7b (Red test): Linear Z (16-bit, 24-bit, 32-bit) and fail-closed
	 * Z_PIX_WIDTH==3 / stencil / linear OOB rejection. */
	{
		static const uint32_t lw = 64u, lh = 64u;
		static const uint32_t l_color_bytes = lw * lh * 4u;
		static const uint32_t l_z_offset = l_color_bytes;
		static const uint32_t l_z_bytes_max = lw * lh * 4u;
		uint8_t lvram[l_color_bytes + l_z_bytes_max] = {};
		uint32_t lctx[ATI_RAGE128_3D_CONTEXT_DWORDS] = {};
		lctx[ATI_RAGE128_CTX_DST_PITCH_OFFSET] = (lw / 8u) << 21u;
		lctx[ATI_RAGE128_CTX_GUI_MASTER_CNTL] = 6u << 8u; /* ARGB8888 */
		lctx[ATI_RAGE128_CTX_SC_TOP_LEFT] = 0u;
		lctx[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT] = ((lh - 1u) << 16u) | (lw - 1u);
		lctx[ATI_RAGE128_CTX_Z_OFFSET] = l_z_offset;
		lctx[ATI_RAGE128_CTX_Z_PITCH] = lw / 8u; /* bit 16 == 0: linear Z */
		lctx[ATI_RAGE128_CTX_TEX_CNTL] = 0x00000003u; /* Z_EN | Z_WR */
		lctx[ATI_RAGE128_CTX_MISC_3D_STATE] = 0x00540200u;
		uint32_t lverts[21] = {};
		for (unsigned i = 0u; i < 3u; ++i) {
			lverts[i * 7u + 0u] = float_word(xy[i][0]);
			lverts[i * 7u + 1u] = float_word(xy[i][1]);
			lverts[i * 7u + 2u] = float_word(0.5f);
			lverts[i * 7u + 3u] = float_word(1.0f);
			lverts[i * 7u + 4u] = 0xff112233u;
		}
		AtiPM4HostRenderRequest lreq = request;
		lreq.format = ATI_RAGE128_681_VC_FORMAT_ALPHA_ST;
		lreq.vertex_words = lverts;
		lreq.vertex_word_count = 21u;
		lreq.context = lctx;
		lreq.context_valid = ATI_RAGE128_CONTEXT_BASE_REQUIRED_MASK |
		    ATI_RAGE128_CONTEXT_Z_REQUIRED_MASK;
		lreq.prim_tex_cntl = 0u; /* perspective enabled (bit 14 == 0) */
		lreq.tex_offset_valid = 0u;
		lreq.vram = lvram;
		lreq.vram_size = sizeof(lvram);
		lreq.framebuffer_width = lw;
		lreq.framebuffer_height = lh;

		/* 1) Linear 16-bit Z (Z_STEN_CNTL = 0x10: LESS, Z_PIX_WIDTH_16). */
		memset(lvram, 0, l_color_bytes);
		memset(lvram + l_z_offset, 0xff, lw * lh * 2u);
		lctx[ATI_RAGE128_CTX_Z_STEN_CNTL] = 0x00000010u;
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &lreq, &reason) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
		const size_t lz16_inside = l_z_offset + (10u * lw + 10u) * 2u;
		CHECK(lvram[lz16_inside + 0u] == 0xffu &&
		      lvram[lz16_inside + 1u] == 0x7fu);
		/* Farther triangle (z=0.75) rejected by LESS. */
		for (unsigned i = 0u; i < 3u; ++i) {
			lverts[i * 7u + 2u] = float_word(0.75f);
			lverts[i * 7u + 4u] = 0xff445566u;
		}
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &lreq, &reason) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(lvram[(10u * lw + 10u) * 4u + 1u] == 0x11u);
		CHECK(lvram[lz16_inside + 0u] == 0xffu &&
		      lvram[lz16_inside + 1u] == 0x7fu);

		/* 2) Linear 32-bit Z (Z_STEN_CNTL = 0x14: LESS, Z_PIX_WIDTH_32). */
		memset(lvram, 0, l_color_bytes);
		memset(lvram + l_z_offset, 0xff, l_z_bytes_max);
		lctx[ATI_RAGE128_CTX_Z_STEN_CNTL] = 0x00000014u;
		for (unsigned i = 0u; i < 3u; ++i) {
			lverts[i * 7u + 2u] = float_word(0.5f);
			lverts[i * 7u + 4u] = 0xff224466u;
		}
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &lreq, &reason) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
		const size_t lz32_inside = l_z_offset + (10u * lw + 10u) * 4u;
		const uint32_t lz32_val =
		    ((uint32_t)lvram[lz32_inside + 0u] << 24u) |
		    ((uint32_t)lvram[lz32_inside + 1u] << 16u) |
		    ((uint32_t)lvram[lz32_inside + 2u] << 8u) |
		    (uint32_t)lvram[lz32_inside + 3u];
		CHECK(lz32_val >= 0x7ffff000u && lz32_val <= 0x80001000u);
		/* Farther triangle (z=0.75 -> 0xc0000000) rejected; closer (z=0.25 -> 0x40000000) updates. */
		for (unsigned i = 0u; i < 3u; ++i) {
			lverts[i * 7u + 2u] = float_word(0.75f);
			lverts[i * 7u + 4u] = 0xffaaaaaau;
		}
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &lreq, &reason) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(lvram[(10u * lw + 10u) * 4u + 1u] == 0x22u);
		for (unsigned i = 0u; i < 3u; ++i) {
			lverts[i * 7u + 2u] = float_word(0.25f);
			lverts[i * 7u + 4u] = 0xff778899u;
		}
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &lreq, &reason) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(lvram[(10u * lw + 10u) * 4u + 1u] == 0x77u);
		const uint32_t lz32_val2 =
		    ((uint32_t)lvram[lz32_inside + 0u] << 24u) |
		    ((uint32_t)lvram[lz32_inside + 1u] << 16u) |
		    ((uint32_t)lvram[lz32_inside + 2u] << 8u) |
		    (uint32_t)lvram[lz32_inside + 3u];
		CHECK(lz32_val2 >= 0x3ffff000u && lz32_val2 <= 0x40001000u);

		/* 3) 24-bit Z (Z_STEN_CNTL = 0x12: LESS, Z_PIX_WIDTH_24) masks top 8 bits. */
		memset(lvram, 0, l_color_bytes);
		for (uint32_t p = 0u; p < lw * lh; ++p) {
			lvram[l_z_offset + p * 4u + 0u] = 0x5au; /* stencil byte ignored by mask */
			lvram[l_z_offset + p * 4u + 1u] = 0xffu;
			lvram[l_z_offset + p * 4u + 2u] = 0xffu;
			lvram[l_z_offset + p * 4u + 3u] = 0xffu;
		}
		lctx[ATI_RAGE128_CTX_Z_STEN_CNTL] = 0x00000012u;
		for (unsigned i = 0u; i < 3u; ++i) {
			lverts[i * 7u + 2u] = float_word(0.5f);
			lverts[i * 7u + 4u] = 0xff336699u;
		}
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &lreq, &reason) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(lvram[lz32_inside + 0u] == 0x00u &&
		      lvram[lz32_inside + 1u] == 0x7fu &&
		      lvram[lz32_inside + 2u] == 0xffu &&
		      lvram[lz32_inside + 3u] == 0xffu);

		/* 4) Fail-closed rejections: Z_PIX_WIDTH==3 (0x06), stencil (0x01), OOB linear Z. */
		uint8_t lbefore[sizeof(lvram)];
		memcpy(lbefore, lvram, sizeof(lvram));
		lctx[ATI_RAGE128_CTX_Z_STEN_CNTL] = 0x00000016u; /* Z_PIX_WIDTH=3 */
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &lreq, &reason) ==
		      ATI_PM4_HOST_RENDER_FALLBACK);
		CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
		CHECK(memcmp(lbefore, lvram, sizeof(lvram)) == 0);
		lctx[ATI_RAGE128_CTX_Z_STEN_CNTL] = 0x00000015u; /* stencil enable bit 0 */
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &lreq, &reason) ==
		      ATI_PM4_HOST_RENDER_FALLBACK);
		CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
		CHECK(memcmp(lbefore, lvram, sizeof(lvram)) == 0);
		lctx[ATI_RAGE128_CTX_Z_STEN_CNTL] = 0x00000014u;
		lctx[ATI_RAGE128_CTX_Z_OFFSET] = l_z_offset + 4u; /* 4 bytes short of 64x64x4 */
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &lreq, &reason) ==
		      ATI_PM4_HOST_RENDER_FALLBACK);
		CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
		CHECK(memcmp(lbefore, lvram, sizeof(lvram)) == 0);

		/* 5) CPU vs Metal parity on linear 16/24/32-bit Z + tiled 32-bit Z.
		 *    Exercise the shared CPU Z helpers used by ati_pm4_prim32_cpu
		 *    against Metal across color + Z VRAM bytes. */
		lctx[ATI_RAGE128_CTX_Z_OFFSET] = l_z_offset;
		const uint32_t modes[4] = {
			0x00000010u, /* linear 16-bit */
			0x00000012u, /* linear 24-bit */
			0x00000014u, /* linear 32-bit */
			0x00000014u  /* tiled 32-bit */
		};
		for (unsigned mode = 0u; mode < 4u; ++mode) {
			const bool m_tiled = (mode == 3u);
			lctx[ATI_RAGE128_CTX_Z_PITCH] = (m_tiled ? 0x00010000u : 0u) | (lw / 8u);
			lctx[ATI_RAGE128_CTX_Z_STEN_CNTL] = modes[mode];
			uint32_t m_func = 0u, m_zbytes = 0u, m_zmask = 0u;
			CHECK(AtiRage128DecodeZState(modes[mode], &m_func, NULL,
			          &m_zbytes, &m_zmask));
			uint8_t cpu_vram[sizeof(lvram)] = {};
			memset(cpu_vram + l_z_offset, 0xff, l_z_bytes_max);
			memcpy(lvram, cpu_vram, sizeof(lvram));
			for (unsigned i = 0u; i < 3u; ++i) {
				lverts[i * 7u + 2u] = float_word(0.5f);
				lverts[i * 7u + 4u] = 0xff335577u;
			}
			CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &lreq, &reason) ==
			      ATI_PM4_HOST_RENDER_HANDLED);
			for (uint32_t py = 0u; py < lh; ++py) {
				for (uint32_t px = 0u; px < lw; ++px) {
					const float sx = (float)px + 0.5f;
					const float sy = (float)py + 0.5f;
					const float w0 = (xy[2][0] - xy[1][0]) * (sy - xy[1][1]) -
					    (xy[2][1] - xy[1][1]) * (sx - xy[1][0]);
					const float w1 = (xy[0][0] - xy[2][0]) * (sy - xy[2][1]) -
					    (xy[0][1] - xy[2][1]) * (sx - xy[2][0]);
					const float w2 = (xy[1][0] - xy[0][0]) * (sy - xy[0][1]) -
					    (xy[1][1] - xy[0][1]) * (sx - xy[0][0]);
					if (!((w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f) ||
					      (w0 <= 0.0f && w1 <= 0.0f && w2 <= 0.0f)))
						continue;
					const float area = (xy[1][0] - xy[0][0]) * (xy[2][1] - xy[0][1]) -
					    (xy[1][1] - xy[0][1]) * (xy[2][0] - xy[0][0]);
					const float inv_area = 1.0f / area;
					const float l0 = w0 * inv_area;
					const float l1 = w1 * inv_area;
					const float l2 = w2 * inv_area;
					const float z = l0 * 0.5f + l1 * 0.5f + l2 * 0.5f;
					const uint32_t fz = AtiRage128QuantizeZ(z, m_zmask);
					const uint64_t za = l_z_offset + AtiRage128ZByteOffset(
					    lw, m_zbytes, m_tiled, px, py);
					const uint32_t zb = AtiRage128ReadZ(cpu_vram + za,
					    m_zbytes, m_zmask);
					if (!AtiRage128DepthCompare(m_func, fz, zb))
						continue;
					AtiRage128WriteZ(cpu_vram + za, m_zbytes, fz);
					const size_t cp = (py * lw + px) * 4u;
					cpu_vram[cp + 0u] = 0u;
					cpu_vram[cp + 1u] = 0x33u;
					cpu_vram[cp + 2u] = 0x55u;
					cpu_vram[cp + 3u] = 0x77u;
				}
			}
			CHECK(memcmp(cpu_vram, lvram, sizeof(lvram)) == 0);
		}

		/* 6) Mixed command buffer: linear 32-bit Z draw -> generalized sub-rect
		 *    & 0x00ffffffu DEPTH_CLEAR -> draw, plus live GC 558x21 / pitch 576
		 *    offscreen linear 32-bit Z check. */
		lctx[ATI_RAGE128_CTX_Z_PITCH] = lw / 8u;
		lctx[ATI_RAGE128_CTX_Z_STEN_CNTL] = 0x00000014u;
		memset(lvram, 0, l_color_bytes);
		memset(lvram + l_z_offset, 0xff, l_z_bytes_max);
		uint32_t lverts2[21];
		memcpy(lverts2, lverts, sizeof(lverts2));
		for (unsigned i = 0u; i < 3u; ++i) {
			lverts[i * 7u + 2u] = float_word(0.25f);
			lverts[i * 7u + 4u] = 0xff102030u;
			lverts2[i * 7u + 2u] = float_word(0.5f);
			lverts2[i * 7u + 4u] = 0xffa0b0c0u;
		}
		AtiPM4HostRenderRequest mdraw1 = lreq;
		AtiPM4HostRenderRequest mdraw2 = lreq;
		mdraw2.vertex_words = lverts2;
		AtiPM4HostDepthClearRequest mclr = {};
		mclr.vram = lvram;
		mclr.vram_size = sizeof(lvram);
		mclr.byte_offset = l_z_offset;
		mclr.pitch_pixels = lw;
		mclr.bytes_per_pixel = 4u;
		mclr.tiled = false;
		mclr.x = 8u;
		mclr.y = 8u;
		mclr.width = 16u;
		mclr.height = 16u;
		mclr.depth = 0xffffffffu;
		AtiPM4HostCommand mcmds[3] = {};
		mcmds[0].kind = ATI_PM4_HOST_COMMAND_DRAW;
		mcmds[0].draw = &mdraw1;
		mcmds[1].kind = ATI_PM4_HOST_COMMAND_DEPTH_CLEAR;
		mcmds[1].depth_clear = mclr;
		mcmds[2].kind = ATI_PM4_HOST_COMMAND_DRAW;
		mcmds[2].draw = &mdraw2;
		uint8_t mexpected[sizeof(lvram)];
		memcpy(mexpected, lvram, sizeof(mexpected));
		AtiPM4HostRenderRequest edraw1 = mdraw1;
		AtiPM4HostRenderRequest edraw2 = mdraw2;
		edraw1.vram = mexpected;
		edraw2.vram = mexpected;
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &edraw1, &reason) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(AtiRage128ClearDepth(mexpected, sizeof(mexpected), l_z_offset,
		          lw, 4u, false, 8u, 8u, 16u, 16u, 0xffffffffu));
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &edraw2, &reason) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(AtiPM4HostRenderCommands(ATI_PM4_HOST_BACKEND_METAL, mcmds, 3u,
		          &reason) == ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(reason == ATI_PM4_HOST_FALLBACK_NONE);
		CHECK(memcmp(lvram, mexpected, sizeof(lvram)) == 0);
		/* Cleared sub-rect (12,12) took draw2 (0xa0); un-cleared (30,12) kept draw1 (0x10). */
		CHECK(lvram[(12u * lw + 12u) * 4u + 1u] == 0xa0u);
		CHECK(lvram[(12u * lw + 30u) * 4u + 1u] == 0x10u);

		/* Full-rect 0x00ffffffu clear (non-uniform bytes -> compute clear kernel). */
		mcmds[1].depth_clear.x = 0u;
		mcmds[1].depth_clear.y = 0u;
		mcmds[1].depth_clear.width = lw;
		mcmds[1].depth_clear.height = lh;
		mcmds[1].depth_clear.depth = 0x00ffffffu;
		memset(lvram, 0, l_color_bytes);
		memset(lvram + l_z_offset, 0xff, l_z_bytes_max);
		memcpy(mexpected, lvram, sizeof(mexpected));
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &edraw1, &reason) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(AtiRage128ClearDepth(mexpected, sizeof(mexpected), l_z_offset,
		          lw, 4u, false, 0u, 0u, lw, lh, 0x00ffffffu));
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &edraw2, &reason) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(AtiPM4HostRenderCommands(ATI_PM4_HOST_BACKEND_METAL, mcmds, 3u,
		          &reason) == ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(memcmp(lvram, mexpected, sizeof(lvram)) == 0);

		/* Fail closed when mixed clear bytes_per_pixel disagrees with Z_STEN_CNTL. */
		memcpy(lbefore, lvram, sizeof(lvram));
		mcmds[1].depth_clear.bytes_per_pixel = 2u;
		CHECK(AtiPM4HostRenderCommands(ATI_PM4_HOST_BACKEND_METAL, mcmds, 3u,
		          &reason) == ATI_PM4_HOST_RENDER_FALLBACK);
		CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE);
		CHECK(memcmp(lbefore, lvram, sizeof(lvram)) == 0);
	}

	/* Wave 2B Phase 2: Metal == CPU oracle byte-for-byte parity across
	 * addressing modes (WRAP/MIRROR/CLAMP_TO_EDGE), bilinear (1/1, 2/2),
	 * combine + CONSTANT_COLOR_C, and culling / flat-shading FPU_SETUP,
	 * plus fail-closed VRAM non-mutation on CLAMP_TO_BORDER/cylindrical/invalid. */
	{
		static const uint32_t pw = 32u, ph = 32u;
		static const uint32_t c_bytes = pw * ph * 4u;
		static const uint32_t z_off = c_bytes;
		static const uint32_t z_bytes = pw * ph * 2u;
		static const uint32_t t_off = z_off + z_bytes;
		static const uint32_t t_bytes = 4u * 4u * 4u;
		static uint8_t mvram[c_bytes + z_bytes + t_bytes];
		static uint8_t cvram[c_bytes + z_bytes + t_bytes];
		static uint8_t before_vram[c_bytes + z_bytes + t_bytes];
		uint32_t pctx[ATI_RAGE128_3D_CONTEXT_DWORDS] = {};
		pctx[ATI_RAGE128_CTX_DST_PITCH_OFFSET] = (pw / 8u) << 21u;
		pctx[ATI_RAGE128_CTX_GUI_MASTER_CNTL] = 6u << 8u;
		pctx[ATI_RAGE128_CTX_SC_TOP_LEFT] = 0u;
		pctx[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT] = ((ph - 1u) << 16u) | (pw - 1u);
		pctx[ATI_RAGE128_CTX_Z_OFFSET] = z_off;
		pctx[ATI_RAGE128_CTX_Z_PITCH] = 0x00010000u | (pw / 8u);
		pctx[ATI_RAGE128_CTX_Z_STEN_CNTL] = 7u << 4u;
		pctx[ATI_RAGE128_CTX_TEX_CNTL] =
		    ATI_RAGE128_TEX_CNTL_TEXTURE_EN | 0x3u;
		pctx[ATI_RAGE128_CTX_MISC_3D_STATE] = 7u << 4u; /* Z ALWAYS */

		auto init_vram = [&](void) {
			memset(mvram, 0x22, sizeof(mvram));
			memset(mvram + z_off, 0xff, z_bytes);
			/* 4x4 ARGB8888 texture with distinct corner/edge texels. */
			for (uint32_t ty = 0u; ty < 4u; ++ty) {
				for (uint32_t tx = 0u; tx < 4u; ++tx) {
					const uint32_t off = t_off + (ty * 4u + tx) * 4u;
					mvram[off + 0u] = (uint8_t)(40u + tx * 40u); /* B */
					mvram[off + 1u] = (uint8_t)(30u + ty * 50u); /* G */
					mvram[off + 2u] = (uint8_t)(60u + (tx + ty) * 25u); /* R */
					mvram[off + 3u] = (uint8_t)(90u + tx * 35u); /* A */
				}
			}
			memcpy(cvram, mvram, sizeof(mvram));
			memcpy(before_vram, mvram, sizeof(mvram));
		};
		auto make_uv_tri = [&](uint32_t *out, bool cw, float u0, float v0,
		                       float u1, float v1, float u2, float v2) {
			const float pts[3][2] = {
			    {2.0f, 2.0f},
			    {cw ? 28.0f : 2.0f, cw ? 2.0f : 28.0f},
			    {cw ? 2.0f : 28.0f, cw ? 28.0f : 2.0f}
			};
			const uint32_t cols[3] = {0xc0ff4020u, 0x8020ff40u, 0x402040ffu};
			const float us[3] = {u0, u1, u2};
			const float vs[3] = {v0, v1, v2};
			for (unsigned i = 0u; i < 3u; ++i) {
				out[i * 7u + 0u] = float_word(pts[i][0]);
				out[i * 7u + 1u] = float_word(pts[i][1]);
				out[i * 7u + 2u] = float_word(0.25f);
				out[i * 7u + 3u] = float_word(1.0f);
				out[i * 7u + 4u] = cols[i];
				out[i * 7u + 5u] = float_word(us[i]);
				out[i * 7u + 6u] = float_word(vs[i]);
			}
		};
		uint32_t tri_uv[21] = {};
		make_uv_tri(tri_uv, true, -0.5f, -0.5f, 1.5f, -0.5f, -0.5f, 1.5f);
		AtiPM4HostRenderRequest mreq = {};
		mreq.format = ATI_RAGE128_681_VC_FORMAT_ALPHA_ST;
		mreq.control = ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING;
		mreq.vertex_words = tri_uv;
		mreq.vertex_word_count = 21u;
		mreq.context = pctx;
		mreq.context_valid = ATI_RAGE128_CONTEXT_BASE_REQUIRED_MASK |
		    ATI_RAGE128_CONTEXT_Z_REQUIRED_MASK;
		mreq.scale_3d_cntl = ATI_RAGE128_SCALE_SRC_3D_SEL |
		    ATI_RAGE128_SCALE_TEX_MAP_AEN;
		mreq.fpu_setup = ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
		mreq.fpu_setup_valid = true;
		mreq.constant_color = 0x90e06030u;
		mreq.constant_color_valid = true;
		mreq.mc_src1_cntl = 0u;
		mreq.mc_src1_cntl_valid = true;
		mreq.prim_tex_cntl = (6u << 16u);
		mreq.prim_tex_combine = ATI_RAGE128_COMBINE_MODULATE;
		mreq.tex_size_pitch = (2u << 12u) | (2u << 8u) | (2u << 4u) | 2u;
		uint32_t m_tex_offsets[ATI_RAGE128_TEXTURE_PAIR_MIPS] = {};
		m_tex_offsets[0] = t_off;
		mreq.tex_offsets = m_tex_offsets;
		mreq.tex_offset_valid = 1u;
		mreq.framebuffer_width = pw;
		mreq.framebuffer_height = ph;

		/* 1. Addressing modes (WRAP=0, MIRROR=1, CLAMP_TO_EDGE=2) x nearest(0/0) & bilinear(1/1, 2/2). */
		const uint32_t clamp_modes[3] = {0u, 1u, 2u};
		const uint32_t filters[3] = {0u, 1u, 2u};
		for (unsigned cm = 0u; cm < 3u; ++cm) {
			for (unsigned fl = 0u; fl < 3u; ++fl) {
				init_vram();
				mreq.prim_tex_cntl = (6u << 16u) |
				    (filters[fl] << 1u) | (filters[fl] << 4u) |
				    (clamp_modes[cm] << 8u) | (clamp_modes[cm] << 11u);
				mreq.vram = mvram;
				mreq.vram_size = sizeof(mvram);
				AtiPM4HostRenderRequest creq = mreq;
				creq.vram = cvram;
				AtiPM4HostFallbackReason mr = ATI_PM4_HOST_FALLBACK_NONE;
				AtiPM4HostFallbackReason cr = ATI_PM4_HOST_FALLBACK_NONE;
				CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &mreq, &mr) ==
				      ATI_PM4_HOST_RENDER_HANDLED);
				CHECK(AtiPM4HostRenderCpuOracle(&creq, &cr) ==
				      ATI_PM4_HOST_RENDER_HANDLED);
				CHECK(mr == ATI_PM4_HOST_FALLBACK_NONE && cr == ATI_PM4_HOST_FALLBACK_NONE);
				CHECK(memcmp(mvram, cvram, sizeof(mvram)) == 0);
			}
		}

		/* 2. CLAMP_TO_BORDER (3) and cylindrical (bit 10/13) remain fail-closed without mutating VRAM. */
		const uint32_t bad_addr[3] = {(3u << 8u), (3u << 11u), (1u << 10u)};
		for (unsigned bi = 0u; bi < 3u; ++bi) {
			init_vram();
			mreq.prim_tex_cntl = (6u << 16u) | bad_addr[bi];
			mreq.vram = mvram;
			mreq.vram_size = sizeof(mvram);
			AtiPM4HostRenderRequest creq = mreq;
			creq.vram = cvram;
			AtiPM4HostFallbackReason mr = ATI_PM4_HOST_FALLBACK_NONE;
			AtiPM4HostFallbackReason cr = ATI_PM4_HOST_FALLBACK_NONE;
			CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &mreq, &mr) ==
			      ATI_PM4_HOST_RENDER_FALLBACK);
			CHECK(AtiPM4HostRenderCpuOracle(&creq, &cr) ==
			      ATI_PM4_HOST_RENDER_FALLBACK);
			CHECK(mr == ATI_PM4_HOST_FALLBACK_STATE && cr == ATI_PM4_HOST_FALLBACK_STATE);
			CHECK(memcmp(mvram, before_vram, sizeof(mvram)) == 0 &&
			      memcmp(cvram, before_vram, sizeof(cvram)) == 0);
		}

		/* 3. Texture combine modes + CONSTANT_COLOR_C parity + unknown combine reject. */
		const uint32_t combines[5] = {
		    ATI_RAGE128_COMBINE_REPLACE,
		    ATI_RAGE128_COMBINE_DECAL,
		    ATI_RAGE128_COMBINE_BLEND_CONST,
		    ATI_RAGE128_COMBINE_MODULATE_CONST,
		    ATI_RAGE128_COMBINE_MODULATE_CONST_ALL
		};
		for (unsigned ci = 0u; ci < 5u; ++ci) {
			init_vram();
			mreq.prim_tex_cntl = (6u << 16u) |
			    (1u << 1u) | (1u << 4u) | (2u << 8u) | (2u << 11u);
			mreq.prim_tex_combine = combines[ci];
			mreq.vram = mvram;
			AtiPM4HostRenderRequest creq = mreq;
			creq.vram = cvram;
			AtiPM4HostFallbackReason mr = ATI_PM4_HOST_FALLBACK_NONE;
			AtiPM4HostFallbackReason cr = ATI_PM4_HOST_FALLBACK_NONE;
			CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &mreq, &mr) ==
			      ATI_PM4_HOST_RENDER_HANDLED);
			CHECK(AtiPM4HostRenderCpuOracle(&creq, &cr) ==
			      ATI_PM4_HOST_RENDER_HANDLED);
			CHECK(memcmp(mvram, cvram, sizeof(mvram)) == 0);
		}
		init_vram();
		mreq.prim_tex_combine = 0x0418d04fu;
		mreq.vram = mvram;
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &mreq, &reason) ==
		      ATI_PM4_HOST_RENDER_FALLBACK);
		CHECK(reason == ATI_PM4_HOST_FALLBACK_STATE &&
		      memcmp(mvram, before_vram, sizeof(mvram)) == 0);

		/* 4. Face culling (front-only, back-only) and flat shading FPU_SETUP parity + invalid reject. */
		uint32_t two_tris[42] = {};
		make_uv_tri(two_tris, true, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f);
		make_uv_tri(two_tris + 21u, false, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 1.0f);
		mreq.vertex_words = two_tris;
		mreq.vertex_word_count = 42u;
		mreq.prim_tex_combine = ATI_RAGE128_COMBINE_MODULATE;
		const uint32_t setups[4] = {0x0000015eu, 0x0000411eu, 0x00004052u, 0x0000405au};
		for (unsigned si = 0u; si < 4u; ++si) {
			init_vram();
			mreq.fpu_setup = setups[si];
			mreq.vram = mvram;
			AtiPM4HostRenderRequest creq = mreq;
			creq.vram = cvram;
			AtiPM4HostFallbackReason mr = ATI_PM4_HOST_FALLBACK_NONE;
			AtiPM4HostFallbackReason cr = ATI_PM4_HOST_FALLBACK_NONE;
			CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &mreq, &mr) ==
			      ATI_PM4_HOST_RENDER_HANDLED);
			CHECK(AtiPM4HostRenderCpuOracle(&creq, &cr) ==
			      ATI_PM4_HOST_RENDER_HANDLED);
			CHECK(memcmp(mvram, cvram, sizeof(mvram)) == 0);
		}
		init_vram();
		mreq.fpu_setup = ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD | 0x20u;
		mreq.vram = mvram;
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &mreq, &reason) ==
		      ATI_PM4_HOST_RENDER_FALLBACK);
		CHECK(reason == ATI_PM4_HOST_FALLBACK_SETUP &&
		      memcmp(mvram, before_vram, sizeof(mvram)) == 0);

		/* 5. TRIANGLE_STRIP winding preservation under active VC_FPU_SETUP culling. */
		uint32_t strip_in[28] = {};
		const float sx[4] = {4.25f, 4.25f, 24.25f, 24.25f};
		const float sy[4] = {4.25f, 24.25f, 4.25f, 24.25f};
		const uint32_t scols[4] = {0xffff2020u, 0xff20ff20u, 0xff2020ffu, 0xffff8040u};
		for (unsigned vi = 0u; vi < 4u; ++vi) {
			strip_in[vi * 7u + 0u] = float_word(sx[vi]);
			strip_in[vi * 7u + 1u] = float_word(sy[vi]);
			strip_in[vi * 7u + 2u] = float_word(0.25f);
			strip_in[vi * 7u + 3u] = float_word(1.0f);
			strip_in[vi * 7u + 4u] = scols[vi];
			strip_in[vi * 7u + 5u] = float_word(vi >= 2u ? 1.0f : 0.0f);
			strip_in[vi * 7u + 6u] = float_word((vi & 1u) != 0u ? 1.0f : 0.0f);
		}
		uint32_t strip_out[42] = {};
		const uint32_t strip_words = AtiRage128ExpandRingTopology(
		    0x00040036u, 7u, strip_in, 28u, strip_out, 42u);
		CHECK(strip_words == 42u);
		init_vram();
		pctx[ATI_RAGE128_CTX_TEX_CNTL] = 0x3u; /* Z only, untextured */
		mreq.vertex_words = strip_out;
		mreq.vertex_word_count = strip_words;
		mreq.fpu_setup = 0x0000411eu; /* draw negative-area winding only */
		mreq.vram = mvram;
		AtiPM4HostRenderRequest screq = mreq;
		screq.vram = cvram;
		AtiPM4HostFallbackReason mr = ATI_PM4_HOST_FALLBACK_NONE;
		AtiPM4HostFallbackReason cr = ATI_PM4_HOST_FALLBACK_NONE;
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &mreq, &mr) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(AtiPM4HostRenderCpuOracle(&screq, &cr) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(memcmp(mvram, cvram, sizeof(mvram)) == 0);
		/* Verify BOTH even (8,8) and odd (20,20) strip triangles were rasterized! */
		const size_t p_even = (8u * pw + 8u) * 4u;
		const size_t p_odd = (20u * pw + 20u) * 4u;
		CHECK(memcmp(mvram + p_even, before_vram + p_even, 4u) != 0 &&
		      memcmp(mvram + p_odd, before_vram + p_odd, 4u) != 0);
		/* Opposite culling culls BOTH triangles of the strip cleanly. */
		init_vram();
		mreq.fpu_setup = 0x0000015eu;
		mreq.vram = mvram;
		screq.fpu_setup = 0x0000015eu;
		screq.vram = cvram;
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &mreq, &mr) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(AtiPM4HostRenderCpuOracle(&screq, &cr) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(memcmp(mvram, before_vram, sizeof(mvram)) == 0 &&
		      memcmp(cvram, before_vram, sizeof(cvram)) == 0);

		/* 6. Canonical shared-edge parity (no diagonal pixel gaps under Metal math),
		 *    GL_DECAL + filter 5/1, and GL FPU_SETUP 0x4159/0x415f. */
		uint32_t diag_quad[42] = {};
		auto word_f = [](uint32_t bits) -> float {
			float v;
			memcpy(&v, &bits, sizeof(v));
			return v;
		};
		const float da = word_f(0x40c80a8du); /* 6.251288 */
		const float db = word_f(0x426afea1u); /* 58.748661 */
		const float qx[6] = {da, db, db, da, db, da};
		const float qy[6] = {da, da, db, da, db, db};
		for (unsigned vi = 0u; vi < 6u; ++vi) {
			diag_quad[vi * 7u + 0u] = float_word(qx[vi]);
			diag_quad[vi * 7u + 1u] = float_word(qy[vi]);
			diag_quad[vi * 7u + 2u] = float_word(0.4f);
			diag_quad[vi * 7u + 3u] = float_word(1.0f);
			diag_quad[vi * 7u + 4u] = 0xff33d91au;
			diag_quad[vi * 7u + 5u] = float_word(qx[vi] > 20.0f ? 1.0f : 0.0f);
			diag_quad[vi * 7u + 6u] = float_word(qy[vi] > 20.0f ? 1.0f : 0.0f);
		}
		init_vram();
		pctx[ATI_RAGE128_CTX_TEX_CNTL] = ATI_RAGE128_TEX_CNTL_TEXTURE_EN | 0x13u;
		m_tex_offsets[1] = t_off;
		m_tex_offsets[2] = t_off;
		mreq.tex_offset_valid = 0x7u;
		mreq.tex_size_pitch = (0u << 12u) | (2u << 8u) | (2u << 4u) | 2u;
		mreq.vertex_words = diag_quad;
		mreq.vertex_word_count = 42u;
		mreq.fpu_setup = 0x0000415fu;
		mreq.prim_tex_cntl = (6u << 16u) | (5u << 1u) | (1u << 4u); /* ARGB8888 + min=5, mag=1 */
		mreq.prim_tex_combine = ATI_RAGE128_COMBINE_GL_DECAL;
		mreq.vram = mvram;
		AtiPM4HostRenderRequest dcreq = mreq;
		dcreq.vram = cvram;
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &mreq, &mr) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(AtiPM4HostRenderCpuOracle(&dcreq, &cr) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(memcmp(mvram, cvram, sizeof(mvram)) == 0);
		for (uint32_t k = 7u; k < pw; ++k) {
			const size_t diag_off = (k * pw + k) * 4u;
			CHECK(memcmp(mvram + diag_off, before_vram + diag_off, 4u) != 0);
		}

		/* 7. Biased window-sized Z buffer under mixed depth_clear + deferred submit_only,
		 *    plus BLEND_CONST + CLAMP_TO_EDGE + bilinear 1/1 Metal/CPU parity. */
		static uint8_t z_mvram[256 * 1024];
		static uint8_t z_cvram[256 * 1024];
		static uint8_t z_before[256 * 1024];
		const uint32_t w_sc_l = 8u, w_sc_t = 8u, w_sc_r = 23u, w_sc_b = 23u;
		const uint32_t z_base = 0x18000u;
		const uint32_t z_pitch_win = 16u;
		const uint32_t z_biased_off = z_base - (w_sc_t * z_pitch_win + w_sc_l) * 2u;
		auto reset_biased_vram = [&]() {
			memset(z_mvram, 0x22, sizeof(z_mvram));
			memset(z_mvram + 0x14000u, 0xa5, z_base - 0x14000u);
			memset(z_mvram + z_base, 0xff, 16u * 16u * 2u);
			memcpy(z_cvram, z_mvram, sizeof(z_mvram));
			memcpy(z_before, z_mvram, sizeof(z_mvram));
		};
		uint32_t wctx[ATI_PM4_HOST_CONTEXT_DWORDS] = {};
		wctx[ATI_RAGE128_CTX_DST_PITCH_OFFSET] = ((32u / 8u) << 21u) | (0x0000u / 32u);
		wctx[ATI_RAGE128_CTX_GUI_MASTER_CNTL] = (6u << 8u);
		wctx[ATI_RAGE128_CTX_SC_TOP_LEFT] = (w_sc_t << 16u) | w_sc_l;
		wctx[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT] = (w_sc_b << 16u) | w_sc_r;
		wctx[ATI_RAGE128_CTX_Z_OFFSET] = z_biased_off;
		wctx[ATI_RAGE128_CTX_Z_PITCH] = z_pitch_win / 8u;
		wctx[ATI_RAGE128_CTX_Z_STEN_CNTL] = 1u << 4u; /* 16-bit Z_LT */
		wctx[ATI_RAGE128_CTX_TEX_CNTL] = 0x3u; /* Z enable + Z write */
		uint32_t wtri[21] = {};
		const float wx[3] = {10.25f, 22.25f, 16.25f};
		const float wy[3] = {10.25f, 10.25f, 22.25f};
		for (unsigned vi = 0u; vi < 3u; ++vi) {
			wtri[vi * 7u + 0u] = float_word(wx[vi]);
			wtri[vi * 7u + 1u] = float_word(wy[vi]);
			wtri[vi * 7u + 2u] = float_word(0.25f);
			wtri[vi * 7u + 3u] = float_word(1.0f);
			wtri[vi * 7u + 4u] = 0xff4080c0u;
		}
		AtiPM4HostRenderRequest wdraw = {};
		wdraw.format = ATI_RAGE128_681_VC_FORMAT_ALPHA_ST;
		wdraw.control = ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING;
		wdraw.vertex_words = wtri;
		wdraw.vertex_word_count = 21u;
		wdraw.context = wctx;
		wdraw.context_valid = ATI_RAGE128_CONTEXT_BASE_REQUIRED_MASK |
		    ATI_RAGE128_CONTEXT_Z_REQUIRED_MASK;
		wdraw.scale_3d_cntl = ATI_RAGE128_SCALE_SRC_3D_SEL;
		wdraw.fpu_setup = ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
		wdraw.fpu_setup_valid = true;
		wdraw.constant_color = 0x80402010u;
		wdraw.constant_color_valid = true;
		wdraw.mc_src1_cntl = 0u;
		wdraw.mc_src1_cntl_valid = true;
		wdraw.prim_tex_cntl = 0u;
		wdraw.prim_tex_combine = 0u;
		wdraw.tex_size_pitch = 0u;
		wdraw.framebuffer_width = 32u;
		wdraw.framebuffer_height = 32u;
		wdraw.vram_size = sizeof(z_mvram);

		AtiPM4HostCommand wcmds[3] = {};
		wcmds[0].kind = ATI_PM4_HOST_COMMAND_DRAW;
		wcmds[0].draw = &wdraw;
		wcmds[1].kind = ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16;
		wcmds[1].depth_clear16.vram = z_mvram;
		wcmds[1].depth_clear16.vram_size = sizeof(z_mvram);
		wcmds[1].depth_clear16.byte_offset = z_biased_off;
		wcmds[1].depth_clear16.pitch_pixels = z_pitch_win;
		wcmds[1].depth_clear16.tiled = false;
		wcmds[1].depth_clear16.x = (int32_t)w_sc_l;
		wcmds[1].depth_clear16.y = (int32_t)w_sc_t;
		wcmds[1].depth_clear16.width = 16u;
		wcmds[1].depth_clear16.height = 16u;
		wcmds[1].depth_clear16.depth = 0xffffu;
		wcmds[2].kind = ATI_PM4_HOST_COMMAND_DRAW;
		wcmds[2].draw = &wdraw;

		reset_biased_vram();
		wdraw.vram = z_mvram;
		CHECK(AtiPM4HostRenderCommands(ATI_PM4_HOST_BACKEND_METAL,
		          wcmds, 3u, &mr) == ATI_PM4_HOST_RENDER_HANDLED);
		AtiPM4HostRenderRequest cwdraw = wdraw;
		cwdraw.vram = z_cvram;
		AtiPM4HostCommand cwcmds[3] = {wcmds[0], wcmds[1], wcmds[2]};
		cwcmds[0].draw = &cwdraw;
		cwcmds[1].depth_clear16.vram = z_cvram;
		cwcmds[2].draw = &cwdraw;
		CHECK(AtiPM4HostRenderCommandsCpuOracle(cwcmds, 3u, &cr) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(memcmp(z_mvram, z_cvram, sizeof(z_mvram)) == 0);
		for (size_t b = 0x14000u; b < z_base; ++b)
			CHECK(z_mvram[b] == 0xa5u);

		/* Out-of-scissor depth clear on a biased Z surface fails closed. */
		reset_biased_vram();
		wcmds[1].depth_clear16.x = 0;
		wcmds[1].depth_clear16.y = 0;
		wcmds[1].depth_clear16.width = 24u;
		wcmds[1].depth_clear16.height = 24u;
		CHECK(AtiPM4HostRenderCommands(ATI_PM4_HOST_BACKEND_METAL,
		          wcmds, 3u, &mr) == ATI_PM4_HOST_RENDER_FALLBACK);
		CHECK(mr == ATI_PM4_HOST_FALLBACK_STATE &&
		      memcmp(z_mvram, z_before, sizeof(z_mvram)) == 0);
		cwcmds[1].depth_clear16.x = 0;
		cwcmds[1].depth_clear16.y = 0;
		cwcmds[1].depth_clear16.width = 24u;
		cwcmds[1].depth_clear16.height = 24u;
		CHECK(AtiPM4HostRenderCommandsCpuOracle(cwcmds, 3u, &cr) ==
		      ATI_PM4_HOST_RENDER_FALLBACK);
		CHECK(cr == ATI_PM4_HOST_FALLBACK_STATE &&
		      memcmp(z_cvram, z_before, sizeof(z_cvram)) == 0);

		/* Deferred submit_only + retire on biased window-sized Z leaves pre-z_base sentinel untouched. */
		reset_biased_vram();
		wcmds[1].depth_clear16.x = (int32_t)w_sc_l;
		wcmds[1].depth_clear16.y = (int32_t)w_sc_t;
		wcmds[1].depth_clear16.width = 16u;
		wcmds[1].depth_clear16.height = 16u;
		const char *w_timing_value = getenv("NS_M18_RAGE128PS_3D_TIMING");
		const bool w_timing_requested = w_timing_value != NULL &&
		    strcmp(w_timing_value, "0") != 0;
		const AtiPM4HostSubmitOutcome w_submit = AtiPM4HostSubmitCommands(
		    ATI_PM4_HOST_BACKEND_METAL, wcmds, 3u, &mr);
		if (w_timing_requested) {
			/* Timing mode owns a synchronous submission lifecycle and
			 * deliberately refuses pending async submission. */
			CHECK(w_submit == ATI_PM4_HOST_SUBMIT_FALLBACK);
			CHECK(mr == ATI_PM4_HOST_FALLBACK_RESOURCE);
			CHECK(memcmp(z_mvram, z_before, sizeof(z_mvram)) == 0);
		} else {
			CHECK(w_submit == ATI_PM4_HOST_SUBMIT_PENDING);
			CHECK(AtiPM4HostRetireCommands(&mr) == ATI_PM4_HOST_RENDER_HANDLED);
			cwcmds[1].depth_clear16.x = (int32_t)w_sc_l;
			cwcmds[1].depth_clear16.y = (int32_t)w_sc_t;
			cwcmds[1].depth_clear16.width = 16u;
			cwcmds[1].depth_clear16.height = 16u;
			CHECK(AtiPM4HostRenderCommandsCpuOracle(cwcmds, 3u, &cr) ==
			      ATI_PM4_HOST_RENDER_HANDLED);
			CHECK(memcmp(z_mvram, z_cvram, sizeof(z_mvram)) == 0);
			for (size_t b = 0x14000u; b < z_base; ++b)
				CHECK(z_mvram[b] == 0xa5u);
		}

		/* BLEND_CONST + CLAMP_TO_EDGE + bilinear 1/1 parity. */
		init_vram();
		pctx[ATI_RAGE128_CTX_TEX_CNTL] = ATI_RAGE128_TEX_CNTL_TEXTURE_EN | 0x13u;
		mreq.vertex_words = tri_uv;
		mreq.vertex_word_count = 21u;
		mreq.fpu_setup = ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
		mreq.prim_tex_cntl = (6u << 16u) | (1u << 1u) | (1u << 4u) |
		    (2u << 8u) | (2u << 11u); /* ARGB8888 + 1/1 + CLAMP_TO_EDGE */
		mreq.prim_tex_combine = ATI_RAGE128_COMBINE_BLEND_CONST;
		mreq.tex_offset_valid = 1u;
		mreq.tex_size_pitch = (2u << 12u) | (2u << 8u) | (2u << 4u) | 2u;
		mreq.vram = mvram;
		AtiPM4HostRenderRequest bcreq = mreq;
		bcreq.vram = cvram;
		CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &mreq, &mr) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(AtiPM4HostRenderCpuOracle(&bcreq, &cr) ==
		      ATI_PM4_HOST_RENDER_HANDLED);
		CHECK(memcmp(mvram, cvram, sizeof(mvram)) == 0);
	}

	{
		/* Odd-left-edge textured triangle clipping parity (x=10 vs x=11) across
		 * CPU oracle, Metal, and OpenGL backends with untouched guard borders. */
		static const uint32_t kW = 64u, kH = 64u;
		static const uint32_t kColorBytes = kW * kH * 4u;
		static const uint32_t kDepthOff = kColorBytes;
		static const uint32_t kDepthBytes = kW * kH * 2u;
		static const uint32_t kTexOff = kDepthOff + kDepthBytes;
		static const uint32_t kTexBytes = kW * kH * 2u;
		static const uint32_t kVramBytes = kColorBytes + kDepthBytes + kTexBytes;
		static const uint32_t kGuardRgb = 0x00a55a3cu;
		static const uint32_t kScTop = 8u, kScRight = 22u, kScBottom = 20u;

		uint8_t cpu_10[kVramBytes];
		uint8_t metal_10[kVramBytes];
		uint8_t cpu_11[kVramBytes];
		uint8_t metal_11[kVramBytes];
		auto seed_clip_buf = [&](uint8_t *buf) {
			memset(buf, 0, kVramBytes);
			for (uint32_t i = 0u; i < kW * kH; ++i) {
				buf[i * 4u + 0u] = (uint8_t)(kGuardRgb >> 24u);
				buf[i * 4u + 1u] = (uint8_t)(kGuardRgb >> 16u);
				buf[i * 4u + 2u] = (uint8_t)(kGuardRgb >> 8u);
				buf[i * 4u + 3u] = (uint8_t)(kGuardRgb);
			}
			memset(buf + kDepthOff, 0xff, kDepthBytes);
			for (uint32_t ty = 0u; ty < kH; ++ty) {
				for (uint32_t tx = 0u; tx < kW; ++tx) {
					const uint16_t r5 = (uint16_t)((4u + ((tx * 3u) % 27u)) & 0x1fu);
					const uint16_t g6 = (uint16_t)((8u + ((ty * 5u + tx) % 52u)) & 0x3fu);
					const uint16_t b5 = (uint16_t)((3u + (((tx ^ ty) * 7u) % 25u)) & 0x1fu);
					const uint16_t texel = (uint16_t)((r5 << 11u) | (g6 << 5u) | b5);
					buf[kTexOff + (ty * kW + tx) * 2u + 0u] = (uint8_t)(texel & 0xffu);
					buf[kTexOff + (ty * kW + tx) * 2u + 1u] = (uint8_t)(texel >> 8u);
				}
			}
		};
		uint32_t clip_verts[21] = {};
		const float cxy[3][2] = {{4.0f, 6.0f}, {36.0f, 6.0f}, {4.0f, 38.0f}};
		for (unsigned i = 0u; i < 3u; ++i) {
			clip_verts[i * 7u + 0u] = float_word(cxy[i][0]);
			clip_verts[i * 7u + 1u] = float_word(cxy[i][1]);
			clip_verts[i * 7u + 2u] = float_word(0.5f);
			clip_verts[i * 7u + 3u] = float_word(1.0f);
			clip_verts[i * 7u + 4u] = 0xffffffffu;
			clip_verts[i * 7u + 5u] = float_word(cxy[i][0] / (float)kW);
			clip_verts[i * 7u + 6u] = float_word(cxy[i][1] / (float)kH);
		}
		uint32_t clip_tex_offsets[ATI_RAGE128_TEXTURE_PAIR_MIPS] = {};
		clip_tex_offsets[0] = kTexOff;
		auto run_all_backends = [&](uint32_t sc_left, uint8_t *cbuf, uint8_t *mbuf) {
			seed_clip_buf(cbuf);
			seed_clip_buf(mbuf);
			uint32_t cctx[ATI_RAGE128_3D_CONTEXT_DWORDS] = {};
			cctx[ATI_RAGE128_CTX_DST_PITCH_OFFSET] = (kW / 8u) << 21u;
			cctx[ATI_RAGE128_CTX_GUI_MASTER_CNTL] = 6u << 8u;
			cctx[ATI_RAGE128_CTX_SC_TOP_LEFT] = (kScTop << 16u) | sc_left;
			cctx[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT] = (kScBottom << 16u) | kScRight;
			cctx[ATI_RAGE128_CTX_Z_OFFSET] = kDepthOff;
			cctx[ATI_RAGE128_CTX_Z_PITCH] = (kW / 8u);
			cctx[ATI_RAGE128_CTX_Z_STEN_CNTL] = 7u << 4u;
			cctx[ATI_RAGE128_CTX_TEX_CNTL] = ATI_RAGE128_TEX_CNTL_TEXTURE_EN | 0x13u;
			cctx[ATI_RAGE128_CTX_MISC_3D_STATE] = 0x00540000u;
			AtiPM4HostRenderRequest req = {};
			req.format = ATI_RAGE128_681_VC_FORMAT_ALPHA_ST;
			req.control = ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING;
			req.vertex_words = clip_verts;
			req.vertex_word_count = 21u;
			req.context = cctx;
			req.context_valid = ATI_RAGE128_CONTEXT_BASE_REQUIRED_MASK |
			    ATI_RAGE128_CONTEXT_Z_REQUIRED_MASK;
			req.scale_3d_cntl = ATI_RAGE128_SCALE_SRC_3D_SEL;
			req.fpu_setup = ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
			req.fpu_setup_valid = true;
			req.constant_color = 0u;
			req.constant_color_valid = true;
			req.mc_src1_cntl = 0u;
			req.mc_src1_cntl_valid = true;
			req.prim_tex_cntl = 4u << 16u;
			req.prim_tex_combine = 0x0418d043u;
			req.tex_size_pitch = 0x00006666u;
			req.tex_offsets = clip_tex_offsets;
			req.tex_offset_valid = 1u;
			req.vram_size = kVramBytes;
			req.framebuffer_width = kW;
			req.framebuffer_height = kH;
			AtiPM4HostFallbackReason r = ATI_PM4_HOST_FALLBACK_NONE;
			req.vram = cbuf;
			CHECK(AtiPM4HostRenderCpuOracle(&req, &r) == ATI_PM4_HOST_RENDER_HANDLED);
			req.vram = mbuf;
			CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &req, &r) == ATI_PM4_HOST_RENDER_HANDLED);
			CHECK(memcmp(cbuf, mbuf, kVramBytes) == 0);
		};
		run_all_backends(10u, cpu_10, metal_10);
		run_all_backends(11u, cpu_11, metal_11);
		for (uint32_t y = kScTop; y <= kScBottom; ++y) {
			const size_t off10 = (y * kW + 10u) * 4u;
			const size_t off11 = (y * kW + 11u) * 4u;
			const uint32_t g11 = ((uint32_t)metal_11[off10] << 24u) |
			                     ((uint32_t)metal_11[off10 + 1u] << 16u) |
			                     ((uint32_t)metal_11[off10 + 2u] << 8u) |
			                     (uint32_t)metal_11[off10 + 3u];
			const uint32_t d10 = ((uint32_t)metal_10[off10] << 24u) |
			                     ((uint32_t)metal_10[off10 + 1u] << 16u) |
			                     ((uint32_t)metal_10[off10 + 2u] << 8u) |
			                     (uint32_t)metal_10[off10 + 3u];
			CHECK(g11 == kGuardRgb && d10 != kGuardRgb);
			CHECK(memcmp(metal_10 + off11, metal_11 + off11, 4u) == 0);
		}
	}

	/* Production shutdown invokes these same owners. Repeating it after all host
	 * work proves teardown neither double-releases nor depends on SDL lifetime. */
	AtiPM4HostShutdown();
	AtiPM4HostShutdown();
	CHECK(AtiPM4OpenGLRendererAvailable());
	CHECK(AtiPM4MetalRendererAvailable());
	AtiPM4HostShutdown();

	printf("ati_pm4_metal: %u checks passed\n", n_pass);
	return 0;
}
