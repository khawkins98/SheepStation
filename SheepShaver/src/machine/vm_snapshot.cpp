/*
 * vm_snapshot.cpp - Versioned immutable VM snapshot bundle format, disk
 *                   binding, canonical TLV state container, and atomic
 *                   publication helpers.
 */

#include "vm_snapshot.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <functional>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <sys/time.h>
#include <thread>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/clonefile.h>
#endif

namespace vm_snapshot {
namespace {

static const uint8_t kStateMagic[8] = {'S', 'S', 'V', 'M', 'S', 'T', '0', '1'};
static const size_t kStateHeaderBytes = 24u;
static const size_t kStateSectionHeaderBytes = 16u;
static const size_t kStateTrailerBytes = 32u;
static const size_t kMaxKnownSections =
    static_cast<size_t>(SectionId::kNativeNvram) -
    static_cast<size_t>(SectionId::kCpuPpc) + 1u;
static const size_t kMaxSectionPayloadBytes = 256u * 1024u * 1024u;
static const size_t kIoChunkBytes = 4u * 1024u * 1024u;

void SetError(std::string *error_out, const std::string &msg)
{
	if (error_out)
		*error_out = msg;
}

std::string ErrnoString(int err)
{
	const char *s = std::strerror(err);
	return s ? std::string(s) : ("errno=" + std::to_string(err));
}

bool IsPowerOfTwo(uint64_t v)
{
	return v != 0 && (v & (v - 1u)) == 0;
}

std::string ToLowerAscii(const std::string &in)
{
	std::string out = in;
	for (size_t i = 0; i < out.size(); ++i) {
		unsigned char c = static_cast<unsigned char>(out[i]);
		if (c >= 'A' && c <= 'Z')
			out[i] = static_cast<char>(c - 'A' + 'a');
	}
	return out;
}

bool IsValidSha256Hex(const std::string &s)
{
	if (s.size() != 64u)
		return false;
	for (size_t i = 0; i < s.size(); ++i) {
		char c = s[i];
		const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
		if (!ok)
			return false;
	}
	return true;
}

void PutU32LE(uint8_t *dst, uint32_t v)
{
	dst[0] = static_cast<uint8_t>(v & 0xffu);
	dst[1] = static_cast<uint8_t>((v >> 8) & 0xffu);
	dst[2] = static_cast<uint8_t>((v >> 16) & 0xffu);
	dst[3] = static_cast<uint8_t>((v >> 24) & 0xffu);
}

uint32_t GetU32LE(const uint8_t *src)
{
	return static_cast<uint32_t>(src[0]) |
	       (static_cast<uint32_t>(src[1]) << 8) |
	       (static_cast<uint32_t>(src[2]) << 16) |
	       (static_cast<uint32_t>(src[3]) << 24);
}

std::string BytesToHex(const uint8_t *data, size_t len)
{
	static const char kHex[] = "0123456789abcdef";
	std::string out;
	out.resize(len * 2u);
	for (size_t i = 0; i < len; ++i) {
		out[i * 2u] = kHex[data[i] >> 4];
		out[i * 2u + 1u] = kHex[data[i] & 0x0fu];
	}
	return out;
}

int HexNibble(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
	if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
	return -1;
}

#if !(defined(__APPLE__) && !defined(VM_SNAPSHOT_FORCE_PORTABLE_SHA256))
uint32_t Rotr32(uint32_t v, unsigned n)
{
	return (v >> n) | (v << (32u - n));
}
#endif

std::string JoinPath(const std::string &dir, const std::string &name)
{
	if (dir.empty())
		return name;
	if (dir[dir.size() - 1u] == '/')
		return dir + name;
	return dir + "/" + name;
}

std::string ParentDir(const std::string &path)
{
	std::string clean = path;
	while (clean.size() > 1u && clean[clean.size() - 1u] == '/')
		clean.erase(clean.size() - 1u);
	size_t slash = clean.rfind('/');
	if (slash == std::string::npos)
		return ".";
	if (slash == 0)
		return "/";
	return clean.substr(0, slash);
}

int FsyncRetry(int fd)
{
	int rc;
	do {
		rc = ::fsync(fd);
	} while (rc != 0 && errno == EINTR);
	return rc;
}

bool WriteAllFd(int fd, const uint8_t *data, size_t len, std::string *error_out)
{
	size_t written = 0;
	while (written < len) {
		ssize_t n = ::write(fd, data + written, len - written);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			SetError(error_out, "write failed: " + ErrnoString(errno));
			return false;
		}
		if (n == 0) {
			SetError(error_out, "write returned 0 bytes");
			return false;
		}
		written += static_cast<size_t>(n);
	}
	return true;
}

bool WriteFileAtomicContents(const std::string &path,
                             const uint8_t *data,
                             size_t len,
                             std::string *error_out)
{
	int fd = ::open(path.c_str(),
	                O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
	                0600);
	if (fd < 0) {
		SetError(error_out, "open(" + path + ") failed: " + ErrnoString(errno));
		return false;
	}
	bool ok = WriteAllFd(fd, data, len, error_out);
	if (ok && FsyncRetry(fd) != 0) {
		SetError(error_out, "fsync(" + path + ") failed: " + ErrnoString(errno));
		ok = false;
	}
	if (::close(fd) != 0 && ok) {
		SetError(error_out, "close(" + path + ") failed: " + ErrnoString(errno));
		ok = false;
	}
	if (!ok)
		::unlink(path.c_str());
	return ok;
}

bool ReadWholeFile(const std::string &path,
                   std::vector<uint8_t> *out,
                   size_t max_bytes,
                   std::string *error_out)
{
	int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		SetError(error_out, "open(" + path + ") failed: " + ErrnoString(errno));
		return false;
	}
	struct stat st;
	if (::fstat(fd, &st) != 0) {
		int e = errno;
		::close(fd);
		SetError(error_out, "fstat(" + path + ") failed: " + ErrnoString(e));
		return false;
	}
	if (!S_ISREG(st.st_mode)) {
		::close(fd);
		SetError(error_out, "not a regular file: " + path);
		return false;
	}
	if (st.st_size < 0 || static_cast<uint64_t>(st.st_size) > max_bytes) {
		::close(fd);
		SetError(error_out, "file exceeds size limit: " + path);
		return false;
	}
	std::vector<uint8_t> buf(static_cast<size_t>(st.st_size));
	size_t pos = 0;
	while (pos < buf.size()) {
		ssize_t n = ::read(fd, buf.data() + pos, buf.size() - pos);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			int e = errno;
			::close(fd);
			SetError(error_out, "read(" + path + ") failed: " + ErrnoString(e));
			return false;
		}
		if (n == 0) {
			::close(fd);
			SetError(error_out, "unexpected EOF reading: " + path);
			return false;
		}
		pos += static_cast<size_t>(n);
	}
	::close(fd);
	out->swap(buf);
	return true;
}

bool RemoveDirectoryRecursive(const std::string &dir_path)
{
	struct stat st;
	if (::lstat(dir_path.c_str(), &st) != 0)
		return errno == ENOENT;
	if (!S_ISDIR(st.st_mode))
		return ::unlink(dir_path.c_str()) == 0;

	DIR *d = ::opendir(dir_path.c_str());
	if (!d)
		return false;
	bool ok = true;
	struct dirent *ent = nullptr;
	while ((ent = ::readdir(d)) != nullptr) {
		if (std::strcmp(ent->d_name, ".") == 0 ||
		    std::strcmp(ent->d_name, "..") == 0)
			continue;
		const std::string child = JoinPath(dir_path, ent->d_name);
		if (!RemoveDirectoryRecursive(child))
			ok = false;
	}
	::closedir(d);
	if (::rmdir(dir_path.c_str()) != 0)
		ok = false;
	return ok;
}

bool FsyncDirectoryContentsAndDir(const std::string &dir_path,
                                  std::string *error_out)
{
	DIR *d = ::opendir(dir_path.c_str());
	if (!d) {
		SetError(error_out, "opendir(" + dir_path + ") failed: " + ErrnoString(errno));
		return false;
	}
	struct dirent *ent = nullptr;
	while ((ent = ::readdir(d)) != nullptr) {
		if (std::strcmp(ent->d_name, ".") == 0 ||
		    std::strcmp(ent->d_name, "..") == 0)
			continue;
		const std::string child = JoinPath(dir_path, ent->d_name);
		struct stat st;
		if (::lstat(child.c_str(), &st) != 0) {
			int e = errno;
			::closedir(d);
			SetError(error_out, "lstat(" + child + ") failed: " + ErrnoString(e));
			return false;
		}
		if (S_ISREG(st.st_mode)) {
			int fd = ::open(child.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
			if (fd < 0) {
				int e = errno;
				::closedir(d);
				SetError(error_out, "open(" + child + ") for fsync failed: " + ErrnoString(e));
				return false;
			}
			if (FsyncRetry(fd) != 0) {
				int e = errno;
				::close(fd);
				::closedir(d);
				SetError(error_out, "fsync(" + child + ") failed: " + ErrnoString(e));
				return false;
			}
			::close(fd);
		} else if (S_ISDIR(st.st_mode)) {
			if (!FsyncDirectoryContentsAndDir(child, error_out)) {
				::closedir(d);
				return false;
			}
		}
	}
	::closedir(d);

	int dfd = ::open(dir_path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (dfd < 0) {
		SetError(error_out, "open dir(" + dir_path + ") failed: " + ErrnoString(errno));
		return false;
	}
	if (FsyncRetry(dfd) != 0) {
		int e = errno;
		::close(dfd);
		SetError(error_out, "fsync dir(" + dir_path + ") failed: " + ErrnoString(e));
		return false;
	}
	::close(dfd);
	return true;
}

bool CopyFileChunked(const std::string &src_path,
                     const std::string &dst_path,
                     mode_t src_mode,
                     std::string *error_out)
{
	int src_fd = ::open(src_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (src_fd < 0) {
		SetError(error_out, "open src(" + src_path + ") failed: " + ErrnoString(errno));
		return false;
	}
	(void)src_mode;
	const mode_t dst_mode = 0600u;
	int dst_fd = ::open(dst_path.c_str(),
	                    O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
	                    dst_mode);
	if (dst_fd < 0) {
		int e = errno;
		::close(src_fd);
		SetError(error_out, "open dst(" + dst_path + ") failed: " + ErrnoString(e));
		return false;
	}

	std::vector<uint8_t> buf(kIoChunkBytes);
	bool ok = true;
	for (;;) {
		ssize_t n = ::read(src_fd, buf.data(), buf.size());
		if (n < 0) {
			if (errno == EINTR)
				continue;
			SetError(error_out, "read(" + src_path + ") failed: " + ErrnoString(errno));
			ok = false;
			break;
		}
		if (n == 0)
			break;
		if (!WriteAllFd(dst_fd, buf.data(), static_cast<size_t>(n), error_out)) {
			ok = false;
			break;
		}
	}

	if (ok && FsyncRetry(dst_fd) != 0) {
		SetError(error_out, "fsync(" + dst_path + ") failed: " + ErrnoString(errno));
		ok = false;
	}
	if (::close(dst_fd) != 0 && ok) {
		SetError(error_out, "close(" + dst_path + ") failed: " + ErrnoString(errno));
		ok = false;
	}
	::close(src_fd);
	if (!ok)
		::unlink(dst_path.c_str());
	return ok;
}

// ---------------------------------------------------------------------------
// Minimal strict JSON DOM + RFC 8259 parser (zero external dependencies)
// ---------------------------------------------------------------------------

struct JsonValue {
	enum Type { kNull, kBool, kUint, kString, kArray, kObject };
	Type type;
	bool bool_val;
	uint64_t uint_val;
	std::string str_val;
	std::vector<JsonValue> arr_val;
	std::map<std::string, JsonValue> obj_val;

	JsonValue() : type(kNull), bool_val(false), uint_val(0) {}
};

class JsonParser {
public:
	explicit JsonParser(const std::string &src) : src_(src), pos_(0) {}

	bool ParseRoot(JsonValue *out, std::string *error_out)
	{
		SkipWs();
		if (!ParseValue(out, error_out, 0))
			return false;
		SkipWs();
		if (pos_ != src_.size()) {
			SetError(error_out, "JSON trailing garbage at byte " + std::to_string(pos_));
			return false;
		}
		return true;
	}

private:
	void SkipWs()
	{
		while (pos_ < src_.size()) {
			char c = src_[pos_];
			if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
				++pos_;
			else
				break;
		}
	}

	bool ParseValue(JsonValue *out, std::string *error_out, int depth)
	{
		if (depth > 32) {
			SetError(error_out, "JSON nesting too deep");
			return false;
		}
		SkipWs();
		if (pos_ >= src_.size()) {
			SetError(error_out, "JSON unexpected end of input");
			return false;
		}
		char c = src_[pos_];
		if (c == '{') return ParseObject(out, error_out, depth + 1);
		if (c == '[') return ParseArray(out, error_out, depth + 1);
		if (c == '"') {
			out->type = JsonValue::kString;
			return ParseString(&out->str_val, error_out);
		}
		if (c == 't' && src_.compare(pos_, 4, "true") == 0) {
			pos_ += 4;
			out->type = JsonValue::kBool;
			out->bool_val = true;
			return true;
		}
		if (c == 'f' && src_.compare(pos_, 5, "false") == 0) {
			pos_ += 5;
			out->type = JsonValue::kBool;
			out->bool_val = false;
			return true;
		}
		if (c == 'n' && src_.compare(pos_, 4, "null") == 0) {
			pos_ += 4;
			out->type = JsonValue::kNull;
			return true;
		}
		if (c >= '0' && c <= '9')
			return ParseUint(out, error_out);

		SetError(error_out, "JSON unexpected token at byte " + std::to_string(pos_));
		return false;
	}

	bool ParseObject(JsonValue *out, std::string *error_out, int depth)
	{
		++pos_; // '{'
		out->type = JsonValue::kObject;
		out->obj_val.clear();
		SkipWs();
		if (pos_ < src_.size() && src_[pos_] == '}') {
			++pos_;
			return true;
		}
		for (;;) {
			SkipWs();
			if (pos_ >= src_.size() || src_[pos_] != '"') {
				SetError(error_out, "JSON expected object key string at byte " + std::to_string(pos_));
				return false;
			}
			std::string key;
			if (!ParseString(&key, error_out))
				return false;
			if (out->obj_val.find(key) != out->obj_val.end()) {
				SetError(error_out, "JSON duplicate object key: " + key);
				return false;
			}
			SkipWs();
			if (pos_ >= src_.size() || src_[pos_] != ':') {
				SetError(error_out, "JSON expected ':' after key '" + key + "'");
				return false;
			}
			++pos_;
			JsonValue val;
			if (!ParseValue(&val, error_out, depth))
				return false;
			out->obj_val[key] = std::move(val);
			SkipWs();
			if (pos_ >= src_.size()) {
				SetError(error_out, "JSON unterminated object");
				return false;
			}
			if (src_[pos_] == '}') {
				++pos_;
				return true;
			}
			if (src_[pos_] != ',') {
				SetError(error_out, "JSON expected ',' or '}' at byte " + std::to_string(pos_));
				return false;
			}
			++pos_;
		}
	}

	bool ParseArray(JsonValue *out, std::string *error_out, int depth)
	{
		++pos_; // '['
		out->type = JsonValue::kArray;
		out->arr_val.clear();
		SkipWs();
		if (pos_ < src_.size() && src_[pos_] == ']') {
			++pos_;
			return true;
		}
		for (;;) {
			JsonValue elem;
			if (!ParseValue(&elem, error_out, depth))
				return false;
			out->arr_val.push_back(std::move(elem));
			SkipWs();
			if (pos_ >= src_.size()) {
				SetError(error_out, "JSON unterminated array");
				return false;
			}
			if (src_[pos_] == ']') {
				++pos_;
				return true;
			}
			if (src_[pos_] != ',') {
				SetError(error_out, "JSON expected ',' or ']' at byte " + std::to_string(pos_));
				return false;
			}
			++pos_;
		}
	}

	bool ParseString(std::string *out, std::string *error_out)
	{
		++pos_; // opening '"'
		out->clear();
		while (pos_ < src_.size()) {
			unsigned char c = static_cast<unsigned char>(src_[pos_++]);
			if (c == '"')
				return true;
			if (c < 0x20u) {
				SetError(error_out, "JSON unescaped control char in string");
				return false;
			}
			if (c != '\\') {
				out->push_back(static_cast<char>(c));
				continue;
			}
			if (pos_ >= src_.size()) {
				SetError(error_out, "JSON truncated escape sequence");
				return false;
			}
			char esc = src_[pos_++];
			switch (esc) {
			case '"': out->push_back('"'); break;
			case '\\': out->push_back('\\'); break;
			case '/': out->push_back('/'); break;
			case 'b': out->push_back('\b'); break;
			case 'f': out->push_back('\f'); break;
			case 'n': out->push_back('\n'); break;
			case 'r': out->push_back('\r'); break;
			case 't': out->push_back('\t'); break;
			case 'u': {
				if (pos_ + 4u > src_.size()) {
					SetError(error_out, "JSON truncated \\u escape");
					return false;
				}
				uint32_t cp = 0;
				for (int i = 0; i < 4; ++i) {
					int nib = HexNibble(src_[pos_++]);
					if (nib < 0) {
						SetError(error_out, "JSON invalid hex in \\u escape");
						return false;
					}
					cp = (cp << 4) | static_cast<uint32_t>(nib);
				}
				if (cp < 0x80u) {
					out->push_back(static_cast<char>(cp));
				} else if (cp < 0x800u) {
					out->push_back(static_cast<char>(0xc0u | (cp >> 6)));
					out->push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
				} else {
					out->push_back(static_cast<char>(0xe0u | (cp >> 12)));
					out->push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3fu)));
					out->push_back(static_cast<char>(0x80u | (cp & 0x3fu)));
				}
				break;
			}
			default:
				SetError(error_out, "JSON invalid escape character");
				return false;
			}
		}
		SetError(error_out, "JSON unterminated string");
		return false;
	}

	bool ParseUint(JsonValue *out, std::string *error_out)
	{
		size_t start = pos_;
		uint64_t val = 0;
		if (src_[pos_] == '0') {
			++pos_;
			if (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
				SetError(error_out, "JSON leading zero in integer");
				return false;
			}
		} else {
			while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
				uint64_t d = static_cast<uint64_t>(src_[pos_] - '0');
				if (val > (std::numeric_limits<uint64_t>::max() - d) / 10u) {
					SetError(error_out, "JSON uint64 overflow at byte " + std::to_string(start));
					return false;
				}
				val = val * 10u + d;
				++pos_;
			}
		}
		if (pos_ < src_.size() &&
		    (src_[pos_] == '.' || src_[pos_] == 'e' || src_[pos_] == 'E')) {
			SetError(error_out, "JSON floating-point values are not allowed in manifest");
			return false;
		}
		out->type = JsonValue::kUint;
		out->uint_val = val;
		return true;
	}

	const std::string &src_;
	size_t pos_;
};

