/*
 * guest_agent_bridge.cpp — Cooperative Guest Agent bridge over OP_DEBUG_STR (0xfe67)
 * and RPC_METHOD_GUEST_AGENT_REQUEST (75) (#159 C2 / #158 C1).
 */
#include "guest_agent_bridge.h"

#include "guest_ptr_bounds.h"
#include "vm_guest_buffer.h"

#include <atomic>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cctype>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <mutex>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <utility>
#include <vector>

namespace {

static const char kPrefix[] = "[SHEEPSTATION-AGENT]";
static constexpr size_t kPrefixLen = sizeof(kPrefix) - 1;

/* Exact Apple MacRoman 0x80..0xFF -> Unicode codepoint table (shared with guest_settings_bridge.cpp). */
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

std::string macroman_to_utf8(const uint8_t *bytes, size_t len) {
	std::string out;
	out.reserve(len);
	for (size_t i = 0; i < len; ++i) {
		const uint8_t b = bytes[i];
		if (b < 0x20u || b == 0x7fu)
			continue;
		if (b < 0x80u) {
			out.push_back(static_cast<char>(b));
		} else {
			append_utf8(out, kMacRomanToUnicode[b - 0x80u]);
		}
	}
	return out;
}

/* File contents and script text: Mac line breaks become LF, tabs stay. */
std::string macroman_text_to_utf8(const uint8_t *bytes, size_t len) {
	std::string out;
	out.reserve(len);
	for (size_t i = 0; i < len; ++i) {
		const uint8_t b = bytes[i];
		if (b == '\r') {
			out.push_back('\n');
			if (i + 1 < len && bytes[i + 1] == '\n')
				++i;
		} else if (b < 0x80u) {
			out.push_back(static_cast<char>(b));
		} else {
			append_utf8(out, kMacRomanToUnicode[b - 0x80u]);
		}
	}
	return out;
}

/* Text has no control characters except tab, CR and LF. */
bool is_plain_text(const uint8_t *bytes, size_t len) {
	for (size_t i = 0; i < len; ++i) {
		const uint8_t b = bytes[i];
		if ((b < 0x20u && b != '\t' && b != '\r' && b != '\n') || b == 0x7fu)
			return false;
	}
	return true;
}

std::string base64_encode(const uint8_t *bytes, size_t len) {
	static const char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve((len + 2) / 3 * 4);
	for (size_t i = 0; i < len; i += 3) {
		const size_t left = len - i;
		const uint32_t v = (static_cast<uint32_t>(bytes[i]) << 16) |
		                   (left > 1 ? static_cast<uint32_t>(bytes[i + 1]) << 8 : 0u) |
		                   (left > 2 ? static_cast<uint32_t>(bytes[i + 2]) : 0u);
		out.push_back(kTable[(v >> 18) & 63u]);
		out.push_back(kTable[(v >> 12) & 63u]);
		out.push_back(left > 1 ? kTable[(v >> 6) & 63u] : '=');
		out.push_back(left > 2 ? kTable[v & 63u] : '=');
	}
	return out;
}

bool unicode_to_macroman_strict(uint32_t cp, uint8_t *out) {
	if (cp >= 0x20u && cp <= 0x7eu) {
		*out = static_cast<uint8_t>(cp);
		return true;
	}
	for (unsigned i = 0; i < 128u; ++i) {
		if (kMacRomanToUnicode[i] == cp) {
			*out = static_cast<uint8_t>(0x80u + i);
			return true;
		}
	}
	return false;
}

/* line_breaks: allow tabs and line breaks, and turn LF and CRLF into CR. Only for text fields. */
bool utf8_to_macroman_strict(const std::string &utf8, std::vector<uint8_t> *out, size_t max_len,
                             bool line_breaks = false) {
	out->clear();
	const unsigned char *p = reinterpret_cast<const unsigned char *>(utf8.data());
	const size_t n = utf8.size();
	size_t i = 0;
	while (i < n) {
		uint32_t cp = 0;
		if (p[i] < 0x80u) {
			cp = p[i++];
		} else if ((p[i] & 0xe0u) == 0xc0u && i + 1 < n && (p[i + 1] & 0xc0u) == 0x80u) {
			cp = ((uint32_t)(p[i] & 0x1fu) << 6) | (uint32_t)(p[i + 1] & 0x3fu);
			i += 2;
			if (cp < 0x80u)
				return false;
		} else if ((p[i] & 0xf0u) == 0xe0u && i + 2 < n &&
		           (p[i + 1] & 0xc0u) == 0x80u && (p[i + 2] & 0xc0u) == 0x80u) {
			cp = ((uint32_t)(p[i] & 0x0fu) << 12) |
			     ((uint32_t)(p[i + 1] & 0x3fu) << 6) |
			     (uint32_t)(p[i + 2] & 0x3fu);
			i += 3;
			if (cp < 0x800u || (cp >= 0xd800u && cp <= 0xdfffu))
				return false;
		} else if ((p[i] & 0xf8u) == 0xf0u && i + 3 < n &&
		           (p[i + 1] & 0xc0u) == 0x80u && (p[i + 2] & 0xc0u) == 0x80u &&
		           (p[i + 3] & 0xc0u) == 0x80u) {
			cp = ((uint32_t)(p[i] & 0x07u) << 18) |
			     ((uint32_t)(p[i + 1] & 0x3fu) << 12) |
			     ((uint32_t)(p[i + 2] & 0x3fu) << 6) |
			     (uint32_t)(p[i + 3] & 0x3fu);
			i += 4;
			if (cp < 0x10000u || cp > 0x10ffffu)
				return false;
		} else {
			return false;
		}
		uint8_t mr = 0;
		if (line_breaks && (cp == '\t' || cp == '\r' || cp == '\n')) {
			if (cp == '\n' && i >= 2 && p[i - 2] == '\r')
				continue; /* the CR of this CRLF is already there */
			mr = cp == '\t' ? '\t' : '\r';
		} else if (cp < 0x20u || cp == 0x7fu || !unicode_to_macroman_strict(cp, &mr)) {
			return false;
		}
		if (out->size() >= max_len)
			return false;
		out->push_back(mr);
	}
	return true;
}

std::string json_escape(const std::string &s) {
	std::string out;
	out.reserve(s.size() + 8);
	for (unsigned char c : s) {
		switch (c) {
		case '"':  out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\b': out += "\\b"; break;
		case '\f': out += "\\f"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20u) {
				char buf[8];
				snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
				out += buf;
			} else {
				out.push_back(static_cast<char>(c));
			}
			break;
		}
	}
	return out;
}

bool ascii_eq_ci(const std::string &a, const char *b) {
	size_t len = strlen(b);
	if (a.size() != len)
		return false;
	for (size_t i = 0; i < len; ++i) {
		if (tolower(static_cast<unsigned char>(a[i])) != tolower(static_cast<unsigned char>(b[i])))
			return false;
	}
	return true;
}

bool span_overlaps(uint32_t addr, uint32_t len, uint32_t base, uint32_t size) {
	if (size == 0 || len == 0)
		return false;
	const uint64_t a0 = addr;
	const uint64_t a1 = a0 + len;
	const uint64_t b0 = base;
	const uint64_t b1 = b0 + size;
	return a0 < b1 && a1 > b0;
}

void write_be16(std::vector<uint8_t> &buf, uint16_t v) {
	buf.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
	buf.push_back(static_cast<uint8_t>(v & 0xffu));
}

void write_be32(std::vector<uint8_t> &buf, uint32_t v) {
	buf.push_back(static_cast<uint8_t>((v >> 24) & 0xffu));
	buf.push_back(static_cast<uint8_t>((v >> 16) & 0xffu));
	buf.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
	buf.push_back(static_cast<uint8_t>(v & 0xffu));
}

uint16_t read_be16(const uint8_t *p) {
	return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

int16_t read_be_i16(const uint8_t *p) {
	return static_cast<int16_t>(read_be16(p));
}

uint32_t read_be32(const uint8_t *p) {
	return (static_cast<uint32_t>(p[0]) << 24) |
	       (static_cast<uint32_t>(p[1]) << 16) |
	       (static_cast<uint32_t>(p[2]) << 8) |
	       static_cast<uint32_t>(p[3]);
}

bool parse_ostype4(const std::string &s, uint32_t *out) {
	if (s.size() != 4u)
		return false;
	uint32_t val = 0u;
	for (size_t i = 0; i < 4u; ++i) {
		const unsigned char c = static_cast<unsigned char>(s[i]);
		if (c < 0x20u || c > 0x7eu)
			return false;
		val = (val << 8) | static_cast<uint32_t>(c);
	}
	*out = val;
	return true;
}

bool valid_rpc_nonce(const std::string &s) {
	if (s.empty() || s.size() > 64u)
		return false;
	for (unsigned char c : s) {
		const bool ok = (c >= '0' && c <= '9') ||
		                (c >= 'A' && c <= 'Z') ||
		                (c >= 'a' && c <= 'z') ||
		                c == '_' || c == '-';
		if (!ok)
			return false;
	}
	return true;
}

bool parse_u32_strict(const char *s, size_t len, uint32_t *out) {
	if (!s || len == 0 || len > 10u)
		return false;
	if (len > 1 && s[0] == '0')
		return false;
	uint64_t acc = 0;
	for (size_t i = 0; i < len; ++i) {
		if (s[i] < '0' || s[i] > '9')
			return false;
		acc = acc * 10ULL + static_cast<uint64_t>(s[i] - '0');
		if (acc > 0xFFFFFFFFULL)
			return false;
	}
	*out = static_cast<uint32_t>(acc);
	return true;
}

bool parse_i16_strict(const char *s, size_t len, int16_t *out) {
	if (!s || len == 0 || len > 6u)
		return false;
	bool neg = false;
	size_t idx = 0;
	if (s[0] == '-') {
		neg = true;
		idx = 1;
		if (len == 1)
			return false;
	}
	const size_t digits = len - idx;
	if (digits > 1 && s[idx] == '0')
		return false;
	if (neg && digits == 1 && s[idx] == '0')
		return false;
	long acc = 0;
	for (; idx < len; ++idx) {
		if (s[idx] < '0' || s[idx] > '9')
			return false;
		acc = acc * 10L + (s[idx] - '0');
	}
	if (neg)
		acc = -acc;
	if (acc < -32768L || acc > 32767L)
		return false;
	*out = static_cast<int16_t>(acc);
	return true;
}

/* Minimal strict JSON parser supporting objects, strings, ints, bools, null. */
struct JsonParser {
	const char *p;
	const char *end;

	void skip_ws() {
		while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
			++p;
	}

	bool consume(char ch) {
		skip_ws();
		if (p < end && *p == ch) {
			++p;
			return true;
		}
		return false;
	}

	/* line_breaks: accept escaped tabs and line breaks. Raw control characters are never JSON. */
	bool parse_string(std::string *out, bool line_breaks = false) {
		skip_ws();
		if (p >= end || *p != '"')
			return false;
		++p;
		out->clear();
		while (p < end) {
			unsigned char c = static_cast<unsigned char>(*p++);
			if (c == '"')
				return true;
			if (c < 0x20u || c == 0x7fu)
				return false;
			if (c == '\\') {
				if (p >= end)
					return false;
				char esc = *p++;
				switch (esc) {
				case '"':  out->push_back('"'); break;
				case '\\': out->push_back('\\'); break;
				case '/':  out->push_back('/'); break;
				case 'b':  return false; /* control chars disallowed */
				case 'f':  return false;
				case 'n':  if (!line_breaks) return false; out->push_back('\n'); break;
				case 'r':  if (!line_breaks) return false; out->push_back('\r'); break;
				case 't':  if (!line_breaks) return false; out->push_back('\t'); break;
				case 'u': {
					if (end - p < 4)
						return false;
					uint32_t cp = 0;
					for (int k = 0; k < 4; ++k) {
						char h = p[k];
						cp <<= 4;
						if (h >= '0' && h <= '9') cp |= (uint32_t)(h - '0');
						else if (h >= 'a' && h <= 'f') cp |= (uint32_t)(h - 'a' + 10);
						else if (h >= 'A' && h <= 'F') cp |= (uint32_t)(h - 'A' + 10);
						else return false;
					}
					p += 4;
					const bool is_break = cp == '\t' || cp == '\r' || cp == '\n';
					if ((cp < 0x20u && !(line_breaks && is_break)) || cp == 0x7fu ||
					    (cp >= 0xd800u && cp <= 0xdfffu))
						return false;
					append_utf8(*out, cp);
					break;
				}
				default:
					return false;
				}
			} else {
				out->push_back(static_cast<char>(c));
			}
		}
		return false;
	}

	bool parse_int64(int64_t *out) {
		skip_ws();
		if (p >= end)
			return false;
		bool neg = false;
		if (*p == '-') {
			neg = true;
			++p;
		}
		if (p >= end || *p < '0' || *p > '9')
			return false;
		if (*p == '0' && p + 1 < end && p[1] >= '0' && p[1] <= '9')
			return false;
		uint64_t acc = 0;
		while (p < end && *p >= '0' && *p <= '9') {
			uint64_t d = static_cast<uint64_t>(*p++ - '0');
			if (acc > (static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) - d) / 10ULL)
				return false;
			acc = acc * 10ULL + d;
		}
		/* Reject floats / exponents */
		if (p < end && (*p == '.' || *p == 'e' || *p == 'E'))
			return false;
		*out = neg ? -static_cast<int64_t>(acc) : static_cast<int64_t>(acc);
		return true;
	}
};

