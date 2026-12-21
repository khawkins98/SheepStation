/*
 *  webcam.cpp - Opt-in host webcam & deterministic test-pattern QuickTime vdig bridge
 *
 *  SheepStation (C) 2026 Contributors
 *  GPL-2.0-or-later
 */

#include "sysdeps.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "cpu_emulation.h"
#include "prefs.h"
#include "hle_guest_guard.h"
#include "webcam.h"

namespace {

std::mutex g_webcam_mutex;
bool g_runtime_enabled = false;
bool g_initialized = false;
std::string g_runtime_device;
uint32_t g_guest_open_count = 0;
bool g_host_camera_open = false;
uint32_t g_frame_seq = 0;
std::chrono::steady_clock::time_point g_start_tp;

bool test_pattern_env_enabled(void) {
	const char *env = std::getenv("NS_WEBCAM_TEST_PATTERN");
	return env != nullptr && std::strcmp(env, "1") == 0;
}

bool use_test_pattern_unlocked(void) {
	return test_pattern_env_enabled() ||
	       g_runtime_device == NS_WEBCAM_TEST_PATTERN_DEVICE;
}

void close_host_camera_unlocked(void) {
	if (!g_host_camera_open)
		return;
#if defined(__APPLE__) && defined(HAVE_FRAMEWORK_AVFOUNDATION) && defined(HAVE_FRAMEWORK_COREMEDIA)
	ns_webcam_macos_close();
#endif
	g_host_camera_open = false;
}

bool ensure_host_camera_unlocked(void) {
	if (!g_runtime_enabled)
		return false;
	if (use_test_pattern_unlocked()) {
		close_host_camera_unlocked();
		return true;
	}
	if (g_host_camera_open)
		return true;
#if defined(__APPLE__) && defined(HAVE_FRAMEWORK_AVFOUNDATION) && defined(HAVE_FRAMEWORK_COREMEDIA)
	if (ns_webcam_macos_open(g_runtime_device.c_str())) {
		g_host_camera_open = true;
		return true;
	}
	return false;
#else
	return false;
#endif
}

bool host_capture_available_unlocked(void) {
	if (use_test_pattern_unlocked())
		return true;
#if defined(__APPLE__) && defined(HAVE_FRAMEWORK_AVFOUNDATION) && defined(HAVE_FRAMEWORK_COREMEDIA)
	return ns_webcam_macos_is_authorized();
#else
	return false;
#endif
}

uint32_t read_be32(const uint8_t *p) {
	return (static_cast<uint32_t>(p[0]) << 24) |
	       (static_cast<uint32_t>(p[1]) << 16) |
	       (static_cast<uint32_t>(p[2]) << 8) |
	       static_cast<uint32_t>(p[3]);
}

uint16_t read_be16(const uint8_t *p) {
	return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) |
	                             static_cast<uint16_t>(p[1]));
}

void write_be32(uint8_t *p, uint32_t v) {
	p[0] = static_cast<uint8_t>((v >> 24) & 0xffu);
	p[1] = static_cast<uint8_t>((v >> 16) & 0xffu);
	p[2] = static_cast<uint8_t>((v >> 8) & 0xffu);
	p[3] = static_cast<uint8_t>(v & 0xffu);
}

bool read_guest_bytes_chunked(uint32_t guest_ea, uint8_t *dst, uint32_t len, int site) {
	if (len == 0)
		return true;
	if (guest_ea == 0 || static_cast<uint64_t>(guest_ea) + len > 0x100000000ULL)
		return false;
	uint32_t done = 0;
	while (done < len) {
		const uint32_t addr = guest_ea + done;
		const uint32_t page_rem = 4096u - (addr & 0xfffu);
		const uint32_t chunk = std::min(len - done, page_rem);
		const uint8_t *host_src = hle_guest_span_access(site, addr, chunk, VMGB_ACCESS_READ);
		if (host_src == nullptr)
			return false;
		std::memcpy(dst + done, host_src, chunk);
		done += chunk;
	}
	return true;
}