std::string JsonEscapeString(const std::string &s)
{
	std::string out;
	out.reserve(s.size() + 2u);
	out.push_back('"');
	for (size_t i = 0; i < s.size(); ++i) {
		unsigned char c = static_cast<unsigned char>(s[i]);
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\b': out += "\\b"; break;
		case '\f': out += "\\f"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20u) {
				char buf[8];
				std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
				out += buf;
			} else {
				out.push_back(static_cast<char>(c));
			}
			break;
		}
	}
	out.push_back('"');
	return out;
}

const JsonValue *GetField(const JsonValue &obj, const char *key)
{
	if (obj.type != JsonValue::kObject)
		return nullptr;
	std::map<std::string, JsonValue>::const_iterator it = obj.obj_val.find(key);
	if (it == obj.obj_val.end())
		return nullptr;
	return &it->second;
}

bool RequireString(const JsonValue &obj,
                   const char *key,
                   std::string *out,
                   std::string *error_out)
{
	const JsonValue *v = GetField(obj, key);
	if (!v || v->type != JsonValue::kString) {
		SetError(error_out, std::string("manifest missing or non-string field: ") + key);
		return false;
	}
	*out = v->str_val;
	return true;
}

bool RequireUint64(const JsonValue &obj,
                   const char *key,
                   uint64_t *out,
                   std::string *error_out)
{
	const JsonValue *v = GetField(obj, key);
	if (!v || v->type != JsonValue::kUint) {
		SetError(error_out, std::string("manifest missing or non-uint field: ") + key);
		return false;
	}
	*out = v->uint_val;
	return true;
}

bool RequireUint32(const JsonValue &obj,
                   const char *key,
                   uint32_t *out,
                   std::string *error_out)
{
	uint64_t v = 0;
	if (!RequireUint64(obj, key, &v, error_out))
		return false;
	if (v > std::numeric_limits<uint32_t>::max()) {
		SetError(error_out, std::string("manifest uint32 overflow in field: ") + key);
		return false;
	}
	*out = static_cast<uint32_t>(v);
	return true;
}

bool RequireBool(const JsonValue &obj,
                 const char *key,
                 bool *out,
                 std::string *error_out)
{
	const JsonValue *v = GetField(obj, key);
	if (!v || v->type != JsonValue::kBool) {
		SetError(error_out, std::string("manifest missing or non-bool field: ") + key);
		return false;
	}
	*out = v->bool_val;
	return true;
}

bool ParseRegionDescriptor(const JsonValue &obj,
                           const char *label,
                           RegionDescriptor *out,
                           std::string *error_out)
{
	if (obj.type != JsonValue::kObject) {
		SetError(error_out, std::string("manifest region is not an object: ") + label);
		return false;
	}
	if (!RequireString(obj, "filename", &out->filename, error_out) ||
	    !RequireUint64(obj, "size_bytes", &out->size_bytes, error_out) ||
	    !RequireString(obj, "sha256", &out->sha256, error_out))
		return false;
	const JsonValue *payload = GetField(obj, "payload_bytes");
	if (payload) {
		if (payload->type != JsonValue::kUint) {
			SetError(error_out, std::string("manifest non-uint payload_bytes in ") + label);
			return false;
		}
		out->payload_bytes = payload->uint_val;
	} else {
		out->payload_bytes = out->size_bytes;
	}
	out->sha256 = ToLowerAscii(out->sha256);
	if (!IsValidSha256Hex(out->sha256)) {
		SetError(error_out, std::string("manifest invalid sha256 in ") + label);
		return false;
	}
	if (out->payload_bytes > out->size_bytes) {
		SetError(error_out, std::string("manifest payload_bytes exceeds size_bytes in ") + label);
		return false;
	}
	return true;
}

void AppendRegionJson(std::ostringstream &os,
                      const char *key,
                      const RegionDescriptor &r,
                      bool trailing_comma)
{
	os << "    " << JsonEscapeString(key) << ": {\n"
	   << "      \"filename\": " << JsonEscapeString(r.filename) << ",\n"
	   << "      \"size_bytes\": " << r.size_bytes << ",\n"
	   << "      \"payload_bytes\": " << r.payload_bytes << ",\n"
	   << "      \"sha256\": " << JsonEscapeString(ToLowerAscii(r.sha256)) << "\n"
	   << "    }" << (trailing_comma ? ",\n" : "\n");
}

bool ValidateFormFactor(const std::string &ff)
{
	return ff == "laptop" || ff == "desktop";
}

bool ValidateMachineCapability(const std::string &cap)
{
	return cap == "faithful" || cap == "enhanced";
}

bool IsValidAdapterToken(const std::string &s)
{
	if (s.empty() || s.size() > 64u)
		return false;
	for (size_t i = 0; i < s.size(); ++i) {
		const char c = s[i];
		const bool ok = (c >= 'a' && c <= 'z') ||
		                (c >= '0' && c <= '9') ||
		                c == '-' || c == '_';
		if (!ok)
			return false;
	}
	return true;
}

bool IsSafeBundleRelPath(const std::string &rel)
{
	if (rel.empty() || rel[0] == '/' || rel[rel.size() - 1u] == '/')
		return false;
	size_t start = 0;
	while (start < rel.size()) {
		size_t slash = rel.find('/', start);
		const size_t end = (slash == std::string::npos) ? rel.size() : slash;
		const size_t len = end - start;
		if (len == 0)
			return false;
		const std::string seg = rel.substr(start, len);
		if (seg == "." || seg == "..")
			return false;
		if (slash == std::string::npos)
			break;
		start = slash + 1u;
	}
	return true;
}

bool EnsureParentDirs(const std::string &root_dir,
                      const std::string &rel_path,
                      std::string *error_out)
{
	std::string cur = root_dir;
	size_t start = 0;
	for (;;) {
		size_t slash = rel_path.find('/', start);
		if (slash == std::string::npos)
			return true;
		cur = JoinPath(cur, rel_path.substr(start, slash - start));
		struct stat st;
		if (::lstat(cur.c_str(), &st) == 0) {
			if (!S_ISDIR(st.st_mode)) {
				SetError(error_out, "path component is not a directory: " + cur);
				return false;
			}
		} else if (errno == ENOENT) {
			if (::mkdir(cur.c_str(), 0700) != 0 && errno != EEXIST) {
				SetError(error_out, "mkdir(" + cur + ") failed: " + ErrnoString(errno));
				return false;
			}
		} else {
			SetError(error_out, "lstat(" + cur + ") failed: " + ErrnoString(errno));
			return false;
		}
		start = slash + 1u;
	}
}

bool VerifyFileMatchesRegion(const std::string &bundle_dir,
                             const RegionDescriptor &r,
                             const char *label,
                             std::string *error_out)
{
	if (r.filename.empty() || r.filename.find('/') != std::string::npos ||
	    r.filename == "." || r.filename == "..") {
		SetError(error_out, std::string("unsafe region filename in ") + label);
		return false;
	}
	const std::string path = JoinPath(bundle_dir, r.filename);
	std::string actual_hash;
	uint64_t actual_size = 0;
	if (!Sha256File(path, &actual_hash, &actual_size, error_out))
		return false;
	if (actual_size != r.size_bytes) {
		SetError(error_out,
		         std::string(label) + " size mismatch: expected " +
		         std::to_string(r.size_bytes) + ", got " + std::to_string(actual_size));
		return false;
	}
	if (actual_hash != ToLowerAscii(r.sha256)) {
		SetError(error_out,
		         std::string(label) + " sha256 mismatch: expected " +
		         ToLowerAscii(r.sha256) + ", got " + actual_hash);
		return false;
	}
	return true;
}

struct ParallelTaskResult {
	bool ok;
	std::string error;

	ParallelTaskResult() : ok(false) {}
};

bool RunParallelTasks(const std::vector<std::function<bool(std::string *)>> &tasks,
                      std::string *error_out)
{
	if (tasks.empty())
		return true;
	if (tasks.size() == 1u)
		return tasks[0](error_out);

	std::vector<ParallelTaskResult> results(tasks.size());
	const size_t num_workers = std::min<size_t>(tasks.size(), 4u);
	std::atomic<size_t> next_idx(0);

	auto worker = [&tasks, &results, &next_idx]() {
		for (;;) {
			const size_t idx = next_idx.fetch_add(1u, std::memory_order_relaxed);
			if (idx >= tasks.size())
				break;
			results[idx].ok = tasks[idx](&results[idx].error);
		}
	};

	std::vector<std::thread> threads;
	threads.reserve(num_workers - 1u);
	for (size_t w = 1u; w < num_workers; ++w)
		threads.emplace_back(worker);
	worker();
	for (size_t w = 0; w < threads.size(); ++w)
		threads[w].join();

	for (size_t i = 0; i < results.size(); ++i) {
		if (!results[i].ok) {
			SetError(error_out, results[i].error);
			return false;
		}
	}
	return true;
}

