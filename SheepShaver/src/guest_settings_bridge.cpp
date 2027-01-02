/*
 * guest_settings_bridge.cpp — In-guest SheepStation Settings bridge (Issue #35).
 */
#include "guest_settings_bridge.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <stdio.h>
#include <string>
#include <string.h>
#include <time.h>

namespace {

static const char kPrefix[] = "[SHEEPSTATION-SETTINGS]";
static constexpr size_t kPrefixLen = sizeof(kPrefix) - 1;

static const char *const kAllowedSections[] = {
	"general",
	"display",
	"input",
	"network",
	"sound",
	"shared-folder",
	"memory",
	"system-disk",
	"work-disk",
	"optical",
};

static const char *const kAllowedToggles[] = {
	"audio_mute",
	"resolution_lock",
	"printer_open_preview",
};

/* Exact Apple MacRoman 0x80..0xFF -> Unicode codepoint table. */
static const uint16_t kMacRomanToUnicode[128] = {
	0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1,
	0x00E0, 0x00E2, 0x00E4, 0x00E3, 0x00E5, 0x00E7, 0x00E9, 0x00E8,
	0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3,
	0x00F2, 0x00F4, 0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC,
	0x2020, 0x00B0, 0x00A2, 0x00A3, 0x00A7, 0x2022, 0x00B6, 0x00DF,
	0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8,
	0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5, 0x2202, 0x2211,
	0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6, 0x00F8,
	0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB,
	0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153,
	0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA,
	0x00FF, 0x0178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02,
	0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1,
	0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC, 0x00D3, 0x00D4,
	0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC,
	0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7,
};

static constexpr uint32_t kEngineLiveMask =
	NS_GS_FLAG_RESOLUTION_LOCKED |
	NS_GS_FLAG_HOST_AUDIO_MUTED |
	NS_GS_FLAG_MOUSE_GRABBED |
	NS_GS_FLAG_FULLSCREEN;

std::atomic<bool> s_snapshot_valid{false};
std::atomic<uint32_t> s_snapshot_d0{0};
std::atomic<uint32_t> s_snapshot_d1{0};
std::atomic<uint32_t> s_snapshot_d3_extra{0};
/* High 16 bits = engine-owned live mask, low 16 bits = live bits. Packed in a
 * single atomic word so read_status never observes a torn mask/bits update. */
std::atomic<uint32_t> s_live_state{0};
std::atomic<uint32_t> s_generation{1};
std::atomic<bool> s_machine_capability_enhanced{false};

struct TzTestOverride {
	bool enabled = false;
	int32_t gmt_offset_sec = 0;
	int is_dst = 0;
	int valid = 0;
	char tz_name[64] = "";
};

std::mutex s_tz_test_mutex;
TzTestOverride s_tz_test_override;

std::mutex s_name_mutex;
char s_vm_name_macroman[NS_GS_NAME_MAX_LEN + 1] = "";
size_t s_vm_name_len = 0;
std::atomic<uint32_t> s_name_gen{1};

struct RateLimitState {
	bool has_last_open = false;
	int64_t last_open_ms = 0;
	bool has_toggle_clock = false;
	int64_t last_toggle_refill_ms = 0;
	int toggle_tokens = NS_GS_TOGGLE_BUCKET_CAP;
};

std::mutex s_rate_mutex;
RateLimitState s_rate_state;

uint32_t sanitize_details(uint32_t d1) {
	uint32_t low8 = d1 & 0x000000ffu;
	/* mousegrabscale encoded as integer percent / 5 (range 5..80 -> 25%..400%, 0 = default 150%). */
	uint32_t scale5 = (d1 >> 8) & 0xffu;
	if (scale5 > 80u)
		scale5 = 80u;
	uint32_t ram = (d1 >> 16) & 0xffffu;
	if (ram > 2048u)
		ram = 2048u;
	return low8 | (scale5 << 8) | (ram << 16);
}

uint32_t ram_bit_for_mb(int mb) {
	switch (mb) {
	case 64:  return NS_GS_RAM_BIT_64;
	case 128: return NS_GS_RAM_BIT_128;
	case 256: return NS_GS_RAM_BIT_256;
	case 512: return NS_GS_RAM_BIT_512;
	default:  return 0u;
	}
}

const char *ram_str_for_mb(int mb) {
	switch (mb) {
	case 64:  return "64";
	case 128: return "128";
	case 256: return "256";
	case 512: return "512";
	default:  return nullptr;
	}
}

const char *match_exact(const char *buf, size_t len, const char *const *table, size_t count) {
	for (size_t i = 0; i < count; ++i) {
		const size_t entry_len = strlen(table[i]);
		if (len == entry_len && memcmp(buf, table[i], entry_len) == 0)
			return table[i];
	}
	return nullptr;
}

void append_utf8(std::string &out, uint32_t cp) {
	if (cp <= 0x7fu) {
		out.push_back(static_cast<char>(cp));
	} else if (cp <= 0x7ffu) {
		out.push_back(static_cast<char>(0xc0u | (cp >> 6)));
		out.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
	} else {
		out.push_back(static_cast<char>(0xe0u | (cp >> 12)));
		out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3fu)));
		out.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
	}
}

uint8_t unicode_to_macroman(uint32_t cp) {
	if (cp >= 0x20u && cp <= 0x7eu)
		return static_cast<uint8_t>(cp);
	for (unsigned i = 0; i < 128u; ++i) {
		if (kMacRomanToUnicode[i] == cp)
			return static_cast<uint8_t>(0x80u + i);
	}
	return static_cast<uint8_t>('?');
}

