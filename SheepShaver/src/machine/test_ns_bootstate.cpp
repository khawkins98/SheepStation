/*
 *  test_ns_bootstate.cpp — standalone unit test for the boot-state differential core
 *
 *  Validates against a FAKE guest memory (no emulator/boot): milestone accumulation,
 *  arm gate (no-op + byte-identical when unset), zone-base indirection through *(0x2a6),
 *  the JSON shape (lowmem/syszone_header/scalars keys), the #201 degenerate-zone signature
 *  (free_head self-link) round-trips into the JSON, and the file sink. Build via the
 *  machine/ Makefile TESTS list.
 */
#include "ns_bootstate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fail = 0;
#define CHECK(cond, msg) do { \
	if (!(cond)) { fprintf(stdout, "  ! FAIL: %s\n", msg); g_fail = 1; } \
	else         { fprintf(stdout, "  ok: %s\n", msg); } \
} while (0)

/* ---- fake guest memory: a HEALTHY zone and a #201-DEGENERATE zone selectable ------- */

static uint32_t g_syszone_base = 0x10000000;
static int      g_degenerate   = 0;   /* 1 => free_head self-links to base (the #201 signature) */

static uint32_t fake_read32(uint32_t ea)
{
	/* lowmem cells */
	switch (ea) {
		case 0x2a6: return g_syszone_base;      /* SysZone ptr           */
		case 0x118: return g_syszone_base;      /* TheZone == SysZone     */
		case 0x2aa: return g_syszone_base;      /* ApplZone == SysZone    */
		case 0x108: return 0x1eecf76e;          /* MemTop                 */
		case 0x2b6: return 0x00001400;          /* ExpandMem              */
		case 0x16a: return 0x0000107d;          /* Ticks                  */
	}
	/* zone header at base+off */
	uint32_t base = g_syszone_base;
	if (ea >= base && ea < base + 0x100) {
		uint32_t off = ea - base;
		switch (off) {
			case 0x00: return base + 0x15890;   /* bkLim (~88KB extent, the HEAVY value) */
			case 0x08: return 0x00005c0c;
			case 0x0c: return 0x00000830;       /* zcbFree                               */
			case 0x10: return 0x00000000;       /* gzProc = 0                            */
			case 0x18: return base;             /* lo                                    */
			case 0x20: return g_degenerate ? base : 0x00000000; /* free_head: self-link vs NIL */
			case 0x24: return 0x00000000;
			case 0x40: return base + 0x15890;   /* hi                                    */
		}
	}
	return 0xffffffffu;
}

/* Capture stderr into a static buffer across fn(). */
static char *capture_stderr(void (*fn)(void))
{
	char path[] = "/tmp/bs-cap-XXXXXX";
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
	static char buf[1 << 18];
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	if (n < 0) n = 0;
	buf[n] = 0;
	close(fd);
	unlink(path);
	return buf;
}

/* ---- scenario bodies -------------------------------------------------------------- */

static void body_two_milestones(void)
{
	ns_bootstate_scalars sc0 = { /*program_max*/2, /*dr68k*/0, /*dec*/12, /*irq*/0 };
	ns_bootstate_scalars sc1 = { /*program_max*/8, /*dr68k*/1, /*dec*/3436, /*irq*/2 };
	g_degenerate = 0;
	ns_bootstate_capture("trampoline-end", fake_read32, &sc0);
	g_degenerate = 1;   /* by the park, the zone has gone degenerate */
	ns_bootstate_capture("terminal-park", fake_read32, &sc1);
	ns_bootstate_drain();
}

static void body_unarmed(void)
{
	ns_bootstate_capture("should-not-appear", fake_read32, NULL);
	ns_bootstate_drain();
}