bool FilesByteEqual(const std::string &path_a,
                    const std::string &path_b,
                    std::string *diff_out)
{
	int fd_a = ::open(path_a.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd_a < 0) {
		SetError(diff_out, "open(" + path_a + ") failed: " + ErrnoString(errno));
		return false;
	}
	int fd_b = ::open(path_b.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd_b < 0) {
		int e = errno;
		::close(fd_a);
		SetError(diff_out, "open(" + path_b + ") failed: " + ErrnoString(e));
		return false;
	}
	struct stat st_a, st_b;
	if (::fstat(fd_a, &st_a) != 0 || ::fstat(fd_b, &st_b) != 0) {
		::close(fd_a);
		::close(fd_b);
		SetError(diff_out, "fstat failed comparing " + path_a + " and " + path_b);
		return false;
	}
	if (st_a.st_size != st_b.st_size) {
		::close(fd_a);
		::close(fd_b);
		SetError(diff_out, "file size mismatch: " + path_a + " vs " + path_b);
		return false;
	}
	std::vector<uint8_t> buf_a(kIoChunkBytes);
	std::vector<uint8_t> buf_b(kIoChunkBytes);
	uint64_t remaining = static_cast<uint64_t>(st_a.st_size);
	uint64_t offset = 0;
	while (remaining > 0) {
		size_t chunk = static_cast<size_t>(std::min<uint64_t>(remaining, kIoChunkBytes));
		size_t got_a = 0, got_b = 0;
		while (got_a < chunk) {
			ssize_t n = ::read(fd_a, buf_a.data() + got_a, chunk - got_a);
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) {
				::close(fd_a); ::close(fd_b);
				SetError(diff_out, "short read on " + path_a);
				return false;
			}
			got_a += static_cast<size_t>(n);
		}
		while (got_b < chunk) {
			ssize_t n = ::read(fd_b, buf_b.data() + got_b, chunk - got_b);
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) {
				::close(fd_a); ::close(fd_b);
				SetError(diff_out, "short read on " + path_b);
				return false;
			}
			got_b += static_cast<size_t>(n);
		}
		if (std::memcmp(buf_a.data(), buf_b.data(), chunk) != 0) {
			::close(fd_a);
			::close(fd_b);
			SetError(diff_out, "byte difference at offset " + std::to_string(offset) +
			                   " between " + path_a + " and " + path_b);
			return false;
		}
		offset += chunk;
		remaining -= chunk;
	}
	::close(fd_a);
	::close(fd_b);
	return true;
}

} // namespace

// ---------------------------------------------------------------------------
// Section IDs & Clock Policy names
// ---------------------------------------------------------------------------

const char *SectionIdName(SectionId id)
{
	switch (id) {
	case SectionId::kCpuPpc: return "CPU_PPC";
	case SectionId::kMmuState: return "MMU_STATE";
	case SectionId::kNkPk: return "NK_PK";
	case SectionId::kClocks: return "CLOCKS";
	case SectionId::kDevices: return "DEVICES";
	case SectionId::kHleDrivers: return "HLE_DRIVERS";
	case SectionId::kStorageMeta: return "STORAGE_META";
	case SectionId::kNativeNvram: return "NATIVE_NVRAM";
	}
	return "UNKNOWN";
}

bool IsKnownSectionId(uint32_t raw_id)
{
	return raw_id >= static_cast<uint32_t>(SectionId::kCpuPpc) &&
	       raw_id <= static_cast<uint32_t>(SectionId::kNativeNvram);
}

const char *ClockPolicyModeName(ClockPolicyMode mode)
{
	switch (mode) {
	case ClockPolicyMode::kFrozen: return "frozen";
	case ClockPolicyMode::kResyncRtc: return "resync_rtc";
	}
	return "frozen";
}

bool ParseClockPolicyMode(const std::string &text, ClockPolicyMode *out)
{
	if (text == "frozen") {
		if (out) *out = ClockPolicyMode::kFrozen;
		return true;
	}
	if (text == "resync_rtc") {
		if (out) *out = ClockPolicyMode::kResyncRtc;
		return true;
	}
	return false;
}

// ---------------------------------------------------------------------------
// Streaming SHA-256 & IEEE CRC-32
// ---------------------------------------------------------------------------

Sha256::Sha256()
{
	Reset();
}

#if defined(__APPLE__) && !defined(VM_SNAPSHOT_FORCE_PORTABLE_SHA256)

void Sha256::Reset()
{
	CC_SHA256_Init(&cc_ctx_);
}

void Sha256::Update(const void *data, size_t len)
{
	if (len == 0 || data == nullptr)
		return;
	const uint8_t *p = static_cast<const uint8_t *>(data);
	static const size_t kMaxCcChunk = 0x40000000u;
	while (len > 0) {
		const size_t chunk = (len > kMaxCcChunk) ? kMaxCcChunk : len;
		CC_SHA256_Update(&cc_ctx_, p, static_cast<CC_LONG>(chunk));
		p += chunk;
		len -= chunk;
	}
}

void Sha256::FinalRaw(uint8_t out_digest[32])
{
	CC_SHA256_Final(out_digest, &cc_ctx_);
}

#else

void Sha256::Reset()
{
	state_[0] = 0x6a09e667u;
	state_[1] = 0xbb67ae85u;
	state_[2] = 0x3c6ef372u;
	state_[3] = 0xa54ff53au;
	state_[4] = 0x510e527fu;
	state_[5] = 0x9b05688cu;
	state_[6] = 0x1f83d9abu;
	state_[7] = 0x5be0cd19u;
	buffer_len_ = 0;
	total_bytes_ = 0;
}

void Sha256::CompressBlock(const uint8_t block[64])
{
	static const uint32_t k[64] = {
		0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
		0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
		0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
		0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
		0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
		0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
		0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
		0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
		0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
		0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
		0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
		0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
		0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
		0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
		0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
		0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
	};

	uint32_t w[64];
	for (size_t i = 0; i < 16u; ++i) {
		const size_t o = i * 4u;
		w[i] = (static_cast<uint32_t>(block[o]) << 24) |
		       (static_cast<uint32_t>(block[o + 1u]) << 16) |
		       (static_cast<uint32_t>(block[o + 2u]) << 8) |
		       static_cast<uint32_t>(block[o + 3u]);
	}
	for (size_t i = 16u; i < 64u; ++i) {
		const uint32_t s0 = Rotr32(w[i - 15u], 7u) ^ Rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3);
		const uint32_t s1 = Rotr32(w[i - 2u], 17u) ^ Rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10);
		w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
	}

	uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
	uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
	for (size_t i = 0; i < 64u; ++i) {
		const uint32_t s1 = Rotr32(e, 6u) ^ Rotr32(e, 11u) ^ Rotr32(e, 25u);
		const uint32_t ch = (e & f) ^ ((~e) & g);
		const uint32_t t1 = h + s1 + ch + k[i] + w[i];
		const uint32_t s0 = Rotr32(a, 2u) ^ Rotr32(a, 13u) ^ Rotr32(a, 22u);
		const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
		const uint32_t t2 = s0 + maj;
		h = g; g = f; f = e; e = d + t1;
		d = c; c = b; b = a; a = t1 + t2;
	}
	state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
	state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
}

void Sha256::Update(const void *data, size_t len)
{
	if (len == 0 || data == nullptr)
		return;
	const uint8_t *p = static_cast<const uint8_t *>(data);
	total_bytes_ += static_cast<uint64_t>(len);
	if (buffer_len_ > 0) {
		const size_t take = std::min(64u - buffer_len_, len);
		std::memcpy(buffer_ + buffer_len_, p, take);
		buffer_len_ += take;
		p += take;
		len -= take;
		if (buffer_len_ == 64u) {
			CompressBlock(buffer_);
			buffer_len_ = 0;
		}
	}
	while (len >= 64u) {
		CompressBlock(p);
		p += 64u;
		len -= 64u;
	}
	if (len > 0) {
		std::memcpy(buffer_, p, len);
		buffer_len_ = len;
	}
}

void Sha256::FinalRaw(uint8_t out_digest[32])
{
	const uint64_t total_bits = total_bytes_ * 8u;
	buffer_[buffer_len_++] = 0x80u;
	if (buffer_len_ > 56u) {
		std::memset(buffer_ + buffer_len_, 0, 64u - buffer_len_);
		CompressBlock(buffer_);
		buffer_len_ = 0;
	}
	std::memset(buffer_ + buffer_len_, 0, 56u - buffer_len_);
	for (size_t i = 0; i < 8u; ++i)
		buffer_[63u - i] = static_cast<uint8_t>((total_bits >> (i * 8u)) & 0xffu);
	CompressBlock(buffer_);
	buffer_len_ = 0;

	for (size_t i = 0; i < 8u; ++i) {
		out_digest[i * 4u] = static_cast<uint8_t>(state_[i] >> 24);
		out_digest[i * 4u + 1u] = static_cast<uint8_t>(state_[i] >> 16);
		out_digest[i * 4u + 2u] = static_cast<uint8_t>(state_[i] >> 8);
		out_digest[i * 4u + 3u] = static_cast<uint8_t>(state_[i]);
	}
}

#endif

void Sha256::UpdateByte(uint8_t byte)
{
	Update(&byte, 1u);
}

void Sha256::UpdateU32LE(uint32_t v)
{
	uint8_t b[4];
	PutU32LE(b, v);
	Update(b, sizeof(b));
}

void Sha256::UpdateU64LE(uint64_t v)
{
	uint8_t b[8];
	for (size_t i = 0; i < 8u; ++i)
		b[i] = static_cast<uint8_t>((v >> (i * 8u)) & 0xffu);
	Update(b, sizeof(b));
}

void Sha256::UpdateLengthPrefixedString(const std::string &s)
{
	UpdateU64LE(static_cast<uint64_t>(s.size()));
	if (!s.empty())
		Update(s.data(), s.size());
}

std::string Sha256::FinalHex()
{
	uint8_t raw[32];
	FinalRaw(raw);
	return BytesToHex(raw, sizeof(raw));
}

std::string Sha256Hex(const void *data, size_t len)
{
	Sha256 h;
	if (len > 0)
		h.Update(data, len);
	return h.FinalHex();
}

bool Sha256File(const std::string &path,
                std::string *hex_out,
                uint64_t *size_out,
                std::string *error_out)
{
	int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		SetError(error_out, "open(" + path + ") failed: " + ErrnoString(errno));
		return false;
	}
	struct stat st;
	if (::fstat(fd, &st) != 0) {
		int e = errno;
		::close(fd);
		SetError(error_out, "fstat(" + path + ") failed: " + ErrnoString(e));
		return false;
	}
	if (!S_ISREG(st.st_mode)) {
		::close(fd);
		SetError(error_out, "not a regular file: " + path);
		return false;
	}
#if defined(__APPLE__)
	(void)::fcntl(fd, F_RDAHEAD, 1);
#elif defined(POSIX_FADV_SEQUENTIAL)
	(void)::posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
#endif
	Sha256 hasher;
	std::vector<uint8_t> buf(kIoChunkBytes);
	uint64_t total = 0;
	for (;;) {
		ssize_t n = ::read(fd, buf.data(), buf.size());
		if (n < 0) {
			if (errno == EINTR)
				continue;
			int e = errno;
			::close(fd);
			SetError(error_out, "read(" + path + ") failed: " + ErrnoString(e));
			return false;
		}
		if (n == 0)
			break;
		hasher.Update(buf.data(), static_cast<size_t>(n));
		total += static_cast<uint64_t>(n);
	}
	::close(fd);
	if (hex_out) *hex_out = hasher.FinalHex();
	if (size_out) *size_out = total;
	return true;
}

uint32_t Crc32(const void *data, size_t len)
{
	const uint8_t *p = static_cast<const uint8_t *>(data);
	uint32_t crc = 0xffffffffu;
	for (size_t i = 0; i < len; ++i) {
		crc ^= static_cast<uint32_t>(p[i]);
		for (int b = 0; b < 8; ++b) {
			const uint32_t mask = static_cast<uint32_t>(-(static_cast<int32_t>(crc & 1u)));
			crc = (crc >> 1) ^ (0xedb88320u & mask);
		}
	}
	return ~crc;
}

// ---------------------------------------------------------------------------
// ByteWriter / ByteReader (explicit little-endian)
// ---------------------------------------------------------------------------

void ByteWriter::WriteU8(uint8_t v)
{
	buf_.push_back(v);
}

void ByteWriter::WriteU16LE(uint16_t v)
{
	buf_.push_back(static_cast<uint8_t>(v & 0xffu));
	buf_.push_back(static_cast<uint8_t>((v >> 8) & 0xffu));
}

void ByteWriter::WriteU32LE(uint32_t v)
{
	uint8_t tmp[4];
	PutU32LE(tmp, v);
	buf_.insert(buf_.end(), tmp, tmp + 4);
}

void ByteWriter::WriteU64LE(uint64_t v)
{
	for (size_t i = 0; i < 8u; ++i)
		buf_.push_back(static_cast<uint8_t>((v >> (i * 8u)) & 0xffu));
}

void ByteWriter::WriteBytes(const void *data, size_t len)
{
	if (len == 0)
		return;
	const uint8_t *p = static_cast<const uint8_t *>(data);
	buf_.insert(buf_.end(), p, p + len);
}

void ByteWriter::WriteString(const std::string &s)
{
	WriteU32LE(static_cast<uint32_t>(s.size()));
	WriteBytes(s.data(), s.size());
}

