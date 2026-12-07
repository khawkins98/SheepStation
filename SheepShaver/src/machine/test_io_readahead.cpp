/*
 *  test_io_readahead.cpp - unit gate for speculative readahead (#911)
 *
 *  The properties worth pinning are the safety ones. Readahead is allowed to be
 *  useless (its ceiling is small -- see #864), but it is never allowed to be
 *  unsafe or to lie: it must not disturb the data the emulator thread reads, it
 *  must be inert when off, and its counters must make "it never ran" visible
 *  rather than indistinguishable from "it ran and did nothing".
 */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "io_readahead.h"

static int failures = 0;

static void check(bool ok, const char *what)
{
	if (!ok) {
		printf("  FAIL: %s\n", what);
		failures++;
	}
}

#define FILE_BYTES  (512u * 1024u)

static char g_path[] = "/tmp/ns911_readahead_XXXXXX";
static int  g_fd = -1;

static bool make_fixture(void)
{
	g_fd = mkstemp(g_path);
	if (g_fd < 0)
		return false;
	uint8_t *buf = (uint8_t *)malloc(FILE_BYTES);
	if (!buf)
		return false;
	for (uint32_t i = 0; i < FILE_BYTES; ++i)
		buf[i] = (uint8_t)(i & 0xffu);
	const bool ok = write(g_fd, buf, FILE_BYTES) == (ssize_t)FILE_BYTES;
	free(buf);
	return ok;
}

/* Wait for the helper to act, with a deadline so a stall fails loudly. */
static bool wait_prefetch(uint64_t target, int timeout_ms)
{
	for (int i = 0; i < timeout_ms * 10; ++i) {
		if (io_readahead_prefetches() >= target)
			return true;
		usleep(100);
	}
	return false;
}

/* ------------------------------------------------------------------ S1 --- */
static void s1_inert_when_off(void)
{
	printf("[S1] inert while stopped\n");
	check(!io_readahead_active(), "S1 not active before start");
	io_readahead_hint(g_fd, 0, 4096);            /* must be a no-op */
	check(io_readahead_hints() == 0, "S1 hint ignored while stopped");
	check(io_readahead_prefetches() == 0, "S1 no prefetch while stopped");
	io_readahead_stop();                          /* no-op, not a crash */
	printf("  (survived while off)\n");
}

/* ------------------------------------------------------------------ S2 --- */
static void s2_prefetch_runs(void)
{
	printf("[S2] helper prefetches a hinted range\n");
	check(io_readahead_start(64 * 1024), "S2 start");
	check(io_readahead_active(), "S2 active");

	io_readahead_hint(g_fd, 8192, 32768);
	check(wait_prefetch(1, 2000), "S2 helper issued a prefetch");
	check(io_readahead_bytes() > 0, "S2 bytes pulled through");
	check(io_readahead_errors() == 0, "S2 no pread errors");
	check(io_readahead_hints() == 1, "S2 hint counted");

	io_readahead_report("S2");
	io_readahead_stop();
	check(!io_readahead_active(), "S2 stopped");
}

/* ------------------------------------------------------------------ S3 --- */
/* The emulator thread's own reads must be byte-identical whether or not the
 * helper is running. This is the claim that lets readahead ship without an
 * IODone protocol: it cannot change what the guest sees. */
static void s3_data_unchanged(void)
{
	printf("[S3] concurrent prefetch does not disturb reader data\n");
	uint8_t want[8192], got[8192];
	check(pread(g_fd, want, sizeof(want), 4096) == (ssize_t)sizeof(want),
	      "S3 baseline read");

	check(io_readahead_start(64 * 1024), "S3 start");
	bool mismatch = false;
	for (int i = 0; i < 200; ++i) {
		io_readahead_hint(g_fd, 4096 + (uint64_t)((i * 512) % 0x40000), 32768);
		if (pread(g_fd, got, sizeof(got), 4096) != (ssize_t)sizeof(got) ||
		    memcmp(want, got, sizeof(want)) != 0) {
			mismatch = true;
			break;
		}
	}
	check(!mismatch, "S3 reader data identical under concurrent prefetch");
	io_readahead_report("S3");
	io_readahead_stop();
}

/* ------------------------------------------------------------------ S4 --- */
/* A burst faster than the helper supersedes older hints -- and says so. */
static void s4_supersede_is_counted(void)
{
	printf("[S4] superseded hints are counted, not silent\n");
	check(io_readahead_start(64 * 1024), "S4 start");
	for (int i = 0; i < 2000; ++i)
		io_readahead_hint(g_fd, (uint64_t)(i * 512) % 0x40000, 16384);
	check(io_readahead_hints() == 2000, "S4 every hint counted");
	/* A single-slot mailbox under a 2000-hint burst must have dropped some. */
	check(io_readahead_superseded() > 0, "S4 supersession visible in counters");
	io_readahead_report("S4");
	io_readahead_stop();
}

/* ------------------------------------------------------------------ S5 --- */
static void s5_bad_fd_is_counted_not_fatal(void)
{
	printf("[S5] bad descriptor is counted, never fatal\n");
	check(io_readahead_start(16 * 1024), "S5 start");
	const uint64_t before = io_readahead_hints();
	io_readahead_hint(-1, 0, 4096);
	check(io_readahead_hints() == before, "S5 negative fd refused at the door");

	/* A closed-but-plausible descriptor reaches pread() and must be absorbed. */
	int dead = dup(g_fd);
	close(dead);
	io_readahead_hint(dead, 0, 4096);
	for (int i = 0; i < 2000 && io_readahead_errors() == 0; ++i)
		usleep(100);
	check(io_readahead_errors() >= 1, "S5 pread failure counted");
	io_readahead_report("S5");
	io_readahead_stop();
	printf("  (survived a dead descriptor)\n");
}

int main(void)
{
	printf("=== io_readahead unit gate (#911) ===\n");
	if (!make_fixture()) {
		printf("FAIL: could not create fixture\n");
		return 1;
	}

	s1_inert_when_off();
	s2_prefetch_runs();
	s3_data_unchanged();
	s4_supersede_is_counted();
	s5_bad_fd_is_counted_not_fatal();

	close(g_fd);
	unlink(g_path);

	if (failures == 0) {
		printf("=== PASS ===\n");
		return 0;
	}
	printf("=== FAIL (%d) ===\n", failures);
	return 1;
}
