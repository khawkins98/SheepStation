// Offline macOS test. Exercise the private queues and real GL dispatch with
// a recording SDL upload path, without starting a GPU device or guest.
#include "sysdeps.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cassert>
#include <vector>

static bool fail_command, fail_texture;
static bool fail_render, fail_submit, fail_readback;
static bool fail_pipeline, fail_sampler;
static unsigned failed_creations;	// Pipelines and samplers SDL was asked for and refused
static unsigned fail_copy_at, copies, submissions, attempts, releases, uploads;
static std::vector<unsigned> encoded, submitted;
static bool submit()
{
	++attempts;
	if (fail_submit)
		return false;
	++submissions;
	submitted.insert(submitted.end(), encoded.begin(), encoded.end());
	return true;
}
static uintptr_t handle = 100;
static std::vector<uint8_t> upload;

#define SDL_CreateGPUTexture(d, ci) (fail_texture ? nullptr : reinterpret_cast<SDL_GPUTexture *>(++handle))
#define SDL_ReleaseGPUTexture(d, tex) (++releases)
#define SDL_CreateGPUBuffer(d, ci) reinterpret_cast<SDL_GPUBuffer *>(1)
#define SDL_ReleaseGPUBuffer(d, buf) ((void)0)
#define SDL_CreateGPUTransferBuffer(d, ci) (upload.resize(std::max(upload.size(), size_t((ci)->size))), reinterpret_cast<SDL_GPUTransferBuffer *>(1))
#define SDL_ReleaseGPUTransferBuffer(d, buf) ((void)0)
#define SDL_MapGPUTransferBuffer(d, buf, cycle) (fail_readback && !(cycle) ? nullptr : upload.data())
#define SDL_UnmapGPUTransferBuffer(d, buf) ((void)0)
#define SDL_AcquireGPUCommandBuffer(d) (encoded.clear(), copies = 0, fail_command ? nullptr : reinterpret_cast<SDL_GPUCommandBuffer *>(1))
#define SDL_CancelGPUCommandBuffer(cmd) assert(cmd)
#define SDL_BeginGPUCopyPass(cmd) (assert(cmd), ++copies == fail_copy_at ? nullptr : reinterpret_cast<SDL_GPUCopyPass *>(1))
#define SDL_UploadToGPUTexture(pass, ...) (assert(pass), ++uploads)
#define SDL_UploadToGPUBuffer(copy, src, dst, cycle) assert(copy && (dst)->size <= upload.size())
#define SDL_DownloadFromGPUTexture(copy, ...) assert(copy)
#define SDL_EndGPUCopyPass(copy) assert(copy)
#define SDL_CreateGPUGraphicsPipeline(...) (fail_pipeline ? (++failed_creations, nullptr) : reinterpret_cast<SDL_GPUGraphicsPipeline *>(1))
#define SDL_CreateGPUSampler(...) (fail_sampler ? (++failed_creations, nullptr) : reinterpret_cast<SDL_GPUSampler *>(1))
#define SDL_BeginGPURenderPass(...) (fail_render ? nullptr : reinterpret_cast<SDL_GPURenderPass *>(1))
#define SDL_PushGPUVertexUniformData(...) ((void)0)
#define SDL_BindGPUGraphicsPipeline(...) ((void)0)
#define SDL_SetGPUScissor(...) ((void)0)
#define SDL_BindGPUVertexBuffers(...) ((void)0)
#define SDL_BindGPUFragmentSamplers(...) ((void)0)
#define SDL_PushGPUFragmentUniformData(...) ((void)0)
#define SDL_DrawGPUPrimitives(pass, count, instances, first, ...) (assert(pass), encoded.push_back(count))
#define SDL_EndGPURenderPass(pass) assert(pass)
#define SDL_SubmitGPUCommandBuffer(cmd) submit()
#define SDL_SubmitGPUCommandBufferAndAcquireFence(cmd) (submit() ? reinterpret_cast<SDL_GPUFence *>(1) : nullptr)
#define SDL_WaitForGPUFences(...) true
#define SDL_ReleaseGPUFence(...) ((void)0)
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
static bool allow_xlate_fault = false;
guest_xlate_status_t guest_xlate_data(uint32_t ea, uint32_t size, bool, uint32_t,
                                      uint8_t **out, uint32_t *, uint32_t *)
{
	if (uint64_t(ea) + size > sizeof(ram)) {
		if (allow_xlate_fault)
			return GUEST_XLATE_UNSERVED;
		assert(uint64_t(ea) + size <= sizeof(ram));
	}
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
	a->w = a->h = b->w = b->h = 1;
	targets = {a, b};
	State state;
	state.texture = TextureNewLevels(1, 1, 1);
	void *other = TextureNewLevels(1, 1, 1);
	Draw(a, state, input.data(), input.size());
	assert(submissions == 1 && upload.size() == bytes);
	assert(submitted.size() == 1 && submitted[0] == rave_gpu::kMaxVertices);
	assert(a->verts.size() == 3 && a->batches.front().first == 0);
	Draw(b, state, input.data(), 3);
	fail_command = true;
	Draw(a, state, input.data(), rave_gpu::kMaxVertices);
	assert(a->verts.size() == 3);
	fail_command = false;
	fail_submit = true;
	TextureDelete(state.texture);
	assert(dead_textures.size() == 1 && !releases);
	TargetDelete(a);
	assert(!releases);
	assert(!TextureNewLevels(1, 1, 1));
	TextureDelete(other);
	assert(releases == 1);
	assert(submitted.size() == 1);
	fail_submit = false;
	Draw(b, State{}, input.data(), 3);
	assert(releases == 2 && dead_textures.empty());
	assert(submitted.size() == 2 && submitted.back() == 3);
	assert(b->verts.size() == 3 && !b->batches.front().state.texture);
	TargetDelete(b);
	void *refill = TextureNewLevels(1, 1, 1);
	assert(refill);
	TextureDelete(refill);
}