size_t utf8_to_macroman(const char *utf8, char *dst, size_t dst_cap) {
	if (!utf8 || !dst || dst_cap == 0)
		return 0;
	const unsigned char *p = reinterpret_cast<const unsigned char *>(utf8);
	size_t out_len = 0;
	while (*p && out_len + 1 < dst_cap) {
		uint32_t cp = 0;
		if (p[0] < 0x80u) {
			cp = p[0];
			p += 1;
		} else if ((p[0] & 0xe0u) == 0xc0u && (p[1] & 0xc0u) == 0x80u) {
			cp = ((uint32_t)(p[0] & 0x1fu) << 6) | (uint32_t)(p[1] & 0x3fu);
			p += 2;
			if (cp < 0x80u)
				continue; /* reject overlong 2-byte UTF-8 */
		} else if ((p[0] & 0xf0u) == 0xe0u &&
		           (p[1] & 0xc0u) == 0x80u &&
		           (p[2] & 0xc0u) == 0x80u) {
			cp = ((uint32_t)(p[0] & 0x0fu) << 12) |
			     ((uint32_t)(p[1] & 0x3fu) << 6) |
			     (uint32_t)(p[2] & 0x3fu);
			p += 3;
			if (cp < 0x800u || (cp >= 0xd800u && cp <= 0xdfffu))
				continue; /* reject overlong 3-byte UTF-8 and surrogates */
		} else if ((p[0] & 0xf8u) == 0xf0u &&
		           (p[1] & 0xc0u) == 0x80u &&
		           (p[2] & 0xc0u) == 0x80u &&
		           (p[3] & 0xc0u) == 0x80u) {
			cp = ((uint32_t)(p[0] & 0x07u) << 18) |
			     ((uint32_t)(p[1] & 0x3fu) << 12) |
			     ((uint32_t)(p[2] & 0x3fu) << 6) |
			     (uint32_t)(p[3] & 0x3fu);
			p += 4;
			if (cp < 0x10000u || cp > 0x10ffffu)
				continue; /* reject overlong 4-byte UTF-8 and out-of-range */
		} else {
			p += 1;
			continue;
		}
		if (cp < 0x20u || cp == 0x7fu)
			continue;
		dst[out_len++] = static_cast<char>(unicode_to_macroman(cp));
	}
	dst[out_len] = '\0';
	return out_len;
}

bool parse_strict_uint_range(const char *val, size_t len, unsigned long max_val, unsigned long *out) {
	if (!val || len == 0 || len > 5)
		return false;
	if (len > 1 && val[0] == '0')
		return false;
	unsigned long acc = 0;
	for (size_t i = 0; i < len; ++i) {
		if (val[i] < '0' || val[i] > '9')
			return false;
		acc = acc * 10ul + static_cast<unsigned long>(val[i] - '0');
		if (acc > max_val)
			return false;
	}
	*out = acc;
	return true;
}

/*
 * Parse "disc=<ver> cert=<0|1> tz=<0|1>" in bounded space without allocations.
 * Design precedent: `utmapp/UTM` (SPICE vdagent capability/version handshake),
 * `insidegui/VirtualBuddy` (`GuestAdditionsDiskImage.swift`), `mihaip/infinite-mac`.
 * Rejects unknown keys, duplicate keys, missing keys, leading zeros, or bad ranges
 * so malformed guest strings are consumed cleanly without touching guest RAM.
 */
bool parse_guest_tools_installed_args(const char *args, size_t args_len, char *canonical_out, size_t canonical_cap) {
	if (!args || args_len == 0 || !canonical_out || canonical_cap == 0)
		return false;
	if (args[0] == ' ' || args[args_len - 1] == ' ')
		return false;

	bool seen_disc = false, seen_cert = false, seen_tz = false;
	unsigned long disc = 0;
	int cert = 0, tz = 0;

	size_t i = 0;
	while (i < args_len) {
		size_t tok_start = i;
		while (i < args_len && args[i] != ' ') {
			const unsigned char ch = static_cast<unsigned char>(args[i]);
			if (ch < 0x20u || ch == 0x7fu)
				return false;
			++i;
		}
		const size_t tok_len = i - tok_start;
		if (tok_len == 0)
			return false;

		const char *tok = args + tok_start;
		const char *eq = static_cast<const char *>(memchr(tok, '=', tok_len));
		if (!eq)
			return false;
		const size_t key_len = static_cast<size_t>(eq - tok);
		const char *val = eq + 1;
		const size_t val_len = tok_len - key_len - 1;
		if (key_len == 0 || val_len == 0)
			return false;

		if (key_len == 4 && memcmp(tok, "disc", 4) == 0) {
			if (seen_disc || !parse_strict_uint_range(val, val_len, NS_GS_GUEST_TOOLS_MAX_DISC_VER, &disc))
				return false;
			seen_disc = true;
		} else if (key_len == 4 && memcmp(tok, "cert", 4) == 0) {
			if (seen_cert || val_len != 1 || (val[0] != '0' && val[0] != '1'))
				return false;
			cert = (val[0] == '1') ? 1 : 0;
			seen_cert = true;
		} else if (key_len == 2 && memcmp(tok, "tz", 2) == 0) {
			if (seen_tz || val_len != 1 || (val[0] != '0' && val[0] != '1'))
				return false;
			tz = (val[0] == '1') ? 1 : 0;
			seen_tz = true;
		} else {
			return false;
		}

		if (i < args_len) {
			/* Single space separator only; consecutive spaces would leave empty tok_len above. */
			++i;
		}
	}

	if (!seen_disc || !seen_cert || !seen_tz || (disc == 0 && cert == 0 && tz == 0))
		return false;

	const int written = snprintf(canonical_out, canonical_cap, "disc=%lu cert=%d tz=%d", disc, cert, tz);
	return written > 0 && static_cast<size_t>(written) < canonical_cap;
}

