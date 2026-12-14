#include "ati_pm4_host_renderer.h"
#include "dev_ati_rage128_probe.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned n_pass;
#define CHECK(condition) do { assert(condition); ++n_pass; } while (0)

int main(void)
{
	bool valid = false;
	CHECK(AtiPM4HostBackendParse(NULL, &valid) == ATI_PM4_HOST_BACKEND_CPU);
	CHECK(valid);
	CHECK(AtiPM4HostBackendParse("", &valid) == ATI_PM4_HOST_BACKEND_CPU);
	CHECK(valid);
	CHECK(AtiPM4HostBackendParse("cpu", &valid) == ATI_PM4_HOST_BACKEND_CPU);
	CHECK(valid);
	CHECK(AtiPM4HostBackendParse("auto", &valid) == ATI_PM4_HOST_BACKEND_AUTO);
	CHECK(valid);
	CHECK(AtiPM4HostBackendParse("metal", &valid) == ATI_PM4_HOST_BACKEND_METAL);
	CHECK(valid);
	CHECK(AtiPM4HostBackendParse("opengl", &valid) == ATI_PM4_HOST_BACKEND_OPENGL);
	CHECK(valid);
	CHECK(AtiPM4HostBackendParse("gl", &valid) == ATI_PM4_HOST_BACKEND_OPENGL);
	CHECK(valid);
	CHECK(AtiPM4HostBackendParse("Metal", &valid) == ATI_PM4_HOST_BACKEND_CPU);
	CHECK(!valid);
	CHECK(strcmp(AtiPM4HostBackendName(ATI_PM4_HOST_BACKEND_OPENGL), "opengl") == 0);
	CHECK(strcmp(AtiPM4HostPlatformName(ATI_PM4_HOST_BACKEND_AUTO), "none") == 0);
	CHECK(strcmp(AtiPM4HostPlatformName(ATI_PM4_HOST_BACKEND_OPENGL), "none") == 0);
	CHECK(!AtiPM4HostBackendAvailable(ATI_PM4_HOST_BACKEND_AUTO));
	CHECK(!AtiPM4HostBackendAvailable(ATI_PM4_HOST_BACKEND_METAL));
	CHECK(!AtiPM4HostBackendAvailable(ATI_PM4_HOST_BACKEND_OPENGL));
	CHECK(AtiPM4HostBackendAvailable(ATI_PM4_HOST_BACKEND_CPU));
	CHECK(AtiPM4HostBackendDefault() == ATI_PM4_HOST_BACKEND_CPU);
	CHECK(AtiPM4HostBackendResolve(ATI_PM4_HOST_BACKEND_AUTO) ==
	      ATI_PM4_HOST_BACKEND_CPU);
	CHECK(AtiPM4HostBackendResolve(ATI_PM4_HOST_BACKEND_METAL) ==
	      ATI_PM4_HOST_BACKEND_CPU);
	CHECK(AtiPM4HostBackendResolve(ATI_PM4_HOST_BACKEND_OPENGL) ==
	      ATI_PM4_HOST_BACKEND_CPU);
	CHECK(AtiPM4HostReset(ATI_PM4_HOST_BACKEND_CPU));
	CHECK(AtiPM4HostReset(ATI_PM4_HOST_BACKEND_AUTO));
	CHECK(AtiPM4HostReset(ATI_PM4_HOST_BACKEND_OPENGL));
	AtiPM4HostShutdown();
	CHECK(!AtiPM4HostDeferredQueueEnabled(ATI_PM4_HOST_BACKEND_CPU, NULL));
	CHECK(!AtiPM4HostDeferredQueueEnabled(ATI_PM4_HOST_BACKEND_AUTO, NULL));
	CHECK(!AtiPM4HostDeferredQueueEnabled(ATI_PM4_HOST_BACKEND_METAL, "1"));
	CHECK(!AtiPM4HostDeferredQueueEnabled(ATI_PM4_HOST_BACKEND_OPENGL, "1"));
	CHECK(strcmp(AtiPM4HostFallbackReasonName(ATI_PM4_HOST_FALLBACK_FORMAT),
	             "format") == 0);
	CHECK(strcmp(AtiPM4HostFallbackReasonName(ATI_PM4_HOST_FALLBACK_SETUP),
	             "setup") == 0);
	CHECK(AtiRage128Scale3DStateSupported(ATI_RAGE128_SCALE_SRC_3D_SEL));
	CHECK(AtiRage128Scale3DStateSupported(ATI_RAGE128_SCALE_SRC_3D_SEL |
	      ATI_RAGE128_SCALE_TEX_MAP_AEN));
	CHECK(!AtiRage128Scale3DStateSupported(0u));
	CHECK(AtiRage128ApplyTextureAlphaState(
	          ATI_RAGE128_SCALE_SRC_3D_SEL, 0x12345678u) == 0xff345678u);
	CHECK(AtiRage128ApplyTextureAlphaState(
	          ATI_RAGE128_SCALE_SRC_3D_SEL | ATI_RAGE128_SCALE_TEX_MAP_AEN,
	          0x12345678u) == 0x12345678u);

	AtiPM4HostRenderRequest request = {};
	request.scale_3d_cntl = ATI_RAGE128_SCALE_SRC_3D_SEL;
	request.fpu_setup = ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
	request.fpu_setup_valid = true;
	request.constant_color = 0x36363222u;
	request.constant_color_valid = true;
	request.mc_src1_cntl = 0u;
	request.mc_src1_cntl_valid = true;
	uint32_t context[ATI_RAGE128_3D_CONTEXT_DWORDS] = {};
	request.context = context;
	request.prim_tex_cntl = 1u << 14u;
	CHECK(AtiPM4HostUnsupportedStateMask(&request) == 0u);
	context[ATI_RAGE128_CTX_TEX_CNTL] = 0x00000213u;
	request.prim_tex_cntl = 0u;
	CHECK(AtiPM4HostUnsupportedStateMask(&request) ==
	      (ATI_PM4_HOST_STATE_DEPTH | ATI_PM4_HOST_STATE_TEXTURE |
	       ATI_PM4_HOST_STATE_BLEND | ATI_PM4_HOST_STATE_PERSPECTIVE));
	AtiPM4HostFallbackReason reason = ATI_PM4_HOST_FALLBACK_NONE;
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_CPU, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_BACKEND);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_AUTO, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_UNAVAILABLE);
	AtiPM4HostCommand commands[2] = {};
	commands[0].kind = ATI_PM4_HOST_COMMAND_DRAW;
	commands[0].draw = &request;
	commands[1].kind = ATI_PM4_HOST_COMMAND_DEPTH_CLEAR16;
	CHECK(AtiPM4HostRenderCommands(
	          ATI_PM4_HOST_BACKEND_AUTO, commands, 2u, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_UNAVAILABLE);
	commands[1].kind = ATI_PM4_HOST_COMMAND_DEPTH_CLEAR;
	CHECK(AtiPM4HostRenderCommands(
	          ATI_PM4_HOST_BACKEND_AUTO, commands, 2u, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_UNAVAILABLE);
	CHECK(AtiPM4HostAppendCommands(
	          ATI_PM4_HOST_BACKEND_AUTO, commands, 2u, &reason) ==
	      ATI_PM4_HOST_SUBMIT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_UNAVAILABLE);
	CHECK(AtiPM4HostSubmitCommands(
	          ATI_PM4_HOST_BACKEND_AUTO, commands, 2u, &reason) ==
	      ATI_PM4_HOST_SUBMIT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_UNAVAILABLE);
	CHECK(AtiPM4HostRetireCommands(&reason) == ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_UNAVAILABLE);
	commands[1].kind = (AtiPM4HostCommandKind)99;
	CHECK(AtiPM4HostRenderCommands(
	          ATI_PM4_HOST_BACKEND_AUTO, commands, 2u, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_INPUT);
	CHECK(AtiPM4HostAppendCommands(
	          ATI_PM4_HOST_BACKEND_AUTO, commands, 2u, &reason) ==
	      ATI_PM4_HOST_SUBMIT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_INPUT);
	CHECK(AtiPM4HostSubmitCommands(
	          ATI_PM4_HOST_BACKEND_AUTO, commands, 2u, &reason) ==
	      ATI_PM4_HOST_SUBMIT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_INPUT);
	const AtiPM4HostRenderRequest *batch[2] = {&request, &request};
	CHECK(AtiPM4HostRenderBatch(ATI_PM4_HOST_BACKEND_AUTO, batch, 2u, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_UNAVAILABLE);
	CHECK(AtiPM4HostRenderBatch(ATI_PM4_HOST_BACKEND_AUTO, batch, 1u, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_INPUT);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_UNAVAILABLE);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_OPENGL, &request, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_UNAVAILABLE);
	CHECK(AtiPM4HostRender(ATI_PM4_HOST_BACKEND_METAL, NULL, &reason) ==
	      ATI_PM4_HOST_RENDER_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_INPUT);
	CHECK(AtiPM4HostPreflight(ATI_PM4_HOST_BACKEND_CPU, &request, &reason) ==
	      ATI_PM4_HOST_PREFLIGHT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_BACKEND);
	CHECK(AtiPM4HostPreflight(ATI_PM4_HOST_BACKEND_AUTO, &request, &reason) ==
	      ATI_PM4_HOST_PREFLIGHT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_UNAVAILABLE);
	CHECK(AtiPM4HostPreflight(ATI_PM4_HOST_BACKEND_METAL, NULL, &reason) ==
	      ATI_PM4_HOST_PREFLIGHT_FALLBACK);
	CHECK(reason == ATI_PM4_HOST_FALLBACK_INPUT);

	/* Deferred execution may retain descriptors but not borrowed callback
	 * arrays. Mutate every source after assignment and require the owned view to
	 * keep the original state while sharing only the emulator-owned VRAM. */
	uint32_t vertices[3] = {0x11111111u, 0x22222222u, 0x33333333u};
	uint32_t offsets[ATI_RAGE128_TEXTURE_PAIR_MIPS] = {};
	uint8_t vram[16] = {};
	for (unsigned i = 0u; i < ATI_RAGE128_3D_CONTEXT_DWORDS; ++i)
		context[i] = 0x1000u + i;
	for (unsigned i = 0u; i < ATI_RAGE128_TEXTURE_PAIR_MIPS; ++i)
		offsets[i] = 0x2000u + i;
	request.format = 0x85u;
	request.control = 0x00030034u;
	request.vertex_words = vertices;
	request.vertex_word_count = 3u;
	request.context = context;
	request.context_valid = 0x0fffu;
	request.prim_tex_cntl = 0x01030080u;
	request.prim_tex_combine = 0x0418d043u;
	request.tex_size_pitch = 0x00004155u;
	request.tex_offsets = offsets;
	request.tex_offset_valid = 0x0007u;
	request.vram = vram;
	request.vram_size = sizeof(vram);
	request.framebuffer_width = 640u;
	request.framebuffer_height = 480u;
	AtiPM4HostOwnedRenderRequest owned = {};
	CHECK(owned.Assign(&request));
	memset(vertices, 0xff, sizeof(vertices));
	memset(context, 0xff, sizeof(context));
	memset(offsets, 0xff, sizeof(offsets));
	AtiPM4HostRenderRequest view = owned.View();
	CHECK(view.format == 0x85u && view.control == 0x00030034u);
	CHECK(view.vertex_word_count == 3u &&
	      view.vertex_words[0] == 0x11111111u &&
	      view.vertex_words[2] == 0x33333333u);
	CHECK(view.context_valid == 0x0fffu && view.context[0] == 0x1000u &&
	      view.context[ATI_RAGE128_3D_CONTEXT_DWORDS - 1u] ==
	          0x1000u + ATI_RAGE128_3D_CONTEXT_DWORDS - 1u);
	CHECK(view.scale_3d_cntl == ATI_RAGE128_SCALE_SRC_3D_SEL);
	CHECK(view.fpu_setup_valid &&
	      view.fpu_setup == ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD);
	CHECK(view.constant_color_valid && view.constant_color == 0x36363222u);
	CHECK(view.mc_src1_cntl_valid && view.mc_src1_cntl == 0u);
	CHECK(view.prim_tex_cntl == 0x01030080u &&
	      view.prim_tex_combine == 0x0418d043u &&
	      view.tex_size_pitch == 0x00004155u);
	CHECK(view.tex_offset_valid == 0x0007u && view.tex_offsets[0] == 0x2000u &&
	      view.tex_offsets[ATI_RAGE128_TEXTURE_PAIR_MIPS - 1u] ==
	          0x2000u + ATI_RAGE128_TEXTURE_PAIR_MIPS - 1u);
	CHECK(view.vram == vram && view.vram_size == sizeof(vram) &&
	      view.framebuffer_width == 640u && view.framebuffer_height == 480u);
	AtiPM4HostRenderRequest malformed = request;
	malformed.context = NULL;
	CHECK(!owned.Assign(&malformed));
	CHECK(owned.View().format == 0x85u &&
	      owned.View().vertex_words[0] == 0x11111111u);

	// Asymmetric bytes distinguish low-byte-first rows and MSB-first pixels,
	// transparent holes, absolute screen phase and the fourth write-mask byte.
	uint8_t mono_pixels[8u * 8u * 4u];
	for (unsigned i = 0u; i < sizeof(mono_pixels); ++i) mono_pixels[i] = (uint8_t)i;
	uint8_t mono_before[sizeof(mono_pixels)];
	memcpy(mono_before, mono_pixels, sizeof(mono_pixels));
	CHECK(AtiPM4MonoInvert32(mono_pixels, sizeof(mono_pixels), 0u, 8u,
	    0u, 0u, 8u, 8u, 0x10204080u, 0x01020408u));
	for (unsigned y = 0u; y < 8u; ++y)
		for (unsigned x = 0u; x < 8u; ++x)
			for (unsigned b = 0u; b < 4u; ++b) {
				const unsigned i = (y * 8u + x) * 4u + b;
				CHECK(mono_pixels[i] == (uint8_t)(mono_before[i] ^ (x == y ? 0xffu : 0u)));
			}
	CHECK(AtiPM4MonoInvert32(mono_pixels, sizeof(mono_pixels), 0u, 8u,
	    0u, 0u, 8u, 8u, 0x10204080u, 0x01020408u));
	CHECK(memcmp(mono_pixels, mono_before, sizeof(mono_pixels)) == 0);
	CHECK(AtiPM4MonoInvert32(mono_pixels, sizeof(mono_pixels), 0u, 8u,
	    2u, 1u, 3u, 3u, 0x10204080u, 0x01020408u));
	for (unsigned y = 0u; y < 8u; ++y)
		for (unsigned x = 0u; x < 8u; ++x) {
			const unsigned i = (y * 8u + x) * 4u;
			CHECK(mono_pixels[i] == (uint8_t)(mono_before[i] ^
			    (x == y && x >= 2u && x < 5u && y >= 1u && y < 4u ? 0xffu : 0u)));
		}
	// #2660: the same diagonal brush at 8 and 16 bpp inverts whole pixels only.
	for (uint32_t bpp = 1u; bpp <= 2u; ++bpp) {
		uint8_t narrow[8u * 8u * 2u];
		for (unsigned i = 0u; i < sizeof(narrow); ++i) narrow[i] = (uint8_t)(i * 3u);
		uint8_t narrow_before[sizeof(narrow)];
		memcpy(narrow_before, narrow, sizeof(narrow));
		CHECK(AtiPM4MonoInvert(narrow, sizeof(narrow), 0u, 8u, bpp,
		    0u, 0u, 8u, 8u, 0x10204080u, 0x01020408u));
		for (unsigned y = 0u; y < 8u; ++y)
			for (unsigned x = 0u; x < 8u; ++x)
				for (unsigned b = 0u; b < bpp; ++b) {
					const unsigned i = (y * 8u + x) * bpp + b;
					CHECK(narrow[i] == (uint8_t)(narrow_before[i] ^ (x == y ? 0xffu : 0u)));
				}
		CHECK(!AtiPM4MonoInvert(narrow, sizeof(narrow), 0u, 8u, 3u,
		    0u, 0u, 8u, 8u, 0x10204080u, 0x01020408u));
	}
	uint8_t mono_snapshot[sizeof(mono_pixels)];
	memcpy(mono_snapshot, mono_pixels, sizeof(mono_pixels));
	CHECK(!AtiPM4MonoInvert32(mono_pixels, sizeof(mono_pixels), 0u, 8u,
	    7u, 7u, 2u, 2u, ~0u, ~0u));
	CHECK(!AtiPM4MonoInvert32(mono_pixels, sizeof(mono_pixels), 0u, UINT32_MAX,
	    0u, UINT32_MAX, 1u, 1u, ~0u, ~0u));
	CHECK(memcmp(mono_pixels, mono_snapshot, sizeof(mono_pixels)) == 0);
	printf("ati_pm4_host_renderer: %u checks passed\n", n_pass);
	return 0;
}