bool ByteReader::ReadU8(uint8_t *out)
{
	if (Remaining() < 1u) return false;
	*out = data_[pos_++];
	return true;
}

bool ByteReader::ReadU16LE(uint16_t *out)
{
	if (Remaining() < 2u) return false;
	*out = static_cast<uint16_t>(data_[pos_]) |
	       static_cast<uint16_t>(static_cast<uint16_t>(data_[pos_ + 1u]) << 8);
	pos_ += 2u;
	return true;
}

bool ByteReader::ReadU32LE(uint32_t *out)
{
	if (Remaining() < 4u) return false;
	*out = GetU32LE(data_ + pos_);
	pos_ += 4u;
	return true;
}

bool ByteReader::ReadU64LE(uint64_t *out)
{
	if (Remaining() < 8u) return false;
	uint64_t v = 0;
	for (size_t i = 0; i < 8u; ++i)
		v |= static_cast<uint64_t>(data_[pos_ + i]) << (i * 8u);
	pos_ += 8u;
	*out = v;
	return true;
}

bool ByteReader::ReadBytes(void *dst, size_t len)
{
	if (len > Remaining()) return false;
	if (len > 0)
		std::memcpy(dst, data_ + pos_, len);
	pos_ += len;
	return true;
}

bool ByteReader::ReadString(std::string *out, size_t max_len)
{
	uint32_t len = 0;
	if (!ReadU32LE(&len) || len > max_len || len > Remaining())
		return false;
	out->assign(reinterpret_cast<const char *>(data_ + pos_), len);
	pos_ += len;
	return true;
}

// ---------------------------------------------------------------------------
// StateTlvWriter / StateTlvReader
// ---------------------------------------------------------------------------

bool StateTlvWriter::AddSection(SectionId id,
                                uint32_t schema_version,
                                const uint8_t *payload,
                                size_t payload_len,
                                std::string *error_out)
{
	if (!IsKnownSectionId(static_cast<uint32_t>(id))) {
		SetError(error_out, "unknown TLV section id");
		return false;
	}
	if (schema_version == 0) {
		SetError(error_out, std::string("section ") + SectionIdName(id) + " has schema_version=0");
		return false;
	}
	if (payload_len > kMaxSectionPayloadBytes) {
		SetError(error_out, std::string("section ") + SectionIdName(id) + " payload exceeds limit");
		return false;
	}
	if (payload_len > 0 && payload == nullptr) {
		SetError(error_out, std::string("section ") + SectionIdName(id) + " has null payload");
		return false;
	}
	for (size_t i = 0; i < sections_.size(); ++i) {
		if (sections_[i].id == id) {
			SetError(error_out, std::string("duplicate TLV section id: ") + SectionIdName(id));
			return false;
		}
	}
	TlvSection sec;
	sec.id = id;
	sec.schema_version = schema_version;
	if (payload_len > 0)
		sec.payload.assign(payload, payload + payload_len);
	sections_.push_back(std::move(sec));
	return true;
}

bool StateTlvWriter::AddSection(SectionId id,
                                uint32_t schema_version,
                                const std::vector<uint8_t> &payload,
                                std::string *error_out)
{
	return AddSection(id, schema_version, payload.data(), payload.size(), error_out);
}

bool StateTlvWriter::Finalize(std::vector<uint8_t> *out_bytes,
                              std::string *error_out) const
{
	if (!out_bytes) {
		SetError(error_out, "null out_bytes");
		return false;
	}

	// Sort canonically by SectionId so state.bin is deterministic regardless of
	// the order subsystems register their sections.
	std::vector<const TlvSection *> sorted;
	sorted.reserve(sections_.size());
	for (size_t i = 0; i < sections_.size(); ++i)
		sorted.push_back(&sections_[i]);
	std::sort(sorted.begin(), sorted.end(),
	          [](const TlvSection *a, const TlvSection *b) {
		          return static_cast<uint32_t>(a->id) < static_cast<uint32_t>(b->id);
	          });

	size_t total_len = kStateHeaderBytes + kStateTrailerBytes;
	for (size_t i = 0; i < sorted.size(); ++i) {
		total_len += kStateSectionHeaderBytes + sorted[i]->payload.size();
	}

	std::vector<uint8_t> buf;
	buf.reserve(total_len);

	// 24-byte header
	buf.insert(buf.end(), kStateMagic, kStateMagic + sizeof(kStateMagic));
	uint8_t hdr_words[16];
	PutU32LE(hdr_words + 0, kFormatVersion);
	PutU32LE(hdr_words + 4, 0u); // flags
	PutU32LE(hdr_words + 8, static_cast<uint32_t>(sorted.size()));
	PutU32LE(hdr_words + 12, 0u); // reserved
	buf.insert(buf.end(), hdr_words, hdr_words + sizeof(hdr_words));

	// TLV sections
	for (size_t i = 0; i < sorted.size(); ++i) {
		const TlvSection &sec = *sorted[i];
		const uint32_t crc = Crc32(sec.payload.data(), sec.payload.size());
		uint8_t shdr[kStateSectionHeaderBytes];
		PutU32LE(shdr + 0, static_cast<uint32_t>(sec.id));
		PutU32LE(shdr + 4, sec.schema_version);
		PutU32LE(shdr + 8, static_cast<uint32_t>(sec.payload.size()));
		PutU32LE(shdr + 12, crc);
		buf.insert(buf.end(), shdr, shdr + sizeof(shdr));
		if (!sec.payload.empty())
			buf.insert(buf.end(), sec.payload.begin(), sec.payload.end());
	}

	// 32-byte whole-file SHA-256 trailer
	Sha256 hasher;
	hasher.Update(buf.data(), buf.size());
	uint8_t digest[32];
	hasher.FinalRaw(digest);
	buf.insert(buf.end(), digest, digest + sizeof(digest));

	out_bytes->swap(buf);
	return true;
}

bool StateTlvReader::Parse(const uint8_t *data, size_t len, std::string *error_out)
{
	sections_.clear();
	if (!data || len < kStateHeaderBytes + kStateTrailerBytes) {
		SetError(error_out, "state.bin too small to contain header and trailer");
		return false;
	}
	if (std::memcmp(data, kStateMagic, sizeof(kStateMagic)) != 0) {
		SetError(error_out, "state.bin bad magic");
		return false;
	}
	const uint32_t version = GetU32LE(data + 8);
	const uint32_t flags = GetU32LE(data + 12);
	const uint32_t section_count = GetU32LE(data + 16);
	const uint32_t reserved = GetU32LE(data + 20);
	if (version != kFormatVersion) {
		SetError(error_out, "state.bin unsupported format_version: " + std::to_string(version));
		return false;
	}
	if (flags != 0 || reserved != 0) {
		SetError(error_out, "state.bin non-zero reserved/flags field");
		return false;
	}

	// Verify whole-file SHA-256 trailer before trusting any section payloads.
	const size_t body_len = len - kStateTrailerBytes;
	Sha256 hasher;
	hasher.Update(data, body_len);
	uint8_t actual_digest[32];
	hasher.FinalRaw(actual_digest);
	if (std::memcmp(actual_digest, data + body_len, kStateTrailerBytes) != 0) {
		SetError(error_out, "state.bin whole-file SHA-256 checksum mismatch");
		return false;
	}

	size_t pos = kStateHeaderBytes;
	const size_t max_possible = (body_len - pos) / kStateSectionHeaderBytes;
	if (section_count > kMaxKnownSections || section_count > max_possible) {
		SetError(error_out, "state.bin section_count exceeds bounds: " +
		         std::to_string(section_count));
		return false;
	}
	std::vector<TlvSection> parsed;
	parsed.reserve(section_count);
	for (uint32_t i = 0; i < section_count; ++i) {
		if (body_len - pos < kStateSectionHeaderBytes) {
			SetError(error_out, "state.bin truncated section header");
			return false;
		}
		const uint32_t raw_id = GetU32LE(data + pos + 0);
		const uint32_t schema_ver = GetU32LE(data + pos + 4);
		const uint32_t payload_len = GetU32LE(data + pos + 8);
		const uint32_t expected_crc = GetU32LE(data + pos + 12);
		pos += kStateSectionHeaderBytes;

		if (!IsKnownSectionId(raw_id)) {
			SetError(error_out, "state.bin unknown section id: " + std::to_string(raw_id));
			return false;
		}
		if (schema_ver == 0) {
			SetError(error_out, "state.bin section schema_version is 0");
			return false;
		}
		if (payload_len > kMaxSectionPayloadBytes || payload_len > body_len - pos) {
			SetError(error_out, "state.bin truncated or oversized section payload");
			return false;
		}
		const SectionId id = static_cast<SectionId>(raw_id);
		for (size_t j = 0; j < parsed.size(); ++j) {
			if (parsed[j].id == id) {
				SetError(error_out, std::string("state.bin duplicate section id: ") + SectionIdName(id));
				return false;
			}
		}
		const uint32_t actual_crc = Crc32(data + pos, payload_len);
		if (actual_crc != expected_crc) {
			SetError(error_out, std::string("state.bin CRC32 mismatch in section ") + SectionIdName(id));
			return false;
		}
		TlvSection sec;
		sec.id = id;
		sec.schema_version = schema_ver;
		if (payload_len > 0)
			sec.payload.assign(data + pos, data + pos + payload_len);
		parsed.push_back(std::move(sec));
		pos += payload_len;
	}

	if (pos != body_len) {
		SetError(error_out, "state.bin trailing bytes between last section and trailer");
		return false;
	}

	sections_.swap(parsed);
	return true;
}

bool StateTlvReader::Parse(const std::vector<uint8_t> &data, std::string *error_out)
{
	return Parse(data.data(), data.size(), error_out);
}

const TlvSection *StateTlvReader::FindSection(SectionId id) const
{
	for (size_t i = 0; i < sections_.size(); ++i) {
		if (sections_[i].id == id)
			return &sections_[i];
	}
	return nullptr;
}

// ---------------------------------------------------------------------------
// Metadata helpers
// ---------------------------------------------------------------------------

std::string DefaultBuildId()
{
#ifdef SHEEPSTATION_BUILD_ID
	return std::string(SHEEPSTATION_BUILD_ID);
#else
	return std::string("sheepstation-dev-") + __DATE__ + "-" + __TIME__;
#endif
}

std::string GenerateSnapshotUuid()
{
	uint8_t b[16];
	bool filled = false;
	int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		size_t got = 0;
		while (got < sizeof(b)) {
			ssize_t n = ::read(fd, b + got, sizeof(b) - got);
			if (n < 0 && errno == EINTR) continue;
			if (n <= 0) break;
			got += static_cast<size_t>(n);
		}
		::close(fd);
		filled = (got == sizeof(b));
	}
	if (!filled) {
		static std::atomic<uint64_t> counter(1u);
		const uint64_t c = counter.fetch_add(1u);
		const uint64_t t = CurrentUnixTimeMs();
		const uint64_t p = static_cast<uint64_t>(::getpid());
		Sha256 h;
		h.UpdateU64LE(t);
		h.UpdateU64LE(p);
		h.UpdateU64LE(c);
		uint8_t raw[32];
		h.FinalRaw(raw);
		std::memcpy(b, raw, sizeof(b));
	}
	// RFC 4122 version 4, variant 1.
	b[6] = static_cast<uint8_t>((b[6] & 0x0fu) | 0x40u);
	b[8] = static_cast<uint8_t>((b[8] & 0x3fu) | 0x80u);

	char out[37];
	std::snprintf(out, sizeof(out),
	              "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
	              b[0], b[1], b[2], b[3],
	              b[4], b[5], b[6], b[7],
	              b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
	return std::string(out);
}

uint64_t CurrentUnixTimeMs()
{
	struct timeval tv;
	if (::gettimeofday(&tv, nullptr) != 0)
		return 0;
	return static_cast<uint64_t>(tv.tv_sec) * 1000u +
	       static_cast<uint64_t>(tv.tv_usec / 1000);
}

bool FormatMacAddress(const std::array<uint8_t, 6> &mac, std::string *out)
{
	if (!out) return false;
	char buf[18];
	std::snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x",
	              mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
	*out = buf;
	return true;
}

bool ParseMacAddress(const std::string &text, std::array<uint8_t, 6> *out)
{
	if (text.size() != 17u)
		return false;
	std::array<uint8_t, 6> mac;
	for (size_t i = 0; i < 6u; ++i) {
		if (i > 0 && text[i * 3u - 1u] != ':')
			return false;
		int hi = HexNibble(text[i * 3u]);
		int lo = HexNibble(text[i * 3u + 1u]);
		if (hi < 0 || lo < 0)
			return false;
		mac[i] = static_cast<uint8_t>((hi << 4) | lo);
	}
	if (out)
		*out = mac;
	return true;
}

// ---------------------------------------------------------------------------
// Canonical snapshot digest (excludes snapshot_uuid, created_unix_ms, disk.path)
// ---------------------------------------------------------------------------

