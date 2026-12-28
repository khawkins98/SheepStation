/*
 *  rave_gpu.cpp - Drawing for the RAVE engine on the host's GPU
 *
 *  Copyright (C) 2026 Isaac Braud. Part of SheepRazor, a fork of
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

/*
 *  SDL's GPU API, drawing into a texture that is read back at the end of
 *  every frame: the guest and seamless mode both take the picture from the
 *  guest frame buffer.
 *
 *  Triangles are collected with the state they were drawn in and go to the
 *  GPU in one render pass per frame. The shaders are written once in HLSL
 *  (tools/rave/shaders) and compiled ahead of time into rave_shaders.h.
 */

// SheepRazor v0.2.2, SheepRazor/src/rave/rave_gpu.cpp
// 781c3606810c3a98819b356e72b8605e73cb8994. SheepStation owns the opt-in.
#include "sysdeps.h"
#include "rave_gpu.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <vector>

// The build's own choice of SDL (USE_SDL3, from configure or the Xcode
// project), not whichever headers are installed: an SDL2 build on a
// machine that also has SDL3's headers links no SDL3 library. The
// version test stays inside: with no SDL header, SDL_VERSION_ATLEAST is
// not a macro and the preprocessor cannot read the call.
#if defined(USE_SDL3)
#include <SDL3/SDL.h>
#if SDL_VERSION_ATLEAST(3, 2, 0)
#define RAVE_HAVE_GPU 1
#endif
#endif
#ifndef RAVE_HAVE_GPU
#define RAVE_HAVE_GPU 0
#endif

