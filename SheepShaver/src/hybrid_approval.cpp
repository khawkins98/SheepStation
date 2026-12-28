/*
 * hybrid_approval.cpp - Host-owned JSON approval store for Hybrid Applications.
 *
 * Self-contained strict JSON parser (no third-party deps) with automatic
 * stat-based reload and fail-closed error handling.
 */
#include "hybrid_approval.h"

#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_set>
#include <vector>

namespace {

constexpr size_t kMaxStoreBytes = 4u * 1024u * 1024u;
constexpr int kMaxJsonDepth = 16;
constexpr uint32_t kMaxAllowedMemMiB = 4096u;
constexpr uint32_t kMaxAllowedTimeoutMs = 300000u;

/* Fail closed: empty/unset or explicit 0/false/no => OFF;
 * 1/true/yes or ANY unrecognized non-empty value => ACTIVE (blocks launches). */
bool parse_kill_switch_env(const char *val) {
	if (!val || !*val) return false;
	std::string s(val);
	for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	if (s == "0" || s == "false" || s == "no") return false;
	return true;
}

struct JsonValue {
	enum class Kind { Null, Bool, UInt, String, Array, Object };
	Kind kind = Kind::Null;
	bool b = false;
	uint64_t u = 0;
	std::string s;
	std::vector<JsonValue> arr;
	std::unordered_map<std::string, JsonValue> obj;
};

class JsonParser {
public:
	explicit JsonParser(const std::string &src) : src_(src) {}

	bool parse(JsonValue &out, std::string &err) {
		skip_ws();
		if (!parse_value(out, 0, err)) return false;
		skip_ws();
		if (pos_ != src_.size()) {
			err = "trailing characters after JSON root";
			return false;
		}
		return true;
	}

private:
	void skip_ws() {
		while (pos_ < src_.size()) {
			char c = src_[pos_];
			if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
				++pos_;
			} else {
				break;
			}
		}
	}

	bool match_literal(const char *lit) {
		size_t n = std::strlen(lit);
		if (src_.size() - pos_ < n) return false;
		if (src_.compare(pos_, n, lit) != 0) return false;
		pos_ += n;
		return true;
	}

	bool parse_hex4(uint32_t &out) {
		if (src_.size() - pos_ < 4) return false;
		uint32_t v = 0;
		for (int i = 0; i < 4; ++i) {
			char c = src_[pos_++];
			v <<= 4;
			if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
			else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
			else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
			else return false;
		}
		out = v;
		return true;
	}

	static void append_utf8(std::string &out, uint32_t cp) {
		if (cp <= 0x7Fu) {
			out.push_back(static_cast<char>(cp));
		} else if (cp <= 0x7FFu) {
			out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
			out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
		} else if (cp <= 0xFFFFu) {
			out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
			out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
			out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
		} else {
			out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
			out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
			out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
			out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
		}
	}