std::string ComputeCanonicalSnapshotDigest(const SnapshotManifest &m)
{
	Sha256 h;
	static const char kDomainTag[] = "SSVM-CANONICAL-DIGEST-V1";
	h.Update(kDomainTag, sizeof(kDomainTag) - 1u);

	h.UpdateU32LE(m.format_version);
	h.UpdateLengthPrefixedString(m.build_id);
	h.UpdateLengthPrefixedString(m.profile);
	h.UpdateLengthPrefixedString(ToLowerAscii(m.rom_digest_sha256));
	h.UpdateLengthPrefixedString(m.rom_version);
	h.UpdateLengthPrefixedString(m.machine_form_factor);
	if (m.pvr != 0u)
		h.UpdateU32LE(m.pvr);
	h.UpdateU64LE(m.ram_size_bytes);
	h.UpdateU64LE(m.ram_page_size);
	h.UpdateU64LE(m.ram_offset);

	// Components: state.bin, ram.bin, emu_lowmem.bin, nvram.bin, vram.bin.
	auto hash_region = [&h](const RegionDescriptor &r) {
		h.UpdateLengthPrefixedString(r.filename);
		h.UpdateU64LE(r.size_bytes);
		h.UpdateU64LE(r.payload_bytes);
		h.UpdateLengthPrefixedString(ToLowerAscii(r.sha256));
	};
	hash_region(m.ram_layout.state);
	hash_region(m.ram_layout.ram);
	hash_region(m.ram_layout.emu_lowmem);
	hash_region(m.ram_layout.nvram);

	h.UpdateLengthPrefixedString(m.ram_layout.vram.filename);
	h.UpdateU64LE(m.ram_layout.vram.size_bytes);
	h.UpdateLengthPrefixedString(ToLowerAscii(m.ram_layout.vram.sha256));
	h.UpdateU32LE(m.ram_layout.vram.width);
	h.UpdateU32LE(m.ram_layout.vram.height);
	h.UpdateU32LE(m.ram_layout.vram.depth);
	h.UpdateU32LE(m.ram_layout.vram.bytes_per_row);

	// Disks sorted canonically by role; host-local path is excluded so clones
	// of the same immutable disk at a new working path retain canonical identity.
	std::vector<const DiskDescriptor *> sorted_disks;
	sorted_disks.reserve(m.disks.size());
	for (size_t i = 0; i < m.disks.size(); ++i)
		sorted_disks.push_back(&m.disks[i]);
	std::sort(sorted_disks.begin(), sorted_disks.end(),
	          [](const DiskDescriptor *a, const DiskDescriptor *b) {
		          return a->role < b->role;
	          });
	h.UpdateU64LE(static_cast<uint64_t>(sorted_disks.size()));
	for (size_t i = 0; i < sorted_disks.size(); ++i) {
		const DiskDescriptor &d = *sorted_disks[i];
		h.UpdateLengthPrefixedString(d.role);
		h.UpdateU64LE(d.size_bytes);
		h.UpdateLengthPrefixedString(ToLowerAscii(d.sha256));
		h.UpdateByte(d.read_only ? 1u : 0u);
		h.UpdateByte(d.mounted ? 1u : 0u);
	}

	// Clock policy & network identity.
	h.UpdateLengthPrefixedString(ClockPolicyModeName(m.clock_policy.mode));
	h.UpdateU32LE(m.clock_policy.ticks_16a);
	h.UpdateU32LE(m.clock_policy.mac_time_20c);
	h.UpdateU64LE(m.clock_policy.tb_raw);

	h.Update(m.network.mac_address.data(), m.network.mac_address.size());
	h.UpdateLengthPrefixedString(m.network.mode);

	if (!m.graphics_adapter.empty() || m.graphics_capability_version != 0u) {
		static const char kGraphicsDomainTag[] = "SSVM-GRAPHICS-V1";
		h.Update(kGraphicsDomainTag, sizeof(kGraphicsDomainTag) - 1u);
		h.UpdateLengthPrefixedString(m.graphics_adapter);
		h.UpdateU32LE(m.graphics_capability_version);
	}
	if (!m.machine_capability.empty()) {
		static const char kCapabilityDomainTag[] = "SSVM-MACHINE-CAPABILITY-V1";
		h.Update(kCapabilityDomainTag, sizeof(kCapabilityDomainTag) - 1u);
		h.UpdateLengthPrefixedString(m.machine_capability);
	}

	return h.FinalHex();
}

// ---------------------------------------------------------------------------
// Manifest JSON serialization and parsing
// ---------------------------------------------------------------------------

bool SerializeManifestJson(const SnapshotManifest &m,
                           std::string *json_out,
                           std::string *error_out)
{
	if (!json_out) {
		SetError(error_out, "null json_out");
		return false;
	}
	if (m.format_version != kFormatVersion) {
		SetError(error_out, "unsupported manifest format_version");
		return false;
	}
	if (m.build_id.empty() || m.profile.empty() || m.rom_version.empty()) {
		SetError(error_out, "manifest missing required build_id, profile, or rom_version");
		return false;
	}
	if (!ValidateFormFactor(m.machine_form_factor)) {
		SetError(error_out, "manifest machine_form_factor must be 'laptop' or 'desktop'");
		return false;
	}
	if (!m.machine_capability.empty() && !ValidateMachineCapability(m.machine_capability)) {
		SetError(error_out, "manifest machine_capability must be 'faithful' or 'enhanced'");
		return false;
	}
	if (!IsValidSha256Hex(ToLowerAscii(m.rom_digest_sha256))) {
		SetError(error_out, "manifest rom_digest_sha256 must be 64 lowercase hex chars");
		return false;
	}
	if (!IsPowerOfTwo(m.ram_page_size) ||
	    m.ram_size_bytes == 0 ||
	    (m.ram_size_bytes % m.ram_page_size) != 0 ||
	    (m.ram_offset % m.ram_page_size) != 0) {
		SetError(error_out, "manifest ram_size_bytes/ram_offset not aligned to power-of-two ram_page_size");
		return false;
	}
	if (!IsValidSha256Hex(ToLowerAscii(m.snapshot_digest))) {
		SetError(error_out, "manifest snapshot_digest must be 64 lowercase hex chars");
		return false;
	}
	if (!m.graphics_adapter.empty() && !IsValidAdapterToken(m.graphics_adapter)) {
		SetError(error_out, "manifest graphics_adapter contains invalid characters");
		return false;
	}
	if (m.graphics_capability_version != 0u && m.graphics_adapter.empty()) {
		SetError(error_out, "manifest sets graphics_capability_version without graphics_adapter");
		return false;
	}

	std::string mac_str;
	FormatMacAddress(m.network.mac_address, &mac_str);

	std::ostringstream os;
	os << "{\n";
	os << "  \"format_version\": " << m.format_version << ",\n";
	os << "  \"snapshot_uuid\": " << JsonEscapeString(m.snapshot_uuid) << ",\n";
	os << "  \"created_unix_ms\": " << m.created_unix_ms << ",\n";
	os << "  \"build_id\": " << JsonEscapeString(m.build_id) << ",\n";
	os << "  \"profile\": " << JsonEscapeString(m.profile) << ",\n";
	os << "  \"rom_digest_sha256\": " << JsonEscapeString(ToLowerAscii(m.rom_digest_sha256)) << ",\n";
	os << "  \"rom_version\": " << JsonEscapeString(m.rom_version) << ",\n";
	os << "  \"machine_form_factor\": " << JsonEscapeString(m.machine_form_factor) << ",\n";
	if (!m.machine_capability.empty())
		os << "  \"machine_capability\": " << JsonEscapeString(m.machine_capability) << ",\n";
	if (m.pvr != 0u)
		os << "  \"pvr\": " << m.pvr << ",\n";
	if (!m.graphics_adapter.empty())
		os << "  \"graphics_adapter\": " << JsonEscapeString(m.graphics_adapter) << ",\n";
	if (m.graphics_capability_version != 0u)
		os << "  \"graphics_capability_version\": " << m.graphics_capability_version << ",\n";
	os << "  \"ram_size_bytes\": " << m.ram_size_bytes << ",\n";
	os << "  \"ram_page_size\": " << m.ram_page_size << ",\n";
	os << "  \"ram_offset\": " << m.ram_offset << ",\n";

	os << "  \"ram_layout\": {\n";
	AppendRegionJson(os, "ram", m.ram_layout.ram, true);
	AppendRegionJson(os, "emu_lowmem", m.ram_layout.emu_lowmem, true);
	os << "    \"vram\": {\n"
	   << "      \"filename\": " << JsonEscapeString(m.ram_layout.vram.filename) << ",\n"
	   << "      \"size_bytes\": " << m.ram_layout.vram.size_bytes << ",\n"
	   << "      \"sha256\": " << JsonEscapeString(ToLowerAscii(m.ram_layout.vram.sha256)) << ",\n"
	   << "      \"width\": " << m.ram_layout.vram.width << ",\n"
	   << "      \"height\": " << m.ram_layout.vram.height << ",\n"
	   << "      \"depth\": " << m.ram_layout.vram.depth << ",\n"
	   << "      \"bytes_per_row\": " << m.ram_layout.vram.bytes_per_row << "\n"
	   << "    },\n";
	AppendRegionJson(os, "nvram", m.ram_layout.nvram, true);
	AppendRegionJson(os, "state", m.ram_layout.state, false);
	os << "  },\n";

	os << "  \"disks\": [";
	if (!m.disks.empty()) os << "\n";
	for (size_t i = 0; i < m.disks.size(); ++i) {
		const DiskDescriptor &d = m.disks[i];
		os << "    {\n"
		   << "      \"role\": " << JsonEscapeString(d.role) << ",\n"
		   << "      \"path\": " << JsonEscapeString(d.path) << ",\n"
		   << "      \"size_bytes\": " << d.size_bytes << ",\n"
		   << "      \"sha256\": " << JsonEscapeString(ToLowerAscii(d.sha256)) << ",\n"
		   << "      \"read_only\": " << (d.read_only ? "true" : "false") << ",\n"
		   << "      \"mounted\": " << (d.mounted ? "true" : "false") << "\n"
		   << "    }" << (i + 1u < m.disks.size() ? ",\n" : "\n");
	}
	os << (m.disks.empty() ? "],\n" : "  ],\n");

	os << "  \"clock_policy\": {\n"
	   << "    \"mode\": " << JsonEscapeString(ClockPolicyModeName(m.clock_policy.mode)) << ",\n"
	   << "    \"ticks_16a\": " << m.clock_policy.ticks_16a << ",\n"
	   << "    \"mac_time_20c\": " << m.clock_policy.mac_time_20c << ",\n"
	   << "    \"tb_raw\": " << m.clock_policy.tb_raw << "\n"
	   << "  },\n";

	os << "  \"network\": {\n"
	   << "    \"mac_address\": " << JsonEscapeString(mac_str) << ",\n"
	   << "    \"mode\": " << JsonEscapeString(m.network.mode) << "\n"
	   << "  },\n";

	os << "  \"snapshot_digest\": " << JsonEscapeString(ToLowerAscii(m.snapshot_digest)) << "\n";
	os << "}\n";

	*json_out = os.str();
	return true;
}

