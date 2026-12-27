// Offline contract test for Hosted OpenGL readback, clipping/padding, failure
// cleanup, and guest-memory vector ABI boundaries (Issue #205 Wave 1).
#include "sysdeps.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// --- Controllable SDL3 GPU transfer/fence/render stubs ---

static bool g_fail_command = false;
static bool g_fail_texture = false;
static bool g_fail_render = false;
static bool g_fail_submit = false;
static bool g_fail_readback = false;
static bool g_fail_wait_fence = false;

static unsigned g_fences_created = 0;
static unsigned g_fences_released = 0;
static unsigned g_wait_fence_calls = 0;
static unsigned g_map_readback_calls = 0;
static unsigned g_unmap_readback_calls = 0;
static unsigned g_download_copies = 0;
static unsigned g_submissions = 0;
static unsigned g_draws_encoded = 0;

static uintptr_t g_next_handle = 100;
static std::vector<uint8_t> g_upload_buf;
static std::vector<uint8_t> g_download_buf;
static uint32_t g_sim_fb_argb = 0xFF000000u;
static uint32_t g_next_draw_argb = 0xFF00FF00u;
static SDL_GPUTransferBuffer *const kUploadHandle = reinterpret_cast<SDL_GPUTransferBuffer *>(1);
static SDL_GPUTransferBuffer *const kDownloadHandle = reinterpret_cast<SDL_GPUTransferBuffer *>(2);

static uint8_t to_u8(float c)
{
	const float clamped = std::max(0.0f, std::min(1.0f, c));
	return static_cast<uint8_t>(std::lround(clamped * 255.0f));
}

static uint32_t argb_from_fcolor(const SDL_FColor &c)
{
	return (uint32_t(to_u8(c.a)) << 24) |
	       (uint32_t(to_u8(c.r)) << 16) |
	       (uint32_t(to_u8(c.g)) << 8) |
	       uint32_t(to_u8(c.b));
}

static SDL_GPUTransferBuffer *test_create_tb(const SDL_GPUTransferBufferCreateInfo *ci)
{
	if (ci->usage == SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD) {
		g_download_buf.resize(std::max(g_download_buf.size(), size_t(ci->size)));
		return kDownloadHandle;
	}
	g_upload_buf.resize(std::max(g_upload_buf.size(), size_t(ci->size)));
	return kUploadHandle;
}

static void *test_map_tb(SDL_GPUTransferBuffer *buf, bool cycle)
{
	if (buf == kDownloadHandle && !cycle) {
		++g_map_readback_calls;
		if (g_fail_readback)
			return nullptr;
		return g_download_buf.data();
	}
	return g_upload_buf.data();
}

static void test_unmap_tb(SDL_GPUTransferBuffer *buf)
{
	if (buf == kDownloadHandle)
		++g_unmap_readback_calls;
}

static SDL_GPURenderPass *test_begin_render_pass(const SDL_GPUColorTargetInfo *color)
{
	if (g_fail_render)
		return nullptr;
	if (color && color->load_op == SDL_GPU_LOADOP_CLEAR)
		g_sim_fb_argb = argb_from_fcolor(color->clear_color);
	return reinterpret_cast<SDL_GPURenderPass *>(1);
}

static void test_draw_primitives(SDL_GPURenderPass *pass, Uint32 count)
{
	assert(pass);
	++g_draws_encoded;
	if (count > 0)
		g_sim_fb_argb = g_next_draw_argb;
}

static void test_download_from_tex(SDL_GPUCopyPass *copy, const SDL_GPUTextureRegion *src)
{
	assert(copy && src);
	++g_download_copies;
	const size_t pixels = size_t(src->w) * size_t(src->h);
	if (g_download_buf.size() < pixels * 4)
		g_download_buf.resize(pixels * 4);
	for (size_t i = 0; i < pixels; ++i) {
		g_download_buf[i * 4 + 0] = static_cast<uint8_t>(g_sim_fb_argb);
		g_download_buf[i * 4 + 1] = static_cast<uint8_t>(g_sim_fb_argb >> 8);
		g_download_buf[i * 4 + 2] = static_cast<uint8_t>(g_sim_fb_argb >> 16);
		g_download_buf[i * 4 + 3] = static_cast<uint8_t>(g_sim_fb_argb >> 24);
	}
}

static bool test_submit_cmd(SDL_GPUCommandBuffer *cmd)
{
	assert(cmd);
	if (g_fail_submit)
		return false;
	++g_submissions;
	return true;
}

static SDL_GPUFence *test_submit_and_fence(SDL_GPUCommandBuffer *cmd)
{
	if (!test_submit_cmd(cmd))
		return nullptr;
	return reinterpret_cast<SDL_GPUFence *>(++g_fences_created);
}

static bool test_wait_fences(Uint32 num_fences)
{
	g_wait_fence_calls += num_fences;
	return !g_fail_wait_fence;
}

static void test_release_fence(SDL_GPUFence *fence)
{
	if (fence)
		++g_fences_released;
}

#define SDL_CreateGPUTexture(d, ci) (g_fail_texture ? nullptr : reinterpret_cast<SDL_GPUTexture *>(++g_next_handle))
#define SDL_ReleaseGPUTexture(d, tex) ((void)0)
#define SDL_CreateGPUBuffer(d, ci) reinterpret_cast<SDL_GPUBuffer *>(1)
#define SDL_ReleaseGPUBuffer(d, buf) ((void)0)
#define SDL_CreateGPUTransferBuffer(d, ci) test_create_tb(ci)
#define SDL_ReleaseGPUTransferBuffer(d, buf) ((void)0)
#define SDL_MapGPUTransferBuffer(d, buf, cycle) test_map_tb(buf, cycle)
#define SDL_UnmapGPUTransferBuffer(d, buf) test_unmap_tb(buf)
#define SDL_AcquireGPUCommandBuffer(d) (g_fail_command ? nullptr : reinterpret_cast<SDL_GPUCommandBuffer *>(1))
#define SDL_CancelGPUCommandBuffer(cmd) assert(cmd)
#define SDL_BeginGPUCopyPass(cmd) (assert(cmd), reinterpret_cast<SDL_GPUCopyPass *>(1))
#define SDL_UploadToGPUTexture(pass, ...) assert(pass)
#define SDL_UploadToGPUBuffer(copy, src, dst, cycle) assert(copy && (dst)->size <= g_upload_buf.size())
#define SDL_DownloadFromGPUTexture(copy, src, dst) test_download_from_tex(copy, src)
#define SDL_EndGPUCopyPass(copy) assert(copy)
#define SDL_CreateGPUGraphicsPipeline(...) reinterpret_cast<SDL_GPUGraphicsPipeline *>(1)
#define SDL_CreateGPUSampler(...) reinterpret_cast<SDL_GPUSampler *>(1)
#define SDL_BeginGPURenderPass(cmd, color, n, depth) test_begin_render_pass(color)
#define SDL_PushGPUVertexUniformData(...) ((void)0)
#define SDL_BindGPUGraphicsPipeline(...) ((void)0)
#define SDL_SetGPUScissor(...) ((void)0)
#define SDL_BindGPUVertexBuffers(...) ((void)0)
#define SDL_BindGPUFragmentSamplers(...) ((void)0)
#define SDL_PushGPUFragmentUniformData(...) ((void)0)
#define SDL_DrawGPUPrimitives(pass, count, instances, first, ...) test_draw_primitives(pass, count)
#define SDL_EndGPURenderPass(pass) assert(pass)
#define SDL_SubmitGPUCommandBuffer(cmd) test_submit_cmd(cmd)
#define SDL_SubmitGPUCommandBufferAndAcquireFence(cmd) test_submit_and_fence(cmd)
#define SDL_WaitForGPUFences(d, wait_all, fences, n) test_wait_fences(n)
#define SDL_ReleaseGPUFence(d, fence) test_release_fence(fence)
#define SDL_GetGPUDeviceDriver(d) "test-gpu"

#include "rave/rave_gpu.cpp"

// --- Real guest RAM/scanout backing + recording guest_xlate_data ---

#include "cpu_emulation.h"
#include "guest_xlate.h"

static constexpr uint32_t kGuestRamBase = 0x00100000u;
static constexpr uint32_t kGuestRamSize = 0x00100000u;
uint32 RAMBase = kGuestRamBase;
uint32 RAMSize = kGuestRamSize;
uint8 *RAMBaseHost = nullptr;
uint32 ROMBase = 0;
uint8 *ROMBaseHost = nullptr;

static std::array<uint8_t, kGuestRamSize> g_guest_ram;

struct GuestPageMapping {
	uint8_t *host = nullptr;
	bool writable = true;
	guest_xlate_status_t fault = GUEST_XLATE_OK;
};

struct XlateTouch {
	uint32_t ea;
	uint32_t size;
	bool write;
	guest_xlate_status_t status;
};

static std::map<uint32_t, GuestPageMapping> g_page_map;
static std::vector<XlateTouch> g_xlate_log;

static void reset_xlate()
{
	g_page_map.clear();
	g_xlate_log.clear();
}

static void map_guest_page(uint32_t page_base, uint8_t *host_page,
                           bool writable = true,
                           guest_xlate_status_t fault = GUEST_XLATE_OK)
{
	assert((page_base & 4095u) == 0);
	g_page_map[page_base] = {host_page, writable, fault};
}