	bool parse_string(std::string &out, std::string &err) {
		if (pos_ >= src_.size() || src_[pos_] != '"') {
			err = "expected '\"'";
			return false;
		}
		++pos_;
		out.clear();
		while (pos_ < src_.size()) {
			unsigned char uc = static_cast<unsigned char>(src_[pos_++]);
			if (uc == '"') return true;
			if (uc < 0x20u) {
				err = "unescaped control character in JSON string";
				return false;
			}
			if (uc == '\\') {
				if (pos_ >= src_.size()) {
					err = "truncated escape sequence";
					return false;
				}
				char e = src_[pos_++];
				switch (e) {
				case '"': out.push_back('"'); break;
				case '\\': out.push_back('\\'); break;
				case '/': out.push_back('/'); break;
				case 'b': out.push_back('\b'); break;
				case 'f': out.push_back('\f'); break;
				case 'n': out.push_back('\n'); break;
				case 'r': out.push_back('\r'); break;
				case 't': out.push_back('\t'); break;
				case 'u': {
					uint32_t cp = 0;
					if (!parse_hex4(cp)) {
						err = "invalid \\u escape";
						return false;
					}
					if (cp >= 0xD800u && cp <= 0xDBFFu) {
						if (src_.size() - pos_ < 2 || src_[pos_] != '\\' || src_[pos_ + 1] != 'u') {
							err = "unpaired high surrogate";
							return false;
						}
						pos_ += 2;
						uint32_t lo = 0;
						if (!parse_hex4(lo) || lo < 0xDC00u || lo > 0xDFFFu) {
							err = "invalid low surrogate";
							return false;
						}
						cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
					} else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
						err = "unexpected low surrogate";
						return false;
					}
					append_utf8(out, cp);
					break;
				}
				default:
					err = "invalid escape sequence";
					return false;
				}
			} else {
				out.push_back(static_cast<char>(uc));
			}
		}
		err = "unterminated JSON string";
		return false;
	}

	bool parse_uint(uint64_t &out, std::string &err) {
		if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
			err = "expected unsigned integer";
			return false;
		}
		size_t start = pos_;
		if (src_[pos_] == '0' && pos_ + 1 < src_.size() &&
		    std::isdigit(static_cast<unsigned char>(src_[pos_ + 1]))) {
			err = "leading zero in JSON number";
			return false;
		}
		uint64_t v = 0;
		while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
			uint64_t digit = static_cast<uint64_t>(src_[pos_++] - '0');
			if (v > (std::numeric_limits<uint64_t>::max() - digit) / 10u) {
				err = "integer overflow in JSON number";
				return false;
			}
			v = v * 10u + digit;
		}
		if (pos_ < src_.size() && (src_[pos_] == '.' || src_[pos_] == 'e' || src_[pos_] == 'E')) {
			err = "floating-point numbers are not permitted";
			return false;
		}
		if (pos_ == start) {
			err = "empty number";
			return false;
		}
		out = v;
		return true;
	}

	bool parse_value(JsonValue &out, int depth, std::string &err) {
		if (depth > kMaxJsonDepth) {
			err = "JSON nesting depth exceeded";
			return false;
		}
		skip_ws();
		if (pos_ >= src_.size()) {
			err = "unexpected end of JSON";
			return false;
		}
		char c = src_[pos_];
		if (c == '{') {
			++pos_;
			out.kind = JsonValue::Kind::Object;
			skip_ws();
			if (pos_ < src_.size() && src_[pos_] == '}') {
				++pos_;
				return true;
			}
			while (true) {
				skip_ws();
				std::string key;
				if (!parse_string(key, err)) return false;
				if (out.obj.find(key) != out.obj.end()) {
					err = "duplicate JSON object key: " + key;
					return false;
				}
				skip_ws();
				if (pos_ >= src_.size() || src_[pos_] != ':') {
					err = "expected ':' after JSON key";
					return false;
				}
				++pos_;
				JsonValue val;
				if (!parse_value(val, depth + 1, err)) return false;
				out.obj.emplace(std::move(key), std::move(val));
				skip_ws();
				if (pos_ >= src_.size()) {
					err = "unterminated JSON object";
					return false;
				}
				if (src_[pos_] == '}') {
					++pos_;
					return true;
				}
				if (src_[pos_] != ',') {
					err = "expected ',' or '}' in JSON object";
					return false;
				}
				++pos_;
			}
		} else if (c == '[') {
			++pos_;
			out.kind = JsonValue::Kind::Array;
			skip_ws();
			if (pos_ < src_.size() && src_[pos_] == ']') {
				++pos_;
				return true;
			}
			while (true) {
				JsonValue val;
				if (!parse_value(val, depth + 1, err)) return false;
				out.arr.push_back(std::move(val));
				skip_ws();
				if (pos_ >= src_.size()) {
					err = "unterminated JSON array";
					return false;
				}
				if (src_[pos_] == ']') {
					++pos_;
					return true;
				}
				if (src_[pos_] != ',') {
					err = "expected ',' or ']' in JSON array";
					return false;
				}
				++pos_;
			}
		} else if (c == '"') {
			out.kind = JsonValue::Kind::String;
			return parse_string(out.s, err);
		} else if (c == 't') {
			if (!match_literal("true")) {
				err = "invalid literal";
				return false;
			}
			out.kind = JsonValue::Kind::Bool;
			out.b = true;
			return true;
		} else if (c == 'f') {
			if (!match_literal("false")) {
				err = "invalid literal";
				return false;
			}
			out.kind = JsonValue::Kind::Bool;
			out.b = false;
			return true;
		} else if (c == 'n') {
			if (!match_literal("null")) {
				err = "invalid literal";
				return false;
			}
			out.kind = JsonValue::Kind::Null;
			return true;
		} else if (std::isdigit(static_cast<unsigned char>(c))) {
			out.kind = JsonValue::Kind::UInt;
			return parse_uint(out.u, err);
		}
		err = "unexpected character in JSON";
		return false;
	}

	const std::string &src_;
	size_t pos_ = 0;
};

