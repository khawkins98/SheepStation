// Offline unit test for the checked prefs text helpers (src/include/prefs_parse.h).
// No emulator: pure logic.  Build+run: make -C SheepShaver prefs-parse-test
#include "prefs_parse.h"
#include <cstdio>

static int failures = 0;
static void check(bool ok, const char *what) {
	if (!ok) { printf("FAIL: %s\n", what); failures++; }
}

static bool file_is(const char *text, int32_t want) {
	int32_t got = 0x5a5a5a5a;
	return prefs_parse_int32(text, false, &got) && got == want;
}
static bool cli_is(const char *text, int32_t want) {
	int32_t got = 0x5a5a5a5a;
	return prefs_parse_int32(text, true, &got) && got == want;
}
static bool file_refused(const char *text) {
	int32_t got = 0x5a5a5a5a;
	return !prefs_parse_int32(text, false, &got) && got == 0x5a5a5a5a;
}
static bool cli_refused(const char *text) {
	int32_t got = 0x5a5a5a5a;
	return !prefs_parse_int32(text, true, &got) && got == 0x5a5a5a5a;
}
static bool trims_to(const char *in, const char *want) {
	char buf[64];
	snprintf(buf, sizeof(buf), "%s", in);
	prefs_trim_trailing_space(buf);
	return strcmp(buf, want) == 0;
}

int main()
{
	// Prefs file: values that already worked must be bit-for-bit unchanged.
	check(file_is("0", 0), "file 0");
	check(file_is("512", 512), "file decimal");
	check(file_is("-1", -1), "file negative");
	check(file_is("0x20000000", 0x20000000), "file hex");
	check(file_is("010", 8), "file octal (base 0)");
	check(file_is("64K", 64 * 1024), "file K");
	check(file_is("64k", 64 * 1024), "file k");
	check(file_is("512M", 512 * 1024 * 1024), "file M");
	check(file_is("1G", 1024 * 1024 * 1024), "file G");
	check(file_is("1GB", 1024 * 1024 * 1024), "file GB (text after the scale letter is ignored)");
	check(file_is("16 # comment", 16), "file trailing text is ignored");
	check(file_is("abc", 0), "file non-numeric text still reads as 0");
	check(file_is("", 0), "file empty value still reads as 0");
	check(file_is("2147483647", INT32_MAX), "file INT32_MAX");
	check(file_is("-2147483648", INT32_MIN), "file INT32_MIN");
	check(file_is("0xFFFFFFFF", -1), "file 32-bit pattern keeps its legacy meaning");
	check(file_is("0x80000000", INT32_MIN), "file 0x80000000 keeps its legacy meaning");
	check(file_is("-2G", INT32_MIN), "file -2G is exactly INT32_MIN");

	// Prefs file: what used to wrap is now refused, leaving the output untouched.
	check(file_refused("2G"), "file 2G overflowed int32 (was a negative ramsize)");
	check(file_refused("3G"), "file 3G");
	check(file_refused("4G"), "file 4G (wrapped to 0)");
	check(file_refused("2048M"), "file 2048M");
	check(file_refused("2097152K"), "file 2097152K");
	check(file_refused("-3G"), "file -3G");
	check(file_refused("4294967296"), "file 2^32 unscaled");
	check(file_refused("-2147483649"), "file below INT32_MIN");
	check(file_refused("99999999999999999999999"), "file beyond long long");

	// Command line: decimal only, no scale (the suffix is ignored, as with atoi).
	check(cli_is("512", 512), "cli decimal");
	check(cli_is("-5", -5), "cli negative");
	check(cli_is("1G", 1), "cli suffix is not a scale");
	check(cli_is("0x10", 0), "cli is decimal only");
	check(cli_is("abc", 0), "cli non-numeric text still reads as 0");
	check(cli_is("2147483647", INT32_MAX), "cli INT32_MAX");
	check(cli_is("-2147483648", INT32_MIN), "cli INT32_MIN");
	check(cli_refused("2147483648"), "cli above INT32_MAX (atoi was undefined here)");
	check(cli_refused("-2147483649"), "cli below INT32_MIN");
	check(cli_refused("99999999999999999999999"), "cli beyond long long");

	// Trailing whitespace on a value.
	check(trims_to("true\r", "true"), "CR from a CRLF line");
	check(trims_to("true \t", "true"), "trailing space and tab");
	check(trims_to("true", "true"), "nothing to trim");
	check(trims_to("", ""), "empty");
	check(trims_to(" \r", ""), "only whitespace");
	check(trims_to("a b ", "a b"), "inner whitespace is kept");

	if (failures) {
		printf("prefs_parse_test: %d FAILED\n", failures);
		return 1;
	}
	printf("prefs_parse_test: all checks passed\n");
	return 0;
}
