/*
 * Bounded adapter for the SheepRazor v0.2.2 guest OpenGL library.
 * The upstream renderer is GPL-2.0-or-later. See the spike notes for provenance.
 */
#include "sysdeps.h"
#include "opengl_spike.h"
#include "guest_buffers.h"
#include "cpu_emulation.h"
#include "thunks.h"
#include "quickdraw_target.h"
#include "opengl/gl_context.h"
#include "rave/rave_gpu.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <vector>

namespace {

constexpr uint32_t kFormat = 1;
constexpr uint32_t kContext = 2;
constexpr uint32_t kRenderer = 3;
constexpr uint32_t kRendererMemory = 32u << 20;
constexpr uint32_t kMaxSize = 1024;
constexpr uint32_t kMaxVertices = 16384;
constexpr uint32_t kGluTableCall = 0x1000;
constexpr size_t kMaxProcesses = 8;
constexpr unsigned kStartupTraceLimit = 128;
unsigned startup_trace_count = 0;
std::bitset<gl::F_COUNT> unhandled_trace;
unsigned unhandled_trace_count = 0;
std::set<uint32_t> traced_integer_queries;

const char *selector_name(uint32_t selector)
{
	static const char *const names[] = {
#define GL_FUNCTION(index, name, result, args) #name,
#include "opengl/gl_functions.inc"
#undef GL_FUNCTION
		"CFMInit", "CFMTerm",
	};
	static_assert(sizeof(names) / sizeof(*names) == gl::F_TERM + 1);
	return selector <= gl::F_TERM ? names[selector] : "unknown";
}
enum {
	kAllRenderers = 1, kRGBA = 4, kDoubleBuffer = 5, kRedSize = 8, kGreenSize = 9, kBlueSize = 10,
	kAlphaSize = 11, kDepthSize = 12, kStencilSize = 13, kNoRecovery = 72,
	kAccelerated = 73, kVideoMemory = 120, kBufferRect = 202, kSwapInterval = 222,
	kBadAttribute = 10000, kBadProperty = 10001, kBadPixelFormat = 10002,
	kBadRenderer = 10003, kBadContext = 10004, kBadDrawable = 10005, kBadDevice = 10006,
	kBadPointer = 10014,
	kVendor = 0x1f00, kExtensions = 0x1f03,
};

uint32_t guest_strings[4] = {};
constexpr uint32_t kColorBuffer = 0x4000;
constexpr uint32_t kModelviewMatrix = 0x0ba6;
constexpr uint32_t kTextureMatrix = 0x0ba8;
constexpr uint32_t kMaxLights = 0x0d31;
constexpr uint32_t kMaxTextureSize = 0x0d33;

bool trace_enabled()
{
	static const bool enabled = [] {
		const char *trace = getenv("NS_OPENGL_SPIKE_TRACE");
		return trace && strcmp(trace, "1") == 0;
	}();
	return enabled;
}

bool timings_enabled()
{
	static const bool enabled = [] {
		const char *timings = getenv("NS_OPENGL_SPIKE_TIMINGS");
		return timings && strcmp(timings, "1") == 0;
	}();
	return enabled;
}

bool startup_trace_enabled()
{
	static const bool enabled = [] {
		const char *trace = getenv("NS_OPENGL_SPIKE_STARTUP_TRACE");
		return trace && strcmp(trace, "1") == 0;
	}();
	return enabled;
}

// Opt-off switch (default ON) for GL_EXT_compiled_vertex_array advertisement,
// glLockArraysEXT/glUnlockArraysEXT allowlisting, and per-draw page-cached
// read_array. Literal "0" restores the pre-CVA uncached path on the same binary.
bool cva_enabled()
{
	static const bool enabled = [] {
		const char *value = getenv("NS_OPENGL_SPIKE_CVA");
		return !(value && strcmp(value, "0") == 0);
	}();
	return enabled;
}

uint64_t clock_us()
{
	using namespace std::chrono;
	return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

struct Offscreen {
	uint32_t width = 0, height = 0, pitch = 0, base = 0;
};

struct Process {
	bool format = false;
	bool renderer = false;
	uint32_t agl_error = 0;
	gl::Format pixel_format;
	bool current = false;
	bool drawing = false;
	uint32_t vertex_count = 0;
	gl::Shared *shared = nullptr;
	gl::Context *context = nullptr;
	Offscreen target;
	uint32_t window_port = 0;
	opengl_spike::DisplayModeGeometry window_mode;
	opengl_spike::DisplayModeGeometry last_refused_depth_mode;
	uint32_t last_refused_depth_selector = UINT32_MAX;
	opengl_spike::BufferRect buffer_rect;
	bool buffer_rect_enabled = false;
	std::vector<uint32_t> readback;
	uint64_t swaps = 0, rejected_swaps = 0;
	uint64_t swap_us = 0, readback_us = 0, max_swap_us = 0;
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
	if (write && ea < opengl_spike::kWriteFloor)
		return nullptr;
	uint8_t *host = nullptr;
	return guest_xlate_data(ea, size, write, call.msr, &host, nullptr, nullptr) == GUEST_XLATE_OK
	    ? host : nullptr;
}

void write_be32(uint8_t *dst, uint32_t value)
{
	dst[0] = static_cast<uint8_t>(value >> 24);
	dst[1] = static_cast<uint8_t>(value >> 16);
	dst[2] = static_cast<uint8_t>(value >> 8);
	dst[3] = static_cast<uint8_t>(value);
}

uint8_t *word_output(const OpenGLSpikeCall &call, uint32_t ea)
{
	return ea && !(ea & 3) ? translate(call, ea, 4, true) : nullptr;
}

bool put_word(const OpenGLSpikeCall &call, uint32_t ea, uint32_t value)
{
	uint8_t *host = word_output(call, ea);
	if (!host)
		return false;
	write_be32(host, value);
	return true;
}

uint32_t report_agl_error(Process &process, uint32_t error)
{
	process.agl_error = error;
	return 0;
}

bool device_list(const OpenGLSpikeCall &call)
{
	if (!call.gpr[0] && call.gpr[1] == 0)
		return true;
	uint32_t device;
	return call.gpr[1] == 1 && opengl_spike::ReadWord(call.msr, call.gpr[0], device) && device;
}

uint32_t choose_format(const OpenGLSpikeCall &call, Process &process, unsigned trace)
{
	if (!device_list(call))
		return report_agl_error(process, kBadDevice);
	// A single direct-color GPU target. An attribute vector ends at NONE.
	// An optional stencil request is accepted and reported as zero bits.
	if (!call.gpr[2] || call.gpr[2] > UINT32_MAX - 128)
		return report_agl_error(process, kBadPointer);
	gl::Format format;
	bool rgba = false;
	for (unsigned i = 0; i < 32; ++i) {
		uint32_t attr, value;
		if (!opengl_spike::ReadWord(call.msr, call.gpr[2] + i * 4, attr))
			return report_agl_error(process, kBadPointer);
		if (trace)
			fprintf(stderr, "[OPENGL-STARTUP] call=%u attribute[%u]=%u\n", trace, i, attr);
		switch (attr) {
		case 0:
			if (!rgba)
				return report_agl_error(process, kBadAttribute);
			process.pixel_format = format;
			process.format = true;
			return kFormat;
		case kRGBA:
			rgba = true;
			break;
		case kDoubleBuffer:
			format.double_buffer = true;
			break;
		case kAllRenderers:
			// SDL retries with all renderers. The hosted renderer is already eligible.
		case kNoRecovery:
		case kAccelerated:
			break;
		case kRedSize: case kGreenSize: case kBlueSize:
		case kAlphaSize: case kDepthSize: case kStencilSize:
			if (++i == 32 || !opengl_spike::ReadWord(call.msr, call.gpr[2] + i * 4, value))
				return report_agl_error(process, kBadPointer);
			if (trace)
				fprintf(stderr, "[OPENGL-STARTUP] call=%u value[%u]=%u\n", trace, i, value);
			if (attr == kDepthSize) {
				if (value > 24)
					return report_agl_error(process, kBadAttribute);
				format.depth = value == 0 ? 0 : value <= 16 ? 16 : 24;
			} else if (value > 8) {
				return report_agl_error(process, kBadAttribute);
			} else if (attr == kAlphaSize) {
				format.alpha = value == 0 ? 0 : 8;
			}
			break;
		default:
			return report_agl_error(process, kBadAttribute);
		}
	}
	return report_agl_error(process, kBadAttribute);
}

uint32_t describe_format(const OpenGLSpikeCall &call, Process &process)
{
	if (!process.format || call.gpr[0] != kFormat)
		return report_agl_error(process, kBadPixelFormat);
	uint32_t value;
	switch (call.gpr[1]) {
	case kRedSize: case kGreenSize: case kBlueSize:
		value = 8;
		break;
	case kAlphaSize:
		value = process.pixel_format.alpha;
		break;
	case kDepthSize:
		value = process.pixel_format.depth;
		break;
	case kStencilSize:
		value = process.pixel_format.stencil;
		break;
	case kDoubleBuffer:
		value = process.pixel_format.double_buffer;
		break;
	default:
		return report_agl_error(process, kBadAttribute);
	}
	return put_word(call, call.gpr[2], value) ? 1 : report_agl_error(process, kBadPointer);
}

bool write_query(const OpenGLSpikeCall &call, const Process &process)
{
	// The init-only ABI probe still uses the original sentinel. An active
	// context advertises the 1024px texture limit enforced by the renderer.
	if (call.gpr[0] == kMaxTextureSize)
		return put_word(call, call.gpr[1], process.context ? 1024 : 2048);
	return process.context && call.gpr[0] == kMaxLights &&
	       put_word(call, call.gpr[1], gl::kLightCount);
}

bool set_target(const OpenGLSpikeCall &call, Process &process)
{
	const Offscreen next{call.gpr[1], call.gpr[2], call.gpr[3], call.gpr[4]};
	if (!process.context || call.gpr[0] != kContext || !next.width || next.width > kMaxSize ||
	    !next.height || next.height > kMaxSize || next.pitch < next.width * 4 ||
	    next.pitch > 4 * kMaxSize || !next.base || (next.base & 3) || (next.pitch & 3) ||
	    uint64_t(next.base) + uint64_t(next.height - 1) * next.pitch + next.width * 4 > (uint64_t(1) << 32))
		return false;
	if (!gl::ContextSetSize(process.context, next.width, next.height))
		return false;
	process.target = next;
	process.window_port = 0;
	process.window_mode = {};
	return true;
}

const opengl_spike::BufferRect *window_buffer(const opengl_spike::BufferRect &rect, bool enabled)
{
	return enabled && rect.width ? &rect : nullptr;
}

void clear_window_drawable(Process &process)
{
	process.window_port = 0;
	process.window_mode = {};
	if (!process.target.base)
		process.target = {};
}

void note_depth_refusal(Process &process, const char *caller, uint32_t selector,
                        const opengl_spike::DisplayModeGeometry &mode)
{
	if (process.last_refused_depth_selector == selector &&
	    process.last_refused_depth_mode == mode)
		return;
	process.last_refused_depth_selector = selector;
	process.last_refused_depth_mode = mode;
	fprintf(stderr,
	        "[OPENGL-SPIKE] refused window drawable on %s: non-32-bit depth=%u "
	        "(base=0x%08x mode=%d %ux%u row_bytes=%u); Hosted OpenGL requires 32-bit color\n",
	        caller, mode.depth, mode.screen_base, mode.cur_mode,
	        mode.width, mode.height, mode.row_bytes);
}

void note_mode_invalidation(const char *caller,
                            const opengl_spike::DisplayModeGeometry &bound,
                            const opengl_spike::DisplayModeGeometry &active)
{
	fprintf(stderr,
	        "[OPENGL-SPIKE] invalidated stale window drawable on %s: "
	        "bound=(base=0x%08x mode=%d %ux%u row_bytes=%u depth=%u gen=%llu) "
	        "active=(base=0x%08x mode=%d %ux%u row_bytes=%u depth=%u gen=%llu)\n",
	        caller,
	        bound.screen_base, bound.cur_mode, bound.width, bound.height, bound.row_bytes, bound.depth,
	        (unsigned long long)bound.mode_generation,
	        active.screen_base, active.cur_mode, active.width, active.height, active.row_bytes, active.depth,
	        (unsigned long long)active.mode_generation);
}

bool resize_window_target(const OpenGLSpikeCall &call, Process &process, uint32_t port,
                          const opengl_spike::BufferRect *buffer, const char *caller,
                          bool require_bound_mode, opengl_spike::DisplayModeGeometry *out_mode = nullptr)
{
	opengl_spike::WindowTarget window;
	opengl_spike::TargetStatus status = opengl_spike::TargetStatus::InvalidDrawable;
	opengl_spike::DisplayModeGeometry active_mode;
	const bool ok = opengl_spike::ReadWindowTarget(call, port, window, buffer, false,
	                                               &status, &active_mode);
	if (status == opengl_spike::TargetStatus::UnsupportedDepth) {
		if (require_bound_mode && process.window_mode.valid() && active_mode != process.window_mode)
			note_mode_invalidation(caller, process.window_mode, active_mode);
		note_depth_refusal(process, caller, call.selector, active_mode);
		if (require_bound_mode)
			clear_window_drawable(process);
		return false;
	}
	if (require_bound_mode &&
	    (status == opengl_spike::TargetStatus::ModeMismatch ||
	     (ok && window.mode != process.window_mode))) {
		note_mode_invalidation(caller, process.window_mode, ok ? window.mode : active_mode);
		clear_window_drawable(process);
		return false;
	}
	if (!ok)
		return false;
	const uint32_t width = window.drawable.right - window.drawable.left;
	const uint32_t height = window.drawable.bottom - window.drawable.top;
	if (!width || width > kMaxSize || !height || height > kMaxSize ||
	    !gl::ContextSetSize(process.context, width, height))
		return false;
	process.target = {width, height, 0, 0};
	process.last_refused_depth_selector = UINT32_MAX;
	process.last_refused_depth_mode = {};
	if (out_mode)
		*out_mode = window.mode;
	return true;
}

bool apply_window_buffer(const OpenGLSpikeCall &call, Process &process,
                         const opengl_spike::BufferRect &rect, bool enabled)
{
	if (process.window_port &&
	    !resize_window_target(call, process, process.window_port,
	                          window_buffer(rect, enabled), "aglUpdateContext", true))
		return false;
	process.buffer_rect = rect;
	process.buffer_rect_enabled = enabled;
	return true;
}

uint32_t set_drawable(const OpenGLSpikeCall &call, Process &process)
{
	if (!process.context || call.gpr[0] != kContext)
		return report_agl_error(process, kBadContext);
	if (process.window_port && process.window_mode.valid()) {
		opengl_spike::DisplayModeGeometry active_now;
		if (opengl_spike::ReadActiveDisplayMode(active_now) &&
		    (active_now.mode_generation != process.window_mode.mode_generation ||
		     (active_now.width && active_now != process.window_mode))) {
			note_mode_invalidation("aglSetDrawable", process.window_mode, active_now);
			clear_window_drawable(process);
		}
	}
	if (call.gpr[1] == 0) {
		clear_window_drawable(process);
		return 1;
	}
	opengl_spike::DisplayModeGeometry bound_mode;
	if (!resize_window_target(call, process, call.gpr[1],
	                          window_buffer(process.buffer_rect, process.buffer_rect_enabled),
	                          "aglSetDrawable", false, &bound_mode)) {
		clear_window_drawable(process);
		return report_agl_error(process, kBadDrawable);
	}
	process.window_port = call.gpr[1];
	process.window_mode = bound_mode;
	return 1;
}

bool read_pixels(Process &process, uint32_t width, uint32_t height)
{
	process.readback.resize(width * height);
	const bool timed = timings_enabled();
	const uint64_t start = timed ? clock_us() : 0;
	const bool ok = gl::ContextRead(process.context, process.readback.data());
	if (timed)
		process.readback_us += clock_us() - start;
	return ok;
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

bool frame_trace_due(const Process &process)
{
	const uint64_t frame = process.swaps + process.rejected_swaps + 1;
	return frame <= 4 || (frame <= 1024 && !(frame & (frame - 1)));
}

bool present_window(const OpenGLSpikeCall &call, Process &process, bool trace,
                    bool wait_if_clipped = false, const char *caller = "aglSwapBuffers")
{
	if (!process.context || process.drawing || !process.window_port) {
		if (!process.window_port)
			process.agl_error = kBadDrawable;
		return false;
	}
	opengl_spike::WindowTarget window;
	opengl_spike::TargetStatus status = opengl_spike::TargetStatus::InvalidDrawable;
	opengl_spike::DisplayModeGeometry active_mode;
	const bool ok = opengl_spike::ReadWindowTarget(
	    call, process.window_port, window,
	    window_buffer(process.buffer_rect, process.buffer_rect_enabled), trace,
	    &status, &active_mode);
	if (status == opengl_spike::TargetStatus::UnsupportedDepth) {
		if (process.window_mode.valid() && active_mode != process.window_mode)
			note_mode_invalidation(caller, process.window_mode, active_mode);
		note_depth_refusal(process, caller, call.selector, active_mode);
		clear_window_drawable(process);
		process.agl_error = kBadDrawable;
		return false;
	}
	if (status == opengl_spike::TargetStatus::ModeMismatch ||
	    (ok && window.mode != process.window_mode)) {
		note_mode_invalidation(caller, process.window_mode, ok ? window.mode : active_mode);
		clear_window_drawable(process);
		process.agl_error = kBadDrawable;
		return false;
	}
	if (!ok) {
		process.agl_error = kBadDrawable;
		return false;
	}
	const uint32_t width = process.target.width, height = process.target.height;
	if (window.drawable.right - window.drawable.left != int(width) ||
	    window.drawable.bottom - window.drawable.top != int(height)) {
		process.agl_error = kBadDrawable;
		return false;
	}
	const auto &clip = window.clip;
	if (clip.right <= clip.left || clip.bottom <= clip.top) {
		// Hidden drawables still advance the GPU target without touching scanout.
		if (wait_if_clipped && !gl::ContextReadLater(process.context))
			return false;
		return gl::ContextRead(process.context, nullptr);
	}

	if (!read_pixels(process, width, height))
		return false;
	const auto &pixels = process.readback;
	if (trace) {
		const uint32_t first = pixels.front();
		const auto different = std::count_if(pixels.begin(), pixels.end(),
		    [first](uint32_t pixel) { return pixel != first; });
		fprintf(stderr, "[OPENGL-STARTUP] window readback first=%08x different=%zu\n",
		        first, size_t(different));
	}
	// ReadWindowTarget admits only the mapped display scanout and clips every
	// destination row to the PixMap. The host pointer does not outlive the swap.
	uint8_t *scanout = Mac2HostAddr(window.base);
	const uint32_t count = uint32_t(clip.right - clip.left);
	for (int y = clip.top; y < clip.bottom; ++y) {
		uint8_t *dst = scanout + (y - window.bounds.top) * window.pitch +
		               uint32_t(clip.left - window.bounds.left) * 4;
		const uint32_t *src = pixels.data() + (y - window.drawable.top) * width +
		                     uint32_t(clip.left - window.drawable.left);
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
	if (!process.context || !target.base || process.drawing)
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
	if (!read_pixels(process, target.width, target.height))
		return false;
	const auto &pixels = process.readback;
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

const char *const gl_signatures[] = {
#define GL_FUNCTION(number, name, ret, args) args,
#include "opengl/gl_functions.inc"
#undef GL_FUNCTION
};
static_assert(sizeof(gl_signatures) / sizeof(gl_signatures[0]) == gl::F_COUNT,
              "signature table must match the v0.2.2 library");

bool decode_arguments(const OpenGLSpikeCall &call, unsigned register_words, std::array<gl::Arg, 16> &arguments)
{
	unsigned word = 0, fp = 0, index = 0;
	for (const char *sig = gl_signatures[call.selector]; *sig; ++sig, ++index) {
		if (index == arguments.size())
			return false;
		if (*sig == 'f' || *sig == 'd') {
			if (fp >= sizeof(call.fpr) / sizeof(call.fpr[0]) || !std::isfinite(call.fpr[fp]))
				return false;
			arguments[index].d = call.fpr[fp++];
			word += *sig == 'd' ? 2 : 1;
		} else {
			if (word < register_words) {
				arguments[index].u = call.gpr[word];
			} else {
				// Stack arguments follow the PPC CFM linkage area. A table
				// call advances its argument base past the context argument.
				const uint64_t address = uint64_t(call.sp) + 24 + 4 * word;
				if (address > UINT32_MAX ||
				    !opengl_spike::ReadWord(call.msr, uint32_t(address), arguments[index].u))
					return false;
			}
			++word;
		}
	}
	return true;
}

template <size_t Count>
uint32_t float_vector_call(const OpenGLSpikeCall &call, Process &process, int scalar_selector)
{
	// Decode through the guest MMU before calling the donor's scalar entry point.
	std::array<gl::Arg, Count> args{};
	const uint32_t base = call.gpr[0];
	if (uint64_t(base) + 4 * Count > (uint64_t(1) << 32))
		return 0;
	for (size_t i = 0; i < Count; ++i) {
		uint32_t bits;
		if (!opengl_spike::ReadWord(call.msr, base + i * 4, bits))
			return 0;
		float value;
		memcpy(&value, &bits, sizeof(value));
		if (!std::isfinite(value))
			return 0;
		args[i].d = value;
	}
	return gl::ContextCall(process.context, scalar_selector, args.data(), call.msr);
}

uint32_t unhandled_gl_call(const OpenGLSpikeCall &call)
{
	// Texture loading can exhaust the startup trace before the first scene.
	// Record each unhandled selector once, with a separate per-boot cap.
	if (startup_trace_enabled() && call.selector < gl::F_COUNT &&
	    unhandled_trace_count < kStartupTraceLimit && !unhandled_trace.test(call.selector)) {
		unhandled_trace.set(call.selector);
		++unhandled_trace_count;
		fprintf(stderr, "[OPENGL-STARTUP] unhandled selector=%u name=%s toc=%08x first-arg=%08x second-arg=%08x\n",
		        call.selector, selector_name(call.selector), call.toc, call.gpr[0], call.gpr[1]);
	}
	return 0;
}

uint32_t gl_call(const OpenGLSpikeCall &call, Process &process, unsigned register_words)
{
	if (!process.current || (!process.target.base && !process.window_port))
		return 0;

	// Expose calls observed in Quake and GLTron's fixed-function routes. Every
	// pointer-taking case in this set uses translated, checked guest copies.
	// Keep the other donor cases inaccessible while their memory ABI is unported.
	switch (call.selector) {
	case gl::F_glFlush:
	case gl::F_glFinish:
		if (!process.context || process.drawing)
			return 0;
		if (gl::ContextDrawsToFront(process.context)) {
			if (process.window_port)
				present_window(call, process, false, call.selector == gl::F_glFinish,
				               call.selector == gl::F_glFinish ? "glFinish" : "glFlush");
			else
				present(call, process);
		} else if (call.selector == gl::F_glFinish) {
			if (gl::ContextReadLater(process.context))
				gl::ContextRead(process.context, nullptr);
		} else {
			gl::ContextRead(process.context, nullptr);
		}
		return 0;
	case gl::F_glBegin:
		if (process.drawing || call.gpr[0] > 9)
			return 0;
		process.drawing = true;
		process.vertex_count = 0;
		break;
	case gl::F_glEnd:
		if (!process.drawing)
			return 0;
		process.drawing = false;
		break;
	case gl::F_glVertex3fv:
		if (!process.drawing || process.vertex_count >= kMaxVertices)
			return 0;
		++process.vertex_count;
		return float_vector_call<3>(call, process, gl::F_glVertex3f);
	case gl::F_glVertex2d:
	case gl::F_glVertex2f:
	case gl::F_glVertex2i:
	case gl::F_glVertex3f:
	case gl::F_glVertex3d:
	case gl::F_glArrayElement:
		if (!process.drawing || process.vertex_count >= kMaxVertices)
			return 0;
		++process.vertex_count;
		break;
	case gl::F_glClear:
		if (process.drawing || (call.gpr[0] & ~(kColorBuffer | 0x0100u | 0x0400u)))
			return 0;
		break;
	case gl::F_glClearColor:
	case gl::F_glClearDepth:
		if (process.drawing)
			return 0;
		break;
	case gl::F_glDrawArrays:
		if (process.drawing || call.gpr[0] > 9 || call.gpr[2] > kMaxVertices)
			return 0;
		break;
	case gl::F_glDrawElements:
		if (process.drawing || call.gpr[0] > 9 || call.gpr[1] > kMaxVertices)
			return 0;
		break;
	case gl::F_glLockArraysEXT: {
		if (!cva_enabled())
			return unhandled_gl_call(call);
		const int32_t first = static_cast<int32_t>(call.gpr[0]);
		const int32_t count = static_cast<int32_t>(call.gpr[1]);
		if (process.drawing || first < 0 || count < 0 ||
		    static_cast<uint32_t>(count) > kMaxVertices ||
		    int64_t(first) + int64_t(count) > INT32_MAX)
			return 0;
		break;
	}
	case gl::F_glUnlockArraysEXT:
		if (!cva_enabled())
			return unhandled_gl_call(call);
		if (process.drawing)
			return 0;
		break;
	case gl::F_glGetFloatv:
		if (process.drawing || call.gpr[0] < kModelviewMatrix || call.gpr[0] > kTextureMatrix)
			return 0;
		break;
	case gl::F_glColor3fv:
		return float_vector_call<3>(call, process, gl::F_glColor3f);
	case gl::F_glColor4fv:
		return float_vector_call<4>(call, process, gl::F_glColor4f);
	case gl::F_glNormal3fv:
		return float_vector_call<3>(call, process, gl::F_glNormal3f);
	case gl::F_glColor3ubv: {
		uint8_t bytes[3];
		if (!opengl_spike::ReadRam(call.msr, call.gpr[0], bytes, sizeof(bytes)))
			return 0;
		std::array<gl::Arg, 3> color{};
		for (size_t i = 0; i < color.size(); ++i)
			color[i].d = bytes[i] / 255.0;
		return gl::ContextCall(process.context, gl::F_glColor3f, color.data(), call.msr);
	}
	case gl::F_glTexCoord2fv:
		return float_vector_call<2>(call, process, gl::F_glTexCoord2f);
	case gl::F_glColorMaterial:
	case gl::F_glFrontFace:
	case gl::F_glLineWidth:
	case gl::F_glLightfv:
	case gl::F_glLightModelfv:
	case gl::F_glLightModeli:
		if (process.drawing)
			return 0;
		break;
	case gl::F_glMaterialf:
	case gl::F_glMaterialfv:
	case gl::F_glNormal3f:
	case gl::F_glRotated:
	case gl::F_glAlphaFunc:
	case gl::F_glBindTexture:
	case gl::F_glBlendFunc:
	case gl::F_glColor3d:
	case gl::F_glColor3f:
	case gl::F_glColor4f:
	case gl::F_glColorPointer:
	case gl::F_glCullFace:
	case gl::F_glDeleteTextures:
	case gl::F_glDepthFunc:
	case gl::F_glDepthMask:
	case gl::F_glDepthRange:
	case gl::F_glDisable:
	case gl::F_glDisableClientState:
	case gl::F_glDrawBuffer:
	case gl::F_glEnable:
	case gl::F_glEnableClientState:
	case gl::F_glFrustum:
	case gl::F_glGetError:
	case gl::F_glGenTextures:
	case gl::F_glLoadIdentity:
	case gl::F_glLoadMatrixf:
	case gl::F_glMatrixMode:
	case gl::F_glMultMatrixd:
	case gl::F_glMultMatrixf:
	case gl::F_glNormalPointer:
	case gl::F_glOrtho:
	case gl::F_glPixelStorei:
	case gl::F_glPointSize:
	case gl::F_glPolygonMode:
	case gl::F_glPolygonOffset:
	case gl::F_glPopMatrix:
	case gl::F_glPushMatrix:
	case gl::F_glRotatef:
	case gl::F_glScalef:
	case gl::F_glScissor:
	case gl::F_glShadeModel:
	case gl::F_glTexCoord2f:
	case gl::F_glTexCoord2i:
	case gl::F_glTexCoordPointer:
	case gl::F_glTexEnvf:
	case gl::F_glTexEnvi:
	case gl::F_glTexImage2D:
	case gl::F_glTexParameterf:
	case gl::F_glTexParameterfv:
	case gl::F_glTexParameteri:
	case gl::F_glTexSubImage2D:
	case gl::F_glTranslated:
	case gl::F_glTranslatef:
	case gl::F_glVertexPointer:
	case gl::F_glViewport:
		break;
	default:
		return unhandled_gl_call(call);
	}
	std::array<gl::Arg, 16> args{};
	if (!decode_arguments(call, register_words, args))
		return 0;
	if (trace_enabled())
		fprintf(stderr, "[OPENGL-SPIKE] gl=%u arg0=%08x fpr=%g,%g,%g,%g vertices=%u\n",
		        call.selector, call.gpr[0], call.fpr[0], call.fpr[1], call.fpr[2], call.fpr[3],
		        process.vertex_count);
	return gl::ContextCall(process.context, call.selector, args.data(), call.msr);
}

}

namespace gl {

void Note(const char *, ...) {}
void Missing(const char *what)
{
	fprintf(stderr, "[OPENGL-SPIKE] renderer refused: %s\n", what);
}

}

static uint32_t dispatch(const OpenGLSpikeCall &call, unsigned trace, unsigned register_words)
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
		if (process.swaps || process.rejected_swaps)
			fprintf(stderr, "[OPENGL-SPIKE] summary swaps=%llu rejected=%llu "
			        "swap-us=%llu readback-us=%llu max-swap-us=%llu timed=%u\n",
			        static_cast<unsigned long long>(process.swaps),
			        static_cast<unsigned long long>(process.rejected_swaps),
			        static_cast<unsigned long long>(process.swap_us),
			        static_cast<unsigned long long>(process.readback_us),
			        static_cast<unsigned long long>(process.max_swap_us),
			        unsigned(timings_enabled()));
		destroy_context(process);
		processes.erase(current);
		fprintf(stderr, "[OPENGL-SPIKE] selector=%u msr=%08x query-write=0\n", call.selector, call.msr);
		return 0;
	case gl::F_glGetIntegerv: {
		const bool copied = write_query(call, process);
		if (!process.context || trace_enabled())
			fprintf(stderr, "[OPENGL-SPIKE] selector=%u msr=%08x query-write=%u\n",
			        call.selector, call.msr, unsigned(copied));
		if (startup_trace_enabled() && traced_integer_queries.size() < kStartupTraceLimit &&
		    traced_integer_queries.insert(call.gpr[0]).second)
			fprintf(stderr, "[OPENGL-STARTUP] integer-query pname=%04x copied=%u\n",
			        call.gpr[0], unsigned(copied));
		return copied ? 0 : UINT32_MAX;
	}
	case gl::F_glGetString:
		return process.current && call.gpr[0] >= kVendor && call.gpr[0] <= kExtensions
		    ? guest_strings[call.gpr[0] - kVendor] : 0;
	case gl::F_aglGetVersion: {
		uint8_t *major = word_output(call, call.gpr[0]);
		uint8_t *minor = word_output(call, call.gpr[1]);
		if (!major || !minor)
			return report_agl_error(process, kBadPointer);
		write_be32(major, 1);
		write_be32(minor, 1);
		return 0;
	}
	case gl::F_aglGetError: {
		const uint32_t error = process.agl_error;
		process.agl_error = 0;
		return error;
	}
	case gl::F_aglQueryRendererInfo:
		if (!device_list(call))
			return report_agl_error(process, kBadDevice);
		process.renderer = rave_gpu::Available();
		return process.renderer ? kRenderer : 0;
	case gl::F_aglDescribeRenderer: {
		if (!process.renderer || call.gpr[0] != kRenderer)
			return report_agl_error(process, kBadRenderer);
		uint32_t value;
		switch (call.gpr[1]) {
		case kAccelerated: value = 1; break;
		case kVideoMemory: value = kRendererMemory; break;
		default: return report_agl_error(process, kBadProperty);
		}
		return put_word(call, call.gpr[2], value) ? 1 : report_agl_error(process, kBadPointer);
	}
	case gl::F_aglDestroyRendererInfo:
		if (call.gpr[0] == kRenderer)
			process.renderer = false;
		return 0;
	case gl::F_aglChoosePixelFormat:
		return choose_format(call, process, trace);
	case gl::F_aglDescribePixelFormat:
		return describe_format(call, process);
	case gl::F_aglDestroyPixelFormat:
		if (call.gpr[0] == kFormat)
			process.format = false;
		return 0;
	case gl::F_aglCreateContext:
		if (!process.format || call.gpr[0] != kFormat || call.gpr[1] || process.context)
			return 0;
		process.shared = gl::SharedNew();
		process.context = gl::ContextNew(process.shared, process.pixel_format,
		                                 startup_trace_enabled(), cva_enabled());
		return kContext;
	case gl::F_aglDestroyContext: {
		if (!process.context || call.gpr[0] != kContext)
			return 0;
		gl::ContextDelete(process.context);
		gl::SharedDelete(process.shared);
		process.context = nullptr;
		process.shared = nullptr;
		process.current = false;
		process.drawing = false;
		process.window_port = 0;
		process.window_mode = {};
		process.last_refused_depth_mode = {};
		process.last_refused_depth_selector = UINT32_MAX;
		process.target = {};
		process.buffer_rect = {};
		process.buffer_rect_enabled = false;
		return 1;
	}
	case gl::F_aglSetInteger: {
		uint32_t value;
		if (!process.context || call.gpr[0] != kContext)
			return report_agl_error(process, kBadContext);
		if (call.gpr[1] == kBufferRect) {
			std::array<uint32_t, 4> words;
			const uint32_t address = call.gpr[2];
			if (address > UINT32_MAX - 15)
				return report_agl_error(process, kBadPointer);
			for (unsigned i = 0; i < words.size(); ++i)
				if (!opengl_spike::ReadWord(call.msr, address + i * 4, words[i]))
					return report_agl_error(process, kBadPointer);
			const opengl_spike::BufferRect rect{int32_t(words[0]), int32_t(words[1]),
			                                   int32_t(words[2]), int32_t(words[3])};
			if (trace)
				fprintf(stderr, "[OPENGL-STARTUP] buffer-rect x=%d y=%d width=%d height=%d\n",
				        rect.x, rect.y, rect.width, rect.height);
			if (rect.width <= 0 || uint32_t(rect.width) > kMaxSize ||
			    rect.height <= 0 || uint32_t(rect.height) > kMaxSize)
				return report_agl_error(process, kBadProperty);
			if (process.buffer_rect_enabled)
				return apply_window_buffer(call, process, rect, true)
				    ? 1 : report_agl_error(process, kBadDrawable);
			process.buffer_rect = rect;
			return 1;
		}
		if (call.gpr[1] != kSwapInterval)
			return report_agl_error(process, kBadProperty);
		if (!opengl_spike::ReadWord(call.msr, call.gpr[2], value))
			return report_agl_error(process, kBadPointer);
		return value == 0 ? 1 : report_agl_error(process, kBadProperty);
	}
	case gl::F_aglEnable:
	case gl::F_aglDisable:
	case gl::F_aglIsEnabled:
		if (!process.context || call.gpr[0] != kContext)
			return report_agl_error(process, kBadContext);
		if (call.gpr[1] != kBufferRect)
			return report_agl_error(process, kBadProperty);
		if (call.selector == gl::F_aglIsEnabled)
			return process.buffer_rect_enabled;
		return apply_window_buffer(call, process, process.buffer_rect, call.selector == gl::F_aglEnable)
		    ? 1 : report_agl_error(process, kBadDrawable);
	case gl::F_aglUpdateContext:
		if (!process.context || call.gpr[0] != kContext)
			return report_agl_error(process, kBadContext);
		if (!process.window_port)
			return process.target.base ? 1 : report_agl_error(process, kBadDrawable);
		return resize_window_target(call, process, process.window_port,
		                            window_buffer(process.buffer_rect, process.buffer_rect_enabled),
		                            "aglUpdateContext", true)
		    ? 1 : report_agl_error(process, kBadDrawable);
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
		const bool timed = timings_enabled();
		const uint64_t start = timed ? clock_us() : 0;
		const bool trace_frame = startup_trace_enabled() && frame_trace_due(process);
		const bool drawn = call.gpr[0] == kContext &&
		                   (window ? present_window(call, process, trace_frame, false, "aglSwapBuffers")
		                           : present(call, process));
		if (!drawn) {
			if (call.gpr[0] != kContext || !process.context)
				process.agl_error = kBadContext;
			else if (!window && !process.target.base)
				process.agl_error = kBadDrawable;
		}
		if (startup_trace_enabled() && process.context)
			gl::ContextTraceFrame(process.context, trace_frame);
		const uint64_t count = drawn ? ++process.swaps : ++process.rejected_swaps;
		if (timed) {
			const uint64_t elapsed = clock_us() - start;
			process.swap_us += elapsed;
			process.max_swap_us = std::max(process.max_swap_us, elapsed);
		}
		if (count <= 4 || !(count & (count - 1)) || (timed && count % 32 == 0) || trace_enabled())
			fprintf(stderr, "[OPENGL-SPIKE] synchronous-%s-swap=%u %ux%u backend=%s count=%llu\n",
			        window ? "window" : "offscreen", unsigned(drawn),
			        process.target.width, process.target.height, rave_gpu::DriverName(),
			        static_cast<unsigned long long>(count));
		if (timed && drawn && window && count % 32 == 0)
			fprintf(stderr, "[OPENGL-SPIKE] window-timing count=%llu swap-us=%llu readback-us=%llu\n",
			        static_cast<unsigned long long>(count),
			        static_cast<unsigned long long>(process.swap_us),
			        static_cast<unsigned long long>(process.readback_us));
		return 0;
	}
	default:
		return gl_call(call, process, register_words);
	}
}

static uint32_t dispatch_traced(const OpenGLSpikeCall &call, unsigned register_words)
{
	if (!startup_trace_enabled() || startup_trace_count >= kStartupTraceLimit)
		return dispatch(call, 0, register_words);

	// Trace before filtering so a dropped selector and a zero return are visible.
	// The per-boot cap prevents an active draw loop from flooding the log.
	const unsigned trace = ++startup_trace_count;
	fprintf(stderr, "[OPENGL-STARTUP] call=%u selector=%u name=%s toc=%08x args=%08x,%08x,%08x,%08x,%08x table=%u\n",
	        trace, call.selector, selector_name(call.selector), call.toc,
	        call.gpr[0], call.gpr[1], call.gpr[2], call.gpr[3], call.gpr[4], unsigned(register_words == 7));
	const uint32_t result = dispatch(call, trace, register_words);
	const auto found = processes.find(call.toc);
	const Process *process = found == processes.end() ? nullptr : &found->second;
	fprintf(stderr, "[OPENGL-STARTUP] call=%u result=%08x process=%u error=%u context=%u current=%u port=%08x\n",
	        trace, result, unsigned(process != nullptr), process ? process->agl_error : 0,
	        unsigned(process && process->context), unsigned(process && process->current), process ? process->window_port : 0);
	return result;
}

uint32_t OpenGLSpikeDispatch(const OpenGLSpikeCall &call)
{
	if (!(call.selector & kGluTableCall))
		return dispatch_traced(call, 8);

	// SheepRazor v0.2.2 glc_cc stubs tag OpenGL calls from Apple's GLU and
	// prepend a context argument in r3. Floating-point registers are unchanged.
	// Only read the now-earlier stack slots when the signature requires them.
	OpenGLSpikeCall table = call;
	table.selector &= ~kGluTableCall;
	if (table.selector >= gl::F_aglChoosePixelFormat || table.sp > UINT32_MAX - 4)
		return 0;
	for (unsigned i = 0; i < 7; ++i)
		table.gpr[i] = call.gpr[i + 1];
	table.sp += 4;
	return dispatch_traced(table, 7);
}

void OpenGLSpikeReset()
{
	for (auto &entry : processes)
		destroy_context(entry.second);
	processes.clear();
	rave_gpu::DrainDeadTextures();
	startup_trace_count = 0;
	unhandled_trace.reset();
	unhandled_trace_count = 0;
	traced_integer_queries.clear();
}

void OpenGLSpikeInitialize()
{
	const bool cva = cva_enabled();
	const std::array<const char *, 4> text = {
		"SheepStation", "SheepRazor SDL GPU", "1.1",
		cva ? "GL_EXT_compiled_vertex_array" : ""
	};
	for (size_t i = 0; i < text.size(); ++i) {
		const size_t size = strlen(text[i]) + 1;
		guest_strings[i] = SheepMem::Reserve(size);
		Host2Mac_memcpy(guest_strings[i], text[i], size);
	}
	fprintf(stderr, "[OPENGL-SPIKE] cva=%u (NS_OPENGL_SPIKE_CVA)\n", unsigned(cva));
}