const JsonValue *require_field(const std::unordered_map<std::string, JsonValue> &obj,
                               const char *name, JsonValue::Kind kind, std::string &err) {
	auto it = obj.find(name);
	if (it == obj.end()) {
		err = std::string("missing required field: ") + name;
		return nullptr;
	}
	if (it->second.kind != kind) {
		err = std::string("wrong type for field: ") + name;
		return nullptr;
	}
	return &it->second;
}

} // namespace

HybridApprovalStore::HybridApprovalStore(std::string explicit_path)
	: path_(explicit_path.empty() ? resolve_default_path() : std::move(explicit_path)) {}

std::string HybridApprovalStore::resolve_default_path() {
	const char *env = std::getenv("NS_HYBRID_APPROVAL_STORE");
	if (env && *env) return std::string(env);
	const char *home = std::getenv("HOME");
	if (home && *home) {
		return std::string(home) + "/Library/Application Support/SheepStation/hybrid-approvals.json";
	}
	return std::string();
}

bool HybridApprovalStore::is_kill_switch_active() {
	return parse_kill_switch_env(std::getenv("NS_HYBRID_KILL_SWITCH"));
}

bool HybridApprovalStore::is_valid_package_id(const std::string &id) {
	if (id.empty() || id.size() > 64) return false;
	auto is_first = [](char c) {
		return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
	};
	auto is_rest = [&](char c) {
		return is_first(c) || c == '.' || c == '_' || c == '-';
	};
	if (!is_first(id[0])) return false;
	for (size_t i = 1; i < id.size(); ++i) {
		if (!is_rest(id[i])) return false;
	}
	return true;
}

bool HybridApprovalStore::is_valid_publisher_id(const std::string &id) {
	if (id.empty() || id.size() > 64) return false;
	for (char c : id) {
		bool ok = (c >= 'a' && c <= 'z') ||
		          (c >= 'A' && c <= 'Z') ||
		          (c >= '0' && c <= '9') ||
		          c == '.' || c == '_' || c == '-';
		if (!ok) return false;
	}
	return true;
}

std::string HybridApprovalStore::make_publisher_key(const std::string &publisher_id,
                                                    const std::string &pubkey_sha256_lower) {
	std::string k;
	k.reserve(publisher_id.size() + 1 + pubkey_sha256_lower.size());
	k.append(publisher_id);
	k.push_back('\0');
	k.append(pubkey_sha256_lower);
	return k;
}

bool HybridApprovalStore::is_valid_hex_sha256(const std::string &hex, std::string *out_lower) {
	if (hex.size() != 64) return false;
	std::string lower;
	if (out_lower) lower.reserve(64);
	for (char c : hex) {
		if (c >= '0' && c <= '9') {
			if (out_lower) lower.push_back(c);
		} else if (c >= 'a' && c <= 'f') {
			if (out_lower) lower.push_back(c);
		} else if (c >= 'A' && c <= 'F') {
			if (out_lower) lower.push_back(static_cast<char>(c - 'A' + 'a'));
		} else {
			return false;
		}
	}
	if (out_lower) *out_lower = std::move(lower);
	return true;
}

