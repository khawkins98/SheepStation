/*
 *  prime_range.h - Range admission for block-driver Prime requests
 *
 *  Pure logic, no emulator headers: built on its own by prime_range_test.cpp
 *  (make -C SheepShaver prime-range-test).
 */

#ifndef PRIME_RANGE_H
#define PRIME_RANGE_H

#include <stdint.h>

/*
 * Why this exists: the disk and floppy drivers pass a guest-chosen position
 * and length straight to pread/pwrite on the backing file.  A write beyond
 * the size the driver reported to the guest grew the host image file (or, on
 * a partitioned image, landed in whatever follows the HFS partition), and a
 * 64-bit position with the top bit set reached the host as a negative offset.
 *
 * The request is admitted only if [position, position + length) lies inside
 * [0, size_bytes).  All arithmetic is 64-bit and written so it cannot wrap.
 * A zero-length request at exactly size_bytes is admitted, matching a seek to
 * end of medium.
 *
 * Not established here: alignment, the guest buffer, or write permission;
 * callers keep their own checks for those.
 */
static inline bool prime_range_ok(int64_t position, uint64_t length, uint64_t size_bytes)
{
	if (position < 0)
		return false;
	if ((uint64_t)position > size_bytes)
		return false;
	return length <= size_bytes - (uint64_t)position;
}

#endif
