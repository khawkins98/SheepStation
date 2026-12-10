#include "printer_policy.h"
#include "printer.h"

#include <arpa/inet.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <limits>

extern "C" int host_service_route_decide(int printer_enabled, uint32_t faddr, uint16_t fport,
                                         uint32_t special_addr, unsigned alias_lastbyte)
{
	if (!printer_enabled) return HOST_SERVICE_NONE;
	const bool is_special_subnet = (faddr & htonl(0xffffff00u)) == special_addr;
	if (!is_special_subnet) return HOST_SERVICE_NONE;
	if ((ntohl(faddr) & 0xffu) != alias_lastbyte) return HOST_SERVICE_NONE;
	if (fport == htons(PRINTER_LPD_PORT)) return HOST_SERVICE_PRINTER;
	return HOST_SERVICE_NONE;
}

namespace printer {

namespace {

std::string lower_ascii(const char *s)
{
	std::string out;
	for (; s && *s; ++s) {
		out += static_cast<char>(std::tolower(static_cast<unsigned char>(*s)));
	}
	return out;
}

void append_utf8(std::string &out, uint32_t cp)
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
	} else {
		out.push_back(static_cast<char>(0xf0u | (cp >> 18)));
		out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3fu)));
		out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3fu)));
		out.push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
	}
}

/* Official Apple Mac OS Roman 0x80..0xFF -> Unicode code points (Unicode Consortium ROMAN.TXT). */
const uint16_t kMacRomanHigh[128] = {
	0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1, /* 80..87 */
	0x00E0, 0x00E2, 0x00E4, 0x00E3, 0x00E5, 0x00E7, 0x00E9, 0x00E8, /* 88..8F */
	0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3, /* 90..97 */
	0x00F2, 0x00F4, 0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC, /* 98..9F */
	0x2020, 0x00B0, 0x00A2, 0x00A3, 0x00A7, 0x2022, 0x00B6, 0x00DF, /* A0..A7 */
	0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8, /* A8..AF */
	0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5, 0x2202, 0x2211, /* B0..B7 */
	0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6, 0x00F8, /* B8..BF */
	0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB, /* C0..C7 */
	0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153, /* C8..CF */
	0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA, /* D0..D7 */
	0x00FF, 0x0178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02, /* D8..DF */
	0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1, /* E0..E7 */
	0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC, 0x00D3, 0x00D4, /* E8..EF */
	0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC, /* F0..F7 */
	0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7  /* F8..FF */
};

/* Truncate UTF-8 cleanly at or below max_bytes without splitting a multi-byte sequence. */
std::string truncate_utf8(const std::string &s, size_t max_bytes)
{
	if (s.size() <= max_bytes) return s;
	size_t n = max_bytes;
	while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xc0u) == 0x80u) {
		--n;
	}
	return s.substr(0, n);
}

} // namespace

Choice parse_choice(const char *v)
{
	if (!v || !*v) return Choice::unset;
	const std::string s = lower_ascii(v);
	if (s == "1" || s == "on" || s == "true" || s == "yes") return Choice::on;
	if (s == "0" || s == "off" || s == "false" || s == "no") return Choice::off;
	if (s == "auto") return Choice::auto_;
	return Choice::invalid;
}

SwitchDecision decide_switch(const char *pref, const char *env, bool product_default,
                             bool network_on, const char *backend)
{
	SwitchDecision d;
	const Choice e = parse_choice(env);
	const Choice p = parse_choice(pref);
	d.env_refused = (e == Choice::invalid);
	d.pref_refused = (p == Choice::invalid);

	bool requested;
	if (e == Choice::on || e == Choice::off) {
		requested = (e == Choice::on);
		d.source = "env";
	} else if (e == Choice::auto_) {
		requested = product_default;
		d.source = "default(auto)";
	} else if (p == Choice::on || p == Choice::off) {
		requested = (p == Choice::on);
		d.source = "pref";
	} else {
		requested = product_default;
		d.source = "default(auto)";
	}
	d.requested = requested;

	if (!network_on) {
		d.reason = "network-off";
	} else if (!requested) {
		d.reason = (d.source == "env") ? "env-off"
		         : (d.source == "pref") ? "pref-off"
		         : "default-off(auto)";
	} else if (!backend || std::strcmp(backend, "slirp") != 0) {
		d.reason = "backend-not-slirp";
	} else {
		d.on = true;
		d.reason = d.source;
	}
	return d;
}

