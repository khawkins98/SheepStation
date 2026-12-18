/*
 * Bounded adapter for the SheepRazor v0.2.2 guest OpenGL library.
 * The upstream renderer is GPL-2.0-or-later. See the spike notes for provenance.
 */
#include "sysdeps.h"
#include "opengl_spike.h"
#include "guest_xlate.h"
#include "cpu_emulation.h"
#include "quickdraw_target.h"
#include "opengl/gl_context.h"
#include "rave/rave_gpu.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <vector>

namespace {

constexpr uint32_t kFormat = 1;
constexpr uint32_t kContext = 2;
constexpr uint32_t kMaxSize = 1024;
constexpr uint32_t kMaxVertices = 1024;
constexpr size_t kMaxProcesses = 8;
constexpr uint32_t kRGBA = 4;
constexpr uint32_t kDoubleBuffer = 5;
constexpr uint32_t kTriangles = 4;
constexpr uint32_t kColorBuffer = 0x4000;
constexpr uint32_t kMaxTextureSize = 0x0d33;

bool trace_enabled()
{
	const char *trace = getenv("NS_OPENGL_SPIKE_TRACE");
	return trace && strcmp(trace, "1") == 0;
}

struct Offscreen {
	uint32_t width = 0, height = 0, pitch = 0, base = 0;
};

struct Process {
	bool format = false;
	bool current = false;
	bool drawing = false;
	uint32_t vertex_count = 0;
	gl::Shared *shared = nullptr;
	gl::Context *context = nullptr;
	Offscreen target;
	uint32_t window_port = 0;
};

std::map<uint32_t, Process> processes;

void destroy_context(Process &process)
{
	if (process.context)
		gl::ContextDelete(process.context);
	if (process.shared)
		gl::SharedDelete(process.shared);
	process = {};
}

uint8_t *translate(const OpenGLSpikeCall &call, uint32_t ea, uint32_t size, bool write)
{
	uint8_t *host = nullptr;
	return guest_xlate_data(ea, size, write, call.msr, &host, nullptr, nullptr) == GUEST_XLATE_OK
	    ? host : nullptr;
}

bool read_be32(const OpenGLSpikeCall &call, uint32_t ea, uint32_t &value)
{
	if (ea == 0 || (ea & 3))
		return false;
	const uint8_t *src = translate(call, ea, 4, false);
	if (!src)
		return false;
	value = (uint32_t(src[0]) << 24) | (uint32_t(src[1]) << 16) | (uint32_t(src[2]) << 8) | src[3];
	return true;
}

bool choose_format(const OpenGLSpikeCall &call)
{
	if (call.gpr[0] || call.gpr[1] || !call.gpr[2] || call.gpr[2] > UINT32_MAX - 12)
		return false;
	bool rgba = false;
	for (unsigned i = 0; i < 4; ++i) {
		uint32_t attr;
		if (!read_be32(call, call.gpr[2] + i * 4, attr))
			return false;
		if (attr == 0)
			return rgba;
		if (attr == kRGBA)
			rgba = true;
		else if (attr != kDoubleBuffer)
			return false;
	}
	return false;
}

bool write_query(const OpenGLSpikeCall &call)
{
	if (call.gpr[0] != kMaxTextureSize || !call.gpr[1] || (call.gpr[1] & 3))
		return false;
	uint8_t *dst = translate(call, call.gpr[1], 4, true);
	if (!dst)
		return false;
	const uint8_t value[] = {0, 0, 8, 0};
	memcpy(dst, value, sizeof(value));
	return true;
}

bool set_target(const OpenGLSpikeCall &call, Process &process)
{
	const Offscreen next{call.gpr[1], call.gpr[2], call.gpr[3], call.gpr[4]};
	if (!process.context || call.gpr[0] != kContext || !next.width || next.width > kMaxSize ||
	    !next.height || next.height > kMaxSize || next.pitch < next.width * 4 ||
	    next.pitch > 4 * kMaxSize || !next.base || (next.base & 3) || (next.pitch & 3) ||
	    uint64_t(next.base) + uint64_t(next.height - 1) * next.pitch + next.width * 4 > (uint64_t(1) << 32))
		return false;
	if (!gl::ContextSetSize(process.context, next.width, next.height)) {
		process.target = {};
		return false;
	}
	process.target = next;
	process.window_port = 0;
	return true;
}

bool set_drawable(const OpenGLSpikeCall &call, Process &process)
{
	if (!process.context || call.gpr[0] != kContext)
		return false;
	if (call.gpr[1] == 0) {
		process.window_port = 0;
		process.target = {};
		return true;
	}
	opengl_spike::WindowTarget window;
	if (!opengl_spike::ReadWindowTarget(call, call.gpr[1], window))
		return false;
	const int width = window.port.right - window.port.left;
	const int height = window.port.bottom - window.port.top;
	if (width <= 0 || uint32_t(width) > kMaxSize || height <= 0 || uint32_t(height) > kMaxSize ||
	    !gl::ContextSetSize(process.context, width, height))
		return false;
	process.window_port = call.gpr[1];
	process.target = {uint32_t(width), uint32_t(height), 0, 0};
	return true;
}

void copy_xrgb(uint8_t *destination, const uint32_t *source, uint32_t count)
{
	for (uint32_t x = 0; x < count; ++x) {
		const uint32_t argb = source[x];
		destination[x * 4] = 0;
		destination[x * 4 + 1] = static_cast<uint8_t>(argb >> 16);
		destination[x * 4 + 2] = static_cast<uint8_t>(argb >> 8);
		destination[x * 4 + 3] = static_cast<uint8_t>(argb);
	}
}

bool present_window(const OpenGLSpikeCall &call, Process &process)
{
	if (call.gpr[0] != kContext || !process.context || process.drawing)
		return false;
	opengl_spike::WindowTarget window;
	if (!opengl_spike::ReadWindowTarget(call, process.window_port, window))
		return false;
	const uint32_t width = process.target.width, height = process.target.height;
	if (window.port.right - window.port.left != int(width) ||
	    window.port.bottom - window.port.top != int(height))
		return false;
	const auto &clip = window.clip;
	if (clip.right <= clip.left || clip.bottom <= clip.top)
		return true;

	std::vector<uint32_t> pixels(width * height);
	if (!gl::ContextRead(process.context, pixels.data()))
		return false;
	// ReadWindowTarget admits only the mapped ATI scanout and clips every
	// destination row to the PixMap. The host pointer does not outlive the swap.
	uint8_t *scanout = Mac2HostAddr(window.base);
	const uint32_t count = uint32_t(clip.right - clip.left);
	for (int y = clip.top; y < clip.bottom; ++y) {
		uint8_t *dst = scanout + (y - window.bounds.top) * window.pitch +
		               uint32_t(clip.left - window.bounds.left) * 4;
		const uint32_t *src = pixels.data() + (y - window.port.top) * width +
		                     uint32_t(clip.left - window.port.left);
		if (window.coverage.empty()) {
			copy_xrgb(dst, src, count);
		} else {
			const auto *mask = window.coverage.data() + (y - clip.top) * count;
			const auto *end = mask + count;
			for (const auto *first = mask; first < end;) {
				first = std::find(first, end, uint8_t(1));
				const auto *last = std::find(first, end, uint8_t(0));
				const uint32_t start = uint32_t(first - mask);
				copy_xrgb(dst + start * 4, src + start, uint32_t(last - first));
				first = last;
			}
		}
	}
	return true;
}

struct RowChunk {
	uint8_t *destination;
	uint32_t first_pixel;
	uint32_t pixel_count;
};

bool present(const OpenGLSpikeCall &call, Process &process)
{
	const Offscreen &target = process.target;
	if (call.gpr[0] != kContext || !process.context || !target.base || process.drawing)
		return false;

	// Resolve every guest destination in this trap before modifying the first
	// pixel. Keep these pointers only until the guest CPU resumes.
	std::vector<RowChunk> chunks;
	for (uint32_t y = 0; y < target.height; ++y) {
		uint32_t x = 0;
		while (x < target.width) {
			const uint32_t ea = target.base + y * target.pitch + x * 4;
			const uint32_t count = std::min(target.width - x, (4096u - (ea & 4095u)) / 4);
			uint8_t *host = translate(call, ea, count * 4, true);
			if (!host)
				return false;
			chunks.push_back({host, y * target.width + x, count});
			x += count;
		}
	}
	std::vector<uint32_t> pixels(target.width * target.height);
	if (!gl::ContextRead(process.context, pixels.data()))
		return false;
	if (trace_enabled()) {
		const uint32_t first = pixels.front();
		const auto different = std::count_if(pixels.begin(), pixels.end(),
		    [first](uint32_t pixel) { return pixel != first; });
		fprintf(stderr, "[OPENGL-SPIKE] readback background=%08x different=%zu\n",
		        first, size_t(different));
	}
	for (const RowChunk &chunk : chunks)
		copy_xrgb(chunk.destination, pixels.data() + chunk.first_pixel, chunk.pixel_count);
	return true;
}

uint32_t scalar_call(const OpenGLSpikeCall &call, Process &process)
{
	if (!process.current || (!process.target.base && !process.window_port))
		return 0;

	// The donor renderer still contains handlers that access guest pointers.
	// Keep it behind an explicit scalar-only set until those handlers are ported.
	switch (call.selector) {
	case gl::F_glBegin:
		if (process.drawing || call.gpr[0] != kTriangles)
			return 0;
		process.drawing = true;
		process.vertex_count = 0;
		break;
	case gl::F_glEnd:
		if (!process.drawing)
			return 0;
		process.drawing = false;
		break;
	case gl::F_glVertex2f:
		if (!process.drawing || process.vertex_count >= kMaxVertices)
			return 0;
		++process.vertex_count;
		break;
	case gl::F_glClear:
		if (process.drawing || call.gpr[0] != kColorBuffer)
			return 0;
		break;
	case gl::F_glClearColor:
		if (process.drawing)
			return 0;
		break;
	case gl::F_glColor3f:
	case gl::F_glGetError:
		break;
	default:
		return 0;
	}
	std::array<gl::Arg, 4> args{};
	for (size_t i = 0; i < args.size(); ++i) {
		args[i].u = call.gpr[i];
		const double value = call.fpr[i];
		args[i].d = std::isfinite(value) && std::abs(value) <= 16.0 ? value : 0.0;
	}
	if (trace_enabled())
		fprintf(stderr, "[OPENGL-SPIKE] scalar=%u arg0=%08x fpr=%g,%g,%g,%g vertices=%u\n",
		        call.selector, call.gpr[0], args[0].d, args[1].d, args[2].d, args[3].d,
		        process.vertex_count);
	return gl::ContextCall(process.context, call.selector, args.data());
}

}