guest_xlate_status_t guest_xlate_data(uint32_t ea, uint32_t size, bool write, uint32_t,
                                      uint8_t **out, uint32_t *out_pa, uint32_t *out_contig)
{
	const uint32_t page = ea & ~4095u;
	const uint32_t offset = ea & 4095u;
	const uint32_t remain = 4096u - offset;
	guest_xlate_status_t status = GUEST_XLATE_UNSERVED;
	uint8_t *host = nullptr;
	auto it = g_page_map.find(page);
	if (it != g_page_map.end()) {
		if (it->second.fault != GUEST_XLATE_OK) {
			status = it->second.fault;
		} else if (write && !it->second.writable) {
			status = GUEST_XLATE_FAULT;
		} else if (size > remain) {
			status = GUEST_XLATE_STRADDLE;
		} else {
			status = GUEST_XLATE_OK;
			host = it->second.host + offset;
		}
	} else if (ea >= kGuestRamBase && uint64_t(ea - kGuestRamBase) + size <= kGuestRamSize && size <= remain) {
		status = GUEST_XLATE_OK;
		host = g_guest_ram.data() + (ea - kGuestRamBase);
	}
	g_xlate_log.push_back({ea, size, write, status});
	if (status != GUEST_XLATE_OK)
		return status;
	if (out)
		*out = host;
	if (out_pa)
		*out_pa = ea;
	if (out_contig)
		*out_contig = remain;
	return GUEST_XLATE_OK;
}

static size_t count_xlate_touches_on_page(uint32_t page_base)
{
	size_t n = 0;
	for (const XlateTouch &t : g_xlate_log) {
		if ((t.ea & ~4095u) == page_base)
			++n;
	}
	return n;
}

static uint8 *test_mac2host(uint32 addr)
{
	assert(addr >= kGuestRamBase && addr - kGuestRamBase < kGuestRamSize);
	return g_guest_ram.data() + (addr - kGuestRamBase);
}

static void test_write_mac8(uint32 addr, uint32 v)
{
	*test_mac2host(addr) = static_cast<uint8>(v);
}

static void test_write_mac32(uint32 addr, uint32 v)
{
	uint8 *p = test_mac2host(addr);
	p[0] = static_cast<uint8>(v >> 24);
	p[1] = static_cast<uint8>(v >> 16);
	p[2] = static_cast<uint8>(v >> 8);
	p[3] = static_cast<uint8>(v);
}

static void *test_host2mac_memcpy(uint32 dest, const void *src, size_t n)
{
	return std::memcpy(test_mac2host(dest), src, n);
}

#undef WriteMacInt8
#undef WriteMacInt32
#undef Mac2HostAddr
#undef Host2Mac_memcpy
#define WriteMacInt8(addr, v) test_write_mac8(addr, v)
#define WriteMacInt32(addr, v) test_write_mac32(addr, v)
#define Mac2HostAddr(addr) test_mac2host(addr)
#define Host2Mac_memcpy(dest, src, n) test_host2mac_memcpy(dest, src, n)

#include "thunks.h"
uint32 SheepMem::page_size = 4096;
uintptr SheepMem::zero_page = 0;
uintptr SheepMem::base = kGuestRamBase;
uintptr SheepMem::data = kGuestRamBase + kGuestRamSize - 0x10000u;
uintptr SheepMem::proc = kGuestRamBase + kGuestRamSize - 0x20000u;

// --- Controllable QuickDraw / DisplayMode fixtures ---

#include "quickdraw_target.h"

static uint64_t g_mode_generation = 1;
static opengl_spike::DisplayModeGeometry g_active_mode;
static opengl_spike::WindowTarget g_window_fixture;
static opengl_spike::TargetStatus g_window_status = opengl_spike::TargetStatus::Ok;
static bool g_window_ok = true;

uint64_t VideoDisplayModeGeneration(void)
{
	return g_mode_generation;
}

namespace opengl_spike {

bool ReadActiveDisplayMode(DisplayModeGeometry &mode)
{
	mode = g_active_mode;
	mode.mode_generation = g_mode_generation;
	return mode.valid();
}

bool ReadWindowTarget(const OpenGLSpikeCall &, uint32_t, WindowTarget &target,
                      const BufferRect *, bool, TargetStatus *out_status,
                      DisplayModeGeometry *out_active_mode)
{
	DisplayModeGeometry active = g_active_mode;
	active.mode_generation = g_mode_generation;
	if (out_active_mode)
		*out_active_mode = active;
	if (out_status)
		*out_status = g_window_status;
	if (!g_window_ok)
		return false;
	target = g_window_fixture;
	target.mode = active;
	return true;
}

} // namespace opengl_spike

#include "opengl/gl_context.cpp"
#include "opengl_spike.cpp"

// --- Helpers for dispatching guest OpenGL calls ---

static constexpr uint32_t kToc = 0x12340000u;
static constexpr uint32_t kTestPort = 0x00110000u;
static constexpr uint32_t kScanoutBase = kGuestRamBase + 0x00040000u;

static uint32_t f32_bits(float v)
{
	uint32_t bits = 0;
	std::memcpy(&bits, &v, sizeof(bits));
	return bits;
}

static void write_be_f32(uint8_t *dst, float v)
{
	write_be32(dst, f32_bits(v));
}

static OpenGLSpikeCall make_call(uint32_t selector,
                                 uint32_t r0 = 0, uint32_t r1 = 0,
                                 uint32_t r2 = 0, uint32_t r3 = 0,
                                 uint32_t r4 = 0)
{
	OpenGLSpikeCall call{};
	call.selector = selector;
	call.toc = kToc;
	call.sp = kGuestRamBase + 0x00010000u;
	call.msr = 0x00003032u;
	call.gpr[0] = r0;
	call.gpr[1] = r1;
	call.gpr[2] = r2;
	call.gpr[3] = r3;
	call.gpr[4] = r4;
	return call;
}

static void reset_test_world()
{
	OpenGLSpikeReset();
	rave_gpu::tried = true;
	rave_gpu::device = reinterpret_cast<SDL_GPUDevice *>(1);
	g_fail_command = g_fail_texture = g_fail_render = g_fail_submit = false;
	g_fail_readback = g_fail_wait_fence = false;
	g_fences_created = g_fences_released = g_wait_fence_calls = 0;
	g_map_readback_calls = g_unmap_readback_calls = g_download_copies = 0;
	g_submissions = g_draws_encoded = 0;
	g_sim_fb_argb = 0xFF000000u;
	g_next_draw_argb = 0xFF00FF00u;
	g_guest_ram.fill(0);
	reset_xlate();

	g_mode_generation = 1;
	g_active_mode = {kScanoutBase, 1, 16, 16, 64, 32, 1};
	g_window_status = opengl_spike::TargetStatus::Ok;
	g_window_ok = true;
	g_window_fixture = {
		kScanoutBase, 64,
		{0, 0, 16, 16},
		{0, 0, 8, 8},
		{0, 0, 8, 8},
		{},
		g_active_mode,
	};
}

static void init_offscreen_context(uint32_t w, uint32_t h, uint32_t pitch, uint32_t guest_base)
{
	OpenGLSpikeDispatch(make_call(gl::F_INIT));
	uint8_t *attrs = test_mac2host(kGuestRamBase + 0x1000u);
	write_be32(attrs + 0, kRGBA);
	write_be32(attrs + 4, kDepthSize);
	write_be32(attrs + 8, 16);
	write_be32(attrs + 12, 0);
	const uint32_t fmt = OpenGLSpikeDispatch(
		make_call(gl::F_aglChoosePixelFormat, 0, 0, kGuestRamBase + 0x1000u));
	assert(fmt == kFormat);
	const uint32_t ctx = OpenGLSpikeDispatch(make_call(gl::F_aglCreateContext, fmt, 0));
	assert(ctx == kContext);
	assert(OpenGLSpikeDispatch(make_call(gl::F_aglSetOffScreen, ctx, w, h, pitch, guest_base)) == 1);
	assert(OpenGLSpikeDispatch(make_call(gl::F_aglSetCurrentContext, ctx)) == 1);
}

static void init_window_context()
{
	OpenGLSpikeDispatch(make_call(gl::F_INIT));
	uint8_t *attrs = test_mac2host(kGuestRamBase + 0x1000u);
	write_be32(attrs + 0, kRGBA);
	write_be32(attrs + 4, kDoubleBuffer);
	write_be32(attrs + 8, kDepthSize);
	write_be32(attrs + 12, 16);
	write_be32(attrs + 16, 0);
	const uint32_t fmt = OpenGLSpikeDispatch(
		make_call(gl::F_aglChoosePixelFormat, 0, 0, kGuestRamBase + 0x1000u));
	assert(fmt == kFormat);
	const uint32_t ctx = OpenGLSpikeDispatch(make_call(gl::F_aglCreateContext, fmt, 0));
	assert(ctx == kContext);
	assert(OpenGLSpikeDispatch(make_call(gl::F_aglSetDrawable, ctx, kTestPort)) == 1);
	assert(OpenGLSpikeDispatch(make_call(gl::F_aglSetCurrentContext, ctx)) == 1);
}

static void clear_color_and_clear(float r, float g, float b, float a)
{
	OpenGLSpikeCall cc = make_call(gl::F_glClearColor);
	cc.fpr[0] = r; cc.fpr[1] = g; cc.fpr[2] = b; cc.fpr[3] = a;
	OpenGLSpikeDispatch(cc);
	OpenGLSpikeDispatch(make_call(gl::F_glClear, kColorBuffer));
}

// ============================================================================
// Readback Contracts (SPEC §4.2)
// ============================================================================