size_t sanitize_tzname(const char *raw, char out[NS_GS_TZNAME_MAX_LEN + 1]) {
	char filtered[NS_GS_TZNAME_MAX_LEN + 1];
	size_t flen = 0;
	if (raw) {
		for (const unsigned char *p = reinterpret_cast<const unsigned char *>(raw); *p; ++p) {
			if (*p >= 0x20u && *p <= 0x7eu) {
				if (flen < NS_GS_TZNAME_MAX_LEN)
					filtered[flen++] = static_cast<char>(*p);
			}
		}
	}
	size_t start = 0;
	while (start < flen && filtered[start] == ' ')
		++start;
	size_t end = flen;
	while (end > start && filtered[end - 1] == ' ')
		--end;
	size_t out_len = end - start;
	if (out_len == 0) {
		memcpy(out, "UTC", 4);
		return 3u;
	}
	if (out_len > NS_GS_TZNAME_MAX_LEN)
		out_len = NS_GS_TZNAME_MAX_LEN;
	memcpy(out, filtered + start, out_len);
	out[out_len] = '\0';
	return out_len;
}

void read_live_or_override_timezone(int32_t *out_offset,
                                    int *out_dst,
                                    char out_name[NS_GS_TZNAME_MAX_LEN + 1],
                                    int *out_valid) {
	{
		std::lock_guard<std::mutex> lock(s_tz_test_mutex);
		if (s_tz_test_override.enabled) {
			*out_offset = s_tz_test_override.gmt_offset_sec;
			*out_dst = s_tz_test_override.is_dst ? 1 : 0;
			*out_valid = s_tz_test_override.valid ? 1 : 0;
			sanitize_tzname(s_tz_test_override.tz_name, out_name);
			return;
		}
	}
	tzset();
	const time_t now = time(nullptr);
	struct tm tm_local;
	memset(&tm_local, 0, sizeof(tm_local));
	if (now == static_cast<time_t>(-1) || localtime_r(&now, &tm_local) == nullptr) {
		*out_offset = 0;
		*out_dst = 0;
		*out_valid = 0;
		sanitize_tzname(nullptr, out_name);
		return;
	}
	const long gmtoff = tm_local.tm_gmtoff;
	const int is_dst = (tm_local.tm_isdst > 0) ? 1 : 0;
	const bool in_range = (gmtoff >= -NS_GS_TZ_MAX_GMT_OFFSET_SEC &&
	                       gmtoff <= NS_GS_TZ_MAX_GMT_OFFSET_SEC);
	*out_offset = in_range ? static_cast<int32_t>(gmtoff) : 0;
	*out_dst = is_dst;
	*out_valid = in_range ? 1 : 0;
	const char *zone = tm_local.tm_zone;
	if (!zone || !*zone)
		zone = tzname[is_dst ? 1 : 0];
	sanitize_tzname(zone, out_name);
}

} // namespace