bool HybridApprovalStore::reload_if_needed_locked(std::string *out_err) {
	auto clear_state = [&]() {
		entries_.clear();
		trusted_publishers_.clear();
		revoked_publisher_ids_.clear();
		revoked_pubkey_sha256s_.clear();
		kill_switch_json_ = false;
	};

	if (path_.empty()) {
		clear_state();
		last_stamp_ = FileStamp{};
		last_parse_ok_ = true;
		last_error_.clear();
		return true;
	}

	int fd = ::open(path_.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		if (errno == ENOENT) {
			/* Absent approval store means zero approved digests or publishers (fail closed). */
			clear_state();
			last_stamp_ = FileStamp{};
			last_parse_ok_ = true;
			last_error_.clear();
			return true;
		}
		clear_state();
		last_stamp_ = FileStamp{};
		last_parse_ok_ = false;
		last_error_ = std::string("open failed: ") + std::strerror(errno);
		if (out_err) *out_err = last_error_;
		return false;
	}

	struct stat st {};
	if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		::close(fd);
		clear_state();
		last_stamp_ = FileStamp{};
		last_parse_ok_ = false;
		last_error_ = "approval store is not a regular file";
		if (out_err) *out_err = last_error_;
		return false;
	}
	if ((st.st_uid != ::geteuid() && st.st_uid != 0) || (st.st_mode & 0022) != 0) {
		::close(fd);
		clear_state();
		last_stamp_ = FileStamp{};
		last_parse_ok_ = false;
		last_error_ = "approval store must be owned by current user or root and not group/world-writable";
		if (out_err) *out_err = last_error_;
		return false;
	}

	FileStamp cur;
	cur.valid = true;
	cur.dev = static_cast<uint64_t>(st.st_dev);
	cur.ino = static_cast<uint64_t>(st.st_ino);
	cur.size = static_cast<uint64_t>(st.st_size);
#if defined(__APPLE__)
	cur.mtime_sec = static_cast<int64_t>(st.st_mtimespec.tv_sec);
	cur.mtime_nsec = static_cast<int64_t>(st.st_mtimespec.tv_nsec);
#else
	cur.mtime_sec = static_cast<int64_t>(st.st_mtim.tv_sec);
	cur.mtime_nsec = static_cast<int64_t>(st.st_mtim.tv_nsec);