bool ParseManifestJson(const std::string &json,
                       SnapshotManifest *manifest_out,
                       std::string *error_out)
{
	if (!manifest_out) {
		SetError(error_out, "null manifest_out");
		return false;
	}
	JsonValue root;
	JsonParser parser(json);
	if (!parser.ParseRoot(&root, error_out))
		return false;
	if (root.type != JsonValue::kObject) {
		SetError(error_out, "manifest root must be a JSON object");
		return false;
	}

	SnapshotManifest m;
	if (!RequireUint32(root, "format_version", &m.format_version, error_out))
		return false;
	if (m.format_version != kFormatVersion) {
		SetError(error_out, "manifest unsupported format_version: " + std::to_string(m.format_version));
		return false;
	}
	if (!RequireString(root, "snapshot_uuid", &m.snapshot_uuid, error_out) ||
	    !RequireUint64(root, "created_unix_ms", &m.created_unix_ms, error_out) ||
	    !RequireString(root, "build_id", &m.build_id, error_out) ||
	    !RequireString(root, "profile", &m.profile, error_out) ||
	    !RequireString(root, "rom_digest_sha256", &m.rom_digest_sha256, error_out) ||
	    !RequireString(root, "rom_version", &m.rom_version, error_out) ||
	    !RequireString(root, "machine_form_factor", &m.machine_form_factor, error_out) ||
	    !RequireUint64(root, "ram_size_bytes", &m.ram_size_bytes, error_out) ||
	    !RequireUint64(root, "ram_page_size", &m.ram_page_size, error_out) ||
	    !RequireUint64(root, "ram_offset", &m.ram_offset, error_out) ||
	    !RequireString(root, "snapshot_digest", &m.snapshot_digest, error_out))
		return false;
	if (GetField(root, "machine_capability") != nullptr) {
		if (!RequireString(root, "machine_capability", &m.machine_capability, error_out))
			return false;
		if (!ValidateMachineCapability(m.machine_capability)) {
			SetError(error_out, "manifest invalid machine_capability: " + m.machine_capability);
			return false;
		}
	}
	if (GetField(root, "pvr") != nullptr && !RequireUint32(root, "pvr", &m.pvr, error_out))
		return false;
	if (GetField(root, "graphics_adapter") != nullptr) {
		if (!RequireString(root, "graphics_adapter", &m.graphics_adapter, error_out))
			return false;
		if (!IsValidAdapterToken(m.graphics_adapter)) {
			SetError(error_out, "manifest invalid graphics_adapter: " + m.graphics_adapter);
			return false;
		}
	}
	if (GetField(root, "graphics_capability_version") != nullptr &&
	    !RequireUint32(root, "graphics_capability_version", &m.graphics_capability_version, error_out))
		return false;
	if (m.graphics_capability_version != 0u && m.graphics_adapter.empty()) {
		SetError(error_out, "manifest sets graphics_capability_version without graphics_adapter");
		return false;
	}

	m.rom_digest_sha256 = ToLowerAscii(m.rom_digest_sha256);
	m.snapshot_digest = ToLowerAscii(m.snapshot_digest);
	if (!IsValidSha256Hex(m.rom_digest_sha256)) {
		SetError(error_out, "manifest invalid rom_digest_sha256");
		return false;
	}
	if (!IsValidSha256Hex(m.snapshot_digest)) {
		SetError(error_out, "manifest invalid snapshot_digest");
		return false;
	}
	if (!ValidateFormFactor(m.machine_form_factor)) {
		SetError(error_out, "manifest invalid machine_form_factor: " + m.machine_form_factor);
		return false;
	}
	if (!IsPowerOfTwo(m.ram_page_size) ||
	    m.ram_size_bytes == 0 ||
	    (m.ram_size_bytes % m.ram_page_size) != 0 ||
	    (m.ram_offset % m.ram_page_size) != 0) {
		SetError(error_out, "manifest invalid RAM size/offset/page alignment");
		return false;
	}

	const JsonValue *layout = GetField(root, "ram_layout");
	if (!layout || layout->type != JsonValue::kObject) {
		SetError(error_out, "manifest missing ram_layout object");
		return false;
	}
	const JsonValue *ram_j = GetField(*layout, "ram");
	const JsonValue *emu_j = GetField(*layout, "emu_lowmem");
	const JsonValue *vram_j = GetField(*layout, "vram");
	const JsonValue *nvram_j = GetField(*layout, "nvram");
	const JsonValue *state_j = GetField(*layout, "state");
	if (!ram_j || !emu_j || !vram_j || !nvram_j || !state_j) {
		SetError(error_out, "manifest ram_layout missing required regions");
		return false;
	}
	if (!ParseRegionDescriptor(*ram_j, "ram", &m.ram_layout.ram, error_out) ||
	    !ParseRegionDescriptor(*emu_j, "emu_lowmem", &m.ram_layout.emu_lowmem, error_out) ||
	    !ParseRegionDescriptor(*nvram_j, "nvram", &m.ram_layout.nvram, error_out) ||
	    !ParseRegionDescriptor(*state_j, "state", &m.ram_layout.state, error_out))
		return false;

	if (vram_j->type != JsonValue::kObject ||
	    !RequireString(*vram_j, "filename", &m.ram_layout.vram.filename, error_out) ||
	    !RequireUint64(*vram_j, "size_bytes", &m.ram_layout.vram.size_bytes, error_out) ||
	    !RequireString(*vram_j, "sha256", &m.ram_layout.vram.sha256, error_out) ||
	    !RequireUint32(*vram_j, "width", &m.ram_layout.vram.width, error_out) ||
	    !RequireUint32(*vram_j, "height", &m.ram_layout.vram.height, error_out) ||
	    !RequireUint32(*vram_j, "depth", &m.ram_layout.vram.depth, error_out) ||
	    !RequireUint32(*vram_j, "bytes_per_row", &m.ram_layout.vram.bytes_per_row, error_out))
		return false;
	m.ram_layout.vram.sha256 = ToLowerAscii(m.ram_layout.vram.sha256);
	if (m.ram_layout.vram.size_bytes > 0 && !IsValidSha256Hex(m.ram_layout.vram.sha256)) {
		SetError(error_out, "manifest invalid vram sha256");
		return false;
	}

	const JsonValue *disks_j = GetField(root, "disks");
	if (!disks_j || disks_j->type != JsonValue::kArray) {
		SetError(error_out, "manifest missing disks array");
		return false;
	}
	for (size_t i = 0; i < disks_j->arr_val.size(); ++i) {
		const JsonValue &dj = disks_j->arr_val[i];
		if (dj.type != JsonValue::kObject) {
			SetError(error_out, "manifest disk entry is not an object");
			return false;
		}
		DiskDescriptor d;
		if (!RequireString(dj, "role", &d.role, error_out) ||
		    !RequireString(dj, "path", &d.path, error_out) ||
		    !RequireUint64(dj, "size_bytes", &d.size_bytes, error_out) ||
		    !RequireString(dj, "sha256", &d.sha256, error_out) ||
		    !RequireBool(dj, "read_only", &d.read_only, error_out) ||
		    !RequireBool(dj, "mounted", &d.mounted, error_out))
			return false;
		d.sha256 = ToLowerAscii(d.sha256);
		if (d.role.empty() || !IsValidSha256Hex(d.sha256)) {
			SetError(error_out, "manifest disk entry has empty role or invalid sha256");
			return false;
		}
		m.disks.push_back(std::move(d));
	}

	const JsonValue *clk_j = GetField(root, "clock_policy");
	if (!clk_j || clk_j->type != JsonValue::kObject) {
		SetError(error_out, "manifest missing clock_policy object");
		return false;
	}
	std::string clk_mode_str;
	if (!RequireString(*clk_j, "mode", &clk_mode_str, error_out) ||
	    !ParseClockPolicyMode(clk_mode_str, &m.clock_policy.mode) ||
	    !RequireUint32(*clk_j, "ticks_16a", &m.clock_policy.ticks_16a, error_out) ||
	    !RequireUint32(*clk_j, "mac_time_20c", &m.clock_policy.mac_time_20c, error_out) ||
	    !RequireUint64(*clk_j, "tb_raw", &m.clock_policy.tb_raw, error_out)) {
		if (error_out && error_out->empty())
			SetError(error_out, "manifest invalid clock_policy");
		return false;
	}

	const JsonValue *net_j = GetField(root, "network");
	if (!net_j || net_j->type != JsonValue::kObject) {
		SetError(error_out, "manifest missing network object");
		return false;
	}
	std::string mac_str;
	if (!RequireString(*net_j, "mac_address", &mac_str, error_out) ||
	    !RequireString(*net_j, "mode", &m.network.mode, error_out))
		return false;
	if (!ParseMacAddress(mac_str, &m.network.mac_address)) {
		SetError(error_out, "manifest invalid network.mac_address: " + mac_str);
		return false;
	}

	*manifest_out = std::move(m);
	return true;
}

// ---------------------------------------------------------------------------
// Compatibility validation (fail-closed)
// ---------------------------------------------------------------------------

bool VmSnapshotVerifyCompat(const SnapshotManifest &manifest,
                            const RuntimeCompatExpectation &expected,
                            std::string *error_out)
{
	if (manifest.format_version != kFormatVersion) {
		SetError(error_out, "snapshot format_version mismatch: got " +
		                    std::to_string(manifest.format_version) + ", expected " +
		                    std::to_string(kFormatVersion));
		return false;
	}
	if (manifest.build_id.empty()) {
		SetError(error_out, "manifest missing required build_id");
		return false;
	}
	if (expected.require_exact_build_id && manifest.build_id != expected.build_id) {
		SetError(error_out, "build_id mismatch: snapshot='" + manifest.build_id +
		                    "' runtime='" + expected.build_id + "'");
		return false;
	}
	if (manifest.profile != expected.profile) {
		SetError(error_out, "profile mismatch: snapshot='" + manifest.profile +
		                    "' runtime='" + expected.profile + "'");
		return false;
	}
	const std::string snap_rom = ToLowerAscii(manifest.rom_digest_sha256);
	const std::string exp_rom = ToLowerAscii(expected.rom_digest_sha256);
	if (!IsValidSha256Hex(snap_rom) || !IsValidSha256Hex(exp_rom) || snap_rom != exp_rom) {
		SetError(error_out, "rom_digest_sha256 mismatch: snapshot='" + snap_rom +
		                    "' runtime='" + exp_rom + "'");
		return false;
	}
	if (!expected.rom_version.empty() && manifest.rom_version != expected.rom_version) {
		SetError(error_out, "rom_version mismatch: snapshot='" + manifest.rom_version +
		                    "' runtime='" + expected.rom_version + "'");
		return false;
	}
	if (!ValidateFormFactor(manifest.machine_form_factor) ||
	    manifest.machine_form_factor != expected.machine_form_factor) {
		SetError(error_out, "machine_form_factor mismatch: snapshot='" +
		                    manifest.machine_form_factor + "' runtime='" +
		                    expected.machine_form_factor + "'");
		return false;
	}
	const std::string snap_cap = manifest.machine_capability.empty()
	    ? std::string("faithful")
	    : manifest.machine_capability;
	const std::string exp_cap = expected.machine_capability.empty()
	    ? std::string("faithful")
	    : expected.machine_capability;
	if (!ValidateMachineCapability(snap_cap)) {
		SetError(error_out, "manifest invalid machine_capability: " + snap_cap);
		return false;
	}
	if (!ValidateMachineCapability(exp_cap)) {
		SetError(error_out, "invalid runtime machine_capability: " + exp_cap);
		return false;
	}
	if (snap_cap != exp_cap) {
		SetError(error_out, "machine_capability mismatch: snapshot='" +
		                    snap_cap + "' runtime='" + exp_cap + "'");
		return false;
	}
	if (expected.pvr != 0u && manifest.pvr != 0u && manifest.pvr != expected.pvr) {
		SetError(error_out, "CPU PVR mismatch: snapshot=" +
		                    std::to_string(manifest.pvr) + " runtime=" +
		                    std::to_string(expected.pvr));
		return false;
	}
	if (expected.pvr != 0u && manifest.pvr == 0u) {
		SetError(error_out, "snapshot manifest missing required CPU pvr");
		return false;
	}
	if (manifest.ram_size_bytes != expected.ram_size_bytes) {
		SetError(error_out, "ram_size_bytes mismatch: snapshot=" +
		                    std::to_string(manifest.ram_size_bytes) + " runtime=" +
		                    std::to_string(expected.ram_size_bytes));
		return false;
	}
	if (expected.check_ram_offset && manifest.ram_offset != expected.ram_offset) {
		SetError(error_out, "ram_offset mismatch: snapshot=" +
		                    std::to_string(manifest.ram_offset) + " runtime=" +
		                    std::to_string(expected.ram_offset));
		return false;
	}
	if (!expected.network_mode.empty() && manifest.network.mode != expected.network_mode) {
		SetError(error_out, "network.mode mismatch: snapshot='" +
		                    manifest.network.mode + "' runtime='" +
		                    expected.network_mode + "'");
		return false;
	}
	if (!IsPowerOfTwo(manifest.ram_page_size) ||
	    (manifest.ram_size_bytes % manifest.ram_page_size) != 0 ||
	    (manifest.ram_offset % manifest.ram_page_size) != 0) {
		SetError(error_out, "snapshot RAM alignment invalid");
		return false;
	}
	if (expected.host_page_size != 0) {
		if (!IsPowerOfTwo(expected.host_page_size) ||
		    (manifest.ram_size_bytes % expected.host_page_size) != 0 ||
		    (manifest.ram_offset % expected.host_page_size) != 0) {
			SetError(error_out, "snapshot RAM not aligned to host_page_size=" +
			                    std::to_string(expected.host_page_size));
			return false;
		}
	}

	// Verify canonical snapshot_digest matches manifest contents.
	const std::string recomputed = ComputeCanonicalSnapshotDigest(manifest);
	if (ToLowerAscii(manifest.snapshot_digest) != recomputed) {
		SetError(error_out, "manifest snapshot_digest inconsistent with canonical fields");
		return false;
	}

	// Verify graphics adapter & capability version compatibility.
	if (manifest.graphics_capability_version != 0u && manifest.graphics_adapter.empty()) {
		SetError(error_out, "manifest sets graphics_capability_version without graphics_adapter");
		return false;
	}
	if (!manifest.graphics_adapter.empty() && expected.graphics_adapter.empty()) {
		SetError(error_out, "graphics_adapter mismatch: snapshot='" +
		                    manifest.graphics_adapter + "' runtime='<unspecified>'");
		return false;
	}
	if (!expected.graphics_adapter.empty()) {
		if (manifest.graphics_adapter.empty()) {
			// Legacy v1 manifest without graphics_adapter: valid on default/rage128/r100
			// (where kDevices checks ATI hardware state), refused on sheepstation.
			if (expected.graphics_adapter == "sheepstation") {
				SetError(error_out,
				         "graphics_adapter mismatch: legacy snapshot without graphics_adapter "
				         "cannot be restored on 'sheepstation'");
				return false;
			}
		} else {
			if (manifest.graphics_adapter != expected.graphics_adapter) {
				SetError(error_out, "graphics_adapter mismatch: snapshot='" +
				                    manifest.graphics_adapter + "' runtime='" +
				                    expected.graphics_adapter + "'");
				return false;
			}
			const uint32_t req_cap = (expected.graphics_capability_version != 0u)
			    ? expected.graphics_capability_version
			    : ((expected.graphics_adapter == "sheepstation")
			           ? kSheepStationDisplayCapabilityVersion
			           : 0u);
			if (req_cap != 0u) {
				if (manifest.graphics_capability_version == 0u ||
				    manifest.graphics_capability_version != req_cap) {
					SetError(error_out,
					         "graphics_capability_version mismatch for '" +
					         manifest.graphics_adapter + "': snapshot=" +
					         std::to_string(manifest.graphics_capability_version) +
					         " runtime=" + std::to_string(req_cap));
					return false;
				}
			} else if (manifest.graphics_capability_version != 0u &&
			           manifest.graphics_capability_version != 1u) {
				SetError(error_out,
				         "graphics_capability_version mismatch for '" +
				         manifest.graphics_adapter + "': snapshot=" +
				         std::to_string(manifest.graphics_capability_version) +
				         " runtime=1");
				return false;
			}
		}
	}

	// Verify exact disk inventory and digests (refuse any same-size modified disk).
	std::map<std::string, const DiskDescriptor *> expected_by_role;
	for (size_t i = 0; i < expected.disks.size(); ++i) {
		const DiskDescriptor &ed = expected.disks[i];
		if (ed.role.empty()) {
			SetError(error_out, "runtime disk descriptor has empty role");
			return false;
		}
		if (expected_by_role.find(ed.role) != expected_by_role.end()) {
			SetError(error_out, "duplicate runtime disk role: " + ed.role);
			return false;
		}
		expected_by_role[ed.role] = &ed;
	}

	std::vector<const DiskDescriptor *> expected_for_manifest(manifest.disks.size(), nullptr);
	for (size_t i = 0; i < manifest.disks.size(); ++i) {
		const DiskDescriptor &sd = manifest.disks[i];
		std::map<std::string, const DiskDescriptor *>::const_iterator it =
			expected_by_role.find(sd.role);
		if (it == expected_by_role.end()) {
			SetError(error_out, "missing runtime disk for snapshot role '" + sd.role + "'");
			return false;
		}
		const DiskDescriptor *ed = it->second;
		if (ed->sha256.empty() && ed->path.empty()) {
			SetError(error_out, "runtime disk '" + ed->role + "' has neither sha256 nor path");
			return false;
		}
		expected_for_manifest[i] = ed;
	}

	// After the per-role pass (#169): a disk the snapshot needs and the runtime
	// lacks is refused above BY NAME.  Every snapshot role is matched and roles
	// are unique by now, so a count difference here can only mean the runtime
	// has a disk the snapshot never saw.
	if (manifest.disks.size() != expected.disks.size()) {
		SetError(error_out, "disk count mismatch: snapshot=" +
		                    std::to_string(manifest.disks.size()) + " runtime=" +
		                    std::to_string(expected.disks.size()));
		return false;
	}

	std::vector<uint64_t> hashed_sizes(manifest.disks.size(), 0);
	std::vector<std::string> hashed_shas(manifest.disks.size());
	std::vector<std::function<bool(std::string *)>> hash_tasks;
	for (size_t i = 0; i < manifest.disks.size(); ++i) {
		const DiskDescriptor *ed = expected_for_manifest[i];
		if (!ed->sha256.empty())
			continue;
		std::string *sha_slot = &hashed_shas[i];
		uint64_t *size_slot = &hashed_sizes[i];
		hash_tasks.push_back([ed, sha_slot, size_slot](std::string *err) {
			std::string hash_err;
			if (!Sha256File(ed->path, sha_slot, size_slot, &hash_err)) {
				SetError(err, "failed hashing runtime disk '" + ed->role +
				              "' (" + ed->path + "): " + hash_err);
				return false;
			}
			return true;
		});
	}
	if (!RunParallelTasks(hash_tasks, error_out))
		return false;

	for (size_t i = 0; i < manifest.disks.size(); ++i) {
		const DiskDescriptor &sd = manifest.disks[i];
		const DiskDescriptor &ed = *expected_for_manifest[i];

		uint64_t actual_size = ed.size_bytes;
		std::string actual_sha = ToLowerAscii(ed.sha256);
		if (actual_sha.empty()) {
			actual_size = hashed_sizes[i];
			actual_sha = hashed_shas[i];
		}

		if (sd.read_only != ed.read_only) {
			SetError(error_out, "disk '" + sd.role + "' read_only flag mismatch");
			return false;
		}
		if (sd.mounted != ed.mounted) {
			SetError(error_out, "disk '" + sd.role + "' mounted flag mismatch");
			return false;
		}
		if (sd.size_bytes != actual_size) {
			SetError(error_out, "disk '" + sd.role + "' size mismatch: snapshot=" +
			                    std::to_string(sd.size_bytes) + " runtime=" +
			                    std::to_string(actual_size));
			return false;
		}
		if (ToLowerAscii(sd.sha256) != actual_sha) {
			SetError(error_out, "disk '" + sd.role + "' sha256 mismatch (modified disk refused): "
			                    "snapshot=" + ToLowerAscii(sd.sha256) +
			                    " runtime=" + actual_sha);
			return false;
		}
	}

	return true;
}