static void contract_readback_stale_frame_rejection()
{
	reset_test_world();
	// 1a/1b: rave_gpu FinishLater + intervening Draw or Clear before Finish.
	using namespace rave_gpu;
	void *vt = TargetNew(2, 2);
	assert(vt);
	auto *t = static_cast<Target *>(vt);
	const float red[4] = {1.0f, 1.0f, 0.0f, 0.0f};
	const float blue[4] = {1.0f, 0.0f, 0.0f, 1.0f};
	std::array<uint32_t, 4> pixels{};

	// Baseline FinishLater -> Finish without intervening work returns red.
	Clear(t, true, true, red);
	assert(FinishLater(t));
	assert(t->fence != nullptr && g_fences_created == 1 && g_fences_released == 0);
	assert(Finish(t, pixels.data()));
	assert(t->fence == nullptr && g_fences_released == 1);
	assert(pixels[0] == 0xFFFF0000u);

	// Intervening Draw invalidates queued FinishLater frame (red) -> returns Draw frame (green).
	Clear(t, true, true, red);
	assert(FinishLater(t));
	assert(t->fence != nullptr && g_fences_created == 2 && g_fences_released == 1);
	g_next_draw_argb = 0xFF11AA22u;
	Vertex tri[3] = {};
	Draw(t, State{}, tri, 3);
	pixels.fill(0);
	assert(Finish(t, pixels.data()));
	assert(t->fence == nullptr && g_fences_created == 3 && g_fences_released == 3);
	for (uint32_t px : pixels)
		assert(px == 0xFF11AA22u);

	// Intervening Clear invalidates queued FinishLater frame -> returns new Clear frame (blue).
	Clear(t, true, true, red);
	assert(FinishLater(t));
	assert(t->fence != nullptr && g_fences_created == 4 && g_fences_released == 3);
	Clear(t, true, false, blue);
	pixels.fill(0);
	assert(Finish(t, pixels.data()));
	assert(t->fence == nullptr && g_fences_created == 5 && g_fences_released == 5);
	for (uint32_t px : pixels)
		assert(px == 0xFF0000FFu);

	TargetDelete(t);

	// 1c/1d: Window ModeMismatch on present_window (aglSwapBuffers) & aglUpdateContext.
	reset_test_world();
	init_window_context();
	uint8_t *scanout = test_mac2host(kScanoutBase);
	std::memset(scanout, 0x5A, 16 * 64);
	clear_color_and_clear(1.0f, 0.0f, 0.0f, 1.0f);
	// Bumping VideoDisplayModeGeneration() triggers ModeMismatch in present_window.
	g_mode_generation = 2;
	g_window_status = opengl_spike::TargetStatus::ModeMismatch;
	g_window_ok = false;
	OpenGLSpikeDispatch(make_call(gl::F_aglSwapBuffers, kContext));
	assert(processes[kToc].swaps == 0 && processes[kToc].rejected_swaps == 1);
	assert(processes[kToc].window_port == 0 && !processes[kToc].window_mode.valid());
	assert(OpenGLSpikeDispatch(make_call(gl::F_aglGetError)) == kBadDrawable);
	for (size_t i = 0; i < 16 * 64; ++i)
		assert(scanout[i] == 0x5Au);

	// ModeMismatch on aglUpdateContext clears bound drawable as well.
	reset_test_world();
	init_window_context();
	g_mode_generation = 2;
	g_window_status = opengl_spike::TargetStatus::ModeMismatch;
	g_window_ok = false;
	assert(OpenGLSpikeDispatch(make_call(gl::F_aglUpdateContext, kContext)) == 0);
	assert(processes[kToc].window_port == 0 && !processes[kToc].window_mode.valid());
	assert(OpenGLSpikeDispatch(make_call(gl::F_aglGetError)) == kBadDrawable);

	// 1e: UnsupportedDepth (e.g. switch to 16-bit) on aglSwapBuffers clears drawable & touches nothing.
	reset_test_world();
	init_window_context();
	scanout = test_mac2host(kScanoutBase);
	std::memset(scanout, 0x5A, 16 * 64);
	clear_color_and_clear(0.0f, 1.0f, 0.0f, 1.0f);
	g_active_mode.depth = 16;
	g_window_status = opengl_spike::TargetStatus::UnsupportedDepth;
	g_window_ok = false;
	OpenGLSpikeDispatch(make_call(gl::F_aglSwapBuffers, kContext));
	assert(processes[kToc].swaps == 0 && processes[kToc].rejected_swaps == 1);
	assert(processes[kToc].window_port == 0);
	assert(OpenGLSpikeDispatch(make_call(gl::F_aglGetError)) == kBadDrawable);
	for (size_t i = 0; i < 16 * 64; ++i)
		assert(scanout[i] == 0x5Au);
}

static void contract_readback_window_clip_and_coverage()
{
	// 2a: Non-rectangular coverage mask + clip smaller than drawable.
	reset_test_world();
	// 8x8 drawable at (2,2)..(10,10); clip strictly smaller (3,3)..(8,7) -> 5x4.
	g_window_fixture.drawable = {2, 2, 10, 10};
	g_window_fixture.clip = {3, 3, 8, 7};
	g_window_fixture.coverage = {
		1, 1, 0, 1, 0, // y=3
		0, 0, 0, 0, 0, // y=4 (fully obscured row inside clip)
		0, 1, 1, 1, 0, // y=5
		1, 0, 1, 0, 1, // y=6
	};
	init_window_context();
	uint8_t *scanout = test_mac2host(kScanoutBase);
	std::memset(scanout, 0x5A, 16 * 64);
	clear_color_and_clear(0.0f, 1.0f, 0.5f, 1.0f); // expect XRGB = 00 00 FF 80
	OpenGLSpikeDispatch(make_call(gl::F_aglSwapBuffers, kContext));
	assert(processes[kToc].swaps == 1 && processes[kToc].rejected_swaps == 0);
	assert(OpenGLSpikeDispatch(make_call(gl::F_aglGetError)) == 0);

	const uint8_t exp_r = to_u8(0.0f), exp_g = to_u8(1.0f), exp_b = to_u8(0.5f);
	for (int y = 0; y < 16; ++y) {
		for (int x = 0; x < 16; ++x) {
			const uint8_t *px = scanout + y * 64 + x * 4;
			bool should_write = false;
			if (x >= 3 && x < 8 && y >= 3 && y < 7) {
				const size_t idx = size_t(y - 3) * 5 + size_t(x - 3);
				should_write = g_window_fixture.coverage[idx] == 1;
			}
			if (should_write) {
				assert(px[0] == 0x00 && px[1] == exp_r && px[2] == exp_g && px[3] == exp_b);
			} else {
				assert(px[0] == 0x5A && px[1] == 0x5A && px[2] == 0x5A && px[3] == 0x5A);
			}
		}
	}

	// 2b: Fully-clipped window (empty clip rect) still calls ContextRead(nullptr)
	// and never touches scanout.
	reset_test_world();
	g_window_fixture.drawable = {2, 2, 10, 10};
	g_window_fixture.clip = {5, 3, 5, 7}; // clip.right <= clip.left
	init_window_context();
	scanout = test_mac2host(kScanoutBase);
	std::memset(scanout, 0x5A, 16 * 64);
	clear_color_and_clear(1.0f, 1.0f, 1.0f, 1.0f);
	OpenGLSpikeDispatch(make_call(gl::F_aglSwapBuffers, kContext));
	assert(processes[kToc].swaps == 1 && processes[kToc].rejected_swaps == 0);
	assert(OpenGLSpikeDispatch(make_call(gl::F_aglGetError)) == 0);
	assert(g_submissions == 1 && g_download_copies == 0 && g_fences_created == 0 &&
	       g_map_readback_calls == 0); // ContextRead(ctx, nullptr) skipped transfer map
	for (size_t i = 0; i < 16 * 64; ++i)
		assert(scanout[i] == 0x5Au);

	// Also verify front-buffer glFinish on fully-clipped window uses ContextReadLater + ContextRead(nullptr).
	OpenGLSpikeDispatch(make_call(gl::F_glDrawBuffer, gl::GL_FRONT));
	clear_color_and_clear(1.0f, 1.0f, 1.0f, 1.0f);
	OpenGLSpikeDispatch(make_call(gl::F_glFinish));
	assert(g_fences_created == 1 && g_fences_released == 1 && g_wait_fence_calls == 1 &&
	       g_map_readback_calls == 0);
	for (size_t i = 0; i < 16 * 64; ++i)
		assert(scanout[i] == 0x5Au);
}

static void contract_readback_untouched_row_padding()
{
	// 3a: Offscreen present() with pitch > width * 4 preserves 0xA5 row padding.
	reset_test_world();
	constexpr uint32_t w = 5, h = 4, pitch = 32; // 12 bytes padding per row
	constexpr uint32_t off_base = kGuestRamBase + 0x00020000u;
	init_offscreen_context(w, h, pitch, off_base);
	uint8_t *dst = test_mac2host(off_base);
	std::memset(dst, 0xA5, (h + 1) * pitch);
	clear_color_and_clear(0.25f, 0.5f, 0.75f, 1.0f);
	OpenGLSpikeDispatch(make_call(gl::F_aglSwapBuffers, kContext));
	assert(processes[kToc].swaps == 1 && processes[kToc].rejected_swaps == 0);
	const uint8_t r = to_u8(0.25f), g = to_u8(0.5f), b = to_u8(0.75f);
	for (uint32_t y = 0; y < h; ++y) {
		const uint8_t *row = dst + y * pitch;
		for (uint32_t x = 0; x < w; ++x)
			assert(row[x * 4 + 0] == 0 && row[x * 4 + 1] == r && row[x * 4 + 2] == g && row[x * 4 + 3] == b);
		for (uint32_t pad = w * 4; pad < pitch; ++pad)
			assert(row[pad] == 0xA5u);
	}
	for (uint32_t i = 0; i < pitch; ++i)
		assert(dst[h * pitch + i] == 0xA5u);

	// 3b: Window present_window() with pitch > width * 4 preserves 0xA5 row padding.
	reset_test_world();
	constexpr uint32_t ww = 4, wh = 3, wpitch = 28; // 12 bytes padding per row
	g_active_mode = {kScanoutBase, 1, ww, wh, wpitch, 32, 1};
	g_window_fixture = {
		kScanoutBase, wpitch,
		{0, 0, int(ww), int(wh)},
		{0, 0, int(ww), int(wh)},
		{0, 0, int(ww), int(wh)},
		{},
		g_active_mode,
	};
	init_window_context();
	uint8_t *scanout = test_mac2host(kScanoutBase);
	std::memset(scanout, 0xA5, (wh + 1) * wpitch);
	clear_color_and_clear(1.0f, 0.25f, 0.0f, 1.0f);
	OpenGLSpikeDispatch(make_call(gl::F_aglSwapBuffers, kContext));
	assert(processes[kToc].swaps == 1 && processes[kToc].rejected_swaps == 0);
	const uint8_t wr = to_u8(1.0f), wg = to_u8(0.25f), wb = to_u8(0.0f);
	for (uint32_t y = 0; y < wh; ++y) {
		const uint8_t *row = scanout + y * wpitch;
		for (uint32_t x = 0; x < ww; ++x)
			assert(row[x * 4 + 0] == 0 && row[x * 4 + 1] == wr && row[x * 4 + 2] == wg && row[x * 4 + 3] == wb);
		for (uint32_t pad = ww * 4; pad < wpitch; ++pad)
			assert(row[pad] == 0xA5u);
	}
	for (uint32_t i = 0; i < wpitch; ++i)
		assert(scanout[wh * wpitch + i] == 0xA5u);
}