struct ParsedAgentRequest {
	bool has_nonce = false;
	std::string caller_nonce;
	NsGaVerbId verb = NS_GA_VERB_NONE;
	std::string verb_name;
	uint16_t flags = 0;
	uint32_t timeout_ms = NS_GA_DEFAULT_TIMEOUT_MS;
	uint8_t max_windows = NS_GA_MAX_WINDOWS;
	std::vector<uint8_t> packet;
	/* Whole content of a long request; the packet holds its first bytes. */
	std::vector<uint8_t> content;
	std::string cancel_nonce;
	/* The client wants bytes, not text. Only for the reply; the agent is not told. */
	bool base64 = false;
};

/* Verbs from #353 on: requests and replies in parts, and work that can be stopped. */
bool is_long_verb(NsGaVerbId verb) {
	return verb == NS_GA_VERB_READ || verb == NS_GA_VERB_RUN_SCRIPT ||
	       verb == NS_GA_VERB_TEST_WORK;
}

bool build_packet(uint16_t verb_id, uint32_t seq, uint16_t flags,
                  const std::vector<uint8_t> &body, std::vector<uint8_t> *out) {
	if (NS_GA_REQ_HEADER_LEN + body.size() > NS_GA_BUF_MAX_LEN)
		return false;
	out->clear();
	out->reserve(NS_GA_REQ_HEADER_LEN + body.size());
	write_be32(*out, NS_GA_REQ_PACKET_MAGIC);
	write_be16(*out, NS_GA_PACKET_VERSION);
	write_be16(*out, verb_id);
	write_be32(*out, seq);
	write_be16(*out, flags);
	write_be16(*out, static_cast<uint16_t>(body.size()));
	out->insert(out->end(), body.begin(), body.end());
	return true;
}

bool build_long_packet(ParsedAgentRequest *req) {
	const size_t room = NS_GA_BUF_MAX_LEN - NS_GA_REQ_HEADER_LEN - NS_GA_LONG_HEADER_LEN;
	const size_t first = req->content.size() < room ? req->content.size() : room;
	std::vector<uint8_t> body;
	write_be32(body, static_cast<uint32_t>(req->content.size()));
	body.insert(body.end(), req->content.begin(),
	            req->content.begin() + static_cast<std::ptrdiff_t>(first));
	return build_packet(static_cast<uint16_t>(req->verb), 0u, req->flags, body, &req->packet);
}