#endif

	if (cur == last_stamp_) {
		::close(fd);
		if (!last_parse_ok_ && out_err) *out_err = last_error_;
		return last_parse_ok_;
	}

	if (cur.size > kMaxStoreBytes) {
		::close(fd);
		clear_state();
		last_stamp_ = cur;
		last_parse_ok_ = false;
		last_error_ = "approval store exceeds maximum allowed size";
		if (out_err) *out_err = last_error_;
		return false;
	}

	std::string content;
	content.reserve(static_cast<size_t>(cur.size));
	char buf[8192];
	while (true) {
		ssize_t n = ::read(fd, buf, sizeof(buf));
		if (n < 0) {
			if (errno == EINTR) continue;
			::close(fd);
			clear_state();
			last_stamp_ = cur;
			last_parse_ok_ = false;
			last_error_ = "failed to read approval store";
			if (out_err) *out_err = last_error_;
			return false;
		}
		if (n == 0) break;
		if (static_cast<size_t>(n) > kMaxStoreBytes - content.size()) {
			::close(fd);
			clear_state();
			last_stamp_ = cur;
			last_parse_ok_ = false;
			last_error_ = "approval store grew past maximum allowed size";
			if (out_err) *out_err = last_error_;
			return false;
		}
		content.append(buf, static_cast<size_t>(n));
	}
	::close(fd);

	JsonValue root;
	std::string parse_err;
	JsonParser parser(content);
	if (!parser.parse(root, parse_err)) {
		clear_state();
		last_stamp_ = cur;
		last_parse_ok_ = false;
		last_error_ = parse_err;
		if (out_err) *out_err = last_error_;
		return false;
	}

	if (root.kind != JsonValue::Kind::Object) {
		clear_state();
		last_stamp_ = cur;
		last_parse_ok_ = false;
		last_error_ = "approval store root must be a JSON object";
		if (out_err) *out_err = last_error_;
		return false;
	}

	static const std::unordered_set<std::string> kAllowedRootKeys = {
		"entries", "trusted_publishers", "revoked_publishers", "kill_switch"
	};
	for (const auto &kv : root.obj) {
		if (kAllowedRootKeys.find(kv.first) == kAllowedRootKeys.end()) {
			clear_state();
			last_stamp_ = cur;
			last_parse_ok_ = false;
			last_error_ = "unknown approval store root field: " + kv.first;
			if (out_err) *out_err = last_error_;
			return false;
		}
	}

	bool parsed_kill_switch = false;
	auto ks_it = root.obj.find("kill_switch");
	if (ks_it != root.obj.end()) {
		if (ks_it->second.kind != JsonValue::Kind::Bool) {
			clear_state();
			last_stamp_ = cur;
			last_parse_ok_ = false;
			last_error_ = "wrong type for field: kill_switch";
			if (out_err) *out_err = last_error_;
			return false;
		}
		parsed_kill_switch = ks_it->second.b;
	}

	auto parse_tier = [](const std::string &s, HybridTrustTier &out, std::string &err) -> bool {
		if (s == "official") { out = HybridTrustTier::Official; return true; }
		if (s == "third_party") { out = HybridTrustTier::ThirdParty; return true; }
		if (s == "local_dev") { out = HybridTrustTier::LocalDev; return true; }
		err = "invalid trust_tier: " + s;
		return false;
	};

	static const std::unordered_set<std::string> kAllowedEntryKeys = {
		"package_digest", "package_id", "status", "trust_tier",
		"max_mem_mib", "max_timeout_ms", "allow_tiles"
	};
	static const std::unordered_set<std::string> kAllowedPubKeys = {
		"publisher_id", "pubkey_sha256", "trust_tier",
		"max_mem_mib", "max_timeout_ms", "allow_tiles"
	};

	std::unordered_map<std::string, HybridApprovalEntry> parsed_entries;
	std::unordered_map<std::string, HybridPublisherPolicy> parsed_pubs;
	std::unordered_set<std::string> parsed_revoked_ids;
	std::unordered_set<std::string> parsed_revoked_keys;

	auto fail_parse = [&](const std::string &msg) -> bool {
		clear_state();
		last_stamp_ = cur;
		last_parse_ok_ = false;
		last_error_ = msg;
		if (out_err) *out_err = last_error_;
		return false;
	};

	auto ent_it = root.obj.find("entries");
	if (ent_it != root.obj.end()) {
		if (ent_it->second.kind != JsonValue::Kind::Array) {
			return fail_parse("wrong type for field: entries");
		}
		for (const JsonValue &item : ent_it->second.arr) {
			if (item.kind != JsonValue::Kind::Object) {
				return fail_parse("entry must be a JSON object");
			}
			for (const auto &kv : item.obj) {
				if (kAllowedEntryKeys.find(kv.first) == kAllowedEntryKeys.end()) {
					return fail_parse("unknown entry field: " + kv.first);
				}
			}
			const JsonValue *j_digest = require_field(item.obj, "package_digest", JsonValue::Kind::String, parse_err);
			const JsonValue *j_pkg_id = require_field(item.obj, "package_id", JsonValue::Kind::String, parse_err);
			const JsonValue *j_status = require_field(item.obj, "status", JsonValue::Kind::String, parse_err);
			const JsonValue *j_tier   = require_field(item.obj, "trust_tier", JsonValue::Kind::String, parse_err);
			const JsonValue *j_mem    = require_field(item.obj, "max_mem_mib", JsonValue::Kind::UInt, parse_err);
			const JsonValue *j_to     = require_field(item.obj, "max_timeout_ms", JsonValue::Kind::UInt, parse_err);
			const JsonValue *j_tiles  = require_field(item.obj, "allow_tiles", JsonValue::Kind::Bool, parse_err);
			if (!j_digest || !j_pkg_id || !j_status || !j_tier || !j_mem || !j_to || !j_tiles) {
				return fail_parse(parse_err);
			}

			HybridApprovalEntry entry;
			if (!is_valid_hex_sha256(j_digest->s, &entry.package_digest)) {
				return fail_parse("invalid package_digest (must be 64 hex chars)");
			}
			if (parsed_entries.find(entry.package_digest) != parsed_entries.end()) {
				return fail_parse("duplicate package_digest in approval store");
			}
			if (!is_valid_package_id(j_pkg_id->s)) {
				return fail_parse("invalid package_id");
			}
			entry.package_id = j_pkg_id->s;

			if (j_status->s == "approved") entry.status = HybridApprovalStatus::Approved;
			else if (j_status->s == "revoked") entry.status = HybridApprovalStatus::Revoked;
			else if (j_status->s == "pending") entry.status = HybridApprovalStatus::Pending;
			else {
				return fail_parse("invalid status: " + j_status->s);
			}

			if (!parse_tier(j_tier->s, entry.trust_tier, parse_err)) return fail_parse(parse_err);
			if (j_mem->u == 0 || j_mem->u > kMaxAllowedMemMiB) {
				return fail_parse("max_mem_mib out of bounds");
			}
			if (j_to->u == 0 || j_to->u > kMaxAllowedTimeoutMs) {
				return fail_parse("max_timeout_ms out of bounds");
			}
			entry.max_mem_mib = static_cast<uint32_t>(j_mem->u);
			entry.max_timeout_ms = static_cast<uint32_t>(j_to->u);
			entry.allow_tiles = j_tiles->b;

			parsed_entries.emplace(entry.package_digest, std::move(entry));
		}
	}

	auto tp_it = root.obj.find("trusted_publishers");
	if (tp_it != root.obj.end()) {
		if (tp_it->second.kind != JsonValue::Kind::Array) {
			return fail_parse("wrong type for field: trusted_publishers");
		}
		for (const JsonValue &item : tp_it->second.arr) {
			if (item.kind != JsonValue::Kind::Object) {
				return fail_parse("trusted_publishers element must be a JSON object");
			}
			for (const auto &kv : item.obj) {
				if (kAllowedPubKeys.find(kv.first) == kAllowedPubKeys.end()) {
					return fail_parse("unknown trusted_publishers field: " + kv.first);
				}
			}
			const JsonValue *j_pub_id = require_field(item.obj, "publisher_id", JsonValue::Kind::String, parse_err);
			const JsonValue *j_key    = require_field(item.obj, "pubkey_sha256", JsonValue::Kind::String, parse_err);
			const JsonValue *j_tier   = require_field(item.obj, "trust_tier", JsonValue::Kind::String, parse_err);
			const JsonValue *j_mem    = require_field(item.obj, "max_mem_mib", JsonValue::Kind::UInt, parse_err);
			const JsonValue *j_to     = require_field(item.obj, "max_timeout_ms", JsonValue::Kind::UInt, parse_err);
			const JsonValue *j_tiles  = require_field(item.obj, "allow_tiles", JsonValue::Kind::Bool, parse_err);
			if (!j_pub_id || !j_key || !j_tier || !j_mem || !j_to || !j_tiles) {
				return fail_parse(parse_err);
			}

			HybridPublisherPolicy pub;
			if (!is_valid_publisher_id(j_pub_id->s)) {
				return fail_parse("invalid publisher_id in trusted_publishers");
			}
			pub.publisher_id = j_pub_id->s;
			if (!is_valid_hex_sha256(j_key->s, &pub.pubkey_sha256)) {
				return fail_parse("invalid pubkey_sha256 (must be 64 hex chars)");
			}
			if (!parse_tier(j_tier->s, pub.trust_tier, parse_err)) return fail_parse(parse_err);
			if (j_mem->u == 0 || j_mem->u > kMaxAllowedMemMiB) {
				return fail_parse("max_mem_mib out of bounds in trusted_publishers");
			}
			if (j_to->u == 0 || j_to->u > kMaxAllowedTimeoutMs) {
				return fail_parse("max_timeout_ms out of bounds in trusted_publishers");
			}
			pub.max_mem_mib = static_cast<uint32_t>(j_mem->u);
			pub.max_timeout_ms = static_cast<uint32_t>(j_to->u);
			pub.allow_tiles = j_tiles->b;

			std::string pkey = make_publisher_key(pub.publisher_id, pub.pubkey_sha256);
			if (parsed_pubs.find(pkey) != parsed_pubs.end()) {
				return fail_parse("duplicate publisher_id+pubkey_sha256 in trusted_publishers");
			}
			parsed_pubs.emplace(std::move(pkey), std::move(pub));
		}
	}

	auto rp_it = root.obj.find("revoked_publishers");
	if (rp_it != root.obj.end()) {
		if (rp_it->second.kind != JsonValue::Kind::Array) {
			return fail_parse("wrong type for field: revoked_publishers");
		}
		for (const JsonValue &item : rp_it->second.arr) {
			if (item.kind != JsonValue::Kind::String) {
				return fail_parse("revoked_publishers element must be a string");
			}
			std::string lower_hex;
			bool is_hex = is_valid_hex_sha256(item.s, &lower_hex);
			bool is_id = is_valid_publisher_id(item.s);
			if (!is_hex && !is_id) {
				return fail_parse("invalid revoked_publishers entry");
			}
			if (is_hex) parsed_revoked_keys.insert(lower_hex);
			else if (is_id) parsed_revoked_ids.insert(item.s);
		}
	}

	entries_ = std::move(parsed_entries);
	trusted_publishers_ = std::move(parsed_pubs);
	revoked_publisher_ids_ = std::move(parsed_revoked_ids);
	revoked_pubkey_sha256s_ = std::move(parsed_revoked_keys);
	kill_switch_json_ = parsed_kill_switch;
	last_stamp_ = cur;
	last_parse_ok_ = true;
	last_error_.clear();
	return true;
}