static void contract_readback_map_failure_cleanup()
{
	// 4a: rave_gpu::Finish SDL_MapGPUTransferBuffer null failure cleanup.
	reset_test_world();
	using namespace rave_gpu;
	void *vt = TargetNew(2, 2);
	auto *t = static_cast<Target *>(vt);
	const float bg[4] = {1.0f, 0.8f, 0.4f, 0.2f};
	Clear(t, true, true, bg);
	Vertex tri[3] = {};
	Draw(t, State{}, tri, 3);
	assert(t->verts.size() == 3 && t->batches.size() == 1 && t->clear_color && t->clear_depth);

	std::array<uint32_t, 4> pixels{};
	pixels.fill(0x5A5A5A5Au);
	g_fail_readback = true;
	assert(!Finish(t, pixels.data()));
	assert(t->fence == nullptr);
	assert(g_fences_created == 1 && g_fences_released == 1);
	assert(g_map_readback_calls == 1 && g_unmap_readback_calls == 0);
	assert(t->verts.empty() && t->batches.empty() && !t->clear_color && !t->clear_depth);
	for (uint32_t px : pixels)
		assert(px == 0x5A5A5A5Au);

	// Subsequent Finish after draw state was cleared must not replay old draws.
	g_fail_readback = false;
	const unsigned draws_before = g_draws_encoded;
	assert(Finish(t, pixels.data()));
	assert(g_draws_encoded == draws_before);
	TargetDelete(t);

	// 4b: present() / present_window() with SDL_MapGPUTransferBuffer null failure leaves guest untouched.
	reset_test_world();
	init_window_context();
	uint8_t *scanout = test_mac2host(kScanoutBase);
	std::memset(scanout, 0x5A, 16 * 64);
	clear_color_and_clear(1.0f, 0.0f, 0.0f, 1.0f);
	g_fail_readback = true;
	OpenGLSpikeDispatch(make_call(gl::F_aglSwapBuffers, kContext));
	assert(processes[kToc].swaps == 0 && processes[kToc].rejected_swaps == 1);
	assert(g_fences_created == 1 && g_fences_released == 1);
	assert(g_map_readback_calls == 1 && g_unmap_readback_calls == 0);
	assert(rave_gpu::targets.size() == 1);
	auto *win_t = static_cast<rave_gpu::Target *>(rave_gpu::targets[0]);
	assert(win_t->fence == nullptr && win_t->verts.empty() && win_t->batches.empty() &&
	       !win_t->clear_color && !win_t->clear_depth);
	for (size_t i = 0; i < 16 * 64; ++i)
		assert(scanout[i] == 0x5Au);

	// Offscreen present() under SDL_MapGPUTransferBuffer null failure leaves guest RAM untouched.
	reset_test_world();
	constexpr uint32_t off_base = kGuestRamBase + 0x00020000u;
	init_offscreen_context(8, 8, 32, off_base);
	uint8_t *off_dst = test_mac2host(off_base);
	std::memset(off_dst, 0x5A, 8 * 32);
	clear_color_and_clear(0.0f, 0.0f, 1.0f, 1.0f);
	g_fail_readback = true;
	OpenGLSpikeDispatch(make_call(gl::F_aglSwapBuffers, kContext));
	assert(processes[kToc].swaps == 0 && processes[kToc].rejected_swaps == 1);
	assert(g_fences_created == 1 && g_fences_released == 1);
	assert(g_map_readback_calls == 1 && g_unmap_readback_calls == 0);
	assert(rave_gpu::targets.size() == 1);
	auto *off_t = static_cast<rave_gpu::Target *>(rave_gpu::targets[0]);
	assert(off_t->fence == nullptr && off_t->verts.empty() && off_t->batches.empty() &&
	       !off_t->clear_color && !off_t->clear_depth);
	for (size_t i = 0; i < 8 * 32; ++i)
		assert(off_dst[i] == 0x5Au);
}

static void contract_readback_multipage_final_page_failure()
{
	// 5a: Offscreen present() spanning 3 discontiguous 4 KiB pages where pages 0 & 1
	// succeed and the final page fails translation -> false, zero bytes written,
	// and rave_gpu::Finish is never invoked.
	reset_test_world();
	static std::array<uint8_t, 4096> host_p0, host_p1, host_p2;
	host_p0.fill(0x5A);
	host_p1.fill(0x5A);
	host_p2.fill(0x5A);
	const uint32_t page0 = 0x00200000u;
	const uint32_t page1 = 0x00201000u;
	const uint32_t page2 = 0x00202000u;
	map_guest_page(page0, host_p0.data(), true, GUEST_XLATE_OK);
	map_guest_page(page1, host_p1.data(), true, GUEST_XLATE_OK);
	map_guest_page(page2, host_p2.data(), true, GUEST_XLATE_FAULT);

	// 64x33 with pitch=256 starting near end of page0 -> spans page0, page1, page2.
	const uint32_t base = page0 + 3840u;
	init_offscreen_context(64, 33, 256, base);
	clear_color_and_clear(1.0f, 1.0f, 0.0f, 1.0f);
	const unsigned subs_before = g_submissions;
	const unsigned dl_before = g_download_copies;
	OpenGLSpikeDispatch(make_call(gl::F_aglSwapBuffers, kContext));
	assert(processes[kToc].swaps == 0 && processes[kToc].rejected_swaps == 1);
	assert(g_submissions == subs_before && g_download_copies == dl_before);
	assert(count_xlate_touches_on_page(page0) >= 1);
	assert(count_xlate_touches_on_page(page1) >= 1);
	assert(count_xlate_touches_on_page(page2) == 1);
	for (uint8_t b : host_p0) assert(b == 0x5Au);
	for (uint8_t b : host_p1) assert(b == 0x5Au);
	for (uint8_t b : host_p2) assert(b == 0x5Au);

	// 5b: WriteRam multi-page final-page failure leaves earlier pages untouched.
	std::vector<uint8_t> payload(8192, 0x3C);
	assert(!opengl_spike::WriteRam(0x3032u, page0 + 3840u, payload.data(), uint32_t(payload.size())));
	for (uint8_t b : host_p0) assert(b == 0x5Au);
	for (uint8_t b : host_p1) assert(b == 0x5Au);
	for (uint8_t b : host_p2) assert(b == 0x5Au);
}

// ============================================================================
// Hosted OpenGL ABI Contracts (SPEC §4.3)
// ============================================================================

static void setup_gl_scalar_vs_vector_context()
{
	reset_test_world();
	init_offscreen_context(16, 16, 64, kScanoutBase);
}

static std::array<float, 4> current_color()
{
	std::array<float, 4> out{};
	std::memcpy(out.data(), processes[kToc].context->a.color, sizeof(out));
	return out;
}

static void contract_abi_byte_order_equivalence()
{
	// 1: glVertex3fv vs glVertex3f and glColor4fv vs glColor4f produce identical
	// context color and rave_gpu::Vertex coordinates.
	setup_gl_scalar_vs_vector_context();
	const uint32_t color_ea = kGuestRamBase + 0x2000u;
	const uint32_t vert_ea = kGuestRamBase + 0x2100u;
	const float cvals[4] = {0.25f, 0.5f, 0.75f, 0.5f};
	const float v0[3] = {-0.5f, -0.5f, 0.0f};
	const float v1[3] = {0.5f, -0.5f, 0.25f};
	const float v2[3] = {0.0f, 0.5f, -0.25f};
	for (size_t i = 0; i < 4; ++i)
		write_be_f32(test_mac2host(color_ea + uint32_t(i * 4)), cvals[i]);
	for (size_t i = 0; i < 3; ++i) {
		write_be_f32(test_mac2host(vert_ea + uint32_t(i * 4)), v0[i]);
		write_be_f32(test_mac2host(vert_ea + 16u + uint32_t(i * 4)), v1[i]);
		write_be_f32(test_mac2host(vert_ea + 32u + uint32_t(i * 4)), v2[i]);
	}

	OpenGLSpikeDispatch(make_call(gl::F_glColor4fv, color_ea));
	OpenGLSpikeDispatch(make_call(gl::F_glBegin, gl::GL_TRIANGLES));
	OpenGLSpikeDispatch(make_call(gl::F_glVertex3fv, vert_ea));
	OpenGLSpikeDispatch(make_call(gl::F_glVertex3fv, vert_ea + 16u));
	OpenGLSpikeDispatch(make_call(gl::F_glVertex3fv, vert_ea + 32u));
	OpenGLSpikeDispatch(make_call(gl::F_glEnd));

	const auto vec_color = current_color();
	assert(rave_gpu::targets.size() == 1);
	const std::vector<rave_gpu::Vertex> vec_verts =
		static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts;
	assert(vec_verts.size() == 3);

	// Now replay exact same sequence with scalar glColor4f + glVertex3f.
	setup_gl_scalar_vs_vector_context();
	OpenGLSpikeCall c4f = make_call(gl::F_glColor4f);
	c4f.fpr[0] = cvals[0]; c4f.fpr[1] = cvals[1]; c4f.fpr[2] = cvals[2]; c4f.fpr[3] = cvals[3];
	OpenGLSpikeDispatch(c4f);
	OpenGLSpikeDispatch(make_call(gl::F_glBegin, gl::GL_TRIANGLES));
	for (const float *v : {v0, v1, v2}) {
		OpenGLSpikeCall v3f = make_call(gl::F_glVertex3f);
		v3f.fpr[0] = v[0]; v3f.fpr[1] = v[1]; v3f.fpr[2] = v[2];
		OpenGLSpikeDispatch(v3f);
	}
	OpenGLSpikeDispatch(make_call(gl::F_glEnd));

	const auto scal_color = current_color();
	assert(vec_color == scal_color);
	const std::vector<rave_gpu::Vertex> scal_verts =
		static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts;
	assert(scal_verts.size() == vec_verts.size());
	for (size_t i = 0; i < vec_verts.size(); ++i)
		assert(std::memcmp(&vec_verts[i], &scal_verts[i], sizeof(rave_gpu::Vertex)) == 0);
}

