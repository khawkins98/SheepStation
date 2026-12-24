/*
 *  prefs_parse.h - Checked text-to-value helpers for preferences
 *
 *  Pure logic, no emulator headers: built on its own by prefs_parse_test.cpp
 *  (make -C SheepShaver prefs-parse-test).
 */

#ifndef PREFS_PARSE_H
#define PREFS_PARSE_H

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/*
 * Parse an INT32 preference value.
 *
 * Returns false only when the value cannot be represented, so the caller can
 * report it and keep the previous setting.  Before this helper the prefs-file
 * loader multiplied an int32 by the K/M/G scale unchecked (`ramsize 2G`
 * wrapped to a negative number and was then clamped to the 16 MiB minimum
 * with no parse error) and the command line used atoi, whose behaviour on an
 * out-of-range number is undefined.
 *
 * Deliberately unchanged, because existing prefs files may depend on it:
 *  - syntax per source: files take base 0 (decimal, 0x hex, 0 octal) and an
 *    optional K/M/G scale; the command line takes decimal with no scale;
 *  - text with no leading number still yields 0, and text after the number
 *    (or after the scale letter) is still ignored;
 *  - an unscaled value in INT32_MAX+1 .. UINT32_MAX keeps its 32-bit pattern
 *    (0xFFFFFFFF stays -1), which is what the old `int32 = strtol()` did.
 * So this is not a strict validator; it only refuses what used to wrap.
 */
static inline bool prefs_parse_int32(const char *value, bool from_cli, int32_t *out)
{
	errno = 0;
	char *end;
	long long n = strtoll(value, &end, from_cli ? 10 : 0);
	if (errno == ERANGE)
		return false;

	long long scale = 1;
	if (!from_cli) {
		switch (*end) {
			case 'k': case 'K': scale = 1024LL; break;
			case 'm': case 'M': scale = 1024LL * 1024; break;
			case 'g': case 'G': scale = 1024LL * 1024 * 1024; break;
		}
	}

	if (scale == 1 && !from_cli) {
		if (n < INT32_MIN || n > (long long)UINT32_MAX)
			return false;
		*out = (int32_t)(uint32_t)n;
		return true;
	}
	if (n < INT32_MIN / scale || n > INT32_MAX / scale)
		return false;
	*out = (int32_t)(n * scale);
	return true;
}

/*
 * Remove trailing whitespace (including the CR of a CRLF line ending) in
 * place.  The file loader compares a boolean value with the exact text
 * "true", so `nosound true\r` or a trailing space silently stored false.
 */
static inline void prefs_trim_trailing_space(char *s)
{
	size_t len = strlen(s);
	while (len > 0 && isspace((unsigned char)s[len - 1]))
		s[--len] = '\0';
}

#endif