int ns_guest_settings_parse_request(const char *str, size_t len, NsGuestSettingsRequest *out) {
	if (!out)
		return 0;
	out->kind = NS_GS_REQ_NOT_OURS;
	out->target = nullptr;
	out->value = -1;
	out->text[0] = '\0';

	if (!str || len < kPrefixLen || memcmp(str, kPrefix, kPrefixLen) != 0)
		return 0;

	/* Reject embedded NUL bytes anywhere in the payload. */
	for (size_t i = kPrefixLen; i < len; ++i) {
		if (str[i] == '\0') {
			out->kind = NS_GS_REQ_REJECTED;
			return 1;
		}
	}

	const char *body = str + kPrefixLen;
	const size_t body_len = len - kPrefixLen;

	if (body_len == 6 && memcmp(body, "status", 6) == 0) {
		out->kind = NS_GS_REQ_STATUS;
		return 1;
	}

	if (body_len == 10 && memcmp(body, "capability", 10) == 0) {
		out->kind = NS_GS_REQ_CAPABILITY;
		return 1;
	}

	if (body_len == 8 && memcmp(body, "timezone", 8) == 0) {
		out->kind = NS_GS_REQ_TIMEZONE;
		return 1;
	}

	if (body_len == 8 && memcmp(body, "tzname:", 7) == 0 &&
	    body[7] >= '0' && body[7] < static_cast<char>('0' + NS_GS_TZNAME_MAX_CHUNKS)) {
		out->kind = NS_GS_REQ_TZNAME;
		out->value = body[7] - '0';
		return 1;
	}

	if (body_len == 6 && memcmp(body, "name:", 5) == 0 &&
	    body[5] >= '0' && body[5] < static_cast<char>('0' + NS_GS_NAME_MAX_CHUNKS)) {
		out->kind = NS_GS_REQ_READ_NAME;
		out->value = body[5] - '0';
		return 1;
	}

	if (body_len > 5 && memcmp(body, "open:", 5) == 0) {
		const char *section = match_exact(
			body + 5, body_len - 5, kAllowedSections,
			sizeof(kAllowedSections) / sizeof(kAllowedSections[0]));
		if (section) {
			out->kind = NS_GS_REQ_OPEN_SECTION;
			out->target = section;
			return 1;
		}
		out->kind = NS_GS_REQ_REJECTED;
		return 1;
	}

	if (body_len > 9 && memcmp(body, "toggle:", 7) == 0) {
		const char *rest = body + 7;
		const size_t rest_len = body_len - 7;
		/* Format must be "<key>:<0|1>" — last two chars must be ":0" or ":1". */
		if (rest_len >= 3 && rest[rest_len - 2] == ':' &&
		    (rest[rest_len - 1] == '0' || rest[rest_len - 1] == '1')) {
			const char *key = match_exact(
				rest, rest_len - 2, kAllowedToggles,
				sizeof(kAllowedToggles) / sizeof(kAllowedToggles[0]));
			if (key) {
				out->kind = NS_GS_REQ_SET_TOGGLE;
				out->target = key;
				out->value = (rest[rest_len - 1] == '1') ? 1 : 0;
				return 1;
			}
		}
		out->kind = NS_GS_REQ_REJECTED;
		return 1;
	}

	if (body_len > 4 && memcmp(body, "ram:", 4) == 0) {
		const char *rest = body + 4;
		const size_t rest_len = body_len - 4;
		int mb = 0;
		if (rest_len == 2 && memcmp(rest, "64", 2) == 0) mb = 64;
		else if (rest_len == 3 && memcmp(rest, "128", 3) == 0) mb = 128;
		else if (rest_len == 3 && memcmp(rest, "256", 3) == 0) mb = 256;
		else if (rest_len == 3 && memcmp(rest, "512", 3) == 0) mb = 512;
		if (mb != 0) {
			out->kind = NS_GS_REQ_SET_RAM_MB;
			out->target = "ramsize";
			out->value = mb;
			return 1;
		}
		out->kind = NS_GS_REQ_REJECTED;
		return 1;
	}

	if (body_len > 7 && memcmp(body, "rename:", 7) == 0) {
		const unsigned char *raw = reinterpret_cast<const unsigned char *>(body + 7);
		size_t start = 0;
		size_t end = body_len - 7;
		/* Trim ASCII space (0x20) and MacRoman NBSP (0xCA -> U+00A0) to match Rust str::trim(). */
		while (start < end && (raw[start] == ' ' || raw[start] == 0xcau))
			++start;
		while (end > start && (raw[end - 1] == ' ' || raw[end - 1] == 0xcau))
			--end;
		const size_t trimmed_len = end - start;
		if (trimmed_len == 0 || trimmed_len > NS_GS_NAME_MAX_LEN) {
			out->kind = NS_GS_REQ_REJECTED;
			return 1;
		}
		std::string utf8;
		utf8.reserve(trimmed_len * 2);
		for (size_t i = start; i < end; ++i) {
			const unsigned char ch = raw[i];
			if (ch < 0x20u || ch == 0x7fu) {
				out->kind = NS_GS_REQ_REJECTED;
				return 1;
			}
			if (ch < 0x80u)
				utf8.push_back(static_cast<char>(ch));
			else
				append_utf8(utf8, kMacRomanToUnicode[ch - 0x80u]);
		}
		if (utf8.size() >= sizeof(out->text)) {
			out->kind = NS_GS_REQ_REJECTED;
			return 1;
		}
		memcpy(out->text, utf8.data(), utf8.size() + 1);
		out->kind = NS_GS_REQ_SET_VM_NAME;
		out->target = "name";
		return 1;
	}

	if (body_len >= 22 && memcmp(body, "guest-tools-installed ", 22) == 0) {
		if (len <= NS_GS_GUEST_TOOLS_MAX_PAYLOAD_LEN &&
		    parse_guest_tools_installed_args(body + 22, body_len - 22, out->text, sizeof(out->text))) {
			out->kind = NS_GS_REQ_GUEST_TOOLS_INSTALLED;
			out->target = "guest_tools";
			return 1;
		}
		out->kind = NS_GS_REQ_REJECTED;
		return 1;
	}

	out->kind = NS_GS_REQ_REJECTED;
	return 1;
}

void ns_guest_settings_set_snapshot(uint32_t d0_flags, uint32_t d1_details, uint32_t d3_extra) {
	const uint32_t clean_d0 = NS_GS_HEADER | (d0_flags & 0x0000ffffu);
	const uint32_t clean_d1 = sanitize_details(d1_details);
	const uint32_t clean_extra = d3_extra & NS_GS_RAM_MASK_ALL;
	const uint32_t prev_d0 = s_snapshot_d0.exchange(clean_d0, std::memory_order_acq_rel);
	const uint32_t prev_d1 = s_snapshot_d1.exchange(clean_d1, std::memory_order_acq_rel);
	const uint32_t prev_extra = s_snapshot_d3_extra.exchange(clean_extra, std::memory_order_acq_rel);
	const bool was_valid = s_snapshot_valid.exchange(true, std::memory_order_acq_rel);
	/* Engine-owned live flags (audio_mute, resolution_lock, mouse_grabbed, fullscreen)
	 * live in s_live_state and are updated directly by SDL3/RPC handlers so Tauri
	 * snapshots never clobber live engine state back to a stale value. */
	if (!was_valid || prev_d0 != clean_d0 || prev_d1 != clean_d1 || prev_extra != clean_extra)
		s_generation.fetch_add(1u, std::memory_order_acq_rel);
}

