/*
 *  clip_sdl3_codec.h - Pure C++ MacRoman/UTF-8/utxt codecs and clipboard state
 *                      for the SDL3 clipboard backend (#3813).
 *
 *  WHY pure C++11 in a header: keeping the MacRoman table, CR/LF normalization,
 *  and staged import/export state machine free of SDL and emulator headers
 *  allows offline unit testing of the exact production codec and echo-guard
 *  logic without requiring an X11/Wayland display or live guest.
 */

#ifndef CLIP_SDL3_CODEC_H
#define CLIP_SDL3_CODEC_H

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#if defined(__has_include)
#if __has_include("clip_utxt_conv.h")
#include "clip_utxt_conv.h"
#else
#include "../MacOSX/clip_utxt_conv.h"
#endif
#if __has_include("clip_import_queue.h")
#include "clip_import_queue.h"
#else
#include "../MacOSX/clip_import_queue.h"
#endif
#else
#include "clip_utxt_conv.h"
#include "clip_import_queue.h"
#endif

namespace clip_sdl3 {

static constexpr uint32_t kTypeText = 0x54455854u; // 'TEXT'
static constexpr uint32_t kTypeUtxt = 0x75747874u; // 'utxt'
static constexpr uint32_t kTypeUt16 = 0x75743136u; // 'ut16'

// Standard Apple MacRoman (Mac OS 8.5+) code points 0x80..0xFF -> Unicode.
// 0xDB maps to Euro (U+20AC) and 0xF0 maps to the Apple logo (U+F8FF).
inline const uint16_t *macroman_high_table()
{
	static const uint16_t kTable[128] = {
		0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1, // 80
		0x00E0, 0x00E2, 0x00E4, 0x00E3, 0x00E5, 0x00E7, 0x00E9, 0x00E8, // 88
		0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3, // 90
		0x00F2, 0x00F4, 0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC, // 98
		0x2020, 0x00B0, 0x00A2, 0x00A3, 0x00A7, 0x2022, 0x00B6, 0x00DF, // A0
		0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8, // A8
		0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5, 0x2202, 0x2211, // B0
		0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6, 0x00F8, // B8
		0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB, // C0
		0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153, // C8
		0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA, // D0
		0x00FF, 0x0178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02, // D8
		0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1, // E0
		0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC, 0x00D3, 0x00D4, // E8
		0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC, // F0
		0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7  // F8
	};
	return kTable;
}

inline int unicode_to_macroman_byte(uint32_t cp)
{
	if (cp < 0x80u)
		return static_cast<int>(cp);
	if (cp > 0xffffu)
		return -1;
	const uint16_t *table = macroman_high_table();
	const uint16_t u16 = static_cast<uint16_t>(cp);
	for (size_t i = 0; i < 128; ++i) {
		if (table[i] == u16)
			return static_cast<int>(0x80u + i);
	}
	return -1;
}

// Collapse CRLF and standalone CR to LF for host UTF-8 text before encoding to
// Classic Mac formats ('utxt' / 'TEXT'), which represent line breaks as CR.
inline std::string normalize_host_newlines(const std::string &utf8)
{
	std::string out;
	out.reserve(utf8.size());
	const size_t n = utf8.size();
	for (size_t i = 0; i < n; ++i) {
		const char ch = utf8[i];
		if (ch == '\r') {
			out.push_back('\n');
			if (i + 1 < n && utf8[i + 1] == '\n')
				++i;
		} else {
			out.push_back(ch);
		}
	}
	return out;
}

inline std::vector<uint8_t> utf8_to_utxt_be_normalized(const std::string &utf8)
{
	return clip_utxt::utf8_to_utxt_be(normalize_host_newlines(utf8));
}

inline std::string utxt_be_to_utf8_normalized(const uint8_t *data, size_t len)
{
	return clip_utxt::utxt_be_to_utf8(data, len);
}

// Convert MacRoman bytes ('TEXT') to host UTF-8, normalizing CR / CRLF to LF.
inline std::string macroman_to_utf8(const uint8_t *data, size_t len)
{
	if (!data || len == 0)
		return std::string();
	const uint16_t *table = macroman_high_table();
	std::string out;
	out.reserve(len);
	for (size_t i = 0; i < len; ++i) {
		const uint8_t b = data[i];
		if (b == '\r') {
			out.push_back('\n');
			if (i + 1 < len && data[i + 1] == '\n')
				++i;
		} else if (b < 0x80u) {
			out.push_back(static_cast<char>(b));
		} else {
			clip_utxt::append_utf8_cp(out, table[b - 0x80u]);
		}
	}
	return out;
}

inline std::string macroman_to_utf8(const std::string &mac)
{
	return macroman_to_utf8(reinterpret_cast<const uint8_t *>(mac.data()), mac.size());
}

// Convert host UTF-8 to MacRoman bytes ('TEXT'), normalizing LF / CRLF to CR.
// Unrepresentable Unicode code points and invalid UTF-8 sequences fall back to '?'.
inline std::vector<uint8_t> utf8_to_macroman(const std::string &utf8)
{
	std::vector<uint8_t> out;
	out.reserve(utf8.size());
	const size_t n = utf8.size();
	size_t i = 0;
	while (i < n) {
		const uint8_t b0 = static_cast<uint8_t>(utf8[i]);
		if (b0 < 0x80u) {
			if (b0 == '\r') {
				out.push_back('\r');
				if (i + 1 < n && utf8[i + 1] == '\n')
					++i;
			} else if (b0 == '\n') {
				out.push_back('\r');
			} else {
				out.push_back(b0);
			}
			++i;
			continue;
		}

		uint32_t cp = 0xfffdu;
		size_t advance = 1;
		if ((b0 & 0xe0u) == 0xc0u) {
			if (b0 >= 0xc2u && i + 1 < n) {
				const uint8_t b1 = static_cast<uint8_t>(utf8[i + 1]);
				if ((b1 & 0xc0u) == 0x80u) {
					cp = (static_cast<uint32_t>(b0 & 0x1fu) << 6) |
					     static_cast<uint32_t>(b1 & 0x3fu);
					advance = 2;
				}
			}
		} else if ((b0 & 0xf0u) == 0xe0u) {
			if (i + 2 < n) {
				const uint8_t b1 = static_cast<uint8_t>(utf8[i + 1]);
				const uint8_t b2 = static_cast<uint8_t>(utf8[i + 2]);
				if ((b1 & 0xc0u) == 0x80u && (b2 & 0xc0u) == 0x80u) {
					const uint32_t cand = (static_cast<uint32_t>(b0 & 0x0fu) << 12) |
					                      (static_cast<uint32_t>(b1 & 0x3fu) << 6) |
					                      static_cast<uint32_t>(b2 & 0x3fu);
					if (cand >= 0x800u && !(cand >= 0xd800u && cand <= 0xdfffu)) {
						cp = cand;
						advance = 3;
					}
				}
			}
		} else if ((b0 & 0xf8u) == 0xf0u) {
			if (b0 <= 0xf4u && i + 3 < n) {
				const uint8_t b1 = static_cast<uint8_t>(utf8[i + 1]);
				const uint8_t b2 = static_cast<uint8_t>(utf8[i + 2]);
				const uint8_t b3 = static_cast<uint8_t>(utf8[i + 3]);
				if ((b1 & 0xc0u) == 0x80u && (b2 & 0xc0u) == 0x80u && (b3 & 0xc0u) == 0x80u) {
					const uint32_t cand = (static_cast<uint32_t>(b0 & 0x07u) << 18) |
					                      (static_cast<uint32_t>(b1 & 0x3fu) << 12) |
					                      (static_cast<uint32_t>(b2 & 0x3fu) << 6) |
					                      static_cast<uint32_t>(b3 & 0x3fu);
					if (cand >= 0x10000u && cand <= 0x10ffffu) {
						cp = cand;
						advance = 4;
					}
				}
			}
		}

		const int mac = (cp == 0xfffdu) ? -1 : unicode_to_macroman_byte(cp);
		out.push_back(mac >= 0 ? static_cast<uint8_t>(mac) : static_cast<uint8_t>('?'));
		i += advance;
	}
	return out;
}

// Host-side SDL3 clipboard state shared between production clip_sdl3.cpp and
// offline unit tests. Manages ZeroScrap/PutScrap guest->host export and
// GetScrap staged-import replay (#3741) without calling guest code.
struct ClipboardState {
	bool enabled = false;
	bool should_clear = false;
	bool has_snapshot = false;
	std::string last_host_utf8;
	bool has_cycle_export = false;
	std::string cycle_exported_utf8;
	std::map<uint32_t, std::vector<uint8_t>> mac_scrap;