bool write_guest_bytes_chunked(uint32_t guest_ea, const uint8_t *src, uint32_t len, int site) {
	if (len == 0)
		return true;
	if (guest_ea == 0 || static_cast<uint64_t>(guest_ea) + len > 0x100000000ULL)
		return false;
	uint32_t done = 0;
	while (done < len) {
		const uint32_t addr = guest_ea + done;
		const uint32_t page_rem = 4096u - (addr & 0xfffu);
		const uint32_t chunk = std::min(len - done, page_rem);
		uint8_t *host_dst = hle_guest_span_access(site, addr, chunk, VMGB_ACCESS_WRITE);
		if (host_dst == nullptr)
			return false;
		std::memcpy(host_dst, src + done, chunk);
		done += chunk;
	}
	return true;
}

void generate_test_pattern_bgra(int w, int h, uint32_t seq, std::vector<uint8_t> &bgra_out) {
	static const uint8_t kBars[8][3] = {
		{235, 235, 235}, // White
		{235, 235,  16}, // Yellow
		{ 16, 235, 235}, // Cyan
		{ 16, 235,  16}, // Green
		{235,  16, 235}, // Magenta
		{235,  16,  16}, // Red
		{ 16,  16, 235}, // Blue
		{ 16,  16,  16}, // Black
	};
	bgra_out.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);

	const int box_sz = std::max(16, std::min(w, h) / 6);
	const int span_x = std::max(1, w - box_sz);
	const int span_y = std::max(1, h - box_sz);
	const int period_x = static_cast<int>((seq * 11u) % static_cast<uint32_t>(span_x * 2));
	const int period_y = static_cast<int>((seq * 7u) % static_cast<uint32_t>(span_y * 2));
	const int box_x = period_x < span_x ? period_x : (span_x * 2 - 1 - period_x);
	const int box_y = period_y < span_y ? period_y : (span_y * 2 - 1 - period_y);

	const int bar_h = (h * 3) / 4;
	const int prog_x = static_cast<int>((seq * 13u) % static_cast<uint32_t>(w));

	for (int y = 0; y < h; ++y) {
		uint8_t *row = bgra_out.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
		for (int x = 0; x < w; ++x) {
			uint8_t r = 24, g = 24, b = 36;
			if (y < bar_h) {
				const int bar = std::min(7, (x * 8) / w);
				r = kBars[bar][0];
				g = kBars[bar][1];
				b = kBars[bar][2];
			} else {
				const int band = ((x / 16) + static_cast<int>(seq)) & 1;
				r = band ? 60 : 28;
				g = band ? 140 : 48;
				b = band ? 220 : 88;
				if (x >= prog_x && x < prog_x + 12) {
					r = 255; g = 210; b = 40;
				}
			}
			if (x >= box_x && x < box_x + box_sz && y >= box_y && y < box_y + box_sz) {
				const bool border = (x == box_x || x == box_x + box_sz - 1 ||
				                     y == box_y || y == box_y + box_sz - 1);
				r = border ? 255 : static_cast<uint8_t>((seq * 37u) & 0xffu);
				g = border ? 255 : static_cast<uint8_t>((seq * 73u + 64u) & 0xffu);
				b = border ? 255 : static_cast<uint8_t>((seq * 113u + 128u) & 0xffu);
			}
			row[x * 4 + 0] = b;
			row[x * 4 + 1] = g;
			row[x * 4 + 2] = r;
			row[x * 4 + 3] = 0xffu;
		}
	}
}

uint8_t clamp_u8(int v) {
	if (v < 0) return 0;
	if (v > 255) return 255;
	return static_cast<uint8_t>(v);
}

