// Offline unit test for prime_range_ok (block-driver Prime range admission).
// No emulator: pure logic.  Build+run: make -C SheepShaver prime-range-test
#include "prime_range.h"
#include <cstdio>

static int failures = 0;
static void check(bool ok, const char *what) {
	if (!ok) { printf("FAIL: %s\n", what); failures++; }
}

int main()
{
	const uint64_t kSize = 2880u * 512u;	// 1440K floppy

	// Ordinary in-range requests.
	check(prime_range_ok(0, 512, kSize), "first block");
	check(prime_range_ok(0, kSize, kSize), "whole medium in one request");
	check(prime_range_ok((int64_t)kSize - 512, 512, kSize), "last block");
	check(prime_range_ok((int64_t)kSize, 0, kSize), "zero-length request at end of medium");

	// The defects: requests that end past the medium used to reach pwrite and grow the image.
	check(!prime_range_ok((int64_t)kSize, 512, kSize), "one block past the end");
	check(!prime_range_ok((int64_t)kSize - 512, 1024, kSize), "request straddling the end");
	check(!prime_range_ok(INT64_C(1) << 40, 512, kSize), "64-bit position far past the end (1 TiB)");
	check(!prime_range_ok((int64_t)kSize + 512, 0, kSize), "zero-length request past the end");

	// A 64-bit ioWPosOffset with the top bit set arrives as a negative position.
	check(!prime_range_ok(-512, 512, kSize), "negative position");
	check(!prime_range_ok(INT64_MIN, 0, kSize), "most negative position");

	// No wrap: position + length would overflow a naive 64-bit sum.
	check(!prime_range_ok(INT64_MAX, UINT64_MAX, kSize), "position + length must not wrap");
	check(!prime_range_ok(512, UINT64_MAX, kSize), "huge length");
	check(prime_range_ok(INT64_MAX - 511, 511, (uint64_t)INT64_MAX), "largest representable medium, last bytes");

	// Empty medium admits only the empty request at 0.
	check(prime_range_ok(0, 0, 0), "empty request on empty medium");
	check(!prime_range_ok(0, 512, 0), "any data on empty medium");

	if (failures) {
		printf("prime_range_test: %d FAILED\n", failures);
		return 1;
	}
	printf("prime_range_test: all checks passed\n");
	return 0;
}