void ns_guest_settings_set_vm_name(const char *utf8_name) {
	char converted[NS_GS_NAME_MAX_LEN + 1];
	const size_t new_len = utf8_to_macroman(utf8_name ? utf8_name : "", converted, sizeof(converted));
	bool changed = false;
	{
		std::lock_guard<std::mutex> lock(s_name_mutex);
		if (new_len != s_vm_name_len || memcmp(converted, s_vm_name_macroman, new_len) != 0) {
			memcpy(s_vm_name_macroman, converted, new_len + 1);
			s_vm_name_len = new_len;
			changed = true;
		}
	}
	if (changed) {
		s_name_gen.fetch_add(1u, std::memory_order_acq_rel);
		s_generation.fetch_add(1u, std::memory_order_acq_rel);
	}
}

void ns_guest_settings_set_live_flag(uint32_t flag_bit, int enabled) {
	const uint32_t masked = flag_bit & kEngineLiveMask;
	if (!masked)
		return;
	uint32_t cur = s_live_state.load(std::memory_order_acquire);
	uint32_t next;
	do {
		const uint32_t cur_mask = (cur >> 16) & 0xffffu;
		const uint32_t cur_bits = cur & 0xffffu;
		const uint32_t next_mask = cur_mask | masked;
		const uint32_t next_bits = enabled ? (cur_bits | masked) : (cur_bits & ~masked);
		next = (next_mask << 16) | next_bits;
	} while (!s_live_state.compare_exchange_weak(cur, next, std::memory_order_acq_rel));
	if (cur != next)
		s_generation.fetch_add(1u, std::memory_order_acq_rel);
}

void ns_guest_settings_set_machine_capability_enhanced(int enhanced) {
	s_machine_capability_enhanced.store(enhanced != 0, std::memory_order_release);
}

void ns_guest_settings_reset_for_test(void) {
	s_snapshot_valid.store(false, std::memory_order_release);
	s_snapshot_d0.store(0u, std::memory_order_release);
	s_snapshot_d1.store(0u, std::memory_order_release);
	s_snapshot_d3_extra.store(0u, std::memory_order_release);
	s_live_state.store(0u, std::memory_order_release);
	s_generation.store(1u, std::memory_order_release);
	s_name_gen.store(1u, std::memory_order_release);
	s_machine_capability_enhanced.store(false, std::memory_order_release);
	{
		std::lock_guard<std::mutex> lock(s_tz_test_mutex);
		s_tz_test_override = TzTestOverride{};
	}
	{
		std::lock_guard<std::mutex> lock(s_name_mutex);
		s_vm_name_macroman[0] = '\0';
		s_vm_name_len = 0;
	}
	std::lock_guard<std::mutex> lock(s_rate_mutex);
	s_rate_state = RateLimitState{};
}

void ns_guest_settings_read_capability(uint32_t out_regs[4]) {
	if (!out_regs)
		return;
	const bool enhanced = s_machine_capability_enhanced.load(std::memory_order_acquire);
	out_regs[0] = NS_GS_CAP_HEADER | (enhanced ? (uint32_t)NS_GS_CAP_FLAG_ENHANCED : 0u);
	out_regs[1] = 0u;
	out_regs[2] = 0u;
	out_regs[3] = 0u;
}

void ns_guest_settings_encode_timezone(int32_t gmt_offset_sec,
                                       int is_dst,
                                       const char *tz_name,
                                       int valid,
                                       uint32_t out_regs[4]) {
	if (!out_regs)
		return;
	const bool offset_ok = (gmt_offset_sec >= -NS_GS_TZ_MAX_GMT_OFFSET_SEC &&
	                        gmt_offset_sec <= NS_GS_TZ_MAX_GMT_OFFSET_SEC);
	if (!valid || !offset_ok) {
		out_regs[0] = NS_GS_TZ_HEADER;
		out_regs[1] = 0u;
		out_regs[2] = 0u;
		out_regs[3] = 0u;
		return;
	}
	char clean_name[NS_GS_TZNAME_MAX_LEN + 1];
	const size_t name_len = sanitize_tzname(tz_name, clean_name);
	const uint32_t dst_bit = is_dst ? (uint32_t)NS_GS_TZ_FLAG_DST : 0u;
	out_regs[0] = NS_GS_TZ_HEADER |
	              NS_GS_TZ_FLAG_VALID |
	              dst_bit |
	              (static_cast<uint32_t>(name_len & 0xffu) << 8);
	out_regs[1] = static_cast<uint32_t>(gmt_offset_sec);
	out_regs[2] = is_dst ? 1u : 0u;
	out_regs[3] = 0u;
}

void ns_guest_settings_encode_tzname_chunk(const char *tz_name,
                                           unsigned chunk_index,
                                           uint32_t out_regs[4]) {
	if (!out_regs)
		return;
	out_regs[0] = 0u;
	out_regs[1] = 0u;
	out_regs[2] = 0u;
	out_regs[3] = 0u;
	if (chunk_index >= NS_GS_TZNAME_MAX_CHUNKS)
		return;

	char clean_name[NS_GS_TZNAME_MAX_LEN + 1];
	const size_t total_len = sanitize_tzname(tz_name, clean_name);
	uint8_t bytes[NS_GS_TZNAME_CHUNK_BYTES] = {0};
	size_t chunk_len = 0;
	const size_t offset = static_cast<size_t>(chunk_index) * NS_GS_TZNAME_CHUNK_BYTES;
	if (offset < total_len) {
		chunk_len = total_len - offset;
		if (chunk_len > NS_GS_TZNAME_CHUNK_BYTES)
			chunk_len = NS_GS_TZNAME_CHUNK_BYTES;
		memcpy(bytes, clean_name + offset, chunk_len);
	}

	out_regs[0] = NS_GS_TZNAME_HEADER |
	              (static_cast<uint32_t>(total_len & 0xffu) << 8) |
	              static_cast<uint32_t>(chunk_len & 0xffu);
	for (unsigned w = 0; w < 3u; ++w) {
		const unsigned base = w * 4u;
		out_regs[1u + w] =
			(static_cast<uint32_t>(bytes[base + 0u]) << 24) |
			(static_cast<uint32_t>(bytes[base + 1u]) << 16) |
			(static_cast<uint32_t>(bytes[base + 2u]) << 8) |
			static_cast<uint32_t>(bytes[base + 3u]);
	}
}