bool HybridApprovalStore::is_effective_kill_switch_active() {
	if (is_kill_switch_active()) return true;
	std::lock_guard<std::mutex> lock(mu_);
	reload_if_needed_locked(nullptr);
	return kill_switch_json_;
}

HybridApprovalLookup HybridApprovalStore::lookup(const std::string &package_digest_hex) {
	HybridApprovalLookup res;
	if (is_kill_switch_active()) {
		res.state = HybridApprovalLookupState::KillSwitchActive;
		res.detail = "NS_HYBRID_KILL_SWITCH is active";
		return res;
	}

	std::string lower;
	if (!is_valid_hex_sha256(package_digest_hex, &lower)) {
		res.state = HybridApprovalLookupState::StoreError;
		res.detail = "invalid digest format";
		return res;
	}

	std::lock_guard<std::mutex> lock(mu_);
	std::string err;
	if (!reload_if_needed_locked(&err)) {
		res.state = HybridApprovalLookupState::StoreError;
		res.detail = err;
		return res;
	}
	if (kill_switch_json_) {
		res.state = HybridApprovalLookupState::KillSwitchActive;
		res.detail = "approval store kill_switch is active";
		return res;
	}

	auto it = entries_.find(lower);
	if (it == entries_.end()) {
		res.state = HybridApprovalLookupState::NotFound;
		return res;
	}
	res.entry = it->second;
	switch (it->second.status) {
	case HybridApprovalStatus::Approved: res.state = HybridApprovalLookupState::Approved; break;
	case HybridApprovalStatus::Revoked:  res.state = HybridApprovalLookupState::Revoked;  break;
	case HybridApprovalStatus::Pending:  res.state = HybridApprovalLookupState::Pending;  break;
	}
	return res;
}