	clip_import::Queue import_queue;
	std::string pending_host_utf8;
	bool import_pending = false;
	bool import_active = false;
	clip_import::Owner import_owner{};
	unsigned long import_text_bytes = 0;
	unsigned long import_utxt_bytes = 0;

	void init(bool sharing_enabled)
	{
		enabled = sharing_enabled;
		should_clear = false;
		has_snapshot = false;
		last_host_utf8.clear();
		has_cycle_export = false;
		cycle_exported_utf8.clear();
		mac_scrap.clear();
		import_queue.clear();
		pending_host_utf8.clear();
		import_pending = false;
		import_active = false;
		import_owner = clip_import::Owner{0, 0, 0};
		import_text_bytes = 0;
		import_utxt_bytes = 0;
	}

	void zero_scrap()
	{
		if (!enabled)
			return;
		should_clear = true;
		has_cycle_export = false;
		cycle_exported_utf8.clear();
	}

	// Returns true and populates out_export_utf8 when the host clipboard should
	// be updated. Deduplicates identical resolved text within one ZeroScrap cycle
	// and prefers lossless 'utxt'/'ut16' over lossy 'TEXT'.
	bool put_scrap(uint32_t type, const void *scrap, int32_t length, std::string &out_export_utf8)
	{
		if (!enabled)
			return false;
		if (import_queue.consume_put(type, length))
			return false;
		if (!scrap || length <= 0)
			return false;

		if (should_clear) {
			mac_scrap.clear();
			should_clear = false;
		}

		const uint8_t *bytes = static_cast<const uint8_t *>(scrap);
		mac_scrap[type].assign(bytes, bytes + static_cast<size_t>(length));

		auto utxt_it = mac_scrap.find(kTypeUtxt);
		if (utxt_it == mac_scrap.end())
			utxt_it = mac_scrap.find(kTypeUt16);
		const auto text_it = mac_scrap.find(kTypeText);

		const bool has_utxt = (utxt_it != mac_scrap.end() && utxt_it->second.size() >= 2);
		const std::string utxt_utf8 = has_utxt
			? utxt_be_to_utf8_normalized(utxt_it->second.data(), utxt_it->second.size())
			: std::string();

		const bool has_text = (text_it != mac_scrap.end());
		const std::string text_utf8 = has_text
			? macroman_to_utf8(text_it->second.data(), text_it->second.size())
			: std::string();

		const clip_utxt::ClipTextSource choice = clip_utxt::choose_clip_text_source(
			has_utxt, utxt_utf8, has_text, text_utf8, false);
		std::string resolved;
		if (choice == clip_utxt::ClipTextSource::Utxt)
			resolved = utxt_utf8;
		else if (choice == clip_utxt::ClipTextSource::TextAndStyl)
			resolved = text_utf8;
		else
			return false;

		if (has_cycle_export && resolved == cycle_exported_utf8)
			return false;

		has_cycle_export = true;
		cycle_exported_utf8 = resolved;
		has_snapshot = true;
		last_host_utf8 = resolved;
		out_export_utf8 = resolved;
		return true;
	}