void ns_guest_settings_read_timezone(uint32_t out_regs[4]) {
	if (!out_regs)
		return;
	int32_t gmt_offset = 0;
	int is_dst = 0;
	int valid = 0;
	char tz_name[NS_GS_TZNAME_MAX_LEN + 1];
	read_live_or_override_timezone(&gmt_offset, &is_dst, tz_name, &valid);
	ns_guest_settings_encode_timezone(gmt_offset, is_dst, tz_name, valid, out_regs);
}

void ns_guest_settings_read_tzname_chunk(unsigned chunk_index, uint32_t out_regs[4]) {
	if (!out_regs)
		return;
	int32_t gmt_offset = 0;
	int is_dst = 0;
	int valid = 0;
	char tz_name[NS_GS_TZNAME_MAX_LEN + 1];
	read_live_or_override_timezone(&gmt_offset, &is_dst, tz_name, &valid);
	ns_guest_settings_encode_tzname_chunk(tz_name, chunk_index, out_regs);
}

void ns_guest_settings_set_tz_override_for_test(int enabled,
                                                int32_t gmt_offset_sec,
                                                int is_dst,
                                                const char *tz_name,
                                                int valid) {
	std::lock_guard<std::mutex> lock(s_tz_test_mutex);
	s_tz_test_override.enabled = (enabled != 0);
	s_tz_test_override.gmt_offset_sec = gmt_offset_sec;
	s_tz_test_override.is_dst = is_dst ? 1 : 0;
	s_tz_test_override.valid = valid ? 1 : 0;
	if (tz_name) {
		strncpy(s_tz_test_override.tz_name, tz_name, sizeof(s_tz_test_override.tz_name) - 1);
		s_tz_test_override.tz_name[sizeof(s_tz_test_override.tz_name) - 1] = '\0';
	} else {
		s_tz_test_override.tz_name[0] = '\0';
	}
}

void ns_guest_settings_read_status(int subscriber_connected,
                                   const NsGuestSettingsFallback *fallback,
                                   uint32_t out_regs[4]) {
	if (!out_regs)
		return;

	uint32_t d0 = NS_GS_HEADER;
	uint32_t d1 = 0u;
	uint32_t ram_mask = 0u;
	const bool has_snap = s_snapshot_valid.load(std::memory_order_acquire);

	if (has_snap) {
		d0 = s_snapshot_d0.load(std::memory_order_acquire);
		d1 = s_snapshot_d1.load(std::memory_order_acquire);
		ram_mask = s_snapshot_d3_extra.load(std::memory_order_acquire) & NS_GS_RAM_MASK_ALL;
	} else if (fallback) {
		d0 = NS_GS_HEADER | (fallback->d0_flags & 0x0000ffffu);
		d1 = sanitize_details(fallback->d1_details);
	}

	/* Overlay engine-observed live bits atomically (resolution lock, audio mute, mouse grab, fullscreen). */
	const uint32_t live_word = s_live_state.load(std::memory_order_acquire);
	const uint32_t live_mask = (live_word >> 16) & kEngineLiveMask;
	const uint32_t live_bits = live_word & live_mask;
	d0 = (d0 & ~live_mask) | live_bits;

	if (subscriber_connected && has_snap) {
		d0 |= NS_GS_FLAG_HOST_APP_CONNECTED | NS_GS_FLAG_CAN_OPEN_HOST_SETTINGS | NS_GS_FLAG_CAN_TOGGLE_AUDIO_MUTED;
		if (d0 & NS_GS_FLAG_DYNAMIC_RESIZE_ENABLED)
			d0 |= NS_GS_FLAG_CAN_TOGGLE_RES_LOCK;
		else
			d0 &= ~NS_GS_FLAG_CAN_TOGGLE_RES_LOCK;
		if (d0 & NS_GS_FLAG_PRINTER_EFFECTIVE)
			d0 |= NS_GS_FLAG_CAN_TOGGLE_OPEN_PREVIEW;
		else
			d0 &= ~NS_GS_FLAG_CAN_TOGGLE_OPEN_PREVIEW;
	} else {
		/* Without an active Tauri subscriber, disallow interactive host actions cleanly. */
		d0 &= ~(NS_GS_FLAG_HOST_APP_CONNECTED |
		        NS_GS_FLAG_CAN_TOGGLE_RES_LOCK |
		        NS_GS_FLAG_CAN_TOGGLE_OPEN_PREVIEW |
		        NS_GS_FLAG_CAN_TOGGLE_AUDIO_MUTED |
		        NS_GS_FLAG_CAN_OPEN_HOST_SETTINGS);
		ram_mask = 0u;
	}

	uint32_t running_ram = fallback ? fallback->running_ram_mb : ((sanitize_details(d1) >> 16) & 0xffffu);
	if (running_ram > 2048u)
		running_ram = 2048u;
	const uint32_t name_gen = s_name_gen.load(std::memory_order_acquire) & 0xffu;

	out_regs[0] = NS_GS_HEADER | (d0 & 0x0000ffffu);
	out_regs[1] = sanitize_details(d1);
	out_regs[2] = s_generation.load(std::memory_order_acquire);
	out_regs[3] = (running_ram & 0xffffu) | (ram_mask << 16) | (name_gen << 24);
}