void convert_bgra_row(const uint8_t *bgra, int width, uint32_t fmt, uint8_t *out) {
	if (fmt == NS_WEBCAM_FMT_ARGB32 || fmt == 0u) {
		for (int x = 0; x < width; ++x) {
			out[x * 4 + 0] = 0xffu;
			out[x * 4 + 1] = bgra[x * 4 + 2];
			out[x * 4 + 2] = bgra[x * 4 + 1];
			out[x * 4 + 3] = bgra[x * 4 + 0];
		}
	} else if (fmt == NS_WEBCAM_FMT_RGB555) {
		for (int x = 0; x < width; ++x) {
			const uint16_t r5 = static_cast<uint16_t>(bgra[x * 4 + 2] >> 3);
			const uint16_t g5 = static_cast<uint16_t>(bgra[x * 4 + 1] >> 3);
			const uint16_t b5 = static_cast<uint16_t>(bgra[x * 4 + 0] >> 3);
			const uint16_t px = static_cast<uint16_t>((r5 << 10) | (g5 << 5) | b5);
			out[x * 2 + 0] = static_cast<uint8_t>((px >> 8) & 0xffu);
			out[x * 2 + 1] = static_cast<uint8_t>(px & 0xffu);
		}
	} else if (fmt == NS_WEBCAM_FMT_2VUY) {
		for (int x = 0; x + 1 < width; x += 2) {
			const int b0 = bgra[x * 4 + 0], g0 = bgra[x * 4 + 1], r0 = bgra[x * 4 + 2];
			const int b1 = bgra[(x + 1) * 4 + 0], g1 = bgra[(x + 1) * 4 + 1], r1 = bgra[(x + 1) * 4 + 2];
			const int y0 = (( 66 * r0 + 129 * g0 +  25 * b0 + 128) >> 8) + 16;
			const int y1 = (( 66 * r1 + 129 * g1 +  25 * b1 + 128) >> 8) + 16;
			const int r_avg = (r0 + r1) >> 1;
			const int g_avg = (g0 + g1) >> 1;
			const int b_avg = (b0 + b1) >> 1;
			const int u = ((-38 * r_avg -  74 * g_avg + 112 * b_avg + 128) >> 8) + 128;
			const int v = ((112 * r_avg -  94 * g_avg -  18 * b_avg + 128) >> 8) + 128;
			out[x * 2 + 0] = clamp_u8(u);
			out[x * 2 + 1] = clamp_u8(y0);
			out[x * 2 + 2] = clamp_u8(v);
			out[x * 2 + 3] = clamp_u8(y1);
		}
	}
}

uint32_t elapsed_ms_unlocked(void) {
	const auto now = std::chrono::steady_clock::now();
	return static_cast<uint32_t>(
	    std::chrono::duration_cast<std::chrono::milliseconds>(now - g_start_tp).count());
}

void lazy_init_unlocked(void) {
	if (g_initialized) {
		return;
	}
	g_start_tp = std::chrono::steady_clock::now();
	const char *env = std::getenv("NS_WEBCAM");
	g_runtime_enabled = (env != nullptr) ? (std::strcmp(env, "1") == 0) : PrefsFindBool("camera");
	const char *pref_dev = PrefsFindString("cameradevice");
	g_runtime_device = pref_dev ? pref_dev : "";
	if (test_pattern_env_enabled() && g_runtime_device.empty()) {
		g_runtime_device = NS_WEBCAM_TEST_PATTERN_DEVICE;
	}
	g_initialized = true;
}

}  // namespace

bool WebcamFeatureEnabled(void) {
	const char *env = std::getenv("NS_WEBCAM");
	if (env != nullptr) {
		return std::strcmp(env, "1") == 0;
	}
	std::lock_guard<std::mutex> lock(g_webcam_mutex);
	if (g_initialized) {
		return g_runtime_enabled;
	}
	return PrefsFindBool("camera");
}

void WebcamInit(void) {
	std::lock_guard<std::mutex> lock(g_webcam_mutex);
	g_initialized = false;
	lazy_init_unlocked();
	g_guest_open_count = 0;
	g_host_camera_open = false;
	g_frame_seq = 0;
	if (g_runtime_enabled) {
		std::fprintf(stderr, "[WEBCAM] Enabled at startup (mode=%s)\n",
		             use_test_pattern_unlocked() ? "test-pattern" : "avfoundation");
	}
}

void WebcamExit(void) {
	std::lock_guard<std::mutex> lock(g_webcam_mutex);
	close_host_camera_unlocked();
	g_guest_open_count = 0;
	g_frame_seq = 0;
	g_runtime_enabled = false;
	g_initialized = false;
}

void webcam_stop_capture(void) {
	std::lock_guard<std::mutex> lock(g_webcam_mutex);
	close_host_camera_unlocked();
	g_guest_open_count = 0;
	g_frame_seq = 0;
}