static bool is_safe_abs_dir(const std::string &p)
{
	if (p.empty() || p[0] != '/') return false;
	for (unsigned char c : p) {
		if (c < 0x20u || c == 0x7fu) return false;
	}
	return true;
}

static std::string resolve_dir_candidate(const char *raw, const char *home)
{
	if (!raw || !*raw) return {};
	std::string s = raw;
	if (s == "~" || (s.size() >= 2 && s[0] == '~' && s[1] == '/')) {
		if (!home || !*home || home[0] != '/') return {};
		std::string h = home;
		while (h.size() > 1 && h.back() == '/') h.pop_back();
		s = (s.size() == 1) ? h : (h + s.substr(1));
	}
	return is_safe_abs_dir(s) ? s : std::string{};
}

std::string output_dir_for(const char *pref_dir, const char *env_dir, const char *home)
{
	if (env_dir && *env_dir) return resolve_dir_candidate(env_dir, home);
	if (pref_dir && *pref_dir) return resolve_dir_candidate(pref_dir, home);
	if (!home || !*home || home[0] != '/') return {};
	std::string h = home;
	while (h.size() > 1 && h.back() == '/') h.pop_back();
	std::string def = h + "/Documents/SheepStation Prints";
	return is_safe_abs_dir(def) ? def : std::string{};
}

std::string mac_roman_to_utf8(const std::string &raw)
{
	std::string out;
	out.reserve(raw.size() + 16);
	for (unsigned char c : raw) {
		if (c < 0x80u) {
			out.push_back(static_cast<char>(c));
		} else {
			append_utf8(out, kMacRomanHigh[c - 0x80u]);
		}
	}
	return out;
}

std::string sanitize_job_title(const std::string &raw_mac_roman)
{
	std::string utf8 = mac_roman_to_utf8(raw_mac_roman);
	std::string cleaned;
	cleaned.reserve(utf8.size());

	bool prev_space = false;
	for (size_t i = 0; i < utf8.size(); ++i) {
		const unsigned char c = static_cast<unsigned char>(utf8[i]);
		if (c < 0x20u || c == 0x7fu) {
			if (!cleaned.empty() && !prev_space) {
				cleaned.push_back(' ');
				prev_space = true;
			}
			continue;
		}
		if (c == '/' || c == ':' || c == '\\' || c == '*' || c == '?' ||
		    c == '"' || c == '<' || c == '>' || c == '|') {
			cleaned.push_back('-');
			prev_space = false;
			continue;
		}
		if (c == 0xc2u && i + 1 < utf8.size() &&
		    static_cast<unsigned char>(utf8[i + 1]) == 0xa0u) {
			/* Treat Mac Roman 0xCA (NBSP, U+00A0) as a regular space. */
			++i;
			if (!cleaned.empty() && !prev_space) {
				cleaned.push_back(' ');
				prev_space = true;
			}
			continue;
		}
		if (c == ' ') {
			if (!cleaned.empty() && !prev_space) {
				cleaned.push_back(' ');
				prev_space = true;
			}
			continue;
		}
		cleaned.push_back(static_cast<char>(c));
		prev_space = false;
	}

	/* Strip leading dots/spaces/hyphens that would create dotfiles, "."/"..",
	 * or CLI-option-like filenames ("-rf.pdf"). */
	size_t start = 0;
	while (start < cleaned.size() &&
	       (cleaned[start] == '.' || cleaned[start] == ' ' || cleaned[start] == '-')) {
		++start;
	}
	cleaned.erase(0, start);

	/* Trim trailing spaces and dots. */
	while (!cleaned.empty() && (cleaned.back() == ' ' || cleaned.back() == '.')) {
		cleaned.pop_back();
	}

	cleaned = truncate_utf8(cleaned, 100);
	while (!cleaned.empty() && (cleaned.back() == ' ' || cleaned.back() == '.')) {
		cleaned.pop_back();
	}

	/* Reject names made purely of dashes/underscores/spaces (e.g., title was "///"). */
	bool has_meaningful = false;
	for (unsigned char c : cleaned) {
		if (c != '-' && c != ' ') {
			has_meaningful = true;
			break;
		}
	}
	if (!has_meaningful || cleaned.empty()) return "Untitled";
	return cleaned;
}