bool parse_rpc_request_json(const std::string &json, ParsedAgentRequest *out, std::string *err_detail) {
	JsonParser jp{json.data(), json.data() + json.size()};
	if (!jp.consume('{')) {
		*err_detail = "request must be a JSON object";
		return false;
	}

	bool seen_nonce = false;
	bool seen_verb = false;
	bool seen_args = false;
	bool seen_timeout = false;
	std::string verb;
	int64_t raw_timeout_ms = 0;

	/* Args fields */
	bool has_kind = false, has_name = false, has_creator = false;
	bool has_hfs_path = false, has_app_name = false, has_app_creator = false;
	bool has_max_windows = false;
	std::string kind, name, creator_str, hfs_path, app_name, app_creator_str;
	int64_t max_windows = NS_GA_MAX_WINDOWS;
	bool has_text = false, has_work_ms = false, has_reply_bytes = false, has_ignore_stop = false;
	bool has_exit = false;
	bool has_request = false;
	std::string text, request_nonce;
	int64_t work_ms = 0, reply_bytes = 0, ignore_stop = 0, exit_agent = 0;
	bool has_path = false, has_fork = false, has_offset = false, has_limit = false;
	bool has_encoding = false;
	std::string path, fork, encoding;
	int64_t read_offset = 0, read_limit = NS_GA_READ_DEFAULT_LEN;
	bool has_script = false;
	std::string script;

	if (!jp.consume('}')) {
		while (true) {
			std::string key;
			if (!jp.parse_string(&key) || !jp.consume(':')) {
				*err_detail = "malformed JSON key";
				return false;
			}
			if (key == "nonce") {
				if (seen_nonce) { *err_detail = "duplicate nonce"; return false; }
				seen_nonce = true;
				if (!jp.parse_string(&out->caller_nonce) || !valid_rpc_nonce(out->caller_nonce)) {
					*err_detail = "invalid nonce";
					return false;
				}
				out->has_nonce = true;
			} else if (key == "verb") {
				if (seen_verb) { *err_detail = "duplicate verb"; return false; }
				seen_verb = true;
				if (!jp.parse_string(&verb)) {
					*err_detail = "verb must be a string";
					return false;
				}
			} else if (key == "timeout_ms") {
				if (seen_timeout) { *err_detail = "duplicate timeout_ms"; return false; }
				seen_timeout = true;
				if (!jp.parse_int64(&raw_timeout_ms) || raw_timeout_ms < NS_GA_MIN_TIMEOUT_MS) {
					*err_detail = "timeout_ms must be >= 100";
					return false;
				}
			} else if (key == "args") {
				if (seen_args) { *err_detail = "duplicate args"; return false; }
				seen_args = true;
				if (!jp.consume('{')) {
					*err_detail = "args must be a JSON object";
					return false;
				}
				if (!jp.consume('}')) {
					while (true) {
						std::string akey;
						if (!jp.parse_string(&akey) || !jp.consume(':')) {
							*err_detail = "malformed args key";
							return false;
						}
						if (akey == "kind") {
							if (has_kind || !jp.parse_string(&kind)) { *err_detail = "invalid args.kind"; return false; }
							has_kind = true;
						} else if (akey == "name") {
							if (has_name || !jp.parse_string(&name)) { *err_detail = "invalid args.name"; return false; }
							has_name = true;
						} else if (akey == "creator") {
							if (has_creator || !jp.parse_string(&creator_str)) { *err_detail = "invalid args.creator"; return false; }
							has_creator = true;
						} else if (akey == "hfs_path") {
							if (has_hfs_path || !jp.parse_string(&hfs_path)) { *err_detail = "invalid args.hfs_path"; return false; }
							has_hfs_path = true;
						} else if (akey == "app_name") {
							if (has_app_name || !jp.parse_string(&app_name)) { *err_detail = "invalid args.app_name"; return false; }
							has_app_name = true;
						} else if (akey == "app_creator") {
							if (has_app_creator || !jp.parse_string(&app_creator_str)) { *err_detail = "invalid args.app_creator"; return false; }
							has_app_creator = true;
						} else if (akey == "max_windows") {
							if (has_max_windows || !jp.parse_int64(&max_windows) ||
							    max_windows < 1 || max_windows > NS_GA_MAX_WINDOWS) {
								*err_detail = "invalid args.max_windows";
								return false;
							}
							has_max_windows = true;
						} else if (akey == "text") {
							if (has_text || !jp.parse_string(&text, true)) { *err_detail = "invalid args.text"; return false; }
							has_text = true;
						} else if (akey == "script") {
							if (has_script || !jp.parse_string(&script, true)) { *err_detail = "invalid args.script"; return false; }
							has_script = true;
						} else if (akey == "path") {
							if (has_path || !jp.parse_string(&path)) { *err_detail = "invalid args.path"; return false; }
							has_path = true;
						} else if (akey == "fork") {
							if (has_fork || !jp.parse_string(&fork) || (fork != "data" && fork != "resource")) { *err_detail = "invalid args.fork"; return false; }
							has_fork = true;
						} else if (akey == "encoding") {
							if (has_encoding || !jp.parse_string(&encoding) || encoding != "base64") { *err_detail = "invalid args.encoding"; return false; }
							has_encoding = true;
						} else if (akey == "offset") {
							if (has_offset || !jp.parse_int64(&read_offset) || read_offset < 0 || read_offset > 0x7fffffff) { *err_detail = "invalid args.offset"; return false; }
							has_offset = true;
						} else if (akey == "limit") {
							if (has_limit || !jp.parse_int64(&read_limit) || read_limit < 1 || read_limit > NS_GA_READ_MAX_LEN) { *err_detail = "invalid args.limit"; return false; }
							has_limit = true;
						} else if (akey == "request") {
							if (has_request || !jp.parse_string(&request_nonce) || !valid_rpc_nonce(request_nonce)) { *err_detail = "invalid args.request"; return false; }
							has_request = true;
						} else if (akey == "work_ms") {
							if (has_work_ms || !jp.parse_int64(&work_ms) || work_ms < 0 || work_ms > 60000) { *err_detail = "invalid args.work_ms"; return false; }
							has_work_ms = true;
						} else if (akey == "reply_bytes") {
							if (has_reply_bytes || !jp.parse_int64(&reply_bytes) || reply_bytes < 0 || reply_bytes > 1000000) { *err_detail = "invalid args.reply_bytes"; return false; }
							has_reply_bytes = true;
						} else if (akey == "ignore_stop") {
							if (has_ignore_stop || !jp.parse_int64(&ignore_stop) || ignore_stop < 0 || ignore_stop > 1) { *err_detail = "invalid args.ignore_stop"; return false; }
							has_ignore_stop = true;
						} else if (akey == "exit") {
							if (has_exit || !jp.parse_int64(&exit_agent) || exit_agent < 0 || exit_agent > 1) { *err_detail = "invalid args.exit"; return false; }
							has_exit = true;
						} else {
							*err_detail = "unknown args field";
							return false;
						}
						if (jp.consume('}'))
							break;
						if (!jp.consume(',')) {
							*err_detail = "malformed args object";
							return false;
						}
					}
				}
			} else {
				*err_detail = "unknown request field";
				return false;
			}
			if (jp.consume('}'))
				break;
			if (!jp.consume(',')) {
				*err_detail = "malformed request object";
				return false;
			}
		}
	}
	jp.skip_ws();
	if (jp.p != jp.end) {
		*err_detail = "trailing data after JSON object";
		return false;
	}
	if (!seen_verb) {
		*err_detail = "missing verb";
		return false;
	}

	const uint32_t default_timeout_ms =
		verb == "run_script" ? NS_GA_RUN_SCRIPT_DEFAULT_TIMEOUT_MS : NS_GA_DEFAULT_TIMEOUT_MS;
	const uint32_t max_timeout_ms =
		verb == "run_script" ? NS_GA_RUN_SCRIPT_MAX_TIMEOUT_MS : NS_GA_MAX_TIMEOUT_MS;
	uint32_t timeout_ms = default_timeout_ms;
	if (seen_timeout) {
		timeout_ms = raw_timeout_ms > static_cast<int64_t>(max_timeout_ms)
			? max_timeout_ms
			: static_cast<uint32_t>(raw_timeout_ms);
	}
	out->timeout_ms = timeout_ms;
	std::vector<uint8_t> body;

	const bool has_old_args = has_kind || has_name || has_creator || has_hfs_path || has_app_name ||
	                          has_app_creator || has_max_windows;
	const bool has_test_args = has_text || has_work_ms || has_reply_bytes || has_ignore_stop || has_exit;
	const bool has_read_args = has_path || has_fork || has_offset || has_limit || has_encoding;
	const bool has_script_args = has_script;
	if ((has_test_args && verb != "test_work") || (has_read_args && verb != "read") ||
	    (has_script_args && verb != "run_script") || (has_request && verb != "cancel")) {
		*err_detail = "unknown args field";
		return false;
	}

	if (verb == "cancel") {
		if (has_old_args || !has_request) {
			*err_detail = "cancel takes args.request only";
			return false;
		}
		out->verb = NS_GA_VERB_CANCEL;
		out->verb_name = "cancel";
		out->cancel_nonce = request_nonce;
		return true;
	} else if (verb == "run_script") {
		if (!seen_args || !has_script || has_old_args) {
			*err_detail = "run_script requires args.script only";
			return false;
		}
		std::vector<uint8_t> script_mr;
		if (!utf8_to_macroman_strict(script, &script_mr, NS_GA_MAX_SCRIPT_SOURCE_BYTES, true) ||
		    script_mr.empty()) {
			*err_detail = "invalid, empty, or oversized script";
			return false;
		}
		out->verb = NS_GA_VERB_RUN_SCRIPT;
		out->verb_name = "run_script";
		out->flags = 0u;
		out->content = std::move(script_mr);
		return build_long_packet(out);
	} else if (verb == "read") {
		/* The agent finds the disk by the first part of the path and checks what kind it is. */
		std::vector<uint8_t> path_mr;
		const size_t colon = path.find(':');
		if (has_old_args || path.empty() || path[0] == '/' || colon == 0 || colon == std::string::npos ||
		    !utf8_to_macroman_strict(path, &path_mr, NS_GA_MAX_HFS_PATH_LEN)) {
			*err_detail = "read requires a full Mac OS path, starting with the disk name and ':'";
			return false;
		}
		out->verb = NS_GA_VERB_READ;
		out->verb_name = "read";
		out->base64 = has_encoding;
		out->flags = fork == "resource" ? NS_GA_READ_RESOURCE_FORK : NS_GA_READ_DATA_FORK;
		write_be32(out->content, static_cast<uint32_t>(read_offset));
		write_be32(out->content, static_cast<uint32_t>(read_limit));
		out->content.push_back(static_cast<uint8_t>(path_mr.size()));
		out->content.insert(out->content.end(), path_mr.begin(), path_mr.end());
		return build_long_packet(out);
	} else if (verb == "test_work") {
		if (has_old_args || (has_text && has_reply_bytes)) {
			*err_detail = "invalid args for test_work";
			return false;
		}
		std::vector<uint8_t> text_mr;
		if (!utf8_to_macroman_strict(text, &text_mr, NS_GA_MAX_LONG_TEXT, true)) {
			*err_detail = "invalid or oversized text";
			return false;
		}
		out->verb = NS_GA_VERB_TEST_WORK;
		out->verb_name = "test_work";
		out->flags = static_cast<uint16_t>(ignore_stop | exit_agent << 1);
		write_be32(out->content, static_cast<uint32_t>(work_ms));
		write_be32(out->content, static_cast<uint32_t>(has_text ? text_mr.size() : reply_bytes));
		out->content.insert(out->content.end(), text_mr.begin(), text_mr.end());
		return build_long_packet(out);
	} else if (verb == "open") {
		if (!seen_args || !has_kind) {
			*err_detail = "open requires args.kind";
			return false;
		}
		if (has_max_windows) {
			*err_detail = "open does not accept max_windows";
			return false;
		}
		out->verb = NS_GA_VERB_OPEN;
		out->verb_name = "open";
		if (kind == "app") {
			if (has_hfs_path || has_app_name || has_app_creator) {
				*err_detail = "open app does not accept doc fields";
				return false;
			}
			if ((!has_name || name.empty()) && (!has_creator || creator_str.empty())) {
				*err_detail = "open app requires name or creator";
				return false;
			}
			uint32_t creator = 0;
			if (has_creator && !creator_str.empty() && !parse_ostype4(creator_str, &creator)) {
				*err_detail = "creator must be 4 printable ASCII chars";
				return false;
			}
			std::vector<uint8_t> name_mr;
			if (has_name && !name.empty()) {
				if (name[0] == '/' || name.find(':') != std::string::npos ||
				    !utf8_to_macroman_strict(name, &name_mr, NS_GA_MAX_NAME_LEN)) {
					*err_detail = "invalid app name";
					return false;
				}
			}
			out->flags = NS_GA_OPEN_APP;
			write_be32(body, creator);
			body.push_back(static_cast<uint8_t>(name_mr.size()));
			body.insert(body.end(), name_mr.begin(), name_mr.end());
		} else if (kind == "doc") {
			if (has_name || has_creator) {
				*err_detail = "open doc uses hfs_path / app_name / app_creator";
				return false;
			}
			if (!has_hfs_path || hfs_path.empty()) {
				*err_detail = "open doc requires hfs_path";
				return false;
			}
			if (hfs_path[0] == '/' || hfs_path.find(':') == std::string::npos) {
				*err_detail = "hfs_path must be an HFS path containing ':'";
				return false;
			}
			std::vector<uint8_t> path_mr;
			if (!utf8_to_macroman_strict(hfs_path, &path_mr, NS_GA_MAX_HFS_PATH_LEN) || path_mr.empty()) {
				*err_detail = "invalid or oversized hfs_path";
				return false;
			}
			uint32_t app_creator = 0;
			if (has_app_creator && !app_creator_str.empty() &&
			    !parse_ostype4(app_creator_str, &app_creator)) {
				*err_detail = "app_creator must be 4 printable ASCII chars";
				return false;
			}
			std::vector<uint8_t> app_name_mr;
			if (has_app_name && !app_name.empty()) {
				if (app_name[0] == '/' || app_name.find(':') != std::string::npos ||
				    !utf8_to_macroman_strict(app_name, &app_name_mr, NS_GA_MAX_NAME_LEN)) {
					*err_detail = "invalid app_name";
					return false;
				}
			}
			out->flags = NS_GA_OPEN_DOC;
			write_be32(body, app_creator);
			body.push_back(static_cast<uint8_t>(app_name_mr.size()));
			body.push_back(static_cast<uint8_t>(path_mr.size()));
			body.insert(body.end(), app_name_mr.begin(), app_name_mr.end());
			body.insert(body.end(), path_mr.begin(), path_mr.end());
		} else {
			*err_detail = "open args.kind must be 'app' or 'doc'";
			return false;
		}
	} else if (verb == "quit" || verb == "activate") {
		if (!seen_args || has_kind || has_hfs_path || has_app_name || has_app_creator || has_max_windows) {
			*err_detail = "invalid args for quit/activate";
			return false;
		}
		if ((!has_name || name.empty()) && (!has_creator || creator_str.empty())) {
			*err_detail = "quit/activate requires name or creator";
			return false;
		}
		uint32_t creator = 0;
		if (has_creator && !creator_str.empty() && !parse_ostype4(creator_str, &creator)) {
			*err_detail = "creator must be 4 printable ASCII chars";
			return false;
		}
		std::vector<uint8_t> name_mr;
		if (has_name && !name.empty()) {
			if (name[0] == '/' || name.find(':') != std::string::npos ||
			    !utf8_to_macroman_strict(name, &name_mr, NS_GA_MAX_NAME_LEN)) {
				*err_detail = "invalid target app name";
				return false;
			}
		}
		if (verb == "quit") {
			if (creator == 0x4d414353u /* 'MACS' */ || ascii_eq_ci(name, "Finder")) {
				*err_detail = "refused to quit Finder";
				return false;
			}
			if (creator == 0x4e534741u /* 'NSGA' */ || ascii_eq_ci(name, "SheepStation Agent")) {
				*err_detail = "refused to quit SheepStation Agent";
				return false;
			}
			if (ascii_eq_ci(name, "System")) {
				*err_detail = "refused to quit System";
				return false;
			}
			out->verb = NS_GA_VERB_QUIT;
			out->verb_name = "quit";
		} else {
			out->verb = NS_GA_VERB_ACTIVATE;
			out->verb_name = "activate";
		}
		out->flags = 0u;
		write_be32(body, creator);
		body.push_back(static_cast<uint8_t>(name_mr.size()));
		body.insert(body.end(), name_mr.begin(), name_mr.end());
	} else if (verb == "get_finder_selection") {
		if (has_kind || has_name || has_creator || has_hfs_path || has_app_name || has_app_creator || has_max_windows) {
			*err_detail = "get_finder_selection takes no args";
			return false;
		}
		out->verb = NS_GA_VERB_GET_FINDER_SELECTION;
		out->verb_name = "get_finder_selection";
		out->flags = 0u;
	} else if (verb == "agent_info") {
		if (seen_args) {
			*err_detail = "agent_info takes no args";
			return false;
		}
		out->verb = NS_GA_VERB_AGENT_INFO;
		out->verb_name = "agent_info";
		return true;
	} else if (verb == "list_finder_windows" || verb == "list Finder windows") {
		if (has_kind || has_name || has_creator || has_hfs_path || has_app_name || has_app_creator) {
			*err_detail = "list_finder_windows takes no target args";
			return false;
		}
		out->verb = NS_GA_VERB_LIST_FINDER_WINDOWS;
		out->verb_name = "list_finder_windows";
		out->flags = 0u;
		out->max_windows = static_cast<uint8_t>(max_windows);
		body.push_back(out->max_windows);
	} else {
		*err_detail = "unlisted verb";
		return false;
	}

	/* Sequence number is filled when enqueued into the mailbox. */
	return build_packet(static_cast<uint16_t>(out->verb), 0u, out->flags, body, &out->packet);
}

std::string format_rpc_reply(bool ok,
                             const std::string &nonce,
                             const char *outcome,
                             bool has_os_err,
                             int16_t os_err,
                             const std::string &result_json,
                             const std::string &detail,
                             bool started = false,
                             bool stopped = true) {
	std::string out = "{\"ok\":";
	out += ok ? "true" : "false";
	out += ",\"trust\":\"guest-cooperative\",\"nonce\":\"";
	out += json_escape(nonce);
	out += "\",\"outcome\":\"";
	out += json_escape(outcome);
	out += "\",\"os_err\":";
	if (has_os_err) {
		char eb[16];
		snprintf(eb, sizeof(eb), "%d", static_cast<int>(os_err));
		out += eb;
	} else {
		out += "null";
	}
	out += ",\"result\":";
	out += result_json.empty() ? "null" : result_json;
	out += ",\"detail\":\"";
	out += json_escape(detail);
	out += "\",\"started\":";
	out += started ? "true" : "false";
	out += ",\"stopped\":";
	out += stopped ? "true" : "false";
	out += "}";
	return out;
}

/* File contents, as text if they are text. */
std::string contents_json(const uint8_t *bytes, size_t len, bool may_be_text) {
	if (may_be_text && is_plain_text(bytes, len))
		return "\"text\":\"" + json_escape(macroman_text_to_utf8(bytes, len)) + "\"";
	return "\"data_base64\":\"" + base64_encode(bytes, len) + "\"";
}