void webcam_reset(void) {
	std::lock_guard<std::mutex> lock(g_webcam_mutex);
	close_host_camera_unlocked();
	g_guest_open_count = 0;
	g_frame_seq = 0;
	if (g_initialized) {
		// Preserve any in-session webcam_set_runtime_capture() RPC override across warm Restart.
		g_start_tp = std::chrono::steady_clock::now();
	} else {
		lazy_init_unlocked();
	}
}

bool webcam_set_runtime_capture(bool enabled, const char *device_name) {
	std::lock_guard<std::mutex> lock(g_webcam_mutex);
	if (!g_initialized) {
		g_start_tp = std::chrono::steady_clock::now();
		g_initialized = true;
	}
	const std::string next_device = device_name ? device_name : "";
	const bool device_changed = (next_device != g_runtime_device);
	g_runtime_enabled = enabled;
	g_runtime_device = next_device;

	if (!g_runtime_enabled) {
		close_host_camera_unlocked();
		return true;
	}
	if (device_changed || use_test_pattern_unlocked()) {
		close_host_camera_unlocked();
	}
	if (g_guest_open_count > 0) {
		return ensure_host_camera_unlocked();
	}
	return true;
}

void webcam_get_runtime_capture(bool *enabled, bool *active,
                                char *device_out, size_t device_cap) {
	std::lock_guard<std::mutex> lock(g_webcam_mutex);
	lazy_init_unlocked();
	if (enabled)
		*enabled = g_runtime_enabled;
	if (active)
		*active = g_runtime_enabled && (g_guest_open_count > 0) &&
		          (use_test_pattern_unlocked() || g_host_camera_open);
	if (device_out && device_cap > 0) {
		std::snprintf(device_out, device_cap, "%s", g_runtime_device.c_str());
	}
}