// ---------------------------------------------------------------------------
// Atomic publication and APFS clone / fallback copy
// ---------------------------------------------------------------------------

bool VmSnapshotPublishAtomic(const std::string &staging_dir,
                             const std::string &final_dir,
                             std::string *error_out)
{
	if (staging_dir.empty() || final_dir.empty()) {
		SetError(error_out, "staging_dir and final_dir must be non-empty");
		return false;
	}
	if (staging_dir == final_dir) {
		SetError(error_out, "staging_dir must not equal final_dir");
		return false;
	}

	struct stat st_stage;
	if (::lstat(staging_dir.c_str(), &st_stage) != 0 || !S_ISDIR(st_stage.st_mode)) {
		SetError(error_out, "staging_dir does not exist or is not a directory: " + staging_dir);
		return false;
	}

	struct stat st_final;
	if (::lstat(final_dir.c_str(), &st_final) == 0) {
		RemoveDirectoryRecursive(staging_dir);
		SetError(error_out, "final_dir already exists (refusing to overwrite immutable snapshot): " + final_dir);
		return false;
	}
	if (errno != ENOENT) {
		int e = errno;
		RemoveDirectoryRecursive(staging_dir);
		SetError(error_out, "lstat(final_dir) failed: " + ErrnoString(e));
		return false;
	}

	if (!FsyncDirectoryContentsAndDir(staging_dir, error_out)) {
		RemoveDirectoryRecursive(staging_dir);
		return false;
	}

	if (::rename(staging_dir.c_str(), final_dir.c_str()) != 0) {
		int e = errno;
		RemoveDirectoryRecursive(staging_dir);
		SetError(error_out, "atomic rename(" + staging_dir + " -> " + final_dir +
		                    ") failed: " + ErrnoString(e));
		return false;
	}

	const std::string parent = ParentDir(final_dir);
	int pfd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (pfd < 0) {
		std::fprintf(stderr,
		             "[SNAPSHOT-PUBLISH] WARNING: open parent dir(%s) after rename failed: %s\n",
		             parent.c_str(), ErrnoString(errno).c_str());
	} else {
		if (FsyncRetry(pfd) != 0) {
			std::fprintf(stderr,
			             "[SNAPSHOT-PUBLISH] WARNING: fsync parent dir(%s) after rename failed: %s\n",
			             parent.c_str(), ErrnoString(errno).c_str());
		}
		::close(pfd);
	}
	return true;
}

bool VmSnapshotCloneDiskOrCopy(const std::string &src_path,
                               const std::string &dst_path,
                               CloneMethod *method_out,
                               std::string *error_out)
{
	if (method_out)
		*method_out = CloneMethod::kNone;
	if (src_path.empty() || dst_path.empty()) {
		SetError(error_out, "src_path and dst_path must be non-empty");
		return false;
	}
	struct stat st_src;
	if (::lstat(src_path.c_str(), &st_src) != 0) {
		SetError(error_out, "lstat(" + src_path + ") failed: " + ErrnoString(errno));
		return false;
	}
	if (!S_ISREG(st_src.st_mode)) {
		SetError(error_out, "src_path is not a regular file: " + src_path);
		return false;
	}
	struct stat st_dst;
	if (::lstat(dst_path.c_str(), &st_dst) == 0) {
		SetError(error_out, "dst_path already exists: " + dst_path);
		return false;
	}
	if (errno != ENOENT) {
		SetError(error_out, "lstat(" + dst_path + ") failed: " + ErrnoString(errno));
		return false;
	}

#if defined(__APPLE__)
	if (::clonefile(src_path.c_str(), dst_path.c_str(), CLONE_NOFOLLOW) == 0) {
		// APFS clonefile creates a distinct inode sharing CoW extents, so
		// normalizing dst to owner-only 0600 never alters src's permissions or bytes.
		if ((st_src.st_mode & 0777u) != 0600u)
			(void)::chmod(dst_path.c_str(), 0600u);
		if (method_out)
			*method_out = CloneMethod::kApfsClonefile;
		return true;
	}
	const int clone_err = errno;
	if (clone_err == EEXIST) {
		SetError(error_out, "dst_path already exists: " + dst_path);
		return false;
	}
	// Fall back cleanly across filesystems or non-APFS volumes.
	if (clone_err != ENOTSUP && clone_err != EXDEV && clone_err != EINVAL &&
	    clone_err != ENOSYS && clone_err != EPERM && clone_err != EACCES) {
		SetError(error_out, "clonefile(" + src_path + " -> " + dst_path +
		                    ") failed: " + ErrnoString(clone_err));
		return false;
	}
#endif

	if (!CopyFileChunked(src_path, dst_path, st_src.st_mode, error_out))
		return false;
	if (method_out)
		*method_out = CloneMethod::kByteCopy;
	return true;
}

// ---------------------------------------------------------------------------
// High-level bundle write, load, integrity verify, and canonical comparison
// ---------------------------------------------------------------------------

