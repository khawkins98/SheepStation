// Offline macOS test. Exercise the private queues and real GL dispatch with
// a recording SDL upload path, without starting a GPU device or guest.
#include "sysdeps.h"
#include <SDL3/SDL.h>
#include <cassert>
#include <vector>

static bool fail_command, fail_texture;
static unsigned submissions, releases;
static uintptr_t handle = 100;
static std::vector<uint8_t> upload;

#define SDL_CreateGPUTexture(d, ci) (fail_texture ? nullptr : reinterpret_cast<SDL_GPUTexture *>(++handle))
#define SDL_ReleaseGPUTexture(d, tex) (++releases)
#define SDL_CreateGPUBuffer(d, ci) reinterpret_cast<SDL_GPUBuffer *>(1)
#define SDL_ReleaseGPUBuffer(d, buf) ((void)0)
#define SDL_CreateGPUTransferBuffer(d, ci) (upload.resize((ci)->size), reinterpret_cast<SDL_GPUTransferBuffer *>(1))
#define SDL_ReleaseGPUTransferBuffer(d, buf) ((void)0)
#define SDL_MapGPUTransferBuffer(d, buf, cycle) upload.data()
#define SDL_UnmapGPUTransferBuffer(d, buf) ((void)0)
#define SDL_AcquireGPUCommandBuffer(d) (fail_command ? nullptr : reinterpret_cast<SDL_GPUCommandBuffer *>(1))
#define SDL_BeginGPUCopyPass(cmd) nullptr
#define SDL_UploadToGPUTexture(...) ((void)0)
#define SDL_UploadToGPUBuffer(copy, src, dst, cycle) assert((dst)->size <= upload.size())
#define SDL_EndGPUCopyPass(copy) ((void)0)
#define SDL_BeginGPURenderPass(...) nullptr
#define SDL_SubmitGPUCommandBuffer(cmd) (++submissions, true)
#include "rave/rave_gpu.cpp"
// The legacy direct-memory paths are outside these dispatch cases.
#include "cpu_emulation.h"
uint32 RAMBase = 0, RAMSize = 0;
#define WriteMacInt32(...) abort()
#define WriteMacInt8(...) abort()
#define Mac2HostAddr(addr) (abort(), static_cast<uint8 *>(nullptr))
#include "opengl/gl_context.cpp"
#include "opengl_spike.cpp"

static uint8_t ram[0x4000];
guest_xlate_status_t guest_xlate_data(uint32_t ea, uint32_t size, bool, uint32_t,
                                      uint8_t **out, uint32_t *, uint32_t *)
{
	assert(uint64_t(ea) + size <= sizeof(ram));
	*out = ram + ea;
	return GUEST_XLATE_OK;
}

static void batches()
{
	using namespace rave_gpu;
	uint32 bytes;
	assert(!vertex_bytes(UINT32_MAX / sizeof(Vertex) + 1, bytes));
	assert(!vertex_bytes(SIZE_MAX, bytes));
	assert(vertex_bytes(rave_gpu::kMaxVertices, bytes));
	std::vector<Vertex> input(rave_gpu::kMaxVertices + 3);
	auto *a = new Target{};
	auto *b = new Target{};
	targets = {a, b};
	State state;
	state.texture = TextureNewLevels(1, 1, 1);
	Draw(a, state, input.data(), input.size());
	assert(submissions == 1 && upload.size() == bytes);
	assert(a->verts.size() == 3 && a->batches.front().first == 0);
	Draw(b, state, input.data(), 3);
	fail_command = true;
	Draw(a, state, input.data(), rave_gpu::kMaxVertices);
	assert(a->verts.size() == 3);
	TextureDelete(state.texture);
	assert(dead_textures.size() == 1 && !releases);
	TargetDelete(a);
	assert(!releases);
	TextureDelete(TextureNewLevels(1, 1, 1));
	assert(releases == 1);
	fail_command = false;
	Draw(b, State{}, input.data(), 3);
	assert(releases == 2 && dead_textures.empty());
	assert(b->verts.size() == 3 && !b->batches.front().state.texture);
	TargetDelete(b);
}

static void textures()
{
	using namespace gl;
	Process &p = processes[1];
	p.shared = SharedNew();
	Context *c = p.context = ContextNew(p.shared, {}, false);
	Arg args[9] = {};
	args[0].u = GL_TEXTURE_2D;
	auto bind = [&](uint32 name) {
		args[1].u = name;
		ContextCall(c, F_glBindTexture, args, 0);
	};
	auto error = [&]() { return ContextCall(c, F_glGetError, args, 0); };
	for (unsigned i = 1; i <= kMaxTextureNames; ++i)
		bind(i);
	assert(!error());
	bind(UINT32_MAX);
	assert(error() == GL_OUT_OF_MEMORY && c->a.bound_2d == kMaxTextureNames);
	bind(1);
	c->attrib_stack.push_back(c->a);
	delete_texture(c, 1);
	bind(UINT32_MAX);
	ContextCall(c, F_glPopAttrib, args, 0);
	assert(!error() && !c->a.bound_2d);
	auto image = [&](unsigned size) {
		args[1].u = 0;
		args[2].u = GL_RGBA;
		args[3].u = args[4].u = size;
		ContextCall(c, F_glTexImage2D, args, 0);
	};
	// 48 full chains fit by 64 bytes. A 49th base image alone would fit
	// if the backend mistakenly counted only level zero for all textures.
	for (int i = 2; i < 50; ++i) {
		bind(i);
		image(1024);
	}
	assert(!error() && p.shared->texture_bytes == kTextureBudget - 64);
	bind(50);
	image(1024);
	assert(error() == GL_OUT_OF_MEMORY && !bound_texture(c).gpu);
	delete_texture(c, 2);
	image(1024);
	assert(!error());
	void *old = bound_texture(c).gpu;
	fail_texture = true;
	image(1);
	assert(error() == GL_OUT_OF_MEMORY && old == bound_texture(c).gpu);
	fail_texture = false;
	image(1);
	assert(!error() && p.shared->texture_bytes == 47 * 5592404ull + 4);
	unsigned before = releases;
	destroy_context(p);
	assert(releases == before + 48);
	p.shared = SharedNew();
	c = p.context = ContextNew(p.shared, {}, false);
	image(1);
	auto *target = new rave_gpu::Target{};
	rave_gpu::targets.push_back(target);
	c->target = target;
	rave_gpu::State state;
	state.texture = bound_texture(c).gpu;
	rave_gpu::Vertex triangle[3] = {};
	rave_gpu::Draw(target, state, triangle, 3);
	bind(1);
	image(1);
	state.texture = bound_texture(c).gpu;
	rave_gpu::Draw(target, state, triangle, 3);
	fail_command = true;
	delete_texture(c, 1);
	assert(rave_gpu::dead_textures.size() == 1);
	OpenGLSpikeReset();
	assert(releases == before + 50 && rave_gpu::dead_textures.empty());
}

int main()
{
	rave_gpu::tried = true;
	rave_gpu::device = reinterpret_cast<SDL_GPUDevice *>(1);
	uint8_t value = 42;
	for (uint32 ea : {4u, 0x2800u, 0x2ffcu}) {
		assert(!opengl_spike::WriteRam(0, ea, &value, 1));
		assert(!put_word({}, ea, 1));
		assert(!ram[ea]);
	}
	assert(opengl_spike::WriteRam(0, 0x3000, &value, 1) && ram[0x3000] == value);
	assert(put_word({}, 0x3000, 1) && ram[0x3003] == 1);
	batches();
	textures();
}