static void retries()
{
	using namespace rave_gpu;
	auto *t = new Target{};
	t->w = t->h = 1;
	targets.push_back(t);
	State state;
	state.texture = TextureNewLevels(1, 1, 1);
	Vertex vertices[6] = {};
	const float bg[4] = {1, 0, 0, 0};
	Clear(t, true, true, bg);
	Draw(t, state, vertices, 6);
	uint32 pixel = 0;
	submitted.clear();
	const unsigned before = attempts;
	fail_copy_at = 1;
	assert(!Finish(t, &pixel));
	fail_copy_at = 2;
	assert(!Finish(t, &pixel));
	fail_copy_at = 0;
	fail_render = true;
	assert(!Finish(t, &pixel));
	assert(attempts == before);
	fail_render = false;
	fail_submit = true;
	assert(!FinishLater(t));
	const float replacement[4] = {};
	Clear(t, true, false, replacement);
	assert(!TextureUpdateRect(state.texture, 0, 0, 0, 1, 1, &pixel));
	assert(attempts == before + 3 && !uploads && submitted.empty());
	assert(t->clear_color && t->clear_depth && t->bg[0] == 1);
	assert(t->verts.size() == 6 && t->batches.size() == 1);
	fail_submit = false;
	fail_readback = true;
	assert(!Finish(t, &pixel));
	assert(!t->clear_color && !t->clear_depth && t->batches.empty());
	fail_readback = false;
	assert(Finish(t, &pixel));
	assert(submitted.size() == 1 && submitted[0] == 6);

	fail_command = true;
	assert(!TextureUpdateRect(state.texture, 0, 0, 0, 1, 1, &pixel));
	fail_command = false;
	fail_copy_at = 1;
	assert(!TextureUpdateRect(state.texture, 0, 0, 0, 1, 1, &pixel));
	fail_copy_at = 0;
	assert(!uploads);
	Draw(t, state, vertices, 3);
	assert(TextureUpdateRect(state.texture, 0, 0, 0, 1, 1, &pixel));
	assert(uploads == 1 && submitted.size() == 2 && submitted.back() == 3);
	TextureDelete(state.texture);
	TargetDelete(t);
}

