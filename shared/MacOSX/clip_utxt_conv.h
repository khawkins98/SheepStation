/*
 *	clip_utxt_conv.h - Pure C++ UTF-8 <-> UTF-16BE ('utxt') clipboard helpers
 *
 *	This program is free software; you can redistribute it and/or modify
 *	it under the terms of the GNU General Public License as published by
 *	the Free Software Foundation; either version 2 of the License, or
 *	(at your option) any later version.
 *
 *	This program is distributed in the hope that it will be useful,
 *	but WITHOUT ANY WARRANTY; without even the implied warranty of
 *	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *	GNU General Public License for more details.
 *
 *	You should have received a copy of the GNU General Public License
 *	along with this program; if not, write to the Free Software
 *	Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef CLIP_UTXT_CONV_H
#define CLIP_UTXT_CONV_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace clip_utxt {

enum class ClipTextSource {
	None,
	TextAndStyl,
	Utxt
};

inline void append_be16(std::vector<uint8_t> &out, uint16_t v)
{
	out.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
	out.push_back(static_cast<uint8_t>(v & 0xffu));
}

inline void append_utf8_cp(std::string &out, uint32_t cp)
{
	if (cp <= 0x7fu) {
		out.push_back(static_cast<char>(cp));
	} else if (cp <= 0x7ffu) {
		out.push_back(static_cast<char>(0xc0u | (cp >> 6)));
		out.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
	} else if (cp <= 0xffffu) {
		out.push_back(static_cast<char>(0xe0u | (cp >> 12)));
		out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3fu)));
		out.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
	} else if (cp <= 0x10ffffu) {
		out.push_back(static_cast<char>(0xf0u | (cp >> 18)));
		out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3fu)));
		out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3fu)));
		out.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
	} else {
		// U+FFFD replacement
		out.push_back(static_cast<char>(0xef));
		out.push_back(static_cast<char>(0xbf));
		out.push_back(static_cast<char>(0xbd));
	}
}

// Convert UTF-8 host text to big-endian UTF-16 ('utxt') WITHOUT a BOM,
// normalizing host '\n' line endings to Classic Mac '\r'.
inline std::vector<uint8_t> utf8_to_utxt_be(const std::string &utf8)
{
	std::vector<uint8_t> out;
	out.reserve(utf8.size() * 2);

	const size_t n = utf8.size();
	size_t i = 0;
	while (i < n) {
		const uint8_t b0 = static_cast<uint8_t>(utf8[i]);
		uint32_t cp = 0xfffdu;
		size_t advance = 1;

		if (b0 < 0x80u) {
			cp = (b0 == '\n') ? '\r' : b0;
		} else if ((b0 & 0xe0u) == 0xc0u) {
			if (b0 >= 0xc2u && i + 1 < n) {
				const uint8_t b1 = static_cast<uint8_t>(utf8[i + 1]);
				if ((b1 & 0xc0u) == 0x80u) {
					cp = ((uint32_t)(b0 & 0x1fu) << 6) | (uint32_t)(b1 & 0x3fu);
					advance = 2;
				}
			}
		} else if ((b0 & 0xf0u) == 0xe0u) {
			if (i + 2 < n) {
				const uint8_t b1 = static_cast<uint8_t>(utf8[i + 1]);
				const uint8_t b2 = static_cast<uint8_t>(utf8[i + 2]);
				if ((b1 & 0xc0u) == 0x80u && (b2 & 0xc0u) == 0x80u) {
					const uint32_t cand = ((uint32_t)(b0 & 0x0fu) << 12) |
					                      ((uint32_t)(b1 & 0x3fu) << 6) |
					                      (uint32_t)(b2 & 0x3fu);
					// Reject overlong encodings and UTF-16 surrogates.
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
					const uint32_t cand = ((uint32_t)(b0 & 0x07u) << 18) |
					                      ((uint32_t)(b1 & 0x3fu) << 12) |
					                      ((uint32_t)(b2 & 0x3fu) << 6) |
					                      (uint32_t)(b3 & 0x3fu);
					if (cand >= 0x10000u && cand <= 0x10ffffu) {
						cp = cand;
						advance = 4;
					}
				}
			}
		}

		if (cp <= 0xffffu) {
			append_be16(out, static_cast<uint16_t>(cp));
		} else {
			const uint32_t adj = cp - 0x10000u;
			append_be16(out, static_cast<uint16_t>(0xd800u | (adj >> 10)));
			append_be16(out, static_cast<uint16_t>(0xdc00u | (adj & 0x3ffu)));
		}
		i += advance;
	}

	return out;
}

// Convert big-endian UTF-16 ('utxt'/'ut16') bytes to UTF-8, dropping any
// trailing odd byte, stripping an optional leading BE BOM (0xFEFF), replacing
// unpaired surrogates with U+FFFD, and normalizing Classic Mac '\r' to '\n'.
inline std::string utxt_be_to_utf8(const uint8_t *data, size_t len)
{
	if (!data || len < 2)
		return std::string();

	const size_t usable_len = len & ~size_t(1);
	size_t i = 0;

	const uint16_t first = (static_cast<uint16_t>(data[0]) << 8) |
	                       static_cast<uint16_t>(data[1]);
	if (first == 0xfeffu)
		i = 2;

	std::string out;
	out.reserve(usable_len);

	while (i < usable_len) {
		const uint16_t cu = (static_cast<uint16_t>(data[i]) << 8) |
		                    static_cast<uint16_t>(data[i + 1]);
		if (cu >= 0xd800u && cu <= 0xdbffu) {
			if (i + 2 < usable_len) {
				const uint16_t lo = (static_cast<uint16_t>(data[i + 2]) << 8) |
				                    static_cast<uint16_t>(data[i + 3]);
				if (lo >= 0xdc00u && lo <= 0xdfffu) {
					const uint32_t cp = 0x10000u +
					    ((static_cast<uint32_t>(cu - 0xd800u) << 10) |
					     static_cast<uint32_t>(lo - 0xdc00u));
					append_utf8_cp(out, cp);
					i += 4;
					continue;
				}
			}
			// Unpaired high surrogate
			append_utf8_cp(out, 0xfffdu);
			i += 2;
		} else if (cu >= 0xdc00u && cu <= 0xdfffu) {
			// Unpaired low surrogate
			append_utf8_cp(out, 0xfffdu);
			i += 2;
		} else {
			append_utf8_cp(out, (cu == '\r') ? '\n' : cu);
			i += 2;
		}
	}

	return out;
}

// Choose between decoded 'utxt'/'ut16' (UTF-8, \r->\n normalized) and decoded
// 'TEXT' (UTF-8, \r->\n normalized) when 'styl' may also be present.
//
// Why: Classic Mac 'styl' byte offsets index MacRoman 'TEXT' bytes, never
// UTF-16 code units. Preserve RTF styling via 'TEXT'+'styl' only when 'TEXT'
// and 'styl' exist and 'utxt' decodes to the exact same Unicode string as
// 'TEXT'. Otherwise prefer lossless 'utxt' so non-MacRoman characters are not
// lost to '?' fallback or sliced with MacRoman byte offsets.
inline ClipTextSource choose_clip_text_source(
	bool has_utxt, const std::string &utxt_utf8,
	bool has_text, const std::string &text_utf8,
	bool has_styl)
{
	if (has_utxt && !utxt_utf8.empty()) {
		if (has_text && has_styl && utxt_utf8 == text_utf8)
			return ClipTextSource::TextAndStyl;
		return ClipTextSource::Utxt;
	}
	if (has_text)
		return ClipTextSource::TextAndStyl;
	return ClipTextSource::None;
}

} // namespace clip_utxt

#endif // CLIP_UTXT_CONV_H
