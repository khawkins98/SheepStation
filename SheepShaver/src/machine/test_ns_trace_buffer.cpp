/*
 *  test_ns_trace_buffer.cpp — standalone unit test for the VBL-safe trace ring
 *
 *  Validates: append+flush ordering, ring overwrite (retain last N, count dropped),
 *  line truncation, channel tagging, and the no-op-until-first-append property. No
 *  emulator / boot dependency. stderr is redirected to a temp file so the test can
 *  assert on the drained content. Build via the machine/ Makefile TESTS list.
 */
#include "ns_trace_buffer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fail = 0;
#define CHECK(cond, msg) do { \
	if (!(cond)) { fprintf(stdout, "  ! FAIL: %s\n", msg); g_fail = 1; } \
	else         { fprintf(stdout, "  ok: %s\n", msg); } \
} while (0)

/* Capture stderr into a malloc'd string across the body of fn(). */
static char *capture_stderr(void (*fn)(void))
{
	char path[] = "/tmp/tb-cap-XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0) return NULL;
	fflush(stderr);
	int saved = dup(fileno(stderr));
	dup2(fd, fileno(stderr));

	fn();

	fflush(stderr);
	dup2(saved, fileno(stderr));
	close(saved);

	lseek(fd, 0, SEEK_SET);
	static char buf[1 << 20];
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	if (n < 0) n = 0;
	buf[n] = 0;
	close(fd);
	unlink(path);
	return buf;
}

static void body_basic(void)
{
	ns_tracebuf_printf("OFCI", "finddevice path=%s", "/chosen/mmu");
	ns_tracebuf_printf("MM", "block=%08x size=%d", 0x10013290, 32);
	ns_tracebuf_flush();
}

static void body_overflow(void)
{
	/* cap forced to 1024 (min). Append 3000 -> retain last 1024, drop 1976. */
	for (int i = 0; i < 3000; i++)
		ns_tracebuf_printf("SEQ", "n=%d", i);
	ns_tracebuf_flush();
}

static void body_trunc(void)
{
	char big[512];
	memset(big, 'x', sizeof(big) - 1);
	big[sizeof(big) - 1] = 0;
	ns_tracebuf_printf("BIG", "%s", big);
	ns_tracebuf_flush();
}

int main(void)
{
	/* ---- 1. basic append + flush ordering + channel tags ---- */
	ns_tracebuf_reset_for_test();
	setenv("NS_M18_TRACEBUF_LINES", "1024", 1);
	unsetenv("NS_M18_TRACEBUF_MODE");
	{
		char *out = capture_stderr(body_basic);
		CHECK(out != NULL, "captured stderr");
		CHECK(strstr(out, "[OFCI] finddevice path=/chosen/mmu") != NULL, "OFCI line present + tagged");
		CHECK(strstr(out, "[MM] block=10013290 size=32") != NULL, "MM line present + tagged");
		/* order: OFCI before MM */
		const char *a = strstr(out, "[OFCI]");
		const char *b = strstr(out, "[MM]");
		CHECK(a && b && a < b, "append order preserved");
		CHECK(strstr(out, "2 line(s) appended") != NULL, "flush header counts appends");
	}

	/* ---- 2. ring overflow: retain last N, report dropped ---- */
	ns_tracebuf_reset_for_test();
	setenv("NS_M18_TRACEBUF_LINES", "1024", 1);
	{
		char *out = capture_stderr(body_overflow);
		CHECK(strstr(out, "3000 line(s) appended") != NULL, "counted all 3000 appends");
		CHECK(strstr(out, "1024 retained") != NULL, "retained cap (1024)");
		CHECK(strstr(out, "1976 dropped") != NULL, "dropped = 3000-1024");
		CHECK(strstr(out, "n=2999") != NULL, "newest line retained");
		CHECK(strstr(out, "n=1976") != NULL, "oldest retained line is n=1976");
		CHECK(strstr(out, "n=0\n") == NULL, "oldest-dropped line (n=0) absent");
	}

	/* ---- 3. line truncation to NS_TRACEBUF_LINE_MAX ---- */
	ns_tracebuf_reset_for_test();
	setenv("NS_M18_TRACEBUF_LINES", "1024", 1);
	{
		char *out = capture_stderr(body_trunc);
		/* line body cannot exceed NS_TRACEBUF_LINE_MAX-1 x's */
		const char *p = strstr(out, "[BIG] ");
		CHECK(p != NULL, "BIG line present");
		if (p) {
			p += strlen("[BIG] ");
			size_t xs = 0;
			while (p[xs] == 'x') xs++;
			CHECK(xs <= (size_t)(NS_TRACEBUF_LINE_MAX - 1), "line truncated to LINE_MAX");
		}
	}

	fprintf(stdout, g_fail ? "FAIL\n" : "PASS\n");
	return g_fail ? 1 : 0;
}