// Lines 'work' writes to stderr
template <typename Work> static unsigned stderr_lines(Work work)
{
	FILE *log = tmpfile();
	assert(log);
	fflush(stderr);
	const int saved = dup(STDERR_FILENO);
	assert(saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
	work();
	fflush(stderr);
	dup2(saved, STDERR_FILENO);
	close(saved);
	rewind(log);
	unsigned lines = 0;
	for (int c; (c = fgetc(log)) != EOF; )
		lines += c == '\n';
	fclose(log);
	return lines;
}

// A state the driver never accepts must not hold the target's other work back
// forever, and one it accepts on a later attempt must still be drawn.
static void rejected_states()
{
	using namespace rave_gpu;
	pipelines.clear();
	samplers.clear();
	auto *t = new Target{};
	t->w = t->h = 1;
	targets.push_back(t);
	const State good;
	State bad;
	bad.z_func = 3;				// Its own pipeline key
	Vertex vertices[6] = {};
	uint32 pixel = 0;
	Draw(t, good, vertices, 3);
	assert(Finish(t, &pixel));	// Caches the good pipeline and the sampler

	// Transient: the batch survives the failures and is drawn once
	submitted.clear();
	fail_pipeline = true;
	Draw(t, bad, vertices, 6);
	for (int i = 0; i < kMaxStateFailures; i++)
		assert(!Finish(t, &pixel) && t->batches.size() == 1);
	fail_pipeline = false;
	assert(Finish(t, &pixel));
	assert(submitted.size() == 1 && submitted[0] == 6);

	// Persistent: only the rejected batch is dropped, and later frames with
	// it do not stall again
	pipelines.clear();
	Draw(t, good, vertices, 3);
	assert(Finish(t, &pixel));
	for (bool *fail : {&fail_pipeline, &fail_sampler}) {
		if (fail == &fail_sampler)
			samplers.clear();
		submitted.clear();
		*fail = true;
		Draw(t, good, vertices, 3);
		Draw(t, bad, vertices, 6);
		int tries = 1;
		failed_creations = 0;
		const unsigned first_lines = stderr_lines([&]() {
			while (!Finish(t, &pixel))
				assert(++tries <= kMaxStateFailures + 1);
		});
		assert(first_lines == kMaxStateFailures + 1u && failed_creations == first_lines);
		assert(tries == kMaxStateFailures + 1 && t->batches.empty());
		// The sampler is shared by both states, so losing it loses both
		assert(submitted.size() == (fail == &fail_pipeline ? 1u : 0u));
		if (fail == &fail_pipeline) {	// A good flush does not renew the retries
			Draw(t, good, vertices, 3);
			assert(Finish(t, &pixel));
		}
		Draw(t, bad, vertices, 6);
		assert(Finish(t, &pixel) && t->batches.empty());

		// Once given up on, frames cost neither creation nor log, bar one
		// silent attempt in every kRefusedRetryInterval uses
		failed_creations = 0;
		const unsigned later_lines = stderr_lines([&]() {
			for (unsigned i = 0; i < 3 * kRefusedRetryInterval; i++) {
				Draw(t, bad, vertices, 6);
				assert(Finish(t, &pixel) && t->batches.empty());
			}
		});
		assert(later_lines == 0);
		assert(failed_creations == 3);

		// That attempt is what brings the state back if the driver recovers
		*fail = false;
		submitted.clear();
		for (unsigned i = 0; submitted.empty(); i++) {
			assert(i < kRefusedRetryInterval);
			Draw(t, bad, vertices, 6);
			assert(Finish(t, &pixel));
		}
		assert(submitted.size() == 1 && submitted[0] == 6);
		pipelines.clear();
		Draw(t, good, vertices, 3);
		assert(Finish(t, &pixel));
	}
	TargetDelete(t);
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
	fail_command = true;
	image(1);
	assert(error() == GL_OUT_OF_MEMORY && old == bound_texture(c).gpu);
	assert(p.shared->texture_bytes == kTextureBudget - 64);
	fail_command = false;
	image(1);
	assert(!error() && p.shared->texture_bytes == 47 * 5592404ull + 4);
	unsigned before = releases;
	destroy_context(p);
	assert(releases == before + 48);
	p.shared = SharedNew();
	c = p.context = ContextNew(p.shared, {}, false);
	image(1);
	auto *target = new rave_gpu::Target{};
	target->w = target->h = 1;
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
	fail_command = false;
	bind(2);
	image(1);
	assert(error() == GL_OUT_OF_MEMORY && !bound_texture(c).gpu);
	OpenGLSpikeReset();
	assert(releases == before + 50 && rave_gpu::dead_textures.empty());
}

static void cva_lock_bounds()
{
	using namespace gl;
	Process &p = processes[2];
	p.shared = SharedNew();
	Context *c = p.context = ContextNew(p.shared, {}, false, true);
	Arg args[4] = {};
	auto error = [&]() { return ContextCall(c, F_glGetError, args, 0); };
	auto lock = [&](int32 first, int32 count) {
		args[0].u = static_cast<uint32>(first);
		args[1].u = static_cast<uint32>(count);
		ContextCall(c, F_glLockArraysEXT, args, 0);
	};

	// Reject negative first, negative count, count > MAX_LOCK_VERTICES, and first + count overflow.
	const std::pair<int32, int32> bad_ranges[] = {
		{-1, 4}, {INT32_MIN, 1}, {0, -1}, {0, INT32_MIN},
		{0, MAX_LOCK_VERTICES + 1}, {0, INT32_MAX},
		{INT32_MAX, 1}, {INT32_MAX - 5, 10},
	};
	for (const auto &range : bad_ranges) {
		lock(range.first, range.second);
		assert(error() == GL_INVALID_VALUE);
		assert(c->lock_count == 0 && c->lock_cache.empty());
	}

	// Valid lock, then verify invalid calls do not clobber active lock state.
	lock(2, 8);
	assert(error() == GL_NO_ERROR && c->lock_first == 2 && c->lock_count == 8);
	lock(-1, 4);
	assert(error() == GL_INVALID_VALUE && c->lock_first == 2 && c->lock_count == 8);

	// Reject lock/unlock inside glBegin..glEnd.
	args[0].u = GL_TRIANGLES;
	ContextCall(c, F_glBegin, args, 0);
	lock(0, 4);
	assert(error() == GL_INVALID_OPERATION && c->lock_first == 2 && c->lock_count == 8);
	ContextCall(c, F_glUnlockArraysEXT, args, 0);
	assert(error() == GL_INVALID_OPERATION && c->lock_first == 2 && c->lock_count == 8);
	// Negative glArrayElement index must not trigger signed overflow against high lock_first.
	c->lock_first = INT32_MAX - 10;
	c->lock_count = 4;
	args[0].u = static_cast<uint32>(-1);
	ContextCall(c, F_glArrayElement, args, 0);
	ContextCall(c, F_glEnd, args, 0);

	// count == 0 cleanly clears an active lock without error.
	lock(0, 0);
	assert(error() == GL_NO_ERROR && c->lock_count == 0 && c->lock_first == 0);

	// mvp_serial wraparound clears lock_serial so wrapped serial 1 cannot alias stale entries.
	lock(0, 4);
	assert(error() == GL_NO_ERROR);
	c->lock_serial[0] = 1;
	c->mvp_serial = UINT32_MAX;
	c->matrix_mode = 0;
	matrix_changed(c);
	assert(c->mvp_serial == 1 && c->lock_serial[0] == 0);

	// PopClientAttrib restores client array pointers and must invalidate lock_serial.
	c->lock_serial[0] = c->mvp_serial;
	ContextCall(c, F_glPushClientAttrib, args, 0);
	ContextCall(c, F_glPopClientAttrib, args, 0);
	assert(c->lock_serial[0] == 0);

	// Unlock clears lock state.
	ContextCall(c, F_glUnlockArraysEXT, args, 0);
	assert(error() == GL_NO_ERROR && c->lock_count == 0 && c->lock_first == 0);

	// When CVA is disabled on the context, glLockArraysEXT is ignored.
	destroy_context(p);
	p.shared = SharedNew();
	c = p.context = ContextNew(p.shared, {}, false, false);
	lock(0, 4);
	assert(c->lock_count == 0 && c->lock_cache.empty());
	OpenGLSpikeReset();
}

static void read_page_cache_bounds()
{
	opengl_spike::ReadPageCache cache;
	uint8_t scratch[32] = {};
	ram[0x1ff8] = 0x11;
	ram[0x1fff] = 0x22;
	ram[0x2000] = 0x33;
	ram[0x2007] = 0x44;

	// Single-page span stays inline (returns direct pointer into translated page).
	const uint8_t *exact = cache.ReadInlineOrCopy(0, 0x1ff0u, 16u, scratch);
	assert(exact == ram + 0x1ff0u);
	assert(cache.ReadInlineOrCopy(0, 0x1010u, 0u, scratch) == ram + 0x1010u);

	// Cross-page span copies into caller scratch.
	const uint8_t *cross = cache.ReadInlineOrCopy(0, 0x1ff8u, 16u, scratch);
	assert(cross == scratch && scratch[0] == 0x11 && scratch[7] == 0x22 &&
	       scratch[8] == 0x33 && scratch[15] == 0x44);

	// Guard against 32-bit uint32_t wrap in offset + size <= 4096u:
	// - (ea=16, size=0xFFFFFFF0u) reaches exactly 2^32 (passes ea+size <= 2^32)
	//   and wraps uint32_t(16 + 0xFFFFFFF0u) == 0 <= 4096u; must NOT return an
	//   inline single-page pointer and must fail cleanly via ReadRam.
	// - (ea=16, size=0xFFFFFFF8u) exceeds 2^32 and also wraps uint32_t(offset + size).
	// - (ea=4, size=0xFFFFFFFCu) and (ea=0xFFC, size=0xFFFFF004u) also hit 2^32 wrap.
	// Size big_scratch to sizeof(ram) because ReadRam copies valid leading pages
	// before failing on the first unmapped page at 0x4000.
	std::vector<uint8_t> big_scratch(sizeof(ram), 0);
	allow_xlate_fault = true;
	assert(cache.ReadInlineOrCopy(0, 0u, 16u, big_scratch.data()) == nullptr);
	assert(cache.ReadInlineOrCopy(0, 16u, 0xFFFFFFF8u, big_scratch.data()) == nullptr);
	assert(cache.ReadInlineOrCopy(0, 16u, 0xFFFFFFF0u, big_scratch.data()) == nullptr);
	assert(cache.ReadInlineOrCopy(0, 4u, 0xFFFFFFFCu, big_scratch.data()) == nullptr);
	assert(cache.ReadInlineOrCopy(0, 0x0FFCu, 0xFFFFF004u, big_scratch.data()) == nullptr);
	allow_xlate_fault = false;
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
	read_page_cache_bounds();
	batches();
	retries();
	rejected_states();
	textures();
	cva_lock_bounds();
}