std::string log_token_safe(const std::string &s, size_t max_len)
{
	if (s.empty()) return "-";
	std::string out;
	out.reserve(s.size());
	for (unsigned char c : s) {
		if (out.size() >= max_len) {
			out += "...";
			break;
		}
		if (c > 0x20u && c < 0x7fu && c != '"' && c != '\\') {
			out.push_back(static_cast<char>(c));
		} else if (c == ' ') {
			out.push_back('_');
		} else {
			out.push_back('?');
		}
	}
	return out.empty() ? "-" : out;
}

std::string unique_candidate_name(const std::string &stem, const std::string &ext,
                                  unsigned attempt)
{
	if (attempt <= 1) return stem + ext;
	return stem + " " + std::to_string(attempt) + ext;
}

static bool has_non_space(const std::string &s)
{
	for (unsigned char c : s) {
		if (c > 0x20u && c != 0x7fu && c != 0xcau) return true;
	}
	return false;
}

std::string ControlFileInfo::preferred_title() const
{
	if (has_non_space(job_name)) return job_name;
	if (has_non_space(file_name)) return file_name;
	return {};
}

ControlFileInfo parse_control_file(const std::string &bytes)
{
	ControlFileInfo info;
	size_t pos = 0;
	while (pos < bytes.size()) {
		size_t eol = bytes.find_first_of("\r\n", pos);
		if (eol == std::string::npos) eol = bytes.size();
		if (eol > pos) {
			const char code = bytes[pos];
			std::string val = bytes.substr(pos + 1, eol - pos - 1);
			switch (code) {
				case 'H': if (info.host.empty()) info.host = val; break;
				case 'P': if (info.user.empty()) info.user = val; break;
				case 'J': if (info.job_name.empty()) info.job_name = val; break;
				case 'N': if (info.file_name.empty()) info.file_name = val; break;
				case 'f':
				case 'l':
					if (info.data_file.empty()) info.data_file = val;
					break;
				default:
					break;
			}
		}
		pos = eol;
		while (pos < bytes.size() && (bytes[pos] == '\r' || bytes[pos] == '\n')) ++pos;
	}
	return info;
}

bool parse_subcommand_header(const std::string &rest, uint64_t &count_out,
                             std::string &name_out)
{
	const size_t sp = rest.find(' ');
	if (sp == std::string::npos || sp == 0) return false;
	uint64_t val = 0;
	for (size_t i = 0; i < sp; ++i) {
		const unsigned char c = static_cast<unsigned char>(rest[i]);
		if (c < '0' || c > '9') return false;
		const uint64_t digit = static_cast<uint64_t>(c - '0');
		if (val > (std::numeric_limits<uint64_t>::max() - digit) / 10u) return false;
		val = val * 10u + digit;
	}
	size_t name_pos = sp + 1;
	while (name_pos < rest.size() && rest[name_pos] == ' ') ++name_pos;
	if (name_pos >= rest.size()) return false;
	count_out = val;
	name_out = rest.substr(name_pos);
	return true;
}

static std::string log_path_safe(const std::string &p)
{
	if (p.empty()) return "none";
	std::string out;
	out.reserve(p.size() + 8);
	for (unsigned char c : p) {
		if (c == ' ') {
			out += "%20";
		} else if (c < 0x20u || c == 0x7fu) {
			out.push_back('?');
		} else {
			out.push_back(static_cast<char>(c));
		}
	}
	return out;
}

std::string format_job_log(uint64_t job_id, uint64_t bytes, const std::string &title,
                           const std::string &out_path, const char *format,
                           const std::string &status)
{
	return "[PRINTER] job=" + std::to_string(job_id) +
	       " bytes=" + std::to_string(bytes) +
	       " title=" + log_token_safe(title) +
	       " out=" + log_path_safe(out_path) +
	       " format=" + (format ? format : "ps") +
	       " status=" + log_token_safe(status);
}

} // namespace printer