/* A name as it is on disk. Some hold control characters, such as the custom icon file's CR. */
std::string name_json(const uint8_t *bytes, size_t len) {
	std::string utf8;
	for (size_t i = 0; i < len; ++i)
		append_utf8(utf8, bytes[i] < 0x80u ? bytes[i] : kMacRomanToUnicode[bytes[i] - 0x80u]);
	return "\"" + json_escape(utf8) + "\"";
}

/* A type or creator code. Codes that do not print, such as 0, come out as a number. */
std::string ostype_json(const uint8_t *p) {
	for (int i = 0; i < 4; ++i) {
		if (p[i] < 0x20u || p[i] == 0x7fu) {
			char hex[16];
			snprintf(hex, sizeof(hex), "\"0x%08X\"", static_cast<unsigned>(read_be32(p)));
			return hex;
		}
	}
	return name_json(p, 4);
}

/* Mac OS local time, in seconds since 1904, without a zone because the disk does not have one. */
std::string mac_time_json(uint32_t secs) {
	int64_t days = secs / 86400u;
	const unsigned rest = secs % 86400u;
	int year = 1904;
	for (;; ++year) {
		const int len = (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)) ? 366 : 365;
		if (days < len)
			break;
		days -= len;
	}
	const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
	const int months[] = { 31, leap ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	int month = 0;
	while (days >= months[month])
		days -= months[month++];
	char buf[80];
	snprintf(buf, sizeof(buf), "\"%04d-%02d-%02dT%02u:%02u:%02u\"", year, month + 1,
	         static_cast<int>(days) + 1, rest / 3600u, rest / 60u % 60u, rest % 60u);
	return buf;
}

/* Never give out an offset past `last`: the next request could not use it. */
std::string page_json(uint64_t total, uint64_t next, bool eof, uint32_t last) {
	const bool cut = !eof && next > last;
	return "\"total\":" + std::to_string(total) + ",\"next_offset\":" +
	       (eof || cut ? "null" : std::to_string(next)) + ",\"eof\":" + (eof ? "true" : "false") +
	       (cut ? ",\"truncated\":\"too-large-to-page\"" : "");
}

/* Header: kind (1 folder, 2 file), alias flag, two zero bytes, type, creator, data fork size or number
 * of items, resource fork size, modification date. Then the bytes asked for, or folder entries:
 * kind (0 file, 1 folder, 2 alias), name length, type, creator, both sizes, date, name. */
bool parse_read_reply(const std::vector<uint8_t> &request, uint16_t flags, bool base64,
                      const std::vector<uint8_t> &reply, std::string *out, std::string *err) {
	const uint32_t offset = read_be32(request.data());
	const uint32_t limit = read_be32(request.data() + 4);
	const uint8_t *p = reply.data();
	const size_t len = reply.size();
	*err = "invalid read reply";
	if (len < NS_GA_READ_HEADER_LEN || p[0] < 1u || p[0] > 2u || p[1] > 1u || p[2] || p[3])
		return false;
	const uint32_t size_a = read_be32(p + 12), size_b = read_be32(p + 16);
	const std::string modified = ",\"modified\":" + mac_time_json(read_be32(p + 20));
	const size_t body = len - NS_GA_READ_HEADER_LEN;

	if (p[0] == 2u) {
		const uint32_t total = flags == NS_GA_READ_RESOURCE_FORK ? size_b : size_a;
		const uint32_t left = offset < total ? total - offset : 0u;
		/* All that was asked for, so that a client that follows next_offset always gets on. */
		if (body != (left < limit ? left : limit))
			return false;
		*out = std::string("{\"kind\":\"file\",\"alias\":") + (p[1] ? "true" : "false") +
		       ",\"type\":" + ostype_json(p + 4) + ",\"creator\":" + ostype_json(p + 8) +
		       ",\"data_size\":" + std::to_string(size_a) +
		       ",\"resource_size\":" + std::to_string(size_b) + modified + "," +
		       page_json(total, static_cast<uint64_t>(offset) + body, body == left,
		                 NS_GA_READ_LAST_BYTE) + "," +
		       contents_json(p + NS_GA_READ_HEADER_LEN, body, flags == NS_GA_READ_DATA_FORK && !base64) + "}";
		return true;
	}

	const uint32_t most = std::min<uint32_t>(limit, NS_GA_READ_MAX_ENTRIES);
	uint32_t count = 0;
	std::string entries;
	for (size_t at = NS_GA_READ_HEADER_LEN; at < len; ++count) {
		static const char *const kKinds[] = { "file", "folder", "alias" };
		const uint8_t *e = p + at;
		if (count == most || len - at < NS_GA_READ_ENTRY_LEN || e[0] > 2u || e[1] == 0u ||
		    e[1] > NS_GA_MAX_NAME_LEN || len - at - NS_GA_READ_ENTRY_LEN < e[1])
			return false;
		entries += std::string(count ? "," : "") + "{\"name\":" + name_json(e + NS_GA_READ_ENTRY_LEN, e[1]) +
		           ",\"kind\":\"" + kKinds[e[0]] + "\"";
		if (e[0] != 1u)
			entries += ",\"type\":" + ostype_json(e + 2) + ",\"creator\":" + ostype_json(e + 6) +
			           ",\"data_size\":" + std::to_string(read_be32(e + 10)) +
			           ",\"resource_size\":" + std::to_string(read_be32(e + 14));
		entries += ",\"modified\":" + mac_time_json(read_be32(e + 18)) + "}";
		at += NS_GA_READ_ENTRY_LEN + e[1];
	}
	/* A short page is the last one: the folder has shrunk if it held more. Unless the page is short
	 * because the agent cannot count any further. */
	const uint64_t next = static_cast<uint64_t>(offset) + count;
	const bool eof = next >= size_a || (count < most && next <= NS_GA_READ_LAST_ITEM);
	*out = "{\"kind\":\"folder\"" + modified + "," +
	       page_json(size_a, next, eof, NS_GA_READ_LAST_ITEM) + ",\"entries\":[" + entries + "]}";
	return true;
}

/* 16-byte big-endian "NSGS" header: magic(4), stage(1), flags(1), reserved(2), error_number(4),
 * text_len(4), followed by MacRoman text bytes. */
bool parse_run_script_reply(const std::vector<uint8_t> &reply, std::string *out, std::string *err) {
	static const char *const kStages[] = { "ok", "compile", "run", "display" };
	const uint8_t *p = reply.data();
	const size_t len = reply.size();
	*err = "invalid run_script reply";
	if (len < NS_GA_SCRIPT_REPLY_HEADER_LEN)
		return false;
	if (read_be32(p) != NS_GA_SCRIPT_REPLY_MAGIC)
		return false;
	const uint8_t stage = p[4];
	const uint8_t flags = p[5];
	const uint16_t reserved = read_be16(p + 6);
	const int32_t error_number = static_cast<int32_t>(read_be32(p + 8));
	const uint32_t text_len = read_be32(p + 12);
	if (stage > NS_GA_SCRIPT_STAGE_DISPLAY ||
	    (flags & ~(NS_GA_SCRIPT_FLAG_TRUNCATED | NS_GA_SCRIPT_FLAG_BLOCKED)) != 0u ||
	    reserved != 0u ||
	    text_len > NS_GA_MAX_SCRIPT_RESULT_BYTES ||
	    NS_GA_SCRIPT_REPLY_HEADER_LEN + static_cast<size_t>(text_len) != len) {
		return false;
	}
	const bool truncated = (flags & NS_GA_SCRIPT_FLAG_TRUNCATED) != 0u;
	const bool blocked = (flags & NS_GA_SCRIPT_FLAG_BLOCKED) != 0u;
	const std::string text_utf8 = macroman_text_to_utf8(p + NS_GA_SCRIPT_REPLY_HEADER_LEN, text_len);
	*out = std::string("{\"stage\":\"") + kStages[stage] +
	       "\",\"error_number\":" + std::to_string(error_number) +
	       ",\"truncated\":" + (truncated ? "true" : "false") +
	       ",\"blocked\":" + (blocked ? "true" : "false") +
	       ",\"result\":\"" + json_escape(text_utf8) + "\"}";
	return true;
}

/* The long reply of a verb as JSON. The bytes are the guest's, so check every one that has a
 * meaning before using it. */
bool parse_long_reply(NsGaVerbId verb, const std::vector<uint8_t> &request, uint16_t flags, bool base64,
                      const std::vector<uint8_t> &reply, std::string *out, std::string *err) {
	if (verb == NS_GA_VERB_READ)
		return parse_read_reply(request, flags, base64, reply, out, err);
	if (verb == NS_GA_VERB_RUN_SCRIPT)
		return parse_run_script_reply(reply, out, err);
	*out = "{\"total\":" + std::to_string(reply.size()) + "," +
	       contents_json(reply.data(), reply.size(), true) + "}";
	return true;
}

bool parse_finder_reply(bool selection, const uint8_t *buf, size_t len, std::string *result_json_out, std::string *err) {
	if (len < NS_GA_REPLY_HEADER_LEN || len > NS_GA_BUF_MAX_LEN) {
		*err = "reply packet length out of range";
		return false;
	}
	const uint32_t magic = read_be32(buf);
	const uint16_t version = read_be16(buf + 4);
	const uint8_t count = buf[6];
	const uint8_t truncated = buf[7];
	if (magic != NS_GA_REPLY_PACKET_MAGIC || version != NS_GA_PACKET_VERSION) {
		*err = "invalid reply packet header";
		return false;
	}
	if (count > NS_GA_MAX_WINDOWS || truncated > 1u) {
		*err = "invalid Finder reply metadata";
		return false;
	}
	size_t off = NS_GA_REPLY_HEADER_LEN;
	std::string out = selection ? "{\"selection\":[" : "{\"windows\":[";
	for (uint8_t i = 0; i < count; ++i) {
		if (selection) {
			// FSSpec identity is volume-local and valid only in this running guest.
			if (off + 7u > len || !buf[off + 6] || buf[off + 6] > NS_GA_MAX_NAME_LEN ||
			    off + 7u + buf[off + 6] > len) {
				*err = "invalid Finder selection entry";
				return false;
			}
			const uint8_t size = buf[off + 6];
			if (i) out.push_back(',');
			out += "{\"vRefNum\":" + std::to_string(read_be_i16(buf + off)) +
			       ",\"parID\":" + std::to_string(static_cast<int32_t>(read_be32(buf + off + 2))) +
			       ",\"name\":\"" + json_escape(macroman_to_utf8(buf + off + 7, size)) + "\"}";
			off += 7u + size;
			continue;
		}
		/* Entry: index(2) + visible(1) + bounds(8) + name_len(1) = 12 bytes + name */
		if (off + 12u > len) {
			*err = "truncated window entry";
			return false;
		}
		const int16_t index = read_be_i16(buf + off);
		const uint8_t visible = buf[off + 2];
		const int16_t top = read_be_i16(buf + off + 3);
		const int16_t left = read_be_i16(buf + off + 5);
		const int16_t bottom = read_be_i16(buf + off + 7);
		const int16_t right = read_be_i16(buf + off + 9);
		const uint8_t name_len = buf[off + 11];
		off += 12u;
		if (visible > 1u || name_len > NS_GA_MAX_WINDOW_NAME || off + name_len > len) {
			*err = "invalid window entry fields";
			return false;
		}
		const std::string name_utf8 = macroman_to_utf8(buf + off, name_len);
		off += name_len;
		if (i > 0)
			out.push_back(',');
		char num[128];
		snprintf(num, sizeof(num),
		         "{\"index\":%d,\"visible\":%s,\"bounds\":{\"top\":%d,\"left\":%d,\"bottom\":%d,\"right\":%d},\"name\":\"",
		         static_cast<int>(index),
		         visible ? "true" : "false",
		         static_cast<int>(top), static_cast<int>(left),
		         static_cast<int>(bottom), static_cast<int>(right));
		out += num;
		out += json_escape(name_utf8);
		out += "\"}";
	}
	if (off != len) {
		*err = "trailing bytes in Finder reply packet";
		return false;
	}
	char tail[64];
	snprintf(tail, sizeof(tail), "],\"count\":%u,\"truncated\":%s}",
	         static_cast<unsigned>(count), truncated ? "true" : "false");
	out += tail;
	*result_json_out = std::move(out);
	return true;
}