void ns_guest_settings_read_name_chunk(unsigned chunk_index, uint32_t out_regs[4]) {
	if (!out_regs)
		return;
	out_regs[0] = 0u;
	out_regs[1] = 0u;
	out_regs[2] = 0u;
	out_regs[3] = 0u;
	if (chunk_index >= NS_GS_NAME_MAX_CHUNKS)
		return;

	uint8_t bytes[NS_GS_NAME_CHUNK_BYTES] = {0};
	size_t total_len = 0;
	size_t chunk_len = 0;
	{
		std::lock_guard<std::mutex> lock(s_name_mutex);
		total_len = s_vm_name_len;
		const size_t offset = static_cast<size_t>(chunk_index) * NS_GS_NAME_CHUNK_BYTES;
		if (offset < total_len) {
			chunk_len = total_len - offset;
			if (chunk_len > NS_GS_NAME_CHUNK_BYTES)
				chunk_len = NS_GS_NAME_CHUNK_BYTES;
			memcpy(bytes, s_vm_name_macroman + offset, chunk_len);
		}
	}

	out_regs[0] = NS_GS_NAME_HEADER |
	              (static_cast<uint32_t>(total_len & 0xffu) << 8) |
	              static_cast<uint32_t>(chunk_len & 0xffu);
	for (unsigned w = 0; w < 3u; ++w) {
		const unsigned base = w * 4u;
		out_regs[1u + w] =
			(static_cast<uint32_t>(bytes[base + 0u]) << 24) |
			(static_cast<uint32_t>(bytes[base + 1u]) << 16) |
			(static_cast<uint32_t>(bytes[base + 2u]) << 8) |
			static_cast<uint32_t>(bytes[base + 3u]);
	}
}

int ns_guest_settings_rate_limit_allow(NsGuestSettingsReqKind kind, int64_t now_ms) {
	std::lock_guard<std::mutex> lock(s_rate_mutex);
	if (kind == NS_GS_REQ_OPEN_SECTION) {
		if (s_rate_state.has_last_open && now_ms >= s_rate_state.last_open_ms &&
		    (now_ms - s_rate_state.last_open_ms) < NS_GS_OPEN_COOLDOWN_MS) {
			return 0;
		}
		s_rate_state.has_last_open = true;
		s_rate_state.last_open_ms = now_ms;
		return 1;
	}

	if (kind == NS_GS_REQ_SET_TOGGLE ||
	    kind == NS_GS_REQ_SET_VM_NAME ||
	    kind == NS_GS_REQ_SET_RAM_MB ||
	    kind == NS_GS_REQ_GUEST_TOOLS_INSTALLED) {
		if (!s_rate_state.has_toggle_clock) {
			s_rate_state.has_toggle_clock = true;
			s_rate_state.last_toggle_refill_ms = now_ms;
			s_rate_state.toggle_tokens = NS_GS_TOGGLE_BUCKET_CAP;
		} else if (now_ms > s_rate_state.last_toggle_refill_ms) {
			const int64_t elapsed = now_ms - s_rate_state.last_toggle_refill_ms;
			const int64_t gained = elapsed / NS_GS_TOGGLE_REFILL_MS;
			if (gained > 0) {
				const int64_t next = (int64_t)s_rate_state.toggle_tokens + gained;
				s_rate_state.toggle_tokens = next > NS_GS_TOGGLE_BUCKET_CAP
					? NS_GS_TOGGLE_BUCKET_CAP
					: (int)next;
				s_rate_state.last_toggle_refill_ms += gained * NS_GS_TOGGLE_REFILL_MS;
			}
		} else if (now_ms < s_rate_state.last_toggle_refill_ms) {
			s_rate_state.last_toggle_refill_ms = now_ms;
		}

		if (s_rate_state.toggle_tokens <= 0)
			return 0;
		s_rate_state.toggle_tokens -= 1;
		return 1;
	}

	return 0;
}