	struct StageInfo {
		bool nested_refused = false;
		bool stale_reset = false;
		bool prev_active = false;
		size_t prev_staged = 0;
	};

	template <typename ReadHostFn>
	bool stage(uint32_t guest_a5, uint32_t guest_sp, uint32_t guest_ticks,
	           ReadHostFn read_host_fn, StageInfo *info = nullptr)
	{
		if (info)
			*info = StageInfo();
		if (!enabled)
			return false;

		const clip_import::Owner now{guest_a5, guest_sp, guest_ticks};
		switch (clip_import::stage_verdict(import_active || import_pending, import_owner, now)) {
		case clip_import::StageVerdict::nested:
			if (info)
				info->nested_refused = true;
			return false;
		case clip_import::StageVerdict::stale:
			if (info) {
				info->stale_reset = true;
				info->prev_active = import_active;
				info->prev_staged = import_queue.size();
			}
			import_active = false;
			import_pending = false;
			import_queue.clear();
			break;
		case clip_import::StageVerdict::start:
			break;
		}

		std::string host_utf8;
		if (!read_host_fn(host_utf8))
			return false;

		if (!has_snapshot && host_utf8.empty()) {
			has_snapshot = true;
			last_host_utf8.clear();
			return false;
		}
		if (has_snapshot && host_utf8 == last_host_utf8)
			return false;

		pending_host_utf8 = host_utf8;
		import_pending = true;
		import_owner = now;
		return true;
	}