/* Global bridge state */
struct BridgeState {
	enum class MailboxState : uint8_t {
		Idle = 0,
		Pending = 1,
		InFlight = 2,
		Completed = 3,
	};

	std::mutex mu;
	std::condition_variable cv;

	bool armed = false;
	char nonce[NS_GA_NONCE_HEX_LEN + 1] = {};

	uint32_t host_epoch = 1u;
	uint32_t next_seq = 1u;

	bool agent_present = false;
	bool has_last_seen_poll = false;
	int64_t last_seen_poll_ms = 0;
	/* From the last accepted poll, so valid only while agent_present. Only for agent_info:
	 * delivery uses the poll in hand. */
	bool agent_reports_verbs = false;
	uint32_t agent_verbs = 0;

	bool has_last_poll_rate = false;
	int64_t last_poll_rate_ms = 0;

	bool has_rpc_clock = false;
	int64_t last_rpc_refill_ms = 0;
	int rpc_tokens = NS_GA_RPC_BUCKET_CAP;

	uint32_t invalid_buf_refusals = 0;
	uint32_t bad_nonce_refusals = 0;

	MailboxState state = MailboxState::Idle;
	uint32_t active_seq = 0;
	uint32_t active_epoch = 0;
	NsGaVerbId active_verb = NS_GA_VERB_NONE;
	std::string active_verb_name;
	uint16_t active_flags = 0;
	bool active_base64 = false;
	std::vector<uint8_t> active_packet;
	std::string active_nonce;
	std::vector<uint8_t> active_content;
	std::vector<uint8_t> reply_content;
	int64_t active_deadline_ms = 0;
	bool cancel_requested = false;

	/* The host gave up on a request the guest had taken, and the agent has not polled since. It
	 * runs one request at a time, so only a poll shows that the old one is over. */
	bool unconfirmed_stop = false;
	int64_t unconfirmed_since_ms = 0;
	uint32_t stop_grace_ms = NS_GA_STOP_GRACE_MS;

	/* Script-only two-way writable Shared Folder reservation state (#353): stays true after an
	 * unconfirmed stop or snapshot save during run_script until the next clean idle poll, guest
	 * restart, or snapshot restore. */
	bool script_writable_share_unconfirmed = false;
	GuestAgentHasWritableShareFn writable_share_hook = nullptr;
	void *writable_share_opaque = nullptr;

	bool done_ok = false;
	std::string done_outcome;
	bool done_has_os_err = false;
	int16_t done_os_err = 0;
	std::string done_result_json;
	std::string done_detail;
	bool done_started = false;
	bool done_stopped = true;
};

BridgeState g_bridge;

/* End the active request. The caller of ns_guest_agent_rpc_request wakes up and frees the slot. */
void complete_locked(const char *outcome, bool has_os_err, int16_t os_err,
                     std::string result_json, const std::string &detail, bool stopped = true) {
	g_bridge.done_started = g_bridge.state == BridgeState::MailboxState::InFlight;
	g_bridge.done_stopped = stopped || !g_bridge.done_started;
	if (!g_bridge.done_stopped) {
		g_bridge.unconfirmed_stop = true;
		if (g_bridge.active_verb == NS_GA_VERB_RUN_SCRIPT)
			g_bridge.script_writable_share_unconfirmed = true;
	}
	g_bridge.state = BridgeState::MailboxState::Completed;
	g_bridge.done_ok = strcmp(outcome, "ok") == 0;
	g_bridge.done_outcome = outcome;
	g_bridge.done_has_os_err = has_os_err;
	g_bridge.done_os_err = os_err;
	g_bridge.done_result_json = std::move(result_json);
	g_bridge.done_detail = detail;
	g_bridge.cv.notify_all();
}

void free_mailbox_locked() {
	g_bridge.state = BridgeState::MailboxState::Idle;
	g_bridge.active_seq = 0u;
	g_bridge.active_verb = NS_GA_VERB_NONE;
	g_bridge.active_nonce.clear();
	g_bridge.active_packet.clear();
	std::vector<uint8_t>().swap(g_bridge.active_content);
	std::vector<uint8_t>().swap(g_bridge.reply_content);
	g_bridge.done_result_json.clear();
	g_bridge.cancel_requested = false;
}

void agent_alive_locked(int64_t now_ms) {
	g_bridge.agent_present = true;
	g_bridge.has_last_seen_poll = true;
	g_bridge.last_seen_poll_ms = now_ms;
}

bool should_stop_locked(int64_t now_ms) {
	return g_bridge.cancel_requested || now_ms >= g_bridge.active_deadline_ms;
}

bool poll_reports_verbs(uint32_t d3) {
	return (d3 & ~static_cast<uint32_t>(NS_GA_POLL_VERBS_MASK)) == NS_GA_POLL_CAPS;
}

/* Verbs the polling agent can run, one bit per verb id. */
uint32_t poll_verbs(uint32_t d3) {
	if (poll_reports_verbs(d3))
		return d3 & NS_GA_POLL_VERBS_MASK;
	return NS_GA_LEGACY_VERBS |
	       (d3 == NS_GA_POLL_SELECTION ? 1u << NS_GA_VERB_GET_FINDER_SELECTION : 0u);
}

bool agent_seen_recently_locked(int64_t now_ms) {
	return g_bridge.agent_present && g_bridge.has_last_seen_poll &&
	       now_ms - g_bridge.last_seen_poll_ms <= NS_GA_HEARTBEAT_STALE_MS;
}

const char *const kAgentAbsent = "no guest agent poll observed in current boot generation";
const char *const kAgentLost =
	"SheepStation Agent stopped responding during an earlier request. In Mac OS 9, open it from the "
	"Startup Items folder in the System Folder, run Setup Agent, or restart";

/* Whether an agent is there, the same for every caller: nullptr, or why not. An agent at work does not
 * poll, so for a while silence proves nothing. */
const char *agent_missing_locked(int64_t now_ms) {
	if (g_bridge.state == BridgeState::MailboxState::InFlight)
		return nullptr;
	if (g_bridge.agent_present && g_bridge.unconfirmed_stop) {
		const int64_t quiet_since = std::max(g_bridge.last_seen_poll_ms, g_bridge.unconfirmed_since_ms);
		return now_ms - quiet_since > NS_GA_LOST_MS ? kAgentLost : nullptr;
	}
	return agent_seen_recently_locked(now_ms) ? nullptr : kAgentAbsent;
}

/* The agent's own claim, so as cooperative as its replies. */
std::string agent_info_json_locked() {
	static const struct { NsGaVerbId id; const char *name; } kVerbs[] = {
		{ NS_GA_VERB_OPEN, "open" },
		{ NS_GA_VERB_QUIT, "quit" },
		{ NS_GA_VERB_ACTIVATE, "activate" },
		{ NS_GA_VERB_LIST_FINDER_WINDOWS, "list_finder_windows" },
		{ NS_GA_VERB_GET_FINDER_SELECTION, "get_finder_selection" },
		{ NS_GA_VERB_READ, "read" },
		{ NS_GA_VERB_RUN_SCRIPT, "run_script" },
	};
	std::string out = "{\"reported\":";
	out += g_bridge.agent_reports_verbs ? "true" : "false";
	out += ",\"verbs\":[";
	bool first = true;
	for (const auto &verb : kVerbs) {
		if (!(g_bridge.agent_verbs & (1u << verb.id)))
			continue;
		if (!first)
			out += ",";
		first = false;
		out += std::string("\"") + verb.name + "\"";
	}
	return out + "]}";
}

bool rpc_rate_allow_locked(int64_t now_ms) {
	if (!g_bridge.has_rpc_clock) {
		g_bridge.has_rpc_clock = true;
		g_bridge.last_rpc_refill_ms = now_ms;
		g_bridge.rpc_tokens = NS_GA_RPC_BUCKET_CAP;
	} else if (now_ms > g_bridge.last_rpc_refill_ms) {
		const int64_t elapsed = now_ms - g_bridge.last_rpc_refill_ms;
		const int64_t added = elapsed / NS_GA_RPC_BUCKET_REFILL_MS;
		if (added > 0) {
			const int next = g_bridge.rpc_tokens + static_cast<int>(added);
			g_bridge.rpc_tokens = next > NS_GA_RPC_BUCKET_CAP ? static_cast<int>(NS_GA_RPC_BUCKET_CAP) : next;
			g_bridge.last_rpc_refill_ms += added * NS_GA_RPC_BUCKET_REFILL_MS;
		}
	}
	if (g_bridge.rpc_tokens <= 0)
		return false;
	--g_bridge.rpc_tokens;
	return true;
}

/* "stale-session" says that this is no longer the same Mac session, so clients must start again.
 * "interrupted" is for a request that ended early in a session that goes on. */
void end_active_locked(const char *outcome, const char *detail, bool stopped) {
	if (g_bridge.state == BridgeState::MailboxState::Pending ||
	    g_bridge.state == BridgeState::MailboxState::InFlight)
		complete_locked(outcome, false, 0, "", detail, stopped);
}

/* "seq=<u32> [off=<u32> ]nonce=<32-hex>" after the command word. */
bool parse_transfer_args(const char *cur, const char *end, uint32_t *seq, uint32_t *off,
                         const char **nonce) {
	const char *const names[] = { "seq=", off ? "off=" : nullptr };
	uint32_t *const values[] = { seq, off };
	for (int i = 0; i < 2; ++i) {
		if (!names[i])
			continue;
		if (end - cur < 4 || memcmp(cur, names[i], 4) != 0)
			return false;
		cur += 4;
		const char *sp = static_cast<const char *>(memchr(cur, ' ', static_cast<size_t>(end - cur)));
		if (!sp || !parse_u32_strict(cur, static_cast<size_t>(sp - cur), values[i]))
			return false;
		cur = sp + 1;
	}
	if (static_cast<size_t>(end - cur) != 6u + NS_GA_NONCE_HEX_LEN || memcmp(cur, "nonce=", 6) != 0)
		return false;
	*nonce = cur + 6;
	return ns_guest_agent_nonce_valid(*nonce, NS_GA_NONCE_HEX_LEN) != 0;
}

/* more, part and check: what an agent calls while it runs a long verb (#353). Anything but
 * NS_GA_RESULT_OK tells it to stop. Never log the bytes: they can be file contents. */