int main(void)
{
	printf("[test_ns_bootstate]\n");

	/* 1) unarmed => no capture, no JSON, byte-identical no-op */
	unsetenv("NS_M18_BOOTSTATE");
	ns_bootstate_reset_for_test();
	{
		char *out = capture_stderr(body_unarmed);
		CHECK(out && strstr(out, "BOOTSTATE-JSON") == NULL, "unarmed: emits no JSON");
		CHECK(ns_bootstate_count_for_test() == 0, "unarmed: captures nothing");
	}

	/* 2) armed => two milestones, JSON shape + scalars + zone indirection */
	setenv("NS_M18_BOOTSTATE", "1", 1);
	ns_bootstate_reset_for_test();
	{
		char *out = capture_stderr(body_two_milestones);
		CHECK(ns_bootstate_count_for_test() == 2, "armed: 2 milestones captured");
		CHECK(out && strstr(out, "[BOOTSTATE-JSON BEGIN] milestones=2"), "framed begin w/ count");
		CHECK(out && strstr(out, "[BOOTSTATE-JSON END]"), "framed end");
		CHECK(out && strstr(out, "\"id\": \"trampoline-end\""), "milestone 0 id present");
		CHECK(out && strstr(out, "\"id\": \"terminal-park\""), "milestone 1 id present");
		CHECK(out && strstr(out, "\"program_max\": 8"), "scalars: program_max=8 in park");
		CHECK(out && strstr(out, "\"dec_expiries\": 3436"), "scalars: dec_expiries carried");
		CHECK(out && strstr(out, "\"SysZone_0x2a6\": \"0x10000000\""), "lowmem: SysZone read");
		CHECK(out && strstr(out, "\"MemTop_0x108\": \"0x1eecf76e\""), "lowmem: MemTop read");
		CHECK(out && strstr(out, "\"syszone_ptr\": \"0x10000000\""), "zone base = *(0x2a6)");
		CHECK(out && strstr(out, "\"gzProc_+0x10\": \"0x00000000\""), "zone hdr: gzProc read via base+off");
		/* The #201 signature: the park milestone's free_head self-links to the zone base. */
		CHECK(out && strstr(out, "\"free_head_+0x20\": \"0x10000000\""),
		      "#201 signature: free_head self-link captured at park");
	}

	/* 3) file sink when the env value is a path */
	{
		char path[] = "/tmp/bs-file-XXXXXX";
		int fd = mkstemp(path); if (fd >= 0) close(fd);
		setenv("NS_M18_BOOTSTATE", path, 1);
		ns_bootstate_reset_for_test();
		g_degenerate = 0;
		ns_bootstate_capture("only", fake_read32, NULL);
		ns_bootstate_drain();
		FILE *f = fopen(path, "r");
		CHECK(f != NULL, "file sink: JSON file created");
		if (f) {
			static char fb[1 << 16];
			size_t n = fread(fb, 1, sizeof(fb) - 1, f); fb[n] = 0; fclose(f);
			CHECK(strstr(fb, "\"capture\": \"heavy-bootstate\"") != NULL, "file sink: valid JSON body");
			CHECK(strstr(fb, "\"id\": \"only\"") != NULL, "file sink: milestone in file");
		}
		unlink(path);
	}

	/* 4) idempotent drain: second drain adds nothing */
	setenv("NS_M18_BOOTSTATE", "1", 1);
	ns_bootstate_reset_for_test();
	{
		g_degenerate = 0;
		ns_bootstate_capture("x", fake_read32, NULL);
		/* capture_stderr returns a shared static buffer, so snapshot the first result. */
		char first[4096];
		strncpy(first, capture_stderr(ns_bootstate_drain), sizeof(first) - 1);
		first[sizeof(first) - 1] = 0;
		char *out2 = capture_stderr(ns_bootstate_drain);
		CHECK(strstr(first, "BOOTSTATE-JSON BEGIN") != NULL, "first drain emits");
		CHECK(out2 && strstr(out2, "BOOTSTATE-JSON BEGIN") == NULL, "second drain is a no-op");
	}

	printf(g_fail ? "[test_ns_bootstate] FAIL\n" : "[test_ns_bootstate] PASS\n");
	return g_fail;
}