static void contract_abi_alignment_and_overflow()
{
	setup_gl_scalar_vs_vector_context();
	const auto initial_color = current_color();

	// Overflow: 0xFFFFFFF8 for glVertex3fv (12 bytes) and 0xFFFFFFF4 for glColor4fv (16 bytes).
	g_xlate_log.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glBegin, gl::GL_TRIANGLES));
	assert(OpenGLSpikeDispatch(make_call(gl::F_glVertex3fv, 0xFFFFFFF8u)) == 0);
	assert(OpenGLSpikeDispatch(make_call(gl::F_glColor4fv, 0xFFFFFFF4u)) == 0);
	OpenGLSpikeDispatch(make_call(gl::F_glEnd));
	assert(g_xlate_log.empty());
	assert(static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.empty());
	assert(current_color() == initial_color);

	// Unaligned pointers: (ea & 3) != 0 rejected before any guest_xlate_data touch.
	for (uint32_t mis : {1u, 2u, 3u}) {
		g_xlate_log.clear();
		OpenGLSpikeDispatch(make_call(gl::F_glBegin, gl::GL_TRIANGLES));
		assert(OpenGLSpikeDispatch(make_call(gl::F_glVertex3fv, kGuestRamBase + 0x2000u + mis)) == 0);
		assert(OpenGLSpikeDispatch(make_call(gl::F_glColor4fv, kGuestRamBase + 0x2000u + mis)) == 0);
		OpenGLSpikeDispatch(make_call(gl::F_glEnd));
		assert(g_xlate_log.empty());
		assert(static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.empty());
		assert(current_color() == initial_color);
	}
}

static void contract_abi_discontiguous_pages_and_refused_second_page()
{
	// 3 & 4: Discontiguous 4 KiB pages (pageA + 4092 -> pageB + 0) and refused pageB.
	setup_gl_scalar_vs_vector_context();
	// Separate host allocations with guard pattern so host-linear reads cannot work.
	static std::array<uint8_t, 4096> host_a, host_guard, host_b;
	host_a.fill(0xCC);
	host_guard.fill(0xDD);
	host_b.fill(0xEE);
	(void)host_guard;
	const uint32_t pageA = 0x00240000u;
	const uint32_t pageB = 0x00241000u;
	map_guest_page(pageA, host_a.data(), false, GUEST_XLATE_OK);
	map_guest_page(pageB, host_b.data(), false, GUEST_XLATE_OK);

	// Split glColor4fv across pageA+4092 (1 float) and pageB+0 (3 floats).
	const float c[4] = {0.125f, 0.375f, 0.625f, 0.875f};
	write_be_f32(host_a.data() + 4092, c[0]);
	write_be_f32(host_b.data() + 0, c[1]);
	write_be_f32(host_b.data() + 4, c[2]);
	write_be_f32(host_b.data() + 8, c[3]);

	g_xlate_log.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glColor4fv, pageA + 4092u));
	assert(count_xlate_touches_on_page(pageA) == 1);
	assert(count_xlate_touches_on_page(pageB) == 3);
	const auto split_color = current_color();

	// Split glVertex3fv across pageA+4092 (1 float) and pageB+0 (2 floats).
	const float v0[3] = {-0.25f, 0.5f, 0.125f};
	const float v1[3] = {0.5f, -0.25f, 0.0f};
	const float v2[3] = {0.25f, 0.25f, -0.125f};
	OpenGLSpikeDispatch(make_call(gl::F_glBegin, gl::GL_TRIANGLES));
	write_be_f32(host_a.data() + 4092, v0[0]);
	write_be_f32(host_b.data() + 0, v0[1]);
	write_be_f32(host_b.data() + 4, v0[2]);
	OpenGLSpikeDispatch(make_call(gl::F_glVertex3fv, pageA + 4092u));
	write_be_f32(host_a.data() + 4092, v1[0]);
	write_be_f32(host_b.data() + 0, v1[1]);
	write_be_f32(host_b.data() + 4, v1[2]);
	OpenGLSpikeDispatch(make_call(gl::F_glVertex3fv, pageA + 4092u));
	write_be_f32(host_a.data() + 4092, v2[0]);
	write_be_f32(host_b.data() + 0, v2[1]);
	write_be_f32(host_b.data() + 4, v2[2]);
	OpenGLSpikeDispatch(make_call(gl::F_glVertex3fv, pageA + 4092u));
	OpenGLSpikeDispatch(make_call(gl::F_glEnd));

	const std::vector<rave_gpu::Vertex> split_verts =
		static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts;
	assert(split_verts.size() == 3);

	// Compare against scalar counterparts.
	setup_gl_scalar_vs_vector_context();
	OpenGLSpikeCall c4f = make_call(gl::F_glColor4f);
	c4f.fpr[0] = c[0]; c4f.fpr[1] = c[1]; c4f.fpr[2] = c[2]; c4f.fpr[3] = c[3];
	OpenGLSpikeDispatch(c4f);
	assert(split_color == current_color());
	OpenGLSpikeDispatch(make_call(gl::F_glBegin, gl::GL_TRIANGLES));
	for (const float *v : {v0, v1, v2}) {
		OpenGLSpikeCall v3f = make_call(gl::F_glVertex3f);
		v3f.fpr[0] = v[0]; v3f.fpr[1] = v[1]; v3f.fpr[2] = v[2];
		OpenGLSpikeDispatch(v3f);
	}
	OpenGLSpikeDispatch(make_call(gl::F_glEnd));
	const std::vector<rave_gpu::Vertex> scal_verts =
		static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts;
	for (size_t i = 0; i < 3; ++i)
		assert(std::memcmp(&split_verts[i], &scal_verts[i], sizeof(rave_gpu::Vertex)) == 0);

	// 4: Refused 2nd page: pageA OK, pageB fault -> returns 0, no state mutation.
	setup_gl_scalar_vs_vector_context();
	map_guest_page(pageA, host_a.data(), false, GUEST_XLATE_OK);
	map_guest_page(pageB, host_b.data(), false, GUEST_XLATE_FAULT);
	write_be_f32(host_a.data() + 4092, 0.5f);
	const auto color_before = current_color();
	g_xlate_log.clear();
	assert(OpenGLSpikeDispatch(make_call(gl::F_glColor4fv, pageA + 4092u)) == 0);
	assert(count_xlate_touches_on_page(pageA) == 1);
	assert(count_xlate_touches_on_page(pageB) == 1);
	assert(current_color() == color_before);

	g_xlate_log.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glBegin, gl::GL_TRIANGLES));
	assert(OpenGLSpikeDispatch(make_call(gl::F_glVertex3fv, pageA + 4092u)) == 0);
	OpenGLSpikeDispatch(make_call(gl::F_glEnd));
	assert(count_xlate_touches_on_page(pageA) == 1);
	assert(count_xlate_touches_on_page(pageB) == 1);
	assert(static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.empty());
}