void dispatch_transfer(char command, uint32_t seq, uint32_t off, const char *nonce,
                       const uint32_t in[4], int64_t now_ms, const GuestAgentMemOps *mem_ops,
                       uint32_t out_regs[4]) {
	std::lock_guard<std::mutex> lk(g_bridge.mu);
	if (!g_bridge.armed) {
		out_regs[0] = NS_GA_RESULT_UNARMED;
		return;
	}
	if (in[0] != NS_GA_PROTO_MAGIC || in[3] != seq)
		return;
	if (memcmp(nonce, g_bridge.nonce, NS_GA_NONCE_HEX_LEN) != 0) {
		out_regs[0] = NS_GA_RESULT_BAD_NONCE;
		return;
	}
	/* Still there, even if its request is over. After a restore only a poll shows which agent it is. */
	if (g_bridge.agent_present)
		g_bridge.last_seen_poll_ms = now_ms;
	/* A new session ends the active request, so its state covers the epoch too. */
	if (g_bridge.state != BridgeState::MailboxState::InFlight || seq != g_bridge.active_seq ||
	    !is_long_verb(g_bridge.active_verb))
		return;
	/* part only stops on an explicit cancel so a script finishing right at its deadline can still
	 * deliver its reply within the grace window; check and more stop on the deadline too. */
	if (command == 'p') {
		if (g_bridge.cancel_requested) {
			out_regs[0] = NS_GA_RESULT_STOP;
			return;
		}
	} else if (should_stop_locked(now_ms)) {
		out_regs[0] = NS_GA_RESULT_STOP;
		return;
	}

	if (command == 'c') {
		out_regs[0] = NS_GA_RESULT_OK;
		out_regs[1] = static_cast<uint32_t>(g_bridge.active_deadline_ms - now_ms);
		return;
	}

	if (command == 'm') {
		const size_t total = g_bridge.active_content.size();
		if (off >= total)
			return;
		uint8_t *const buf = ns_guest_agent_validate_span(
			in[1], in[2], NS_GA_BUF_MIN_LEN, NS_GA_BUF_MAX_LEN, VMGB_ACCESS_WRITE, mem_ops);
		if (!buf) {
			out_regs[0] = NS_GA_RESULT_INVALID_BUF;
			return;
		}
		const size_t len = total - off < in[2] ? total - off : in[2];
		memcpy(buf, g_bridge.active_content.data() + off, len);
		out_regs[0] = NS_GA_RESULT_OK;
		out_regs[1] = off;
		out_regs[2] = static_cast<uint32_t>(len);
		return;
	}

	const uint8_t *const buf = ns_guest_agent_validate_span(
		in[1], in[2], 1u, NS_GA_BUF_MAX_LEN, VMGB_ACCESS_READ, mem_ops);
	if (!buf) {
		out_regs[0] = NS_GA_RESULT_INVALID_BUF;
		return;
	}
	/* The agent learns from this call that its request is over, but it may still be working. */
	if (off != g_bridge.reply_content.size()) {
		complete_locked("refused", false, 0, "", "reply-out-of-order", false);
		return;
	}
	if (in[2] > NS_GA_MAX_LONG_REPLY - g_bridge.reply_content.size()) {
		complete_locked("refused", false, 0, "", "reply-too-long", false);
		return;
	}
	g_bridge.reply_content.insert(g_bridge.reply_content.end(), buf, buf + in[2]);
	out_regs[0] = NS_GA_RESULT_OK;
}

} // namespace

extern "C" int ns_guest_agent_nonce_valid(const char *nonce, size_t len) {
	if (!nonce || len != NS_GA_NONCE_HEX_LEN)
		return 0;
	for (size_t i = 0; i < len; ++i) {
		const char c = nonce[i];
		const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
		if (!ok)
			return 0;
	}
	return 1;
}

extern "C" void ns_guest_agent_pack_nonce_part(const char *expected_nonce,
                                               uint32_t part,
                                               uint32_t out_regs[4]) {
	out_regs[0] = out_regs[1] = out_regs[2] = out_regs[3] = 0u;
	if (!expected_nonce || part >= NS_GA_NONCE_PARTS ||
	    !ns_guest_agent_nonce_valid(expected_nonce, strlen(expected_nonce))) {
		return;
	}
	const size_t offset = static_cast<size_t>(part) * NS_GA_NONCE_CHUNK_LEN;
	if (offset >= NS_GA_NONCE_HEX_LEN)
		return;
	const size_t rem = NS_GA_NONCE_HEX_LEN - offset;
	const size_t chunk_len = rem < NS_GA_NONCE_CHUNK_LEN ? rem : static_cast<size_t>(NS_GA_NONCE_CHUNK_LEN);
	out_regs[0] = NS_GA_NONCE_MAGIC | (part << 8) | static_cast<uint32_t>(chunk_len);
	for (size_t i = 0; i < chunk_len; ++i) {
		const unsigned idx = 1u + static_cast<unsigned>(i / 4u);
		const unsigned shift = 24u - 8u * static_cast<unsigned>(i % 4u);
		out_regs[idx] |= static_cast<uint32_t>(static_cast<unsigned char>(expected_nonce[offset + i])) << shift;
	}
}

extern "C" void ns_guest_agent_configure(bool armed, const char *nonce_32hex) {
	std::lock_guard<std::mutex> lk(g_bridge.mu);
	memset(g_bridge.nonce, 0, sizeof(g_bridge.nonce));
	g_bridge.armed = false;
	if (armed && nonce_32hex && ns_guest_agent_nonce_valid(nonce_32hex, strlen(nonce_32hex))) {
		memcpy(g_bridge.nonce, nonce_32hex, NS_GA_NONCE_HEX_LEN);
		g_bridge.nonce[NS_GA_NONCE_HEX_LEN] = '\0';
		g_bridge.armed = true;
	}
}

extern "C" void ns_guest_agent_reset_guest_session(void) {
	std::lock_guard<std::mutex> lk(g_bridge.mu);
	g_bridge.agent_present = false;
	g_bridge.has_last_seen_poll = false;
	g_bridge.last_seen_poll_ms = 0;
	g_bridge.has_last_poll_rate = false;
	g_bridge.last_poll_rate_ms = 0;
	g_bridge.has_rpc_clock = false;
	g_bridge.rpc_tokens = NS_GA_RPC_BUCKET_CAP;
	++g_bridge.host_epoch;
	if (g_bridge.host_epoch == 0u)
		g_bridge.host_epoch = 1u;
	g_bridge.unconfirmed_stop = false;
	g_bridge.script_writable_share_unconfirmed = false;
	end_active_locked("stale-session", "guest session reset", true);
}

extern "C" void ns_guest_agent_prepare_snapshot_quiesce(void) {
	std::lock_guard<std::mutex> lk(g_bridge.mu);
	/* The Mac runs on after a save, or until it hibernates, and so does the work. */
	end_active_locked("interrupted", "the Mac was being saved; try again", false);
}

extern "C" void ns_guest_agent_on_snapshot_restore(void) {
	std::lock_guard<std::mutex> lk(g_bridge.mu);
	g_bridge.agent_present = false;
	g_bridge.has_last_seen_poll = false;
	g_bridge.last_seen_poll_ms = 0;
	g_bridge.has_last_poll_rate = false;
	g_bridge.last_poll_rate_ms = 0;
	++g_bridge.host_epoch;
	if (g_bridge.host_epoch == 0u)
		g_bridge.host_epoch = 1u;
	end_active_locked("stale-session", "snapshot restore invalidated session", false);
	/* A restored snapshot replaces guest state cleanly, so a pre-restore unconfirmed script no
	 * longer threatens new writable Shared Folders. */
	g_bridge.script_writable_share_unconfirmed = false;
}

extern "C" void ns_guest_agent_set_writable_share_hook(GuestAgentHasWritableShareFn fn, void *opaque) {
	std::lock_guard<std::mutex> lk(g_bridge.mu);
	g_bridge.writable_share_hook = fn;
	g_bridge.writable_share_opaque = opaque;
}

extern "C" bool ns_guest_agent_commit_writable_share(GuestAgentWritableShareCommitFn commit,
                                                      void *opaque,
                                                      char *err_buf,
                                                      size_t err_cap) {
	if (!commit) {
		if (err_buf && err_cap > 0)
			snprintf(err_buf, err_cap, "Missing ExtFS commit callback.");
		return false;
	}
	std::lock_guard<std::mutex> lk(g_bridge.mu);
	const bool script_active =
		(g_bridge.state == BridgeState::MailboxState::Pending ||
		 g_bridge.state == BridgeState::MailboxState::InFlight) &&
		g_bridge.active_verb == NS_GA_VERB_RUN_SCRIPT;
	if (script_active || g_bridge.script_writable_share_unconfirmed) {
		if (err_buf && err_cap > 0) {
			snprintf(err_buf, err_cap,
			         "Cannot add a writable Shared Folder while an AppleScript is running or unconfirmed.");
		}
		return false;
	}
	return commit(opaque);
}

extern "C" bool ns_guest_agent_is_armed(void) {
	std::lock_guard<std::mutex> lk(g_bridge.mu);
	return g_bridge.armed;
}

extern "C" bool ns_guest_agent_is_present(void) {
	std::lock_guard<std::mutex> lk(g_bridge.mu);
	return g_bridge.agent_present;
}

extern "C" uint8_t *ns_guest_agent_validate_span(uint32_t ptr,
                                                 uint32_t len,
                                                 uint32_t min_len,
                                                 uint32_t max_len,
                                                 int access,
                                                 const GuestAgentMemOps *mem_ops) {
	if (!mem_ops || !mem_ops->resolve_span)
		return nullptr;
	if (len < min_len || len > max_len || len == 0)
		return nullptr;
	if ((ptr & 1u) != 0u)
		return nullptr;
	if (static_cast<uint64_t>(ptr & 0xfffu) + static_cast<uint64_t>(len) > 0x1000ULL)
		return nullptr;
	const uint64_t end64 = static_cast<uint64_t>(ptr) + static_cast<uint64_t>(len);
	if (end64 > 0x100000000ULL)
		return nullptr;
	if (span_overlaps(ptr, len, mem_ops->rom_base, mem_ops->rom_area_size) ||
	    span_overlaps(ptr, len, mem_ops->sheepmem_base, mem_ops->sheepmem_size) ||
	    span_overlaps(ptr, len, mem_ops->kernel_data_base, mem_ops->kernel_area_size) ||
	    span_overlaps(ptr, len, mem_ops->kernel_data2_base, mem_ops->kernel_area_size)) {
		return nullptr;
	}
	if (mem_ops->is_mmio && mem_ops->is_mmio(ptr, len, mem_ops->opaque))
		return nullptr;

	const bool logical_mapped = mem_ops->paged_vm_active
		? (mem_ops->is_logical_mapped ? mem_ops->is_logical_mapped(ptr, len, mem_ops->opaque) : true)
		: false;
	if (!guest_ptr_ok_vm(ptr, mem_ops->ram_base, mem_ops->ram_size,
	                     mem_ops->paged_vm_active, logical_mapped)) {
		return nullptr;
	}
	if (!guest_range_ok_vm(ptr + len - 1u, mem_ops->ram_base, mem_ops->ram_size,
	                       mem_ops->paged_vm_active, logical_mapped)) {
		return nullptr;
	}

	return mem_ops->resolve_span(ptr, len, access, mem_ops->opaque);
}