bool webcam_handle_guest_fline(uint32 op, uint32 a0,
                               uint32 *d0, uint32 *d1,
                               uint32 *d2, uint32 *d3) {
	uint32 out0 = 0, out1 = 0, out2 = 0, out3 = 0;

	if (op == NS_WEBCAM_OP_QUERY) {
		std::lock_guard<std::mutex> lock(g_webcam_mutex);
		lazy_init_unlocked();
		out0 = NS_GUEST_WEBCAM_REPLY_OK;
		out1 = g_runtime_enabled ? 1u : 0u;
		out2 = (static_cast<uint32>(NS_WEBCAM_DEFAULT_WIDTH) << 16) |
		       static_cast<uint32>(NS_WEBCAM_DEFAULT_HEIGHT);
		out3 = host_capture_available_unlocked() ? 1u : 0u;
	} else if (op == NS_WEBCAM_OP_OPEN) {
		std::lock_guard<std::mutex> lock(g_webcam_mutex);
		lazy_init_unlocked();
		if (ensure_host_camera_unlocked()) {
			g_guest_open_count++;
			out0 = NS_GUEST_WEBCAM_REPLY_OK;
			out1 = (static_cast<uint32>(NS_WEBCAM_DEFAULT_WIDTH) << 16) |
			       static_cast<uint32>(NS_WEBCAM_DEFAULT_HEIGHT);
			out2 = use_test_pattern_unlocked() ? 1u : 0u;
		}
	} else if (op == NS_WEBCAM_OP_CLOSE) {
		std::lock_guard<std::mutex> lock(g_webcam_mutex);
		if (g_guest_open_count > 0) {
			g_guest_open_count--;
		}
		if (g_guest_open_count == 0) {
			close_host_camera_unlocked();
		}
		out0 = NS_GUEST_WEBCAM_REPLY_OK;
	} else if (op == NS_WEBCAM_OP_GRAB) {
		bool enabled_snapshot = false;
		bool test_pat = false;
		uint32_t seq = 0;
		uint32_t ts_ms = 0;
		{
			std::lock_guard<std::mutex> lock(g_webcam_mutex);
			enabled_snapshot = g_runtime_enabled && (g_guest_open_count > 0);
			if (enabled_snapshot && !ensure_host_camera_unlocked()) {
				enabled_snapshot = false;
			}
			if (enabled_snapshot) {
				test_pat = use_test_pattern_unlocked();
				seq = g_frame_seq + 1u;
				ts_ms = elapsed_ms_unlocked();
			}
		}

		if (enabled_snapshot && a0 != 0u) {
			uint8_t req[24] = {};
			if (read_guest_bytes_chunked(a0, req, sizeof(req), NS_HLE_SITE(WEBCAM_PARAM))) {
				const uint32_t dst_addr = read_be32(req + 0);
				const uint32_t dst_rowbytes = read_be32(req + 4);
				const uint16_t width = read_be16(req + 8);
				const uint16_t height = read_be16(req + 10);
				const uint32_t fmt = read_be32(req + 12);

				uint32_t bpp = 0;
				if (fmt == NS_WEBCAM_FMT_ARGB32 || fmt == 0u) {
					bpp = 4u;
				} else if (fmt == NS_WEBCAM_FMT_RGB555 ||
				           (fmt == NS_WEBCAM_FMT_2VUY && (width % 2u) == 0u)) {
					bpp = 2u;
				}

				const bool valid_dims =
				    width >= NS_WEBCAM_MIN_DIM && width <= NS_WEBCAM_MAX_WIDTH &&
				    height >= NS_WEBCAM_MIN_DIM && height <= NS_WEBCAM_MAX_HEIGHT &&
				    bpp != 0u && dst_addr != 0u &&
				    dst_rowbytes >= static_cast<uint32_t>(width) * bpp &&
				    dst_rowbytes <= NS_WEBCAM_MAX_ROWBYTES;

				if (valid_dims) {
					const uint64_t total_span =
					    static_cast<uint64_t>(height - 1u) * dst_rowbytes +
					    static_cast<uint64_t>(width) * bpp;
					if (static_cast<uint64_t>(dst_addr) + total_span <= 0x100000000ULL) {
						const uint32_t row_payload = static_cast<uint32_t>(width) * bpp;
						bool preflight_ok = hle_guest_fields_ok_access(
						    NS_HLE_SITE(WEBCAM_PARAM), a0 + 16u, 8u, VMGB_ACCESS_WRITE);
						for (uint16_t y = 0; preflight_ok && y < height; ++y) {
							const uint32_t row_ea =
							    dst_addr + static_cast<uint32_t>(y) * dst_rowbytes;
							if (!hle_guest_fields_ok_access(
							        NS_HLE_SITE(WEBCAM_BUF), row_ea, row_payload,
							        VMGB_ACCESS_WRITE)) {
								preflight_ok = false;
							}
						}
						std::vector<uint8_t> bgra;
						bool got_frame = false;
						if (preflight_ok) {
							if (test_pat) {
								generate_test_pattern_bgra(width, height, seq, bgra);
								got_frame = true;
							} else {
#if defined(__APPLE__) && defined(HAVE_FRAMEWORK_AVFOUNDATION) && defined(HAVE_FRAMEWORK_COREMEDIA)
								bgra.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
								got_frame = ns_webcam_macos_copy_latest_frame(width, height, bgra.data());
#endif
							}
						}
						if (got_frame) {
							std::vector<uint8_t> row_out(row_payload);
							bool all_rows_ok = true;
							for (uint16_t y = 0; y < height; ++y) {
								convert_bgra_row(
								    bgra.data() + static_cast<size_t>(y) * width * 4u,
								    width, fmt, row_out.data());
								const uint32_t row_ea =
								    dst_addr + static_cast<uint32_t>(y) * dst_rowbytes;
								if (!write_guest_bytes_chunked(
								        row_ea, row_out.data(), row_payload,
								        NS_HLE_SITE(WEBCAM_BUF))) {
									all_rows_ok = false;
									break;
								}
							}
							if (all_rows_ok) {
								uint8_t tail[8] = {};
								write_be32(tail + 0, seq);
								write_be32(tail + 4, ts_ms);
								if (write_guest_bytes_chunked(
								        a0 + 16u, tail, sizeof(tail),
								        NS_HLE_SITE(WEBCAM_PARAM))) {
									{
										std::lock_guard<std::mutex> lock(g_webcam_mutex);
										g_frame_seq = seq;
									}
									out0 = NS_GUEST_WEBCAM_REPLY_OK;
									out1 = seq;
									out2 = ts_ms;
								}
							}
						}
					}
				}
			}
		}
	}

	if (d0) *d0 = out0;
	if (d1) *d1 = out1;
	if (d2) *d2 = out2;
	if (d3) *d3 = out3;
	return true;
}