bool VmSnapshotWriteBundle(const std::string &final_bundle_dir,
                           const BundleWriteInput &input,
                           SnapshotManifest *written_manifest_out,
                           std::string *error_out)
{
	if (final_bundle_dir.empty()) {
		SetError(error_out, "final_bundle_dir is empty");
		return false;
	}
	if (!input.ram_data || input.ram_size == 0) {
		SetError(error_out, "ram_data/ram_size must be non-empty");
		return false;
	}
	if (!input.emu_lowmem_data || input.emu_lowmem_size != kEmuLowmemPayloadBytes) {
		SetError(error_out, "emu_lowmem_data must be exactly 0x3000 bytes");
		return false;
	}
	if (!input.nvram_data || input.nvram_size != kNvramBytes) {
		SetError(error_out, "nvram_data must be exactly 8192 bytes");
		return false;
	}
	if (input.vram_size > 0 && !input.vram_data) {
		SetError(error_out, "vram_data is null with non-zero vram_size");
		return false;
	}

	SnapshotManifest m = input.manifest_template;
	m.format_version = kFormatVersion;
	if (m.snapshot_uuid.empty())
		m.snapshot_uuid = GenerateSnapshotUuid();
	if (m.created_unix_ms == 0)
		m.created_unix_ms = CurrentUnixTimeMs();
	if (m.build_id.empty())
		m.build_id = DefaultBuildId();
	if (m.ram_page_size == 0) {
		long ps = ::sysconf(_SC_PAGESIZE);
		m.ram_page_size = (ps > 0) ? static_cast<uint64_t>(ps) : 16384u;
	}
	m.ram_size_bytes = static_cast<uint64_t>(input.ram_size);
	if (!IsPowerOfTwo(m.ram_page_size) || (m.ram_size_bytes % m.ram_page_size) != 0) {
		SetError(error_out, "ram_size must be a multiple of ram_page_size");
		return false;
	}

	// Build canonical state.bin bytes via StateTlvWriter.
	StateTlvWriter tlv;
	for (size_t i = 0; i < input.state_sections.size(); ++i) {
		const TlvSection &s = input.state_sections[i];
		if (!tlv.AddSection(s.id, s.schema_version, s.payload, error_out))
			return false;
	}
	std::vector<uint8_t> state_bytes;
	if (!tlv.Finalize(&state_bytes, error_out))
		return false;

	// Create unique sibling staging directory so rename() is same-filesystem atomic.
	static std::atomic<uint64_t> s_stage_seq(1u);
	const std::string parent = ParentDir(final_bundle_dir);
	std::string staging_dir;
	bool created = false;
	for (unsigned attempt = 0; attempt < 128u; ++attempt) {
		const uint64_t seq = s_stage_seq.fetch_add(1u);
		staging_dir = JoinPath(parent,
		                       ".vm-snapshot-staging-" + std::to_string(::getpid()) +
		                       "-" + std::to_string(seq));
		if (::mkdir(staging_dir.c_str(), 0700) == 0) {
			created = true;
			break;
		}
		if (errno != EEXIST) {
			SetError(error_out, "mkdir(" + staging_dir + ") failed: " + ErrnoString(errno));
			return false;
		}
	}
	if (!created) {
		SetError(error_out, "failed to create unique staging directory under " + parent);
		return false;
	}

	auto abort_staging = [&staging_dir]() {
		RemoveDirectoryRecursive(staging_dir);
	};

	// Prepare emu_lowmem.bin buffer (optionally zero-padded to ram_page_size).
	std::vector<uint8_t> emu_buf;
	const uint8_t *emu_ptr = input.emu_lowmem_data;
	size_t emu_file_size = input.emu_lowmem_size;
	if (input.pad_emu_lowmem_to_page && m.ram_page_size > input.emu_lowmem_size) {
		emu_file_size = static_cast<size_t>(m.ram_page_size);
		emu_buf.assign(emu_file_size, 0u);
		std::memcpy(emu_buf.data(), input.emu_lowmem_data, input.emu_lowmem_size);
		emu_ptr = emu_buf.data();
	}

	// Validate disk_clones and prepare staging subdirectories sequentially before
	// launching parallel workers so directory creation and role checks stay deterministic.
	std::set<std::string> seen_roles;
	std::set<std::string> seen_rel_paths;
	for (size_t j = 0; j < m.disks.size(); ++j)
		seen_roles.insert(m.disks[j].role);
	bool created_disks_dir = false;
	std::vector<DiskDescriptor> cloned_disks(input.disk_clones.size());
	for (size_t i = 0; i < input.disk_clones.size(); ++i) {
		const DiskCloneSpec &spec = input.disk_clones[i];
		if (spec.role.empty() || spec.src_host_path.empty()) {
			SetError(error_out, "disk_clone entry missing role or src_host_path");
			abort_staging();
			return false;
		}
		if (!seen_roles.insert(spec.role).second) {
			SetError(error_out, "duplicate disk role in snapshot: " + spec.role);
			abort_staging();
			return false;
		}
		cloned_disks[i].role = spec.role;
		cloned_disks[i].read_only = spec.read_only;
		cloned_disks[i].mounted = spec.mounted;
		if (!spec.read_only && spec.mounted) {
			if (!IsSafeBundleRelPath(spec.bundle_rel_path)) {
				SetError(error_out, "unsafe disk_clone bundle_rel_path: " + spec.bundle_rel_path);
				abort_staging();
				return false;
			}
			if (!seen_rel_paths.insert(spec.bundle_rel_path).second) {
				SetError(error_out, "duplicate disk_clone bundle_rel_path in snapshot: " + spec.bundle_rel_path);
				abort_staging();
				return false;
			}
			if (!created_disks_dir) {
				const std::string disks_dir = JoinPath(staging_dir, "disks");
				if (::mkdir(disks_dir.c_str(), 0700) != 0 && errno != EEXIST) {
					SetError(error_out, "mkdir(" + disks_dir + ") failed: " + ErrnoString(errno));
					abort_staging();
					return false;
				}
				created_disks_dir = true;
			}
			if (!EnsureParentDirs(staging_dir, spec.bundle_rel_path, error_out)) {
				abort_staging();
				return false;
			}
			cloned_disks[i].path = spec.bundle_rel_path;
		} else {
			cloned_disks[i].path = spec.src_host_path;
		}
	}

	std::string ram_sha, emu_sha, nvram_sha, vram_sha, state_sha;
	std::vector<std::function<bool(std::string *)>> tasks;
	tasks.reserve(6u + input.disk_clones.size());

	tasks.push_back([&staging_dir, &input](std::string *err) {
		return WriteFileAtomicContents(JoinPath(staging_dir, kRamFilename),
		                               input.ram_data, input.ram_size, err);
	});
	tasks.push_back([&input, &ram_sha](std::string *) {
		ram_sha = Sha256Hex(input.ram_data, input.ram_size);
		return true;
	});
	tasks.push_back([&staging_dir, emu_ptr, emu_file_size, &emu_sha](std::string *err) {
		if (!WriteFileAtomicContents(JoinPath(staging_dir, kEmuLowmemFilename),
		                             emu_ptr, emu_file_size, err))
			return false;
		emu_sha = Sha256Hex(emu_ptr, emu_file_size);
		return true;
	});
	tasks.push_back([&staging_dir, &input, &nvram_sha](std::string *err) {
		if (!WriteFileAtomicContents(JoinPath(staging_dir, kNvramFilename),
		                             input.nvram_data, input.nvram_size, err))
			return false;
		nvram_sha = Sha256Hex(input.nvram_data, input.nvram_size);
		return true;
	});
	if (input.vram_size > 0) {
		tasks.push_back([&staging_dir, &input, &vram_sha](std::string *err) {
			if (!WriteFileAtomicContents(JoinPath(staging_dir, kVramFilename),
			                             input.vram_data, input.vram_size, err))
				return false;
			vram_sha = Sha256Hex(input.vram_data, input.vram_size);
			return true;
		});
	}
	tasks.push_back([&staging_dir, &state_bytes, &state_sha](std::string *err) {
		if (!WriteFileAtomicContents(JoinPath(staging_dir, kStateFilename),
		                             state_bytes.data(), state_bytes.size(), err))
			return false;
		state_sha = Sha256Hex(state_bytes.data(), state_bytes.size());
		return true;
	});

	for (size_t i = 0; i < input.disk_clones.size(); ++i) {
		const DiskCloneSpec *spec = &input.disk_clones[i];
		DiskDescriptor *out = &cloned_disks[i];
		tasks.push_back([&staging_dir, spec, out](std::string *err) {
			if (!spec->read_only && spec->mounted) {
				const std::string dst_path = JoinPath(staging_dir, spec->bundle_rel_path);
				if (!VmSnapshotCloneDiskOrCopy(spec->src_host_path, dst_path, nullptr, err))
					return false;
				// Golden bundled disk artifacts must remain immutable on disk; clone
				// overlays make their own writable copies before booting.
				(void)::chmod(dst_path.c_str(), 0400);
				return Sha256File(dst_path, &out->sha256, &out->size_bytes, err);
			}
			return Sha256File(spec->src_host_path, &out->sha256, &out->size_bytes, err);
		});
	}

	if (!RunParallelTasks(tasks, error_out)) {
		abort_staging();
		return false;
	}

	m.ram_layout.ram.filename = kRamFilename;
	m.ram_layout.ram.size_bytes = input.ram_size;
	m.ram_layout.ram.payload_bytes = input.ram_size;
	m.ram_layout.ram.sha256 = std::move(ram_sha);

	m.ram_layout.emu_lowmem.filename = kEmuLowmemFilename;
	m.ram_layout.emu_lowmem.size_bytes = emu_file_size;
	m.ram_layout.emu_lowmem.payload_bytes = input.emu_lowmem_size;
	m.ram_layout.emu_lowmem.sha256 = std::move(emu_sha);

	m.ram_layout.nvram.filename = kNvramFilename;
	m.ram_layout.nvram.size_bytes = input.nvram_size;
	m.ram_layout.nvram.payload_bytes = input.nvram_size;
	m.ram_layout.nvram.sha256 = std::move(nvram_sha);

	m.ram_layout.vram.filename = (input.vram_size > 0) ? kVramFilename : "";
	m.ram_layout.vram.size_bytes = input.vram_size;
	if (input.vram_size > 0)
		m.ram_layout.vram.sha256 = std::move(vram_sha);
	else
		m.ram_layout.vram.sha256.clear();

	m.ram_layout.state.filename = kStateFilename;
	m.ram_layout.state.size_bytes = state_bytes.size();
	m.ram_layout.state.payload_bytes = state_bytes.size();
	m.ram_layout.state.sha256 = std::move(state_sha);

	for (size_t i = 0; i < cloned_disks.size(); ++i)
		m.disks.push_back(std::move(cloned_disks[i]));

	// Compute canonical snapshot digest and serialize manifest.json.
	m.snapshot_digest = ComputeCanonicalSnapshotDigest(m);
	std::string manifest_json;
	if (!SerializeManifestJson(m, &manifest_json, error_out)) {
		abort_staging();
		return false;
	}
	if (!WriteFileAtomicContents(JoinPath(staging_dir, kManifestFilename),
	                             reinterpret_cast<const uint8_t *>(manifest_json.data()),
	                             manifest_json.size(),
	                             error_out)) {
		abort_staging();
		return false;
	}

	if (!VmSnapshotPublishAtomic(staging_dir, final_bundle_dir, error_out))
		return false;

	if (written_manifest_out)
		*written_manifest_out = std::move(m);
	return true;
}

bool VmSnapshotLoadManifest(const std::string &bundle_dir,
                            SnapshotManifest *manifest_out,
                            std::string *error_out)
{
	std::vector<uint8_t> raw;
	if (!ReadWholeFile(JoinPath(bundle_dir, kManifestFilename),
	                   &raw, 16u * 1024u * 1024u, error_out))
		return false;
	std::string json(reinterpret_cast<const char *>(raw.data()), raw.size());
	return ParseManifestJson(json, manifest_out, error_out);
}

bool VmSnapshotVerifyBundleIntegrity(const std::string &bundle_dir,
                                     SnapshotManifest *manifest_out,
                                     std::vector<TlvSection> *sections_out,
                                     std::string *error_out,
                                     bool verify_bundled_disks)
{
	SnapshotManifest m;
	if (!VmSnapshotLoadManifest(bundle_dir, &m, error_out))
		return false;

	const std::string recomputed = ComputeCanonicalSnapshotDigest(m);
	if (m.snapshot_digest != recomputed) {
		SetError(error_out, "bundle snapshot_digest mismatch: manifest=" +
		                    m.snapshot_digest + " recomputed=" + recomputed);
		return false;
	}

	if (m.ram_layout.ram.size_bytes != m.ram_size_bytes) {
		SetError(error_out, "manifest ram_layout.ram.size_bytes != ram_size_bytes");
		return false;
	}
	if (m.ram_layout.emu_lowmem.payload_bytes != kEmuLowmemPayloadBytes) {
		SetError(error_out, "manifest emu_lowmem.payload_bytes must be 0x3000");
		return false;
	}
	if (m.ram_layout.nvram.size_bytes != kNvramBytes) {
		SetError(error_out, "manifest nvram.size_bytes must be 8192");
		return false;
	}

	if (m.ram_layout.ram.filename != kRamFilename ||
	    m.ram_layout.emu_lowmem.filename != kEmuLowmemFilename ||
	    m.ram_layout.nvram.filename != kNvramFilename ||
	    m.ram_layout.state.filename != kStateFilename) {
		SetError(error_out, "manifest ram_layout contains non-canonical region filename");
		return false;
	}
	if (m.ram_layout.vram.size_bytes > 0 && m.ram_layout.vram.filename != kVramFilename) {
		SetError(error_out, "manifest vram.filename must be vram.bin when vram.size_bytes > 0");
		return false;
	}
	if (m.ram_layout.vram.size_bytes == 0 && !m.ram_layout.vram.filename.empty()) {
		SetError(error_out, "manifest vram.filename must be empty when vram.size_bytes == 0");
		return false;
	}

	std::vector<std::function<bool(std::string *)>> tasks;
	tasks.reserve(5u + (verify_bundled_disks ? m.disks.size() : 0u));

	tasks.push_back([&bundle_dir, &m](std::string *err) {
		return VerifyFileMatchesRegion(bundle_dir, m.ram_layout.ram, "ram.bin", err);
	});
	tasks.push_back([&bundle_dir, &m](std::string *err) {
		return VerifyFileMatchesRegion(bundle_dir, m.ram_layout.emu_lowmem, "emu_lowmem.bin", err);
	});
	tasks.push_back([&bundle_dir, &m](std::string *err) {
		return VerifyFileMatchesRegion(bundle_dir, m.ram_layout.nvram, "nvram.bin", err);
	});
	tasks.push_back([&bundle_dir, &m](std::string *err) {
		return VerifyFileMatchesRegion(bundle_dir, m.ram_layout.state, "state.bin", err);
	});

	if (m.ram_layout.vram.size_bytes > 0) {
		RegionDescriptor vreg;
		vreg.filename = m.ram_layout.vram.filename;
		vreg.size_bytes = m.ram_layout.vram.size_bytes;
		vreg.payload_bytes = m.ram_layout.vram.size_bytes;
		vreg.sha256 = m.ram_layout.vram.sha256;
		tasks.push_back([&bundle_dir, vreg](std::string *err) {
			return VerifyFileMatchesRegion(bundle_dir, vreg, "vram.bin", err);
		});
	}

	// Verify any bundled disk images stored under disks/ inside the bundle
	// unless caller explicitly skips redundant template copies (e.g. live
	// emulator restore, which hashes every attached runtime disk directly).
	for (size_t i = 0; i < m.disks.size(); ++i) {
		const DiskDescriptor *dp = &m.disks[i];
		if (dp->path.compare(0, 6, "disks/") == 0) {
			if (!IsSafeBundleRelPath(dp->path)) {
				SetError(error_out, "unsafe bundled disk path: " + dp->path);
				return false;
			}
			if (verify_bundled_disks) {
				tasks.push_back([&bundle_dir, dp](std::string *err) {
					const std::string disk_full = JoinPath(bundle_dir, dp->path);
					std::string actual_sha;
					uint64_t actual_size = 0;
					if (!Sha256File(disk_full, &actual_sha, &actual_size, err))
						return false;
					if (actual_size != dp->size_bytes) {
						SetError(err, "bundled disk '" + dp->role + "' size mismatch");
						return false;
					}
					if (actual_sha != ToLowerAscii(dp->sha256)) {
						SetError(err, "bundled disk '" + dp->role + "' sha256 mismatch");
						return false;
					}
					return true;
				});
			}
		}
	}

	if (!RunParallelTasks(tasks, error_out))
		return false;

	std::vector<uint8_t> state_bytes;
	if (!ReadWholeFile(JoinPath(bundle_dir, m.ram_layout.state.filename),
	                   &state_bytes, kMaxSectionPayloadBytes, error_out))
		return false;
	StateTlvReader reader;
	if (!reader.Parse(state_bytes, error_out))
		return false;

	if (sections_out)
		*sections_out = reader.Sections();
	if (manifest_out)
		*manifest_out = std::move(m);
	return true;
}

bool VmSnapshotBundlesCanonicallyEqual(const std::string &bundle_dir_a,
                                       const std::string &bundle_dir_b,
                                       std::string *diff_out)
{
	SnapshotManifest ma, mb;
	std::string err;
	if (!VmSnapshotVerifyBundleIntegrity(bundle_dir_a, &ma, nullptr, &err)) {
		SetError(diff_out, "bundle A invalid: " + err);
		return false;
	}
	if (!VmSnapshotVerifyBundleIntegrity(bundle_dir_b, &mb, nullptr, &err)) {
		SetError(diff_out, "bundle B invalid: " + err);
		return false;
	}
	if (ma.snapshot_digest != mb.snapshot_digest) {
		SetError(diff_out, "canonical snapshot_digest mismatch: A=" +
		                   ma.snapshot_digest + " B=" + mb.snapshot_digest);
		return false;
	}

	if (!FilesByteEqual(JoinPath(bundle_dir_a, ma.ram_layout.state.filename),
	                    JoinPath(bundle_dir_b, mb.ram_layout.state.filename), diff_out) ||
	    !FilesByteEqual(JoinPath(bundle_dir_a, ma.ram_layout.ram.filename),
	                    JoinPath(bundle_dir_b, mb.ram_layout.ram.filename), diff_out) ||
	    !FilesByteEqual(JoinPath(bundle_dir_a, ma.ram_layout.emu_lowmem.filename),
	                    JoinPath(bundle_dir_b, mb.ram_layout.emu_lowmem.filename), diff_out) ||
	    !FilesByteEqual(JoinPath(bundle_dir_a, ma.ram_layout.nvram.filename),
	                    JoinPath(bundle_dir_b, mb.ram_layout.nvram.filename), diff_out))
		return false;

	if (ma.ram_layout.vram.size_bytes != mb.ram_layout.vram.size_bytes) {
		SetError(diff_out, "vram size mismatch");
		return false;
	}
	if (ma.ram_layout.vram.size_bytes > 0) {
		if (!FilesByteEqual(JoinPath(bundle_dir_a, ma.ram_layout.vram.filename),
		                    JoinPath(bundle_dir_b, mb.ram_layout.vram.filename), diff_out))
			return false;
	}
	return true;
}

} // namespace vm_snapshot