namespace gl {

void Note(const char *, ...) {}
void Missing(const char *what)
{
	fprintf(stderr, "[OPENGL-SPIKE] renderer refused: %s\n", what);
}

}

uint32_t OpenGLSpikeDispatch(const OpenGLSpikeCall &call)
{
	if (call.selector == gl::F_INIT) {
		auto previous = processes.find(call.toc);
		if (previous != processes.end())
			destroy_context(previous->second);
		else if (processes.size() == kMaxProcesses)
			return UINT32_MAX;
		else
			processes.emplace(call.toc, Process{});
		fprintf(stderr, "[OPENGL-SPIKE] selector=%u msr=%08x query-write=0\n", call.selector, call.msr);
		return 0;
	}

	const auto current = processes.find(call.toc);
	if (current == processes.end())
		return call.selector == gl::F_TERM ? 0 : UINT32_MAX;
	Process &process = current->second;
	switch (call.selector) {
	case gl::F_TERM:
		destroy_context(process);
		processes.erase(current);
		fprintf(stderr, "[OPENGL-SPIKE] selector=%u msr=%08x query-write=0\n", call.selector, call.msr);
		return 0;
	case gl::F_glGetIntegerv: {
		const bool copied = write_query(call);
		fprintf(stderr, "[OPENGL-SPIKE] selector=%u msr=%08x query-write=%u\n",
		        call.selector, call.msr, unsigned(copied));
		return copied ? 0 : UINT32_MAX;
	}
	case gl::F_aglChoosePixelFormat:
		process.format = choose_format(call);
		return process.format ? kFormat : 0;
	case gl::F_aglDestroyPixelFormat:
		if (call.gpr[0] == kFormat)
			process.format = false;
		return 0;
	case gl::F_aglCreateContext:
		if (!process.format || call.gpr[0] != kFormat || call.gpr[1] || process.context)
			return 0;
		process.shared = gl::SharedNew();
		process.context = gl::ContextNew(process.shared, {});
		return kContext;
	case gl::F_aglDestroyContext: {
		if (!process.context || call.gpr[0] != kContext)
			return 0;
		const bool format = process.format;
		destroy_context(process);
		process.format = format;
		return 1;
	}
	case gl::F_aglSetCurrentContext:
		if (call.gpr[0] && (call.gpr[0] != kContext || !process.context))
			return 0;
		process.current = call.gpr[0] != 0;
		return 1;
	case gl::F_aglSetOffScreen:
		return set_target(call, process);
	case gl::F_aglSetDrawable:
		return set_drawable(call, process);
	case gl::F_aglSwapBuffers: {
		const bool window = process.window_port != 0;
		const bool drawn = window ? present_window(call, process) : present(call, process);
		fprintf(stderr, "[OPENGL-SPIKE] synchronous-%s-swap=%u %ux%u backend=%s\n",
		        window ? "window" : "offscreen", unsigned(drawn),
		        process.target.width, process.target.height, rave_gpu::DriverName());
		return 0;
	}
	default:
		return scalar_call(call, process);
	}
}

void OpenGLSpikeReset()
{
	for (auto &entry : processes)
		destroy_context(entry.second);
	processes.clear();
}