extern "C" int ns_guest_agent_dispatch_0xfe67(const char *str,
                                              size_t len,
                                              uint32_t in_d0,
                                              uint32_t in_d1,
                                              uint32_t in_d2,
                                              uint32_t in_d3,
                                              int64_t now_ms,
                                              const GuestAgentMemOps *mem_ops,
                                              uint32_t out_regs[4]) {
	if (!out_regs)
		return 0;
	if (!str || len < kPrefixLen || memcmp(str, kPrefix, kPrefixLen) != 0)
		return 0;

	out_regs[0] = NS_GA_RESULT_REJECTED;
	out_regs[1] = 0u;
	out_regs[2] = 0u;
	out_regs[3] = 0u;

	const char *p = str + kPrefixLen;
	const size_t rem = len - kPrefixLen;

	/* 1. "[SHEEPSTATION-AGENT]nonce part=<0|1|2>" */
	if (rem == 12u && memcmp(p, "nonce part=", 11u) == 0 &&
	    p[11] >= '0' && p[11] <= '2') {
		std::lock_guard<std::mutex> lk(g_bridge.mu);
		if (!g_bridge.armed) {
			out_regs[0] = out_regs[1] = out_regs[2] = out_regs[3] = 0u;
			return 1;
		}
		ns_guest_agent_pack_nonce_part(g_bridge.nonce, static_cast<uint32_t>(p[11] - '0'), out_regs);
		return 1;
	}

	/* 2. "[SHEEPSTATION-AGENT]poll nonce=<32-hex>" */
	if (rem == 11u + NS_GA_NONCE_HEX_LEN && memcmp(p, "poll nonce=", 11u) == 0) {
		const char *nonce_tok = p + 11u;
		if (!ns_guest_agent_nonce_valid(nonce_tok, NS_GA_NONCE_HEX_LEN)) {
			out_regs[0] = NS_GA_RESULT_REJECTED;
			return 1;
		}

		std::lock_guard<std::mutex> lk(g_bridge.mu);
		if (!g_bridge.armed) {
			out_regs[0] = NS_GA_RESULT_UNARMED;
			return 1;
		}
		if (in_d0 != NS_GA_PROTO_MAGIC || (in_d3 != 0u && in_d3 != NS_GA_POLL_SELECTION &&
		                                    !poll_reports_verbs(in_d3))) {
			out_regs[0] = NS_GA_RESULT_REJECTED;
			return 1;
		}
		if (memcmp(nonce_tok, g_bridge.nonce, NS_GA_NONCE_HEX_LEN) != 0) {
			if (g_bridge.bad_nonce_refusals < 8u) {
				++g_bridge.bad_nonce_refusals;
				fprintf(stderr, "[GUEST-AGENT] poll refused: nonce mismatch (#%u)\n",
				        g_bridge.bad_nonce_refusals);
			}
			out_regs[0] = NS_GA_RESULT_BAD_NONCE;
			return 1;
		}
		if (g_bridge.has_last_poll_rate &&
		    now_ms - g_bridge.last_poll_rate_ms < NS_GA_POLL_COOLDOWN_MS) {
			out_regs[0] = NS_GA_RESULT_RATE_LIMITED;
			return 1;
		}
		g_bridge.has_last_poll_rate = true;
		g_bridge.last_poll_rate_ms = now_ms;

		/* Validate guest buffer pointer & capacity BEFORE delivering any request
		 * and BEFORE advertising agent presence. Zero guest RAM written on failure. */
		uint8_t *const guest_buf = ns_guest_agent_validate_span(
			in_d1, in_d2, NS_GA_BUF_MIN_LEN, NS_GA_BUF_MAX_LEN,
			VMGB_ACCESS_WRITE, mem_ops);
		if (!guest_buf) {
			if (g_bridge.invalid_buf_refusals < 8u) {
				++g_bridge.invalid_buf_refusals;
				fprintf(stderr, "[GUEST-AGENT] poll refused: invalid buffer ptr=0x%08x len=%u (#%u)\n",
				        (unsigned)in_d1, (unsigned)in_d2, g_bridge.invalid_buf_refusals);
			}
			out_regs[0] = NS_GA_RESULT_INVALID_BUF;
			return 1;
		}

		agent_alive_locked(now_ms);
		g_bridge.unconfirmed_stop = false;
		if (g_bridge.state != BridgeState::MailboxState::Pending ||
		    g_bridge.active_verb != NS_GA_VERB_RUN_SCRIPT) {
			g_bridge.script_writable_share_unconfirmed = false;
		}
		g_bridge.agent_reports_verbs = poll_reports_verbs(in_d3);
		g_bridge.agent_verbs = poll_verbs(in_d3);

		/* The agent polls only between requests, so it gave this one up, or was started again. */
		if (g_bridge.state == BridgeState::MailboxState::InFlight)
			complete_locked("interrupted", false, 0, "", "SheepStation Agent gave up the request or was started again");

		if (g_bridge.state == BridgeState::MailboxState::Pending) {
			/* Bind capability to the actual recipient, not a previous heartbeat.
			 * An old agent's unknown-verb paramErr would be indistinguishable
			 * from Finder's own blank-desktop error. */
			if (!(poll_verbs(in_d3) & (1u << g_bridge.active_verb))) {
				/* No released agent has the selection verb, so an update would not add it. */
				complete_locked("refused", false, 0, "",
				                g_bridge.active_verb == NS_GA_VERB_GET_FINDER_SELECTION
				                    ? "selection-unsupported" : "agent-outdated");
				out_regs[0] = NS_GA_RESULT_IDLE;
				return 1;
			}
			const size_t pkt_len = g_bridge.active_packet.size();
			if (pkt_len == 0 || pkt_len > in_d2) {
				out_regs[0] = NS_GA_RESULT_INVALID_BUF;
				return 1;
			}
			memcpy(guest_buf, g_bridge.active_packet.data(), pkt_len);
			g_bridge.state = BridgeState::MailboxState::InFlight;
			out_regs[0] = NS_GA_RESULT_OK;
			out_regs[1] = g_bridge.active_seq;
			out_regs[2] = static_cast<uint32_t>(pkt_len);
			out_regs[3] = (static_cast<uint32_t>(g_bridge.active_verb) << 16) |
			              static_cast<uint32_t>(g_bridge.active_flags);
			return 1;
		}

		out_regs[0] = NS_GA_RESULT_IDLE;
		return 1;
	}

	/* 3. "[SHEEPSTATION-AGENT]more|part seq=<u32> off=<u32> nonce=<32-hex>" and "check seq= nonce=" */
	for (const char *word : { "more ", "part ", "check " }) {
		const size_t n = strlen(word);
		if (rem <= n || memcmp(p, word, n) != 0)
			continue;
		uint32_t seq = 0, off = 0;
		const char *nonce_tok = nullptr;
		const uint32_t in[4] = { in_d0, in_d1, in_d2, in_d3 };
		if (parse_transfer_args(p + n, p + rem, &seq, word[0] == 'c' ? nullptr : &off, &nonce_tok))
			dispatch_transfer(word[0], seq, off, nonce_tok, in, now_ms, mem_ops, out_regs);
		return 1;
	}

	/* 4. "[SHEEPSTATION-AGENT]reply seq=<u32> status=<ok|err> oserr=<i16> nonce=<32-hex>" */
	if (rem > 10u && memcmp(p, "reply seq=", 10u) == 0) {
		const char *cur = p + 10u;
		const char *end = p + rem;
		const char *sp1 = static_cast<const char *>(memchr(cur, ' ', static_cast<size_t>(end - cur)));
		uint32_t seq = 0;
		if (!sp1 || !parse_u32_strict(cur, static_cast<size_t>(sp1 - cur), &seq)) {
			out_regs[0] = NS_GA_RESULT_REJECTED;
			return 1;
		}
		cur = sp1 + 1;
		if (end - cur < 8 || memcmp(cur, "status=", 7) != 0) {
			out_regs[0] = NS_GA_RESULT_REJECTED;
			return 1;
		}
		cur += 7;
		const char *sp2 = static_cast<const char *>(memchr(cur, ' ', static_cast<size_t>(end - cur)));
		if (!sp2) {
			out_regs[0] = NS_GA_RESULT_REJECTED;
			return 1;
		}
		bool status_ok = false;
		const size_t st_len = static_cast<size_t>(sp2 - cur);
		if (st_len == 2 && memcmp(cur, "ok", 2) == 0)
			status_ok = true;
		else if (st_len == 3 && memcmp(cur, "err", 3) == 0)
			status_ok = false;
		else {
			out_regs[0] = NS_GA_RESULT_REJECTED;
			return 1;
		}
		cur = sp2 + 1;
		if (end - cur < 7 || memcmp(cur, "oserr=", 6) != 0) {
			out_regs[0] = NS_GA_RESULT_REJECTED;
			return 1;
		}
		cur += 6;
		const char *sp3 = static_cast<const char *>(memchr(cur, ' ', static_cast<size_t>(end - cur)));
		int16_t oserr = 0;
		if (!sp3 || !parse_i16_strict(cur, static_cast<size_t>(sp3 - cur), &oserr)) {
			out_regs[0] = NS_GA_RESULT_REJECTED;
			return 1;
		}
		cur = sp3 + 1;
		if (static_cast<size_t>(end - cur) != 6u + NS_GA_NONCE_HEX_LEN ||
		    memcmp(cur, "nonce=", 6) != 0) {
			out_regs[0] = NS_GA_RESULT_REJECTED;
			return 1;
		}
		const char *nonce_tok = cur + 6;
		if (!ns_guest_agent_nonce_valid(nonce_tok, NS_GA_NONCE_HEX_LEN)) {
			out_regs[0] = NS_GA_RESULT_REJECTED;
			return 1;
		}

		std::lock_guard<std::mutex> lk(g_bridge.mu);
		if (!g_bridge.armed) {
			out_regs[0] = NS_GA_RESULT_UNARMED;
			return 1;
		}
		if (in_d0 != NS_GA_PROTO_MAGIC || in_d3 != seq) {
			out_regs[0] = NS_GA_RESULT_REJECTED;
			return 1;
		}
		if (memcmp(nonce_tok, g_bridge.nonce, NS_GA_NONCE_HEX_LEN) != 0) {
			out_regs[0] = NS_GA_RESULT_BAD_NONCE;
			return 1;
		}
		/* An authenticated reply proves the cooperative agent is alive right now;
		 * refresh the heartbeat timestamp so verbs taking >5s do not leave the very
		 * next RPC falsely seeing stale last_seen_poll_ms -> agent-absent. */
		agent_alive_locked(now_ms);
		if (g_bridge.state != BridgeState::MailboxState::InFlight ||
		    seq != g_bridge.active_seq ||
		    g_bridge.active_epoch != g_bridge.host_epoch) {
			out_regs[0] = NS_GA_RESULT_REJECTED;
			return 1;
		}

		if (is_long_verb(g_bridge.active_verb)) {
			/* D2 repeats the length, so a lost part cannot pass for a short reply. */
			if (in_d1 != 0u || in_d2 != (status_ok ? g_bridge.reply_content.size() : 0u)) {
				complete_locked("refused", false, 0, "", "reply-length-mismatch");
				return 1;
			}
			if (g_bridge.cancel_requested) {
				complete_locked("cancelled", false, 0, "",
				                status_ok ? "finished before it could stop" : "stopped");
			} else if (oserr == NS_GA_ERR_STOPPED && now_ms >= g_bridge.active_deadline_ms) {
				complete_locked("timeout", false, 0, "", "stopped at the time limit");
			} else if (status_ok && oserr == 0) {
				std::string result_json, parse_err;
				if (!parse_long_reply(g_bridge.active_verb, g_bridge.active_content,
				                      g_bridge.active_flags, g_bridge.active_base64,
				                      g_bridge.reply_content, &result_json, &parse_err)) {
					complete_locked("refused", false, 0, "", parse_err);
					return 1;
				}
				complete_locked("ok", true, 0, std::move(result_json), "ok");
			} else {
				const int16_t code = oserr != 0 ? oserr : -1;
				complete_locked("guest-error", true, code, "",
				                "guest-error(" + std::to_string(code) + ")");
			}
			out_regs[0] = NS_GA_RESULT_OK;
			return 1;
		}

		/* Check reply payload rules before consuming mailbox. */
		const bool selection = g_bridge.active_verb == NS_GA_VERB_GET_FINDER_SELECTION;
		if (status_ok && oserr == 0 && (selection || g_bridge.active_verb == NS_GA_VERB_LIST_FINDER_WINDOWS)) {
			if (in_d1 == 0u || in_d2 < NS_GA_REPLY_HEADER_LEN || in_d2 > NS_GA_BUF_MAX_LEN) {
				out_regs[0] = NS_GA_RESULT_INVALID_BUF;
				return 1;
			}
			const uint8_t *const guest_buf = ns_guest_agent_validate_span(
				in_d1, in_d2, NS_GA_REPLY_HEADER_LEN, NS_GA_BUF_MAX_LEN,
				VMGB_ACCESS_READ, mem_ops);
			if (!guest_buf) {
				out_regs[0] = NS_GA_RESULT_INVALID_BUF;
				return 1;
			}
			std::string result_json;
			std::string parse_err;
			if (!parse_finder_reply(selection, guest_buf, in_d2, &result_json, &parse_err)) {
				complete_locked("refused", false, 0, "", parse_err);
				out_regs[0] = NS_GA_RESULT_REJECTED;
				return 1;
			}
			complete_locked("ok", true, 0, std::move(result_json), "ok");
			out_regs[0] = NS_GA_RESULT_OK;
			return 1;
		}

		/* Non-list or error replies MUST pass D1=0, D2=0 so host skips buffer read. */
		if (in_d1 != 0u || in_d2 != 0u) {
			out_regs[0] = NS_GA_RESULT_INVALID_BUF;
			return 1;
		}

		if (status_ok && oserr == 0) {
			complete_locked("ok", true, 0, "{\"verb\":\"" + g_bridge.active_verb_name + "\"}", "ok");
		} else {
			const int16_t code = oserr != 0 ? oserr : -1;
			complete_locked("guest-error", true, code, "",
			                "guest-error(" + std::to_string(code) + ")");
		}
		out_regs[0] = NS_GA_RESULT_OK;
		return 1;
	}

	out_regs[0] = NS_GA_RESULT_REJECTED;
	return 1;
}