static void contract_abi_early_nonfinite_stop_page_touch_parity()
{
	// 5: Early NaN / +Inf / -Inf stop with ZERO pageB touches.
	setup_gl_scalar_vs_vector_context();
	static std::array<uint8_t, 4096> host_a, host_b;
	const uint32_t pageA = 0x00260000u;
	const uint32_t pageB = 0x00261000u;
	map_guest_page(pageA, host_a.data(), false, GUEST_XLATE_OK);
	map_guest_page(pageB, host_b.data(), false, GUEST_XLATE_FAULT);

	const auto color_before = current_color();
	const uint32_t nonfinite_words[] = {0x7FC00000u, 0x7F800000u, 0xFF800000u}; // qNaN, +Inf, -Inf

	for (uint32_t bad_word : nonfinite_words) {
		// Element 0 non-finite at pageA + 4092: pageB must have 0 touches.
		write_be32(host_a.data() + 4092, bad_word);
		g_xlate_log.clear();
		assert(OpenGLSpikeDispatch(make_call(gl::F_glColor4fv, pageA + 4092u)) == 0);
		assert(count_xlate_touches_on_page(pageA) == 1);
		assert(count_xlate_touches_on_page(pageB) == 0);
		assert(current_color() == color_before);

		g_xlate_log.clear();
		OpenGLSpikeDispatch(make_call(gl::F_glBegin, gl::GL_TRIANGLES));
		assert(OpenGLSpikeDispatch(make_call(gl::F_glVertex3fv, pageA + 4092u)) == 0);
		OpenGLSpikeDispatch(make_call(gl::F_glEnd));
		assert(count_xlate_touches_on_page(pageA) == 1);
		assert(count_xlate_touches_on_page(pageB) == 0);
		assert(static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.empty());

		// Element 0 finite at pageA + 4088, Element 1 non-finite at pageA + 4092,
		// Element 2 on pageB + 0: pageA touched twice, pageB has 0 touches!
		write_be_f32(host_a.data() + 4088, 1.0f);
		write_be32(host_a.data() + 4092, bad_word);
		g_xlate_log.clear();
		assert(OpenGLSpikeDispatch(make_call(gl::F_glColor4fv, pageA + 4088u)) == 0);
		assert(count_xlate_touches_on_page(pageA) == 2);
		assert(count_xlate_touches_on_page(pageB) == 0);
		assert(current_color() == color_before);

		g_xlate_log.clear();
		OpenGLSpikeDispatch(make_call(gl::F_glBegin, gl::GL_TRIANGLES));
		assert(OpenGLSpikeDispatch(make_call(gl::F_glVertex3fv, pageA + 4088u)) == 0);
		OpenGLSpikeDispatch(make_call(gl::F_glEnd));
		assert(count_xlate_touches_on_page(pageA) == 2);
		assert(count_xlate_touches_on_page(pageB) == 0);
		assert(static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.empty());
	}
}

// ============================================================================
// CVA + glDrawElements + Per-Draw Page-Cached read_array Contracts (Issue #205)
// ============================================================================

struct MeshFixture {
	static constexpr uint32_t kVPageA = 0x00280000u;
	static constexpr uint32_t kVPageB = 0x00281000u;
	static constexpr uint32_t kCPageA = 0x00290000u;
	static constexpr uint32_t kCPageB = 0x00291000u;
	static constexpr uint32_t kTPageA = 0x002A0000u;
	static constexpr uint32_t kTPageB = 0x002A1000u;
	static constexpr uint32_t kIPageA = 0x002B0000u;
	static constexpr uint32_t kIPageB = 0x002B1000u;

	// Separate host buffers with guard pages so host-linear reads across
	// guest page boundaries always fail.
	std::array<uint8_t, 4096> vA{}, guard0{}, vB{}, guard1{}, vB_alt{};
	std::array<uint8_t, 4096> cA{}, guard2{}, cB{};
	std::array<uint8_t, 4096> tA{}, guard3{}, tB{};
	std::array<uint8_t, 4096> iA{}, guard4{}, iB{};

	// Vertex 0 straddles vPageA+4092 -> vPageB+0 (12 bytes/vertex, 6 vertices).
	static constexpr uint32_t kVertBase = kVPageA + 4092u;
	// Color 0 straddles cPageA+4094 -> cPageB+0 (4 bytes/color, 6 colors).
	static constexpr uint32_t kColBase = kCPageA + 4094u;
	// TexCoord 0 straddles tPageA+4092 -> tPageB+0 (8 bytes/texcoord, 6 texcoords).
	static constexpr uint32_t kTexBase = kTPageA + 4092u;
	// Index 0 sits at iPageA+4092, indices 1..17 on iPageB+0 (18 uint32 indices = 6 triangles).
	static constexpr uint32_t kIdxBase = kIPageA + 4092u;

	static constexpr float kPos[6][3] = {
		{-0.8f, -0.8f,  0.0f},
		{-0.4f, -0.6f,  0.1f},
		{ 0.4f, -0.6f, -0.1f},
		{ 0.5f,  0.5f,  0.2f},
		{-0.5f,  0.6f, -0.2f},
		{ 0.8f,  0.8f,  0.0f},
	};
	static constexpr uint8_t kCol[6][4] = {
		{255,   0,   0, 255},
		{  0, 255,   0, 255},
		{  0,   0, 255, 255},
		{255, 255,   0, 255},
		{  0, 255, 255, 255},
		{255,   0, 255, 255},
	};
	static constexpr float kTex[6][2] = {
		{0.0f, 0.0f}, {0.25f, 0.0f}, {0.75f, 0.25f},
		{1.0f, 0.5f}, {0.5f, 0.75f}, {1.0f, 1.0f},
	};
	// Heavy vertex reuse across 6 triangles (18 indices referencing 6 vertices).
	static constexpr uint32_t kIndices[18] = {
		1, 2, 3,  1, 3, 4,  1, 2, 4,  2, 3, 4,  0, 1, 2,  3, 4, 5,
	};

	static void write_split(std::array<uint8_t, 4096> &a, std::array<uint8_t, 4096> &b,
	                        uint32_t offset_in_a, const uint8_t *src, size_t len)
	{
		for (size_t i = 0; i < len; ++i) {
			const uint32_t pos = offset_in_a + uint32_t(i);
			if (pos < 4096u)
				a[pos] = src[i];
			else
				b[pos - 4096u] = src[i];
		}
	}

	void populate_and_map(bool alt_vb = false)
	{
		vA.fill(0xCC); guard0.fill(0xDD); vB.fill(0xEE); guard1.fill(0xDD); vB_alt.fill(0xEE);
		cA.fill(0xCC); guard2.fill(0xDD); cB.fill(0xEE);
		tA.fill(0xCC); guard3.fill(0xDD); tB.fill(0xEE);
		iA.fill(0xCC); guard4.fill(0xDD); iB.fill(0xEE);

		for (size_t v = 0; v < 6; ++v) {
			uint8_t vbuf[12];
			for (size_t k = 0; k < 3; ++k)
				write_be_f32(vbuf + k * 4, kPos[v][k]);
			write_split(vA, vB, 4092u + uint32_t(v * 12), vbuf, sizeof(vbuf));

			uint8_t vbuf_alt[12];
			for (size_t k = 0; k < 3; ++k)
				write_be_f32(vbuf_alt + k * 4, kPos[v][k] * 0.5f);
			write_split(vA, vB_alt, 4092u + uint32_t(v * 12), vbuf_alt, sizeof(vbuf_alt));
			// Restore vA[4092..4095] to original x0 so only vPageB differs between vB and vB_alt.
			write_be_f32(vA.data() + 4092, kPos[0][0]);

			write_split(cA, cB, 4094u + uint32_t(v * 4), kCol[v], 4);

			uint8_t tbuf[8];
			write_be_f32(tbuf + 0, kTex[v][0]);
			write_be_f32(tbuf + 4, kTex[v][1]);
			write_split(tA, tB, 4092u + uint32_t(v * 8), tbuf, sizeof(tbuf));
		}
		for (size_t i = 0; i < 18; ++i) {
			uint8_t ibuf[4];
			write_be32(ibuf, kIndices[i]);
			write_split(iA, iB, 4092u + uint32_t(i * 4), ibuf, sizeof(ibuf));
		}

		map_guest_page(kVPageA, vA.data(), false, GUEST_XLATE_OK);
		map_guest_page(kVPageB, alt_vb ? vB_alt.data() : vB.data(), false, GUEST_XLATE_OK);
		map_guest_page(kCPageA, cA.data(), false, GUEST_XLATE_OK);
		map_guest_page(kCPageB, cB.data(), false, GUEST_XLATE_OK);
		map_guest_page(kTPageA, tA.data(), false, GUEST_XLATE_OK);
		map_guest_page(kTPageB, tB.data(), false, GUEST_XLATE_OK);
		map_guest_page(kIPageA, iA.data(), false, GUEST_XLATE_OK);
		map_guest_page(kIPageB, iB.data(), false, GUEST_XLATE_OK);
	}

	void bind_arrays() const
	{
		OpenGLSpikeDispatch(make_call(gl::F_glEnableClientState, gl::GL_VERTEX_ARRAY));
		OpenGLSpikeDispatch(make_call(gl::F_glEnableClientState, gl::GL_COLOR_ARRAY));
		OpenGLSpikeDispatch(make_call(gl::F_glEnableClientState, gl::GL_TEXTURE_COORD_ARRAY));
		OpenGLSpikeDispatch(make_call(gl::F_glVertexPointer, 3, gl::GL_FLOAT, 0, kVertBase));
		OpenGLSpikeDispatch(make_call(gl::F_glColorPointer, 4, gl::GL_UNSIGNED_BYTE, 0, kColBase));
		OpenGLSpikeDispatch(make_call(gl::F_glTexCoordPointer, 2, gl::GL_FLOAT, 0, kTexBase));
	}
};

constexpr float MeshFixture::kPos[6][3];
constexpr uint8_t MeshFixture::kCol[6][4];
constexpr float MeshFixture::kTex[6][2];
constexpr uint32_t MeshFixture::kIndices[18];

static std::vector<rave_gpu::Vertex> render_mesh_scalar_reference()
{
	setup_gl_scalar_vs_vector_context();
	OpenGLSpikeDispatch(make_call(gl::F_glBegin, gl::GL_TRIANGLES));
	for (uint32_t idx : MeshFixture::kIndices) {
		OpenGLSpikeCall cf = make_call(gl::F_glColor4f);
		for (int k = 0; k < 4; ++k)
			cf.fpr[k] = MeshFixture::kCol[idx][k] / 255.0f;
		OpenGLSpikeDispatch(cf);
		OpenGLSpikeCall tf = make_call(gl::F_glTexCoord2f);
		tf.fpr[0] = MeshFixture::kTex[idx][0];
		tf.fpr[1] = MeshFixture::kTex[idx][1];
		OpenGLSpikeDispatch(tf);
		OpenGLSpikeCall vf = make_call(gl::F_glVertex3f);
		vf.fpr[0] = MeshFixture::kPos[idx][0];
		vf.fpr[1] = MeshFixture::kPos[idx][1];
		vf.fpr[2] = MeshFixture::kPos[idx][2];
		OpenGLSpikeDispatch(vf);
	}
	OpenGLSpikeDispatch(make_call(gl::F_glEnd));
	return static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts;
}