namespace rave_gpu {

#if RAVE_HAVE_GPU

namespace {

// The shaders, compiled for each kind of GPU from tools/rave/shaders
#include "rave_shaders.h"

SDL_GPUDevice *device = NULL;
bool tried = false;
std::string why_not = "not tried";
SDL_GPUShaderFormat shader_format = SDL_GPU_SHADERFORMAT_INVALID;
SDL_GPUShader *vertex_shader = NULL, *fragment_shader = NULL;
std::map<uint32, SDL_GPUSampler *> samplers;
SDL_GPUTexture *white = NULL;
std::map<uint32, SDL_GPUGraphicsPipeline *> pipelines;

// Flushes to retry when a pipeline or sampler cannot be made. After that the
// batches that need it are dropped: the driver may never accept the state, and
// holding it would stop everything else its target draws. Counted by state,
// not by target, so good flushes in between do not renew the retries.
constexpr int kMaxStateFailures = 3;
// A state given up on is tried again, silently, once in this many uses, so a
// driver that recovers gets it back without every frame paying for the attempt.
constexpr uint32 kRefusedRetryInterval = 1024;

struct Refusal {
	int failures = 0;			// Stops at kMaxStateFailures + 1: given up
	uint32 skipped = 0;			// Uses since the last attempt after that
};
std::map<uint32, Refusal> pipeline_refusals, sampler_refusals;

// False, setting give_up, when making 'key' is not to be tried this time
bool worth_trying(std::map<uint32, Refusal> &refusals, uint32 key, bool &give_up)
{
	const auto i = refusals.find(key);
	if (i == refusals.end() || i->second.failures <= kMaxStateFailures)
		return true;
	if (++i->second.skipped < kRefusedRetryInterval) {
		give_up = true;
		return false;
	}
	i->second.skipped = 0;
	return true;
}

void refused(std::map<uint32, Refusal> &refusals, uint32 key, const char *what, bool &give_up)
{
	Refusal &r = refusals[key];
	if (r.failures <= kMaxStateFailures) {
		r.failures++;
		fprintf(stderr, "RAVE: %s %#x failed%s: %s\n", what, key,
		        r.failures > kMaxStateFailures ? ", dropping what needs it" : "", SDL_GetError());
	}
	give_up |= r.failures > kMaxStateFailures;
}

const SDL_GPUTextureFormat COLOR_FORMAT = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;	// 0xAARRGGBB as a little-endian word
const SDL_GPUTextureFormat DEPTH_FORMAT = SDL_GPU_TEXTUREFORMAT_D32_FLOAT;

struct Batch {
	State state;
	uint32 first, count;
};

struct Target {
	int w, h;
	SDL_GPUTexture *color, *depth;
	SDL_GPUTransferBuffer *download;
	SDL_GPUBuffer *vbuf;
	SDL_GPUTransferBuffer *vupload;
	uint32 vcapacity;				// Vertices the two buffers hold
	std::vector<Vertex> verts;
	std::vector<Batch> batches;
	bool retry_flush = false;
	bool clear_color, clear_depth;
	float bg[4];					// a r g b
	SDL_GPUFence *fence;			// A read-back FinishLater() sent, not yet waited for
};

std::vector<SDL_GPUTexture *> dead_textures;	// Deleted by the guest, perhaps still in a batch
std::vector<Target *> targets;

SDL_GPUShader *make_shader(SDL_GPUShaderFormat format, bool vertex, uint32 samplers)
{
	SDL_GPUShaderCreateInfo ci;
	SDL_zero(ci);
	ci.format = format;
	ci.entrypoint = "main";
	if (format == SDL_GPU_SHADERFORMAT_MSL) {
		const char *source = vertex ? vertex_msl : fragment_msl;
		ci.code = (const Uint8 *)source;
		ci.code_size = strlen(source);
		ci.entrypoint = "main0";			// spirv-cross's name for it
	} else if (format == SDL_GPU_SHADERFORMAT_SPIRV) {
		ci.code = vertex ? vertex_spirv : fragment_spirv;
		ci.code_size = vertex ? sizeof(vertex_spirv) : sizeof(fragment_spirv);
#if RAVE_SHADERS_HAVE_DXIL
	} else if (format == SDL_GPU_SHADERFORMAT_DXIL) {
		ci.code = vertex ? vertex_dxil : fragment_dxil;
		ci.code_size = vertex ? sizeof(vertex_dxil) : sizeof(fragment_dxil);
#endif
	} else
		return NULL;
	ci.stage = vertex ? SDL_GPU_SHADERSTAGE_VERTEX : SDL_GPU_SHADERSTAGE_FRAGMENT;
	ci.num_samplers = samplers;
	ci.num_uniform_buffers = 1;
	return SDL_CreateGPUShader(device, &ci);
}

bool upload_texture(SDL_GPUTexture *tex, int level, int x, int y, int w, int h, const uint32 *argb)
{
	SDL_GPUTransferBufferCreateInfo tci;
	SDL_zero(tci);
	tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	tci.size = w * h * 4;
	SDL_GPUTransferBuffer *tb = SDL_CreateGPUTransferBuffer(device, &tci);
	if (!tb)
		return false;
	bool ok = false;
	uint32 *p = (uint32 *)SDL_MapGPUTransferBuffer(device, tb, false);
	if (p) {
		for (int i = 0; i < w * h; i++)
			p[i] = SDL_Swap32LE(argb[i]);
		SDL_UnmapGPUTransferBuffer(device, tb);
		SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(device);
		SDL_GPUCopyPass *pass = cmd ? SDL_BeginGPUCopyPass(cmd) : NULL;
		if (!pass) {
			if (cmd)
				SDL_CancelGPUCommandBuffer(cmd);
			SDL_ReleaseGPUTransferBuffer(device, tb);
			return false;
		}
		SDL_GPUTextureTransferInfo src;
		SDL_zero(src);
		src.transfer_buffer = tb;
		src.pixels_per_row = w;
		src.rows_per_layer = h;
		SDL_GPUTextureRegion dst;
		SDL_zero(dst);
		dst.texture = tex;
		dst.mip_level = level;
		dst.x = x; dst.y = y;
		dst.w = w; dst.h = h; dst.d = 1;
		SDL_UploadToGPUTexture(pass, &src, &dst, false);
		SDL_EndGPUCopyPass(pass);
		ok = SDL_SubmitGPUCommandBuffer(cmd);
	}
	SDL_ReleaseGPUTransferBuffer(device, tb);
	return ok;
}

SDL_GPUTexture *make_texture(int w, int h, SDL_GPUTextureFormat format, SDL_GPUTextureUsageFlags usage, int levels = 1)
{
	SDL_GPUTextureCreateInfo ci;
	SDL_zero(ci);
	ci.type = SDL_GPU_TEXTURETYPE_2D;
	ci.format = format;
	ci.usage = usage;
	ci.width = w; ci.height = h;
	ci.layer_count_or_depth = 1;
	ci.num_levels = levels;
	ci.sample_count = SDL_GPU_SAMPLECOUNT_1;
	return SDL_CreateGPUTexture(device, &ci);
}

bool init()
{
	if (tried)
		return device != NULL;
	tried = true;

	// SheepStation's native OpenGL dispatch owns the opt-in. The offscreen
	// renderer has no separate guest preference or display-window ownership.

	// Offer every form the shaders exist in; the device says which it takes
	SDL_GPUShaderFormat have = SDL_GPU_SHADERFORMAT_MSL | SDL_GPU_SHADERFORMAT_SPIRV;
#if RAVE_SHADERS_HAVE_DXIL
	have |= SDL_GPU_SHADERFORMAT_DXIL;
#endif
	device = SDL_CreateGPUDevice(have, false, NULL);
	if (!device) {
		why_not = std::string("no GPU device: ") + SDL_GetError();
		return false;
	}
	const SDL_GPUShaderFormat takes = SDL_GetGPUShaderFormats(device);
	const SDL_GPUShaderFormat format = (takes & SDL_GPU_SHADERFORMAT_MSL) ? SDL_GPU_SHADERFORMAT_MSL
		: (takes & SDL_GPU_SHADERFORMAT_DXIL & have) ? SDL_GPU_SHADERFORMAT_DXIL
		: (takes & SDL_GPU_SHADERFORMAT_SPIRV) ? SDL_GPU_SHADERFORMAT_SPIRV : SDL_GPU_SHADERFORMAT_INVALID;
	shader_format = format;

	vertex_shader = make_shader(format, true, 0);
	fragment_shader = make_shader(format, false, 1);

	white = make_texture(1, 1, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_SAMPLER);
	const uint32 one = 0xffffffff;
	if (!vertex_shader || !fragment_shader || !white || !upload_texture(white, 0, 0, 0, 1, 1, &one)) {
		why_not = std::string("GPU set-up failed: ") + SDL_GetError();
		SDL_DestroyGPUDevice(device);
		device = NULL;
		return false;
	}
	return true;
}

// Sets give_up when it cannot be made and its batch is not worth keeping
SDL_GPUSampler *sampler_for(const State &s, bool &give_up)
{
	const uint32 sample = (s.sample & SAMPLE_GIVEN) ? s.sample : s.filter ? (uint32)SAMPLE_MIN_LINEAR : 0;
	const bool mip = (sample & (SAMPLE_MIP_NEAREST | SAMPLE_MIP_LINEAR)) != 0;
	const uint32 max_level = mip ? s.max_level : 0;
	const uint32 key = (sample & 0x7f) | (s.filter ? 0x100 : 0) | (max_level << 16);
	std::map<uint32, SDL_GPUSampler *>::iterator i = samplers.find(key);
	if (i != samplers.end())
		return i->second;
	if (!worth_trying(sampler_refusals, key, give_up))
		return NULL;

	SDL_GPUSamplerCreateInfo si;
	SDL_zero(si);
	si.mag_filter = s.filter ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
	si.min_filter = (sample & SAMPLE_MIN_LINEAR) ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
	si.mipmap_mode = (sample & SAMPLE_MIP_LINEAR) ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
	si.address_mode_u = (sample & SAMPLE_CLAMP_S) ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
	si.address_mode_v = (sample & SAMPLE_CLAMP_T) ? SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE : SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
	si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
	si.min_lod = 0;
	si.max_lod = (float)max_level;
	SDL_GPUSampler *p = SDL_CreateGPUSampler(device, &si);
	if (!p) {
		refused(sampler_refusals, key, "sampler", give_up);
	} else {
		sampler_refusals.erase(key);
		samplers[key] = p;
	}
	return p;
}

// The blending a state asks for: RAVE's two ways, or OpenGL's factors
struct Blend {
	bool on;
	uint32 src, dst, src_alpha, dst_alpha;		// BF_ values
};

Blend blend_for(const State &s)
{
	Blend b;
	if (s.src_factor == BF_RAVE || s.dst_factor == BF_RAVE) {
		b.on = true;
		b.src = s.blend == 0 ? BF_ONE : BF_SRC_ALPHA;
		b.dst = BF_ONE_MINUS_SRC_ALPHA;
		b.src_alpha = BF_ONE;
		b.dst_alpha = BF_ONE_MINUS_SRC_ALPHA;
	} else {
		b.src = b.src_alpha = s.src_factor;
		b.dst = b.dst_alpha = s.dst_factor;
		b.on = !(s.src_factor == BF_ONE && s.dst_factor == BF_ZERO);
	}
	return b;
}

// Sets give_up as sampler_for() does
SDL_GPUGraphicsPipeline *pipeline_for(const State &s, bool &give_up)
{
	const uint32 z_func = s.z_func > 8 ? 0 : s.z_func;
	const Blend bl = blend_for(s);
	const uint32 mask_off = s.color_mask_off & 0xf;
	const uint32 key = z_func | (s.z_write ? 0x10 : 0) | (bl.src << 5) | (bl.dst << 9) | (bl.src_alpha << 13)
		| (bl.dst_alpha << 17) | (bl.on ? 1u << 21 : 0) | (mask_off << 22);
	std::map<uint32, SDL_GPUGraphicsPipeline *>::iterator i = pipelines.find(key);
	if (i != pipelines.end())
		return i->second;
	if (!worth_trying(pipeline_refusals, key, give_up))
		return NULL;

	static const SDL_GPUCompareOp ops[9] = {
		SDL_GPU_COMPAREOP_ALWAYS, SDL_GPU_COMPAREOP_LESS, SDL_GPU_COMPAREOP_EQUAL, SDL_GPU_COMPAREOP_LESS_OR_EQUAL,
		SDL_GPU_COMPAREOP_GREATER, SDL_GPU_COMPAREOP_NOT_EQUAL, SDL_GPU_COMPAREOP_GREATER_OR_EQUAL,
		SDL_GPU_COMPAREOP_ALWAYS, SDL_GPU_COMPAREOP_NEVER
	};

	SDL_GPUVertexBufferDescription vb;
	SDL_zero(vb);
	vb.slot = 0;
	vb.pitch = sizeof(Vertex);
	vb.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
	SDL_GPUVertexAttribute at[6];
	SDL_zeroa(at);
	static const SDL_GPUVertexElementFormat formats[6] = {
		SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT2,
		SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT
	};
	static const uint32 offsets[6] = { 0, 16, 32, 40, 52, 64 };
	static_assert(offsetof(Vertex, rq) == 64 && sizeof(Vertex) == 68, "Vertex is laid out as the shaders read it");
	// The DXIL in rave_shaders.h may be older than the shaders' source, and
	// not read rq; Direct3D is then told of the other five only. Once dxc has
	// rebuilt the DXIL (tools/rave/mkshaders.py --dxc), RAVE_SHADERS_DXIL_RQ
	// is 1 and Direct3D gets all six, as it must.
	const int attributes = shader_format == SDL_GPU_SHADERFORMAT_DXIL && !RAVE_SHADERS_DXIL_RQ ? 5 : 6;
	for (int k = 0; k < attributes; k++) {
		at[k].location = k;
		at[k].format = formats[k];
		at[k].offset = offsets[k];
	}

	SDL_GPUColorTargetDescription ct;
	SDL_zero(ct);
	ct.format = COLOR_FORMAT;
	// BF_ values are SDL's
	ct.blend_state.enable_blend = bl.on;
	ct.blend_state.src_color_blendfactor = (SDL_GPUBlendFactor)bl.src;
	ct.blend_state.dst_color_blendfactor = (SDL_GPUBlendFactor)bl.dst;
	ct.blend_state.color_blend_op = SDL_GPU_BLENDOP_ADD;
	ct.blend_state.src_alpha_blendfactor = (SDL_GPUBlendFactor)bl.src_alpha;
	ct.blend_state.dst_alpha_blendfactor = (SDL_GPUBlendFactor)bl.dst_alpha;
	ct.blend_state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
	if (mask_off) {
		ct.blend_state.enable_color_write_mask = true;
		ct.blend_state.color_write_mask = (SDL_GPUColorComponentFlags)(~mask_off & 0xf);
	}

	SDL_GPUGraphicsPipelineCreateInfo ci;
	SDL_zero(ci);
	ci.vertex_shader = vertex_shader;
	ci.fragment_shader = fragment_shader;
	ci.vertex_input_state.vertex_buffer_descriptions = &vb;
	ci.vertex_input_state.num_vertex_buffers = 1;
	ci.vertex_input_state.vertex_attributes = at;
	ci.vertex_input_state.num_vertex_attributes = attributes;
	ci.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
	ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
	ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
	ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
	ci.rasterizer_state.enable_depth_clip = false;
	ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
	ci.depth_stencil_state.compare_op = ops[z_func];
	ci.depth_stencil_state.enable_depth_test = z_func != 0;
	ci.depth_stencil_state.enable_depth_write = z_func != 0 && s.z_write;
	ci.target_info.color_target_descriptions = &ct;
	ci.target_info.num_color_targets = 1;
	ci.target_info.depth_stencil_format = DEPTH_FORMAT;
	ci.target_info.has_depth_stencil_target = true;

	SDL_GPUGraphicsPipeline *p = SDL_CreateGPUGraphicsPipeline(device, &ci);
	if (!p) {
		refused(pipeline_refusals, key, "pipeline", give_up);
	} else {
		pipeline_refusals.erase(key);
		pipelines[key] = p;
	}
	return p;
}

bool same_state(const State &a, const State &b)
{
	return a.z_func == b.z_func && a.z_write == b.z_write && a.persp_z == b.persp_z && a.blend == b.blend
		&& a.texture == b.texture && a.filter == b.filter && a.tex_op == b.tex_op
		&& a.alpha_func == b.alpha_func && a.alpha_ref == b.alpha_ref
		&& a.src_factor == b.src_factor && a.dst_factor == b.dst_factor && a.color_mask_off == b.color_mask_off
		&& a.sample == b.sample && a.max_level == b.max_level && a.scissor == b.scissor
		&& (!a.scissor || (a.sx == b.sx && a.sy == b.sy && a.sw == b.sw && a.sh == b.sh));
}

// Wait for the read-back FinishLater() sent and copy the picture to
// 'pixels' (NULL: only wait)
bool collect(Target *t, uint32 *pixels)
{
	SDL_GPUFence *fence = t->fence;
	t->fence = NULL;
	const bool ready = SDL_WaitForGPUFences(device, true, &fence, 1);
	SDL_ReleaseGPUFence(device, fence);
	if (!ready)
		return false;
	if (!pixels)
		return true;
	const uint32 *p = (const uint32 *)SDL_MapGPUTransferBuffer(device, t->download, false);
	if (!p)
		return false;
#if SDL_BYTEORDER == SDL_LIL_ENDIAN
	memcpy(pixels, p, t->w * t->h * 4);
#else
	for (int i = 0; i < t->w * t->h; i++)
		pixels[i] = SDL_Swap32LE(p[i]);
#endif
	SDL_UnmapGPUTransferBuffer(device, t->download);
	return true;
}

// Keep whole triangles together, including when a single call spans batches.
constexpr uint32 kMaxVertices = 262144 / 3 * 3;

bool vertex_bytes(size_t count, uint32 &bytes)
{
	if (count > kMaxVertices)
		return false;
	const uint64_t size = uint64_t(count) * sizeof(Vertex);
	if (size > UINT32_MAX)
		return false;
	bytes = static_cast<uint32>(size);
	return true;
}

// Send what is pending to the GPU. With pixels, wait for it and read the
// picture back; with 'later', send the read-back too but leave the waiting
// to collect().
bool flush(Target *t, uint32 *pixels, bool later = false)
{
	if (t->fence && !collect(t, NULL))
		return false;			// The download buffer is about to be used again
	uint32 used, capacity;
	if (!vertex_bytes(t->verts.size(), used) || !vertex_bytes(t->vcapacity, capacity))
		return false;
	const uint32 nverts = t->verts.size();
	if (nverts > t->vcapacity) {
		t->vcapacity = std::min(kMaxVertices, nverts + nverts / 2 + 3000);
		if (!vertex_bytes(t->vcapacity, capacity))
			return false;
		if (t->vbuf) SDL_ReleaseGPUBuffer(device, t->vbuf);
		if (t->vupload) SDL_ReleaseGPUTransferBuffer(device, t->vupload);
		SDL_GPUBufferCreateInfo bci;
		SDL_zero(bci);
		bci.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
		bci.size = capacity;
		t->vbuf = SDL_CreateGPUBuffer(device, &bci);
		SDL_GPUTransferBufferCreateInfo tci;
		SDL_zero(tci);
		tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
		tci.size = capacity;
		t->vupload = SDL_CreateGPUTransferBuffer(device, &tci);
		if (!t->vbuf || !t->vupload) {
			t->vcapacity = 0;
			return false;
		}
	}

	SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(device);
	if (!cmd)
		return false;

	if (nverts && t->vbuf && t->vupload) {
		void *p = SDL_MapGPUTransferBuffer(device, t->vupload, true);
		if (!p) {
			SDL_CancelGPUCommandBuffer(cmd);
			return false;
		}
		memcpy(p, t->verts.data(), used);
		SDL_UnmapGPUTransferBuffer(device, t->vupload);
		SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
		if (!copy) {
			SDL_CancelGPUCommandBuffer(cmd);
			return false;
		}
		SDL_GPUTransferBufferLocation src;
		SDL_zero(src);
		src.transfer_buffer = t->vupload;
		SDL_GPUBufferRegion dst;
		SDL_zero(dst);
		dst.buffer = t->vbuf;
		dst.size = used;
		SDL_UploadToGPUBuffer(copy, &src, &dst, true);
		SDL_EndGPUCopyPass(copy);
	}

	SDL_GPUColorTargetInfo color;
	SDL_zero(color);
	color.texture = t->color;
	color.load_op = t->clear_color ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
	color.store_op = SDL_GPU_STOREOP_STORE;
	color.clear_color.a = t->bg[0]; color.clear_color.r = t->bg[1];
	color.clear_color.g = t->bg[2]; color.clear_color.b = t->bg[3];
	SDL_GPUDepthStencilTargetInfo depth;
	SDL_zero(depth);
	depth.texture = t->depth;
	depth.load_op = t->clear_depth ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
	depth.store_op = SDL_GPU_STOREOP_STORE;
	depth.stencil_load_op = SDL_GPU_LOADOP_DONT_CARE;
	depth.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
	depth.clear_depth = 1.0f;

	SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cmd, &color, 1, &depth);
	if (!pass) {
		SDL_CancelGPUCommandBuffer(cmd);
		return false;
	}
	{
		const float vu[4] = { 1.0f / t->w, 1.0f / t->h, 0, 0 };
		SDL_PushGPUVertexUniformData(cmd, 0, vu, sizeof(vu));
		SDL_GPUBufferBinding vb;
		SDL_zero(vb);
		vb.buffer = t->vbuf;
		if (nverts && t->vbuf)
			for (size_t i = 0; i < t->batches.size(); i++) {
				const Batch &b = t->batches[i];
				SDL_Rect r = { 0, 0, t->w, t->h };
				if (b.state.scissor) {
					const int x0 = SDL_max((int)b.state.sx, 0), y0 = SDL_max((int)b.state.sy, 0);
					const int x1 = SDL_min(b.state.sx + b.state.sw, t->w), y1 = SDL_min(b.state.sy + b.state.sh, t->h);
					if (x1 <= x0 || y1 <= y0)
						continue;
					r.x = x0; r.y = y0; r.w = x1 - x0; r.h = y1 - y0;
				}
				bool give_up = false;
				SDL_GPUGraphicsPipeline *p = pipeline_for(b.state, give_up);
				SDL_GPUSampler *smp = sampler_for(b.state, give_up);
				if (!p || !smp) {
					if (give_up)
						continue;
					SDL_EndGPURenderPass(pass);
					SDL_CancelGPUCommandBuffer(cmd);
					return false;
				}
				SDL_BindGPUGraphicsPipeline(pass, p);
				SDL_SetGPUScissor(pass, &r);
				SDL_BindGPUVertexBuffers(pass, 0, &vb, 1);
				SDL_GPUTextureSamplerBinding ts;
				ts.texture = b.state.texture ? (SDL_GPUTexture *)b.state.texture : white;
				ts.sampler = smp;
				SDL_BindGPUFragmentSamplers(pass, 0, &ts, 1);
				const float fu[8] = {
					b.state.texture ? 1.0f : 0.0f, (float)b.state.tex_op, (float)b.state.alpha_func, b.state.alpha_ref,
					b.state.persp_z ? 1.0f : 0.0f, 0, 0, 0
				};
				SDL_PushGPUFragmentUniformData(cmd, 0, fu, sizeof(fu));
				SDL_DrawGPUPrimitives(pass, b.count, 1, b.first, 0);
			}
		SDL_EndGPURenderPass(pass);
	}

