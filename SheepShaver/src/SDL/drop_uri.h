/*
 * drop_uri.h - Normalize SDL3 drag-and-drop file paths and file:// URIs.
 *
 * Kept header-only and SDL-independent so offline unit tests can exercise
 * URI stripping, percent-decoding, and NUL-byte rejection directly.
 */
#ifndef NS_DROP_URI_H
#define NS_DROP_URI_H

#include <cstring>
#include <string>
#include <utility>

#ifdef _WIN32
#define ns_drop_strncasecmp _strnicmp
#else
#include <strings.h>
#define ns_drop_strncasecmp strncasecmp
#endif

inline int ns_drop_hex_value(unsigned char ch) {
	if (ch >= '0' && ch <= '9')
		return ch - '0';
	if (ch >= 'a' && ch <= 'f')
		return 10 + (ch - 'a');
	if (ch >= 'A' && ch <= 'F')
		return 10 + (ch - 'A');
	return -1;
}

/*
 * Normalize a single dropped path or file:// URI into a local filesystem path.
 * - Strips file://localhost/ -> /... and file:/// -> /...
 * - Percent-decodes valid %XX sequences, rejecting %00 (embedded NUL).
 * - Rejects non-local file://<host>/... URIs.
 * - Passes non-file:// paths straight through unchanged.
 */
inline bool ns_normalize_drop_path(const char *raw, std::string &out) {
	out.clear();
	if (!raw || !*raw)
		return false;

	if (ns_drop_strncasecmp(raw, "file://", 7) != 0) {
		out.assign(raw);
		return true;
	}

	const char *p = raw + 7;
	if (ns_drop_strncasecmp(p, "localhost/", 10) == 0) {
		p += 9;
	} else if (*p != '/') {
		return false;
	}

	std::string decoded;
	decoded.reserve(std::strlen(p));
	for (size_t i = 0; p[i] != '\0';) {
		if (p[i] == '%') {
			const int hi = p[i + 1] ? ns_drop_hex_value(static_cast<unsigned char>(p[i + 1])) : -1;
			const int lo = (hi >= 0 && p[i + 2]) ? ns_drop_hex_value(static_cast<unsigned char>(p[i + 2])) : -1;
			if (hi >= 0 && lo >= 0) {
				const unsigned char byte = static_cast<unsigned char>((hi << 4) | lo);
				if (byte == 0)
					return false;
				decoded.push_back(static_cast<char>(byte));
				i += 3;
				continue;
			}
		}
		decoded.push_back(p[i]);
		i += 1;
	}

	if (decoded.empty())
		return false;
	out = std::move(decoded);
	return true;
}

#undef ns_drop_strncasecmp

#endif /* NS_DROP_URI_H */