extern "C" int64_t ns_guest_agent_now_ms(void) {
	return static_cast<int64_t>(
		std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now().time_since_epoch())
			.count());
}

/* Costs the guest nothing and leaves the mailbox alone, so it takes no rate-limit token: asking
 * must not use up a client's agent requests. */
static std::string agent_info_reply(const std::string &nonce, int64_t now_ms) {
	std::lock_guard<std::mutex> lk(g_bridge.mu);
	if (!g_bridge.armed)
		return format_rpc_reply(false, nonce, "refused", false, 0, "", "agent-unarmed");
	if (const char *missing = agent_missing_locked(now_ms))
		return format_rpc_reply(false, nonce, "agent-absent", false, 0, "", missing);
	return format_rpc_reply(true, nonce, "ok", false, 0, agent_info_json_locked(), "ok");
}

/* Like agent_info, no token and no slot: a cancel must get through while the slot is taken. It names
 * its request, so it cannot stop someone else's. found=false can also mean "not here yet". */
static std::string cancel_reply(const std::string &nonce, const std::string &target) {
	std::lock_guard<std::mutex> lk(g_bridge.mu);
	if (!g_bridge.armed)
		return format_rpc_reply(false, nonce, "refused", false, 0, "", "agent-unarmed");
	const bool pending = g_bridge.state == BridgeState::MailboxState::Pending;
	const bool found = (pending || (g_bridge.state == BridgeState::MailboxState::InFlight &&
	                                is_long_verb(g_bridge.active_verb))) &&
	                   g_bridge.active_nonce == target;
	if (found) {
		g_bridge.cancel_requested = true;
		if (pending)
			complete_locked("cancelled", false, 0, "", "cancelled before it started");
		g_bridge.cv.notify_all();
	}
	return format_rpc_reply(true, nonce, "ok", false, 0,
	                        found ? "{\"found\":true}" : "{\"found\":false}", "ok");
}

std::string ns_guest_agent_rpc_busy(const std::string &request_json)
{
	ParsedAgentRequest req;
	std::string err;
	const bool valid = parse_rpc_request_json(request_json, &req, &err);
	if (valid && req.verb == NS_GA_VERB_AGENT_INFO)
		return agent_info_reply(req.has_nonce ? req.caller_nonce : "", ns_guest_agent_now_ms());
	if (valid && req.verb == NS_GA_VERB_CANCEL)
		return cancel_reply(req.has_nonce ? req.caller_nonce : "", req.cancel_nonce);
	return format_rpc_reply(false, valid && req.has_nonce ? req.caller_nonce : "",
	                        "agent-busy", false, 0, "", "guest agent worker pool busy");
}

std::string ns_guest_agent_rpc_request(const std::string &request_json,
                                       GuestAgentWakeCpuFn wake_cpu,
                                       void *wake_opaque,
                                       int64_t (*now_ms_fn)(void *),
                                       void *now_opaque) {
	const int64_t now_ms = now_ms_fn ? now_ms_fn(now_opaque) : ns_guest_agent_now_ms();

	ParsedAgentRequest req;
	std::string parse_err;
	const bool parsed_ok = parse_rpc_request_json(request_json, &req, &parse_err);
	const std::string echo_nonce = req.has_nonce ? req.caller_nonce : "";

	if (parsed_ok && req.verb == NS_GA_VERB_AGENT_INFO)
		return agent_info_reply(echo_nonce, now_ms);
	if (parsed_ok && req.verb == NS_GA_VERB_CANCEL)
		return cancel_reply(echo_nonce, req.cancel_nonce);

	{
		std::unique_lock<std::mutex> lk(g_bridge.mu);

		if (!g_bridge.armed) {
			return format_rpc_reply(false, echo_nonce, "refused", false, 0, "", "agent-unarmed");
		}
		if (!rpc_rate_allow_locked(now_ms)) {
			return format_rpc_reply(false, echo_nonce, "refused", false, 0, "", "rate-limited");
		}
		if (!parsed_ok) {
			return format_rpc_reply(false, echo_nonce, "refused", false, 0, "", parse_err);
		}
		if (const char *missing = agent_missing_locked(now_ms))
			return format_rpc_reply(false, echo_nonce, "agent-absent", false, 0, "", missing);
		if (req.verb == NS_GA_VERB_RUN_SCRIPT && g_bridge.script_writable_share_unconfirmed) {
			return format_rpc_reply(
				false, echo_nonce, "refused", false, 0, "",
				"Writable Shared Folder check is unconfirmed until the next idle Guest Agent poll, restart, or snapshot restore");
		}
		if (g_bridge.unconfirmed_stop) {
			return format_rpc_reply(false, echo_nonce, "agent-busy", false, 0, "",
			                        "an earlier request may still be running in Mac OS 9; try again shortly");
		}
		if (g_bridge.state != BridgeState::MailboxState::Idle) {
			return format_rpc_reply(false, echo_nonce, "agent-busy", false, 0, "",
			                        "another guest agent request is already in flight");
		}
		if (req.verb == NS_GA_VERB_RUN_SCRIPT && g_bridge.writable_share_hook &&
		    g_bridge.writable_share_hook(g_bridge.writable_share_opaque)) {
			return format_rpc_reply(
				false, echo_nonce, "refused", false, 0, "",
				"Writable Shared Folders must be removed or set read-only before running AppleScript");
		}

		const uint32_t seq = g_bridge.next_seq++;
		if (g_bridge.next_seq == 0u)
			g_bridge.next_seq = 1u;

		/* Patch seq into big-endian header offset 8..11. */
		req.packet[8]  = static_cast<uint8_t>((seq >> 24) & 0xffu);
		req.packet[9]  = static_cast<uint8_t>((seq >> 16) & 0xffu);
		req.packet[10] = static_cast<uint8_t>((seq >> 8) & 0xffu);
		req.packet[11] = static_cast<uint8_t>(seq & 0xffu);

		g_bridge.state = BridgeState::MailboxState::Pending;
		g_bridge.active_seq = seq;
		g_bridge.active_epoch = g_bridge.host_epoch;
		g_bridge.active_verb = req.verb;
		g_bridge.active_verb_name = req.verb_name;
		g_bridge.active_flags = req.flags;
		g_bridge.active_base64 = req.base64;
		g_bridge.active_packet = std::move(req.packet);
		g_bridge.active_nonce = echo_nonce;
		g_bridge.active_content = std::move(req.content);
		g_bridge.active_deadline_ms = now_ms + req.timeout_ms;
		g_bridge.done_ok = false;
		g_bridge.done_outcome.clear();
		g_bridge.done_has_os_err = false;
		g_bridge.done_os_err = 0;
		g_bridge.done_result_json.clear();
		g_bridge.done_detail.clear();

		lk.unlock();
		if (wake_cpu)
			(void)wake_cpu(wake_opaque);
		lk.lock();

		/* The slot is ours until we free it. Wait to the deadline, or a little longer if the guest is
		 * running something it can stop, so that its own answer normally gets here. */
		typedef std::chrono::steady_clock Clock;
		const auto grace = std::chrono::milliseconds(g_bridge.stop_grace_ms);
		const Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(req.timeout_ms);
		Clock::time_point cancel_limit = Clock::time_point::max();
		while (g_bridge.state != BridgeState::MailboxState::Completed) {
			const bool stoppable = g_bridge.state == BridgeState::MailboxState::InFlight &&
			                       is_long_verb(req.verb);
			Clock::time_point limit = stoppable ? deadline + grace : deadline;
			if (g_bridge.cancel_requested && cancel_limit == Clock::time_point::max())
				cancel_limit = Clock::now() + grace;
			if (cancel_limit < limit)
				limit = cancel_limit;
			if (Clock::now() >= limit) {
				if (g_bridge.cancel_requested)
					complete_locked("cancelled", false, 0, "", "the guest did not confirm it stopped", false);
				else
					complete_locked("timeout", false, 0, "",
					                "guest agent did not reply before timeout", false);
				break;
			}
			g_bridge.cv.wait_until(lk, limit);
		}

		if (g_bridge.unconfirmed_stop)
			g_bridge.unconfirmed_since_ms = now_ms_fn ? now_ms_fn(now_opaque) : ns_guest_agent_now_ms();
		const std::string reply = format_rpc_reply(
			g_bridge.done_ok,
			echo_nonce,
			g_bridge.done_outcome.c_str(),
			g_bridge.done_has_os_err,
			g_bridge.done_os_err,
			g_bridge.done_result_json,
			g_bridge.done_detail,
			g_bridge.done_started,
			g_bridge.done_stopped);
		free_mailbox_locked();
		return reply;
	}
}

void ns_guest_agent_test_set_stop_grace_ms(uint32_t ms) {
	std::lock_guard<std::mutex> lk(g_bridge.mu);
	g_bridge.stop_grace_ms = ms;
}

void ns_guest_agent_test_reset_all(void) {
	std::lock_guard<std::mutex> lk(g_bridge.mu);
	g_bridge.armed = false;
	memset(g_bridge.nonce, 0, sizeof(g_bridge.nonce));
	g_bridge.host_epoch = 1u;
	g_bridge.next_seq = 1u;
	g_bridge.agent_present = false;
	g_bridge.has_last_seen_poll = false;
	g_bridge.last_seen_poll_ms = 0;
	g_bridge.has_last_poll_rate = false;
	g_bridge.last_poll_rate_ms = 0;
	g_bridge.has_rpc_clock = false;
	g_bridge.last_rpc_refill_ms = 0;
	g_bridge.rpc_tokens = NS_GA_RPC_BUCKET_CAP;
	g_bridge.invalid_buf_refusals = 0;
	g_bridge.bad_nonce_refusals = 0;
	free_mailbox_locked();
	g_bridge.unconfirmed_stop = false;
	g_bridge.script_writable_share_unconfirmed = false;
	g_bridge.writable_share_hook = nullptr;
	g_bridge.writable_share_opaque = nullptr;
	g_bridge.stop_grace_ms = NS_GA_STOP_GRACE_MS;
	g_bridge.active_epoch = 0;
	g_bridge.active_verb = NS_GA_VERB_NONE;
	g_bridge.active_verb_name.clear();
	g_bridge.active_flags = 0;
	g_bridge.active_base64 = false;
	g_bridge.done_ok = false;
	g_bridge.done_outcome.clear();
	g_bridge.done_has_os_err = false;
	g_bridge.done_os_err = 0;
	g_bridge.done_detail.clear();
}