	if (pixels || later) {
		SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
		if (!copy) {
			SDL_CancelGPUCommandBuffer(cmd);
			return false;
		}
		SDL_GPUTextureRegion src;
		SDL_zero(src);
		src.texture = t->color;
		src.w = t->w; src.h = t->h; src.d = 1;
		SDL_GPUTextureTransferInfo dst;
		SDL_zero(dst);
		dst.transfer_buffer = t->download;
		dst.pixels_per_row = t->w;
		dst.rows_per_layer = t->h;
		SDL_DownloadFromGPUTexture(copy, &src, &dst);
		SDL_EndGPUCopyPass(copy);

		t->fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
		if (!t->fence)
			return false;
	} else if (!SDL_SubmitGPUCommandBuffer(cmd))
		return false;

	// Submission commits the draws and clears. A subsequent readback failure
	// must not replay them (in particular, blended triangles) on retry.
	t->verts.clear();
	t->batches.clear();
	t->clear_color = t->clear_depth = false;
	t->retry_flush = false;
	DrainDeadTextures();
	return !pixels || later || collect(t, pixels);
}

bool references(const Target *t, void *texture)
{
	for (const Batch &batch : t->batches)
		if (batch.state.texture == texture)
			return true;
	return false;
}

}	// namespace

void DrainDeadTextures()
{
	// SDL owns submitted work, but CPU batches on *any* target still need
	// their handles. An unrelated busy target must not pin an exiting app.
	auto out = dead_textures.begin();
	for (auto *texture : dead_textures) {
		if (std::any_of(targets.begin(), targets.end(),
		                [texture](Target *t) { return references(t, texture); }))
			*out++ = texture;
		else
			SDL_ReleaseGPUTexture(device, texture);
	}
	dead_textures.erase(out, dead_textures.end());
}