static void assert_verts_equal(const std::vector<rave_gpu::Vertex> &a,
                               const std::vector<rave_gpu::Vertex> &b)
{
	assert(a.size() == b.size() && !a.empty());
	for (size_t i = 0; i < a.size(); ++i)
		assert(std::memcmp(&a[i], &b[i], sizeof(rave_gpu::Vertex)) == 0);
}

static void contract_cva_extensions_and_lock_validation()
{
	setup_gl_scalar_vs_vector_context();
	OpenGLSpikeInitialize();

	// GL_EXTENSIONS advertises GL_EXT_compiled_vertex_array when NS_OPENGL_SPIKE_CVA=1.
	const uint32_t ext_ea = OpenGLSpikeDispatch(make_call(gl::F_glGetString, kExtensions));
	assert(ext_ea != 0);
	assert(std::strcmp(reinterpret_cast<const char *>(test_mac2host(ext_ea)),
	                   "GL_EXT_compiled_vertex_array") == 0);

	gl::Context *ctx = processes[kToc].context;
	assert(ctx && ctx->cva_enabled);

	// Out-of-range lock arguments are rejected at dispatch without mutating lock state.
	const std::pair<uint32_t, uint32_t> bad_locks[] = {
		{uint32_t(-1), 4u},
		{uint32_t(INT32_MIN), 1u},
		{0u, uint32_t(-1)},
		{0u, uint32_t(INT32_MIN)},
		{0u, kMaxVertices + 1u},
		{0u, 0x7FFFFFFFu},
		{uint32_t(INT32_MAX), 1u},
		{uint32_t(INT32_MAX - 5), 10u},
	};
	for (const auto &bad : bad_locks) {
		OpenGLSpikeDispatch(make_call(gl::F_glLockArraysEXT, bad.first, bad.second));
		assert(ctx->lock_count == 0 && ctx->lock_cache.empty());
	}

	// Valid lock works; lock/unlock inside glBegin..glEnd is refused.
	OpenGLSpikeDispatch(make_call(gl::F_glLockArraysEXT, 0u, 6u));
	assert(ctx->lock_first == 0 && ctx->lock_count == 6);
	OpenGLSpikeDispatch(make_call(gl::F_glBegin, gl::GL_TRIANGLES));
	OpenGLSpikeDispatch(make_call(gl::F_glLockArraysEXT, 1u, 3u));
	assert(ctx->lock_first == 0 && ctx->lock_count == 6);
	OpenGLSpikeDispatch(make_call(gl::F_glUnlockArraysEXT));
	assert(ctx->lock_first == 0 && ctx->lock_count == 6);
	OpenGLSpikeDispatch(make_call(gl::F_glEnd));

	// count == 0 clears lock cleanly.
	OpenGLSpikeDispatch(make_call(gl::F_glLockArraysEXT, 0u, 0u));
	assert(ctx->lock_first == 0 && ctx->lock_count == 0);

	// Destroy context & reset cleanly release lock state.
	OpenGLSpikeDispatch(make_call(gl::F_glLockArraysEXT, 0u, 6u));
	assert(ctx->lock_count == 6);
	assert(OpenGLSpikeDispatch(make_call(gl::F_aglDestroyContext, kContext)) == 1);
	assert(processes[kToc].context == nullptr);
	OpenGLSpikeReset();
	assert(processes.empty());
}

static void contract_cva_discontiguous_pages_and_per_draw_cache()
{
	const auto expected_verts = render_mesh_scalar_reference();

	setup_gl_scalar_vs_vector_context();
	MeshFixture mesh;
	mesh.populate_and_map(false);
	mesh.bind_arrays();

	// 1) Unlocked glDrawElements across discontiguous vertex/color/texcoord/index pages:
	// bit-exact match with scalar reference AND at most 1 xlate touch per distinct page!
	g_xlate_log.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glDrawElements, gl::GL_TRIANGLES, 18u,
	                              gl::GL_UNSIGNED_INT, MeshFixture::kIdxBase));
	const auto draw1_verts = static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts;
	assert_verts_equal(draw1_verts, expected_verts);
	for (uint32_t page : {MeshFixture::kVPageA, MeshFixture::kVPageB,
	                      MeshFixture::kCPageA, MeshFixture::kCPageB,
	                      MeshFixture::kTPageA, MeshFixture::kTPageB,
	                      MeshFixture::kIPageA, MeshFixture::kIPageB}) {
		assert(count_xlate_touches_on_page(page) == 1);
	}

	// 2) Negative control: per-draw page cache NEVER persists across draws/traps!
	// Remap vPageB to host vB_alt between draws; draw 2 must re-translate vPageB
	// and observe the remapped host page.
	static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.clear();
	map_guest_page(MeshFixture::kVPageB, mesh.vB_alt.data(), false, GUEST_XLATE_OK);
	g_xlate_log.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glDrawElements, gl::GL_TRIANGLES, 18u,
	                              gl::GL_UNSIGNED_INT, MeshFixture::kIdxBase));
	assert(count_xlate_touches_on_page(MeshFixture::kVPageB) == 1);
	const auto draw2_verts = static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts;
	assert(draw2_verts.size() == draw1_verts.size());
	bool any_diff = false;
	for (size_t i = 0; i < draw1_verts.size(); ++i)
		if (std::memcmp(&draw1_verts[i], &draw2_verts[i], sizeof(rave_gpu::Vertex)) != 0)
			any_diff = true;
	assert(any_diff);

	// 3) glDrawArrays across discontiguous pages also caches at most 1 touch per page.
	setup_gl_scalar_vs_vector_context();
	mesh.populate_and_map(false);
	mesh.bind_arrays();
	g_xlate_log.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glDrawArrays, gl::GL_TRIANGLES, 0u, 6u));
	assert(static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.size() == 6);
	for (uint32_t page : {MeshFixture::kVPageA, MeshFixture::kVPageB,
	                      MeshFixture::kCPageA, MeshFixture::kCPageB,
	                      MeshFixture::kTPageA, MeshFixture::kTPageB}) {
		assert(count_xlate_touches_on_page(page) == 1);
	}
}

static void contract_cva_refused_second_page_and_touch_order()
{
	// 1) Refused 2nd page on straddling vertex array: vPageA OK, vPageB FAULT.
	// Must abort entire draw (zero emitted vertices), touch vPageA then vPageB once,
	// and leave lock_serial unpoisoned.
	setup_gl_scalar_vs_vector_context();
	MeshFixture mesh;
	mesh.populate_and_map(false);
	map_guest_page(MeshFixture::kVPageB, mesh.vB.data(), false, GUEST_XLATE_FAULT);
	mesh.bind_arrays();
	OpenGLSpikeDispatch(make_call(gl::F_glLockArraysEXT, 0u, 6u));
	g_xlate_log.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glDrawElements, gl::GL_TRIANGLES, 18u,
	                              gl::GL_UNSIGNED_INT, MeshFixture::kIdxBase));
	assert(static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.empty());
	assert(count_xlate_touches_on_page(MeshFixture::kVPageB) == 1);
	for (uint32_t s : processes[kToc].context->lock_serial)
		assert(s == 0);

	// 2) Vertex 0 straddles vPageA+4092 -> vPageB with vPageA FAULT and vPageB FAULT:
	// ascending page-touch order must stop on vPageA with ZERO vPageB touches.
	setup_gl_scalar_vs_vector_context();
	mesh.populate_and_map(false);
	map_guest_page(MeshFixture::kVPageA, mesh.vA.data(), false, GUEST_XLATE_FAULT);
	map_guest_page(MeshFixture::kVPageB, mesh.vB.data(), false, GUEST_XLATE_FAULT);
	mesh.bind_arrays();
	// Write an index array starting at index 0 so vertex 0 is fetched first.
	uint8_t idx0[12];
	write_be32(idx0 + 0, 0);
	write_be32(idx0 + 4, 1);
	write_be32(idx0 + 8, 2);
	MeshFixture::write_split(mesh.iA, mesh.iB, 4092u, idx0, sizeof(idx0));
	g_xlate_log.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glDrawElements, gl::GL_TRIANGLES, 3u,
	                              gl::GL_UNSIGNED_INT, MeshFixture::kIdxBase));
	assert(static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.empty());
	assert(count_xlate_touches_on_page(MeshFixture::kVPageA) == 1);
	assert(count_xlate_touches_on_page(MeshFixture::kVPageB) == 0);

	// 3) Refused 2nd page on index array: iPageA OK, iPageB FAULT -> zero touches on vertex/color/texcoord pages.
	setup_gl_scalar_vs_vector_context();
	mesh.populate_and_map(false);
	map_guest_page(MeshFixture::kIPageB, mesh.iB.data(), false, GUEST_XLATE_FAULT);
	mesh.bind_arrays();
	g_xlate_log.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glDrawElements, gl::GL_TRIANGLES, 18u,
	                              gl::GL_UNSIGNED_INT, MeshFixture::kIdxBase));
	assert(static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.empty());
	assert(count_xlate_touches_on_page(MeshFixture::kIPageA) == 1);
	assert(count_xlate_touches_on_page(MeshFixture::kIPageB) == 1);
	assert(count_xlate_touches_on_page(MeshFixture::kVPageA) == 0);
	assert(count_xlate_touches_on_page(MeshFixture::kVPageB) == 0);
	assert(count_xlate_touches_on_page(MeshFixture::kCPageA) == 0);
	assert(count_xlate_touches_on_page(MeshFixture::kTPageA) == 0);
}

