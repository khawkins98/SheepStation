/*
 *  printer_policy.h - Pure, dependency-free policy and LPD helpers for the
 *  SheepStation PDF printer (Issue #13).
 *
 *  Unit-tested directly without building SheepShaver or booting a guest.
 */
#ifndef SHEEPSTATION_PRINTER_POLICY_H
#define SHEEPSTATION_PRINTER_POLICY_H

#include <cstddef>
#include <cstdint>
#include <string>

namespace printer {

enum class Choice { unset, on, off, auto_, invalid };

struct SwitchDecision {
	bool on = false;
	bool requested = false;
	bool env_refused = false;
	bool pref_refused = false;
	std::string source = "default(auto)";
	std::string reason = "off";
};

Choice parse_choice(const char *v);
SwitchDecision decide_switch(const char *pref, const char *env, bool product_default,
                             bool network_on, const char *backend);

/* Default output folder: <home>/Documents/SheepStation Prints (when pref/env unset). */
std::string output_dir_for(const char *pref_dir, const char *env_dir, const char *home);

/* Full Apple Mac Roman (0x00..0xFF) to UTF-8 conversion. */
std::string mac_roman_to_utf8(const std::string &raw);

/* Convert a raw Mac Roman LPD job title into a safe, portable host filename
 * stem (no path separators, no ':', no control chars, no leading dots, bounded
 * length on a UTF-8 codepoint boundary, non-empty fallback "Untitled"). */
std::string sanitize_job_title(const std::string &raw_mac_roman);

/* Sanitize a string for single-line [PRINTER] log fields (ASCII printable, no spaces/quotes). */
std::string log_token_safe(const std::string &s, size_t max_len = 80);

/* Collision-numbered candidate filename: attempt 1 -> "<stem><ext>",
 * attempt N>=2 -> "<stem> <N><ext>". */
std::string unique_candidate_name(const std::string &stem, const std::string &ext,
                                  unsigned attempt);

/* Parsed fields from an RFC 1179 LPD control file (cfA...). */
struct ControlFileInfo {
	std::string host;       /* 'H' */
	std::string user;       /* 'P' */
	std::string job_name;   /* 'J' */
	std::string file_name;  /* 'N' */
	std::string data_file;  /* 'f' or 'l' */

	/* Preferred raw Mac Roman title: J if non-empty, else N, else empty. */
	std::string preferred_title() const;
};

ControlFileInfo parse_control_file(const std::string &bytes);

/* Parse an LPD subcommand header "<count> <name>" (after stripping opcode byte
 * and trailing CR/LF). Returns false on malformed or overflowing count. */
bool parse_subcommand_header(const std::string &rest, uint64_t &count_out,
                             std::string &name_out);

/* Format the single-line [PRINTER] job log entry. */
std::string format_job_log(uint64_t job_id, uint64_t bytes, const std::string &title,
                           const std::string &out_path, const char *format,
                           const std::string &status);

} // namespace printer

#endif /* SHEEPSTATION_PRINTER_POLICY_H */