bool Available()
{
	return init();
}

const char *DriverName()
{
	return device ? SDL_GetGPUDeviceDriver(device) : why_not.c_str();
}

void *TargetNew(int w, int h)
{
	if (!init())
		return NULL;
	Target *t = new Target;
	t->w = w; t->h = h;
	t->color = make_texture(w, h, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
	t->depth = make_texture(w, h, DEPTH_FORMAT, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET);
	SDL_GPUTransferBufferCreateInfo tci;
	SDL_zero(tci);
	tci.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
	tci.size = w * h * 4;
	t->download = SDL_CreateGPUTransferBuffer(device, &tci);
	t->vbuf = NULL; t->vupload = NULL; t->vcapacity = 0;
	t->fence = NULL;
	t->clear_color = t->clear_depth = true;
	t->bg[0] = 1; t->bg[1] = t->bg[2] = t->bg[3] = 0;
	if (!t->color || !t->depth || !t->download) {
		fprintf(stderr, "RAVE: GPU target %dx%d failed: %s\n", w, h, SDL_GetError());
		TargetDelete(t);
		return NULL;
	}
	targets.push_back(t);
	return t;
}

void TargetDelete(void *target)
{
	Target *t = (Target *)target;
	if (!t)
		return;
	for (size_t i = 0; i < targets.size(); i++)
		if (targets[i] == t) {
			targets.erase(targets.begin() + i);
			break;
		}
	if (t->fence)
		collect(t, NULL);
	if (t->color) SDL_ReleaseGPUTexture(device, t->color);
	if (t->depth) SDL_ReleaseGPUTexture(device, t->depth);
	if (t->download) SDL_ReleaseGPUTransferBuffer(device, t->download);
	if (t->vbuf) SDL_ReleaseGPUBuffer(device, t->vbuf);
	if (t->vupload) SDL_ReleaseGPUTransferBuffer(device, t->vupload);
	delete t;
	DrainDeadTextures();
}

// Deferred handles still occupy storage already credited back to GL.
void *TextureNew(int w, int h, const uint32 *argb)
{
	if (!dead_textures.empty() || !init())
		return NULL;
	SDL_GPUTexture *tex = make_texture(w, h, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_SAMPLER);
	if (tex && !upload_texture(tex, 0, 0, 0, w, h, argb)) {
		SDL_ReleaseGPUTexture(device, tex);
		return NULL;
	}
	return tex;
}

void *TextureNewLevels(int w, int h, int levels)
{
	if (!dead_textures.empty() || !init())
		return NULL;
	return make_texture(w, h, COLOR_FORMAT, SDL_GPU_TEXTUREUSAGE_SAMPLER, levels);
}

bool TextureUpdateRect(void *texture, int level, int x, int y, int w, int h, const uint32 *argb)
{
	if (!texture || w <= 0 || h <= 0)
		return false;
	// The upload goes to the GPU now, so what was drawn with the old
	// contents must go first
	for (Target *t : targets)
		if (references(t, texture) && !flush(t, NULL))
			return false;
	return upload_texture((SDL_GPUTexture *)texture, level, x, y, w, h, argb);
}

void TextureUpdate(void *texture, int w, int h, const uint32 *argb)
{
	TextureUpdateRect(texture, 0, 0, 0, w, h, argb);
}

void TextureDelete(void *texture)
{
	if (!texture)
		return;
	// Submit users before returning the texture's budget to GL. If submission
	// stalls, do not accumulate more retired handles behind that batch.
	bool pending = false;
	for (Target *t : targets) {
		if (references(t, texture) && !flush(t, NULL) && !t->batches.empty()) {
			t->retry_flush = true;
			pending = true;
		}
	}
	if (pending)
		dead_textures.push_back((SDL_GPUTexture *)texture);
	else
		SDL_ReleaseGPUTexture(device, (SDL_GPUTexture *)texture);
}

void Draw(void *target, const State &state, const Vertex *v, int n)
{
	Target *t = (Target *)target;
	while (n > 0) {
		const uint32 count = std::min(uint32(n), kMaxVertices);
		if ((t->retry_flush || t->verts.size() > kMaxVertices - count) && !flush(t, NULL))
			return;
		const uint32 first = t->verts.size();
		t->verts.insert(t->verts.end(), v, v + count);
		if (!t->batches.empty() && same_state(t->batches.back().state, state))
			t->batches.back().count += count;
		else
			t->batches.push_back({state, first, count});
		v += count;
		n -= count;
	}
}

void Clear(void *target, bool color, bool depth, const float *argb)
{
	Target *t = (Target *)target;
	if (!t->batches.empty() && !flush(t, NULL))
		return;				// What was drawn before the clear still counts
	if (color) {
		t->clear_color = true;
		memcpy(t->bg, argb, sizeof(t->bg));
	}
	if (depth)
		t->clear_depth = true;
}

void Discard(void *target)
{
	Target *t = (Target *)target;
	t->verts.clear();
	t->batches.clear();
	t->retry_flush = false;
	DrainDeadTextures();
}

bool Finish(void *target, uint32 *pixels)
{
	Target *t = (Target *)target;
	// The read-back FinishLater() sent still holds the picture if nothing
	// was drawn or cleared since
	if (t->fence && t->batches.empty() && !t->clear_color && !t->clear_depth)
		return collect(t, pixels);
	return flush(t, pixels);
}

bool FinishLater(void *target)
{
	return flush((Target *)target, NULL, true);
}

#else	// No GPU API in this build

bool Available() { return false; }
const char *DriverName() { return "no GPU API in this build"; }
void *TargetNew(int, int) { return NULL; }
void TargetDelete(void *) {}
void *TextureNew(int, int, const uint32 *) { return NULL; }
void TextureUpdate(void *, int, int, const uint32 *) {}
void *TextureNewLevels(int, int, int) { return NULL; }
bool TextureUpdateRect(void *, int, int, int, int, int, const uint32 *) { return false; }
void TextureDelete(void *) {}
void DrainDeadTextures() {}
void Draw(void *, const State &, const Vertex *, int) {}
void Clear(void *, bool, bool, const float *) {}
void Discard(void *) {}
bool Finish(void *, uint32 *) { return false; }
bool FinishLater(void *) { return false; }

#endif

}