static void contract_cva_locking_multipass_and_invalidation()
{
	const auto expected_verts = render_mesh_scalar_reference();

	setup_gl_scalar_vs_vector_context();
	MeshFixture mesh;
	mesh.populate_and_map(false);
	mesh.bind_arrays();

	// Lock subrange [1, 5) (first=1, count=4) so index 0 and index 5 remain unlocked.
	OpenGLSpikeDispatch(make_call(gl::F_glLockArraysEXT, 1u, 4u));
	g_xlate_log.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glDrawElements, gl::GL_TRIANGLES, 18u,
	                              gl::GL_UNSIGNED_INT, MeshFixture::kIdxBase));
	const auto pass1_verts = static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts;
	assert_verts_equal(pass1_verts, expected_verts);
	gl::Context *ctx = processes[kToc].context;
	for (uint32_t s : ctx->lock_serial)
		assert(s == ctx->mvp_serial);

	// Multi-pass CVA: mutate vertex RAM for locked indices [1..4] and rebind texcoord/color
	// pointers WITHOUT unlocking. Draw only the locked triangles (first 12 indices = 1..4):
	// vertex positions must stay cached (ZERO vertex page touches!) while new colors take effect.
	std::array<uint8_t, 4096> c2{};
	for (size_t v = 0; v < 6; ++v) {
		c2[v * 4 + 0] = 64; c2[v * 4 + 1] = 128; c2[v * 4 + 2] = 192; c2[v * 4 + 3] = 255;
	}
	const uint32_t kCol2Page = 0x002C0000u;
	map_guest_page(kCol2Page, c2.data(), false, GUEST_XLATE_OK);
	// Overwrite locked vertices in guest RAM; must NOT be seen until invalidated/unlocked.
	for (size_t v = 1; v <= 4; ++v) {
		uint8_t moved[12];
		write_be_f32(moved + 0, MeshFixture::kPos[v][0] * 0.25f);
		write_be_f32(moved + 4, MeshFixture::kPos[v][1] * 0.25f);
		write_be_f32(moved + 8, MeshFixture::kPos[v][2]);
		MeshFixture::write_split(mesh.vA, mesh.vB, 4092u + uint32_t(v * 12), moved, sizeof(moved));
	}
	OpenGLSpikeDispatch(make_call(gl::F_glColorPointer, 4, gl::GL_UNSIGNED_BYTE, 0, kCol2Page));
	static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.clear();
	g_xlate_log.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glDrawElements, gl::GL_TRIANGLES, 12u,
	                              gl::GL_UNSIGNED_INT, MeshFixture::kIdxBase));
	assert(count_xlate_touches_on_page(MeshFixture::kVPageA) == 0);
	assert(count_xlate_touches_on_page(MeshFixture::kVPageB) == 0);
	const auto pass2_verts = static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts;
	assert(pass2_verts.size() == 12);
	for (size_t i = 0; i < 12; ++i) {
		// Positions match pass1 (cached), colors reflect new kCol2Page.
		assert(pass2_verts[i].x == pass1_verts[i].x && pass2_verts[i].y == pass1_verts[i].y);
		assert(std::fabs(pass2_verts[i].r - (64.0f / 255.0f)) < 1e-5f);
	}

	// Mid-frame glVertexPointer update while locked invalidates lock_cache.
	OpenGLSpikeDispatch(make_call(gl::F_glVertexPointer, 3, gl::GL_FLOAT, 0, MeshFixture::kVertBase));
	for (uint32_t s : ctx->lock_serial)
		assert(s == 0);
	static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.clear();
	g_xlate_log.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glDrawElements, gl::GL_TRIANGLES, 12u,
	                              gl::GL_UNSIGNED_INT, MeshFixture::kIdxBase));
	assert(count_xlate_touches_on_page(MeshFixture::kVPageB) == 1);
	const auto moved_verts = static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts;
	assert(moved_verts.size() == 12);
	assert(moved_verts[0].x != pass1_verts[0].x);

	// Mid-frame glDisableClientState / glEnableClientState(GL_VERTEX_ARRAY) invalidates lock_cache.
	OpenGLSpikeDispatch(make_call(gl::F_glDisableClientState, gl::GL_VERTEX_ARRAY));
	for (uint32_t s : ctx->lock_serial)
		assert(s == 0);
	OpenGLSpikeDispatch(make_call(gl::F_glEnableClientState, gl::GL_VERTEX_ARRAY));

	// Re-fill lock_cache, then verify mvp_serial change (glTranslatef) re-transforms.
	static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glDrawElements, gl::GL_TRIANGLES, 12u,
	                              gl::GL_UNSIGNED_INT, MeshFixture::kIdxBase));
	const uint32_t serial_before = ctx->mvp_serial;
	OpenGLSpikeCall tr = make_call(gl::F_glTranslatef);
	tr.fpr[0] = 0.25; tr.fpr[1] = 0.0; tr.fpr[2] = 0.0;
	OpenGLSpikeDispatch(tr);
	assert(ctx->mvp_serial != serial_before);
	static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glDrawElements, gl::GL_TRIANGLES, 12u,
	                              gl::GL_UNSIGNED_INT, MeshFixture::kIdxBase));
	const auto shifted_verts = static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts;
	assert(shifted_verts.size() == 12 && shifted_verts[0].x != moved_verts[0].x);

	// Re-lock without intervening unlock clears lock_serial and picks up restored RAM.
	OpenGLSpikeDispatch(make_call(gl::F_glLoadIdentity));
	mesh.populate_and_map(false);
	OpenGLSpikeDispatch(make_call(gl::F_glColorPointer, 4, gl::GL_UNSIGNED_BYTE, 0, MeshFixture::kColBase));
	OpenGLSpikeDispatch(make_call(gl::F_glLockArraysEXT, 0u, 6u));
	for (uint32_t s : ctx->lock_serial)
		assert(s == 0);
	static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glDrawElements, gl::GL_TRIANGLES, 18u,
	                              gl::GL_UNSIGNED_INT, MeshFixture::kIdxBase));
	assert_verts_equal(static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts, expected_verts);

	// glUnlockArraysEXT clears lock_count and resumes uncached vertex reads.
	OpenGLSpikeDispatch(make_call(gl::F_glUnlockArraysEXT));
	assert(ctx->lock_count == 0 && ctx->lock_first == 0);
}

static void contract_cva_off_fallback_child()
{
	// Runs in a fresh process with NS_OPENGL_SPIKE_CVA=0 so the latched switch is genuinely OFF.
	setup_gl_scalar_vs_vector_context();
	OpenGLSpikeInitialize();
	const uint32_t ext_ea = OpenGLSpikeDispatch(make_call(gl::F_glGetString, kExtensions));
	assert(ext_ea != 0);
	assert(std::strcmp(reinterpret_cast<const char *>(test_mac2host(ext_ea)), "") == 0);

	gl::Context *ctx = processes[kToc].context;
	assert(ctx && !ctx->cva_enabled);

	// glLockArraysEXT and glUnlockArraysEXT are NOT allowlisted when NS_OPENGL_SPIKE_CVA=0.
	OpenGLSpikeDispatch(make_call(gl::F_glLockArraysEXT, 0u, 6u));
	assert(ctx->lock_count == 0 && ctx->lock_cache.empty());
	OpenGLSpikeDispatch(make_call(gl::F_glUnlockArraysEXT));
	assert(ctx->lock_count == 0);

	// Uncached read_array produces bit-exact output and touches pages per-element (>1 per page).
	const auto expected_verts = render_mesh_scalar_reference();
	setup_gl_scalar_vs_vector_context();
	MeshFixture mesh;
	mesh.populate_and_map(false);
	mesh.bind_arrays();
	g_xlate_log.clear();
	OpenGLSpikeDispatch(make_call(gl::F_glDrawElements, gl::GL_TRIANGLES, 18u,
	                              gl::GL_UNSIGNED_INT, MeshFixture::kIdxBase));
	assert_verts_equal(static_cast<rave_gpu::Target *>(rave_gpu::targets[0])->verts, expected_verts);
	assert(count_xlate_touches_on_page(MeshFixture::kVPageB) > 1);
	assert(count_xlate_touches_on_page(MeshFixture::kCPageB) > 1);
	assert(count_xlate_touches_on_page(MeshFixture::kTPageB) > 1);
}

static void contract_cva_off_fallback_parity(const char *argv0)
{
	const pid_t pid = fork();
	assert(pid >= 0);
	if (pid == 0) {
		setenv("NS_OPENGL_SPIKE_CVA", "0", 1);
		char flag[] = "--cva-off-only";
		char *args[] = {const_cast<char *>(argv0), flag, nullptr};
		execv(argv0, args);
		_exit(127);
	}
	int status = 0;
	assert(waitpid(pid, &status, 0) == pid);
	assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

int main(int argc, char **argv)
{
	if (argc == 2 && std::strcmp(argv[1], "--cva-off-only") == 0) {
		contract_cva_off_fallback_child();
		return 0;
	}
	contract_readback_stale_frame_rejection();
	contract_readback_window_clip_and_coverage();
	contract_readback_untouched_row_padding();
	contract_readback_map_failure_cleanup();
	contract_readback_multipage_final_page_failure();

	contract_abi_byte_order_equivalence();
	contract_abi_alignment_and_overflow();
	contract_abi_discontiguous_pages_and_refused_second_page();
	contract_abi_early_nonfinite_stop_page_touch_parity();

	contract_cva_extensions_and_lock_validation();
	contract_cva_discontiguous_pages_and_per_draw_cache();
	contract_cva_refused_second_page_and_touch_order();
	contract_cva_locking_multipass_and_invalidation();
	contract_cva_off_fallback_parity(argv[0]);

	fprintf(stderr, "[READBACK-ABI-CONTRACTS] PASS (5 readback + 5 OpenGL ABI + 5 CVA/page-cache contracts)\n");
	return 0;
}