	uint32_t convert()
	{
		if (!enabled || !import_pending)
			return 0;
		import_pending = false;
		import_active = true;
		import_queue.clear();
		import_text_bytes = 0;
		import_utxt_bytes = 0;
		mac_scrap.clear();

		if (!pending_host_utf8.empty()) {
			const std::vector<uint8_t> text_bytes = utf8_to_macroman(pending_host_utf8);
			if (!text_bytes.empty() &&
			    import_queue.add(kTypeText, text_bytes.data(), text_bytes.size())) {
				import_text_bytes = static_cast<unsigned long>(text_bytes.size());
			}
			const std::vector<uint8_t> utxt_bytes = utf8_to_utxt_be_normalized(pending_host_utf8);
			if (!utxt_bytes.empty() &&
			    import_queue.add(kTypeUtxt, utxt_bytes.data(), utxt_bytes.size())) {
				import_utxt_bytes = static_cast<unsigned long>(utxt_bytes.size());
			}
		}

		// Record snapshot now so a failed or re-entered replay does not loop forever.
		last_host_utf8 = pending_host_utf8;
		has_snapshot = true;
		return static_cast<uint32_t>(import_queue.size());
	}

	uint32_t next_length() const
	{
		return import_active ? import_queue.next_length() : 0;
	}

	const uint8_t *current(uint32_t *type, uint32_t *length) const
	{
		const clip_import::Item *it = import_active ? import_queue.current() : nullptr;
		*type = it ? it->type : 0;
		*length = it ? static_cast<uint32_t>(it->bytes.size()) : 0;
		return it ? &it->bytes[0] : nullptr;
	}

	void filled(bool copied, bool allocated)
	{
		if (!import_active)
			return;
		const clip_import::Item *it = import_queue.current();
		if (copied && it)
			mac_scrap[it->type] = it->bytes;
		import_queue.filled(copied, allocated);
	}

	void put_result(int32_t err)
	{
		if (import_active)
			import_queue.put_result(err);
	}

	bool finish(clip_import::Stats &out_stats, size_t &out_staged,
	            unsigned long &out_text_bytes, unsigned long &out_utxt_bytes)
	{
		if (!import_active)
			return false;
		import_active = false;
		out_stats = import_queue.stats();
		out_staged = import_queue.size();
		out_text_bytes = import_text_bytes;
		out_utxt_bytes = import_utxt_bytes;
		import_queue.clear();
		return true;
	}
};

} // namespace clip_sdl3

#endif // CLIP_SDL3_CODEC_H