HybridApprovalDecision HybridApprovalStore::evaluate_package(
		const std::string &package_digest_hex,
		const std::string &package_id,
		bool has_valid_sig,
		const std::string &publisher_id,
		const std::string &pubkey_sha256_hex) {
	HybridApprovalDecision res;
	if (is_kill_switch_active()) {
		res.state = HybridApprovalLookupState::KillSwitchActive;
		res.detail = "NS_HYBRID_KILL_SWITCH is active";
		return res;
	}

	std::string lower_digest;
	if (!is_valid_hex_sha256(package_digest_hex, &lower_digest)) {
		res.state = HybridApprovalLookupState::StoreError;
		res.detail = "invalid digest format";
		return res;
	}

	std::string lower_pub;
	if (has_valid_sig && !is_valid_hex_sha256(pubkey_sha256_hex, &lower_pub)) {
		res.state = HybridApprovalLookupState::StoreError;
		res.detail = "invalid pubkey_sha256 format";
		return res;
	}

	std::lock_guard<std::mutex> lock(mu_);
	std::string err;
	if (!reload_if_needed_locked(&err)) {
		res.state = HybridApprovalLookupState::StoreError;
		res.detail = err;
		return res;
	}
	if (kill_switch_json_) {
		res.state = HybridApprovalLookupState::KillSwitchActive;
		res.detail = "approval store kill_switch is active";
		return res;
	}

	/* Revocation ALWAYS overrides both trusted_publishers and digest entries. */
	if (has_valid_sig) {
		if (revoked_publisher_ids_.count(publisher_id) > 0 ||
		    revoked_pubkey_sha256s_.count(lower_pub) > 0) {
			res.state = HybridApprovalLookupState::Revoked;
			res.detail = "publisher or key is revoked";
			return res;
		}
	}

	auto eit = entries_.find(lower_digest);
	if (eit != entries_.end()) {
		const HybridApprovalEntry &e = eit->second;
		if (e.status == HybridApprovalStatus::Revoked) {
			res.state = HybridApprovalLookupState::Revoked;
			res.detail = "package digest is revoked";
			return res;
		}
		if (e.package_id != package_id) {
			res.state = HybridApprovalLookupState::NotFound;
			res.detail = "package_id mismatch for digest entry";
			return res;
		}
		res.package_id = e.package_id;
		res.trust_tier = e.trust_tier;
		res.max_mem_mib = e.max_mem_mib;
		res.max_timeout_ms = e.max_timeout_ms;
		res.allow_tiles = e.allow_tiles;
		res.state = (e.status == HybridApprovalStatus::Approved)
		    ? HybridApprovalLookupState::Approved
		    : HybridApprovalLookupState::Pending;
		return res;
	}

	if (has_valid_sig) {
		auto pit = trusted_publishers_.find(make_publisher_key(publisher_id, lower_pub));
		if (pit != trusted_publishers_.end()) {
			const HybridPublisherPolicy &p = pit->second;
			res.state = HybridApprovalLookupState::Approved;
			res.package_id = package_id;
			res.trust_tier = p.trust_tier;
			res.max_mem_mib = p.max_mem_mib;
			res.max_timeout_ms = p.max_timeout_ms;
			res.allow_tiles = p.allow_tiles;
			return res;
		}
	}

	res.state = HybridApprovalLookupState::NotFound;
	return res;
}
