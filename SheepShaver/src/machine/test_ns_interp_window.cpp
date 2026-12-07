/*
 *  test_ns_interp_window.cpp — standalone unit test for the JIT->interp window switch
 *
 *  Non-vacuously validates: record-threshold start/end, relative (+N) end, pc-visit
 *  start/end triggers, open-ended (EOF) windows, and the default-OFF no-op. No emulator
 *  / boot dependency. Build via the machine/ Makefile TESTS list.
 */
#include "ns_interp_window.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(cond, msg) do { \
	if (!(cond)) { fprintf(stderr, "  ! FAIL: %s\n", msg); g_fail = 1; } \
	else         { fprintf(stderr, "  ok: %s\n", msg); } \
} while (0)

/* Drive a synthetic record stream: recno increments 1 per call; pc is scriptable. */
static void arm(const char *spec)
{
	ns_iwindow_reset_for_test();
	if (spec) setenv("NS_M18_INTERP_WINDOW", spec, 1);
	else      unsetenv("NS_M18_INTERP_WINDOW");
	(void)ns_iwindow_armed();
}

int main(void)
{
	/* ---- 1. record-range window: JIT before, interp in [start,end), JIT after ---- */
	arm("100-200");
	CHECK(ns_iwindow_armed() == 1, "record-range armed");
	CHECK(ns_iwindow_force_interp(99,  0) == 0, "rec 99 -> JIT (before window)");
	CHECK(ns_iwindow_force_interp(100, 0) == 1, "rec 100 -> interp (window opens)");
	CHECK(ns_iwindow_force_interp(150, 0) == 1, "rec 150 -> interp (mid window)");
	CHECK(ns_iwindow_force_interp(200, 0) == 0, "rec 200 -> JIT (window closes at end)");
	CHECK(ns_iwindow_force_interp(250, 0) == 0, "rec 250 -> JIT (after window)");

	/* ---- 2. relative end (+N) is measured from the LATCHED start recno ---- */
	arm("1000+50");
	CHECK(ns_iwindow_force_interp(999,  0) == 0, "rel: rec 999 -> JIT");
	CHECK(ns_iwindow_force_interp(1000, 0) == 1, "rel: rec 1000 opens, base latched");
	CHECK(ns_iwindow_force_interp(1049, 0) == 1, "rel: rec 1049 still in window (base+49)");
	CHECK(ns_iwindow_force_interp(1050, 0) == 0, "rel: rec 1050 closes (base+50)");

	/* ---- 3. open-ended window (no end) stays open forever ---- */
	arm("500");
	CHECK(ns_iwindow_force_interp(499, 0) == 0, "eof: before start -> JIT");
	CHECK(ns_iwindow_force_interp(500, 0) == 1, "eof: opens at 500");
	CHECK(ns_iwindow_force_interp(9000000, 0) == 1, "eof: still open far later");

	/* ---- 4. pc-visit start trigger: opens on the 2nd hit of pc 0x50035fd0 ---- */
	arm("pc50035fd0/2");
	CHECK(ns_iwindow_force_interp(10, 0x50035fd0) == 0, "pc: 1st hit -> still JIT");
	CHECK(ns_iwindow_force_interp(11, 0x11111111) == 0, "pc: non-matching pc -> JIT");
	CHECK(ns_iwindow_force_interp(12, 0x50035fd0) == 1, "pc: 2nd hit -> opens");
	CHECK(ns_iwindow_force_interp(13, 0x22222222) == 1, "pc: stays open (no end) ");

	/* ---- 5. pc start + pc end ---- */
	arm("pcAAAA-pcBBBB");
	CHECK(ns_iwindow_force_interp(1, 0xAAAA) == 1, "pcpc: opens on pcAAAA");
	CHECK(ns_iwindow_force_interp(2, 0x1234) == 1, "pcpc: interp until pcBBBB");
	CHECK(ns_iwindow_force_interp(3, 0xBBBB) == 0, "pcpc: closes on pcBBBB");
	CHECK(ns_iwindow_force_interp(4, 0xAAAA) == 0, "pcpc: stays closed (one-shot)");

	/* ---- 6. hex record numbers parse (0x form) ---- */
	arm("0x10-0x20");
	CHECK(ns_iwindow_force_interp(0x0f, 0) == 0, "hex: before");
	CHECK(ns_iwindow_force_interp(0x10, 0) == 1, "hex: opens at 0x10");
	CHECK(ns_iwindow_force_interp(0x20, 0) == 0, "hex: closes at 0x20");

	/* ---- 7. default-OFF: never forces interp ---- */
	arm(NULL);
	CHECK(ns_iwindow_armed() == 0, "unset -> not armed");
	CHECK(ns_iwindow_force_interp(100, 0) == 0, "unset: never forces interp");
	CHECK(ns_iwindow_force_interp(6000000, 0x50035fd0) == 0, "unset: still JIT at rec 6M");

	fprintf(stderr, g_fail ? "FAIL\n" : "PASS\n");
	return g_fail ? 1 : 0;
}