int64_t ns_guest_settings_now_ms(void) {
	const auto now = std::chrono::steady_clock::now().time_since_epoch();
	return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

int ns_guest_settings_dispatch(const char *str,
                               size_t len,
                               int subscriber_connected,
                               const NsGuestSettingsFallback *fallback,
                               int64_t now_ms,
                               NsGuestSettingsEmitFn emit_fn,
                               uint32_t *d0,
                               uint32_t *d1,
                               uint32_t *d2,
                               uint32_t *d3) {
	NsGuestSettingsRequest req;
	if (!ns_guest_settings_parse_request(str, len, &req))
		return 0;

	uint32_t regs[4] = {0u, 0u, 0u, 0u};

	switch (req.kind) {
	case NS_GS_REQ_STATUS:
		ns_guest_settings_read_status(subscriber_connected, fallback, regs);
		break;

	case NS_GS_REQ_READ_NAME:
		ns_guest_settings_read_name_chunk(static_cast<unsigned>(req.value), regs);
		break;

	case NS_GS_REQ_CAPABILITY:
		ns_guest_settings_read_capability(regs);
		break;

	case NS_GS_REQ_TIMEZONE:
		ns_guest_settings_read_timezone(regs);
		break;

	case NS_GS_REQ_TZNAME:
		ns_guest_settings_read_tzname_chunk(static_cast<unsigned>(req.value), regs);
		break;

	case NS_GS_REQ_OPEN_SECTION:
		if (!subscriber_connected || !emit_fn) {
			regs[0] = NS_GS_RESULT_REJECTED;
		} else if (!ns_guest_settings_rate_limit_allow(NS_GS_REQ_OPEN_SECTION, now_ms)) {
			regs[0] = NS_GS_RESULT_RATE_LIMITED;
		} else {
			regs[0] = emit_fn("open_section", req.target, -1, nullptr)
				? NS_GS_RESULT_ACCEPTED
				: NS_GS_RESULT_REJECTED;
		}
		break;

	case NS_GS_REQ_SET_TOGGLE: {
		if (!subscriber_connected || !emit_fn) {
			regs[0] = NS_GS_RESULT_REJECTED;
			break;
		}
		/* Enforce capability guards before rate-limiting/enqueueing so disabled
		 * subsystems (dynamic_resize OFF, printer OFF) cannot be mutated from guest. */
		uint32_t cur_regs[4] = {0u, 0u, 0u, 0u};
		ns_guest_settings_read_status(subscriber_connected, fallback, cur_regs);
		uint32_t required_cap = 0u;
		if (strcmp(req.target, "audio_mute") == 0)
			required_cap = NS_GS_FLAG_CAN_TOGGLE_AUDIO_MUTED;
		else if (strcmp(req.target, "resolution_lock") == 0)
			required_cap = NS_GS_FLAG_CAN_TOGGLE_RES_LOCK;
		else if (strcmp(req.target, "printer_open_preview") == 0)
			required_cap = NS_GS_FLAG_CAN_TOGGLE_OPEN_PREVIEW;

		if (!required_cap || (cur_regs[0] & required_cap) == 0u) {
			regs[0] = NS_GS_RESULT_REJECTED;
		} else if (!ns_guest_settings_rate_limit_allow(NS_GS_REQ_SET_TOGGLE, now_ms)) {
			regs[0] = NS_GS_RESULT_RATE_LIMITED;
		} else {
			regs[0] = emit_fn("set_toggle", req.target, req.value, nullptr)
				? NS_GS_RESULT_ACCEPTED
				: NS_GS_RESULT_REJECTED;
		}
		break;
	}

	case NS_GS_REQ_SET_VM_NAME: {
		if (!subscriber_connected || !emit_fn) {
			regs[0] = NS_GS_RESULT_REJECTED;
			break;
		}
		uint32_t cur_regs[4] = {0u, 0u, 0u, 0u};
		ns_guest_settings_read_status(subscriber_connected, fallback, cur_regs);
		if ((cur_regs[0] & NS_GS_FLAG_HOST_APP_CONNECTED) == 0u) {
			regs[0] = NS_GS_RESULT_REJECTED;
		} else if (!ns_guest_settings_rate_limit_allow(NS_GS_REQ_SET_VM_NAME, now_ms)) {
			regs[0] = NS_GS_RESULT_RATE_LIMITED;
		} else {
			regs[0] = emit_fn("set_vm_name", "name", -1, req.text)
				? NS_GS_RESULT_ACCEPTED
				: NS_GS_RESULT_REJECTED;
		}
		break;
	}

	case NS_GS_REQ_SET_RAM_MB: {
		if (!subscriber_connected || !emit_fn) {
			regs[0] = NS_GS_RESULT_REJECTED;
			break;
		}
		uint32_t cur_regs[4] = {0u, 0u, 0u, 0u};
		ns_guest_settings_read_status(subscriber_connected, fallback, cur_regs);
		const uint32_t allowed_mask = (cur_regs[3] >> 16) & NS_GS_RAM_MASK_ALL;
		const uint32_t needed_bit = ram_bit_for_mb(req.value);
		const char *mb_str = ram_str_for_mb(req.value);
		if ((cur_regs[0] & NS_GS_FLAG_HOST_APP_CONNECTED) == 0u ||
		    !needed_bit || (allowed_mask & needed_bit) == 0u || !mb_str) {
			regs[0] = NS_GS_RESULT_REJECTED;
		} else if (!ns_guest_settings_rate_limit_allow(NS_GS_REQ_SET_RAM_MB, now_ms)) {
			regs[0] = NS_GS_RESULT_RATE_LIMITED;
		} else {
			regs[0] = emit_fn("set_ram_mb", "ramsize", -1, mb_str)
				? NS_GS_RESULT_ACCEPTED
				: NS_GS_RESULT_REJECTED;
		}
		break;
	}

	case NS_GS_REQ_GUEST_TOOLS_INSTALLED:
		if (!subscriber_connected || !emit_fn) {
			regs[0] = NS_GS_RESULT_REJECTED;
		} else if (!ns_guest_settings_rate_limit_allow(NS_GS_REQ_GUEST_TOOLS_INSTALLED, now_ms)) {
			regs[0] = NS_GS_RESULT_RATE_LIMITED;
		} else {
			regs[0] = emit_fn("guest_tools_installed", "guest_tools", -1, req.text)
				? NS_GS_RESULT_ACCEPTED
				: NS_GS_RESULT_REJECTED;
		}
		break;

	case NS_GS_REQ_REJECTED:
	case NS_GS_REQ_NOT_OURS:
	default:
		regs[0] = NS_GS_RESULT_REJECTED;
		break;
	}

	if (d0) *d0 = regs[0];
	if (d1) *d1 = regs[1];
	if (d2) *d2 = regs[2];
	if (d3) *d3 = regs[3];
	return 1;
}
