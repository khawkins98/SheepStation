/*
 *  test_display_modes.cpp - Unit tests for the advertised resolution policy (#632).
 *
 *  Build/run standalone: see the machine Makefile (`make test_display_modes`).
 */

#include "display_modes.h"

static int failures = 0;

#define CHECK(cond) do { \
	if (!(cond)) { \
		printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		failures++; \
	} \
} while (0)

static int index_of(const NSDisplayModeEntry *m, int count, int w, int h)
{
	for (int i = 0; i < count; i++)
		if (m[i].width == w && m[i].height == h)
			return i;
	return -1;
}

/* The regression this issue exists for: a VM booted at 640x480 used to be
 * offered nothing but 640x480, because the old list kept only entries strictly
 * smaller than the boot geometry. */
static void test_small_boot_still_offers_larger(void)
{
	NSDisplayModeEntry m[NS_DISPLAY_MAX_MODES];
	int n = NSDisplayBuildModeList(640, 480, 0, 0, m, NS_DISPLAY_MAX_MODES);

	CHECK(n > 1);
	CHECK(index_of(m, n, 800, 600) > 0);
	CHECK(index_of(m, n, 1024, 768) > 0);
	CHECK(index_of(m, n, 1280, 720) > 0);
	CHECK(index_of(m, n, 1440, 900) > 0);
	CHECK(index_of(m, n, 1920, 1080) > 0);
	CHECK(index_of(m, n, 1280, 1024) > 0);
	CHECK(index_of(m, n, 1600, 1200) > 0);
}

static void test_configured_mode_leads(void)
{
	NSDisplayModeEntry m[NS_DISPLAY_MAX_MODES];

	int n = NSDisplayBuildModeList(800, 600, 0, 0, m, NS_DISPLAY_MAX_MODES);
	CHECK(n >= 1);
	CHECK(m[0].width == 800 && m[0].height == 600);
	CHECK(m[0].apple_id == 0x83);
	/* and it is not also emitted a second time */
	int dupes = 0;
	for (int i = 0; i < n; i++)
		if (m[i].width == 800 && m[i].height == 600) dupes++;
	CHECK(dupes == 1);

	/* Catalog widescreen mode leads with its distinct Apple ID. */
	n = NSDisplayBuildModeList(1440, 900, 0, 0, m, NS_DISPLAY_MAX_MODES);
	CHECK(m[0].width == 1440 && m[0].height == 900);
	CHECK(m[0].apple_id == 0x8c);

	/* An arbitrary custom geometry still leads, as the single APPLE_CUSTOM entry. */
	n = NSDisplayBuildModeList(1366, 768, 0, 0, m, NS_DISPLAY_MAX_MODES);
	CHECK(m[0].width == 1366 && m[0].height == 768);
	CHECK(m[0].apple_id == 0x92);
}

/* Apple mode IDs must be distinct: Display Manager and cscSwitchMode key on
 * them, and two entries sharing APPLE_CUSTOM would be indistinguishable. */
static void test_ids_are_distinct(void)
{
	const struct { int w, h; } cases[] = {
		{ 640, 480 }, { 800, 600 }, { 1024, 768 }, { 1440, 900 },
		{ 1920, 1080 }, { 1152, 870 }, { 512, 384 }, { 1600, 1200 },
		{ 1366, 768 },
	};
	for (unsigned c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
		NSDisplayModeEntry m[NS_DISPLAY_MAX_MODES];
		int n = NSDisplayBuildModeList(cases[c].w, cases[c].h, 0, 0,
		                               m, NS_DISPLAY_MAX_MODES);
		for (int i = 0; i < n; i++)
			for (int j = i + 1; j < n; j++)
				CHECK(m[i].apple_id != m[j].apple_id);
	}
}

/* The (resolution x depth) product has to stay inside VModes[256]. */
static void test_vmodes_budget(void)
{
	NSDisplayModeEntry m[NS_DISPLAY_MAX_MODES];
	int n = NSDisplayBuildModeList(1440, 900, 0, 0, m, NS_DISPLAY_MAX_MODES);
	CHECK(n <= NS_DISPLAY_MAX_MODES);
	CHECK(n * NS_DISPLAY_MAX_DEPTHS <= 256);
	CHECK(NS_DISPLAY_MAX_MODES * NS_DISPLAY_MAX_DEPTHS <= 256);
}

static void test_host_bound(void)
{
	NSDisplayModeEntry m[NS_DISPLAY_MAX_MODES];
	int n = NSDisplayBuildModeList(800, 600, 1280, 800, m, NS_DISPLAY_MAX_MODES);

	CHECK(index_of(m, n, 1024, 768) > 0);	/* fits */
	CHECK(index_of(m, n, 1280, 1024) < 0);	/* too tall */
	CHECK(index_of(m, n, 1600, 1200) < 0);	/* too wide and tall */

	/* An oversized configured geometry is still honoured -- the user asked. */
	n = NSDisplayBuildModeList(1600, 1200, 1280, 800, m, NS_DISPLAY_MAX_MODES);
	CHECK(m[0].width == 1600 && m[0].height == 1200);
}

static void test_degenerate_inputs(void)
{
	NSDisplayModeEntry m[NS_DISPLAY_MAX_MODES];

	int n = NSDisplayBuildModeList(0, 0, 0, 0, m, NS_DISPLAY_MAX_MODES);
	CHECK(n >= 1);
	CHECK(m[0].width == 640 && m[0].height == 480);

	n = NSDisplayBuildModeList(-3, 99999, 0, 0, m, NS_DISPLAY_MAX_MODES);
	CHECK(n >= 1);
	CHECK(m[0].width == 640 && m[0].height == 480);

	/* Capacity is respected, and over-large capacity is clamped. */
	n = NSDisplayBuildModeList(640, 480, 0, 0, m, 2);
	CHECK(n == 2);
	CHECK(NSDisplayBuildModeList(640, 480, 0, 0, m, 0) == 0);
	CHECK(NSDisplayBuildModeList(640, 480, 0, 0, 0, 4) == 0);
}

static void test_nearest_mode(void)
{
	NSDisplayModeEntry m[NS_DISPLAY_MAX_MODES];
	int n = NSDisplayBuildModeList(800, 600, 0, 0, m, NS_DISPLAY_MAX_MODES);

	/* Exact hit. */
	int i = NSDisplayNearestMode(m, n, 1024, 768);
	CHECK(i >= 0 && m[i].width == 1024 && m[i].height == 768);

	/* Largest mode that fits, never one that overflows the window. */
	i = NSDisplayNearestMode(m, n, 1100, 800);
	CHECK(i >= 0 && m[i].width == 1024 && m[i].height == 768);

	i = NSDisplayNearestMode(m, n, 900, 700);
	CHECK(i >= 0 && m[i].width == 800 && m[i].height == 600);

	/* A window narrower than everything degrades to the smallest mode
	 * (letterboxed scaling) rather than failing. */
	i = NSDisplayNearestMode(m, n, 320, 200);
	CHECK(i >= 0 && m[i].width == 640 && m[i].height == 480);

	/* A window taller but narrower than a mode must not select it. */
	i = NSDisplayNearestMode(m, n, 700, 2000);
	CHECK(i >= 0 && m[i].width == 640 && m[i].height == 480);

	CHECK(NSDisplayNearestMode(m, 0, 800, 600) == -1);
	CHECK(NSDisplayNearestMode(0, 4, 800, 600) == -1);
}

static void test_authentic_filter(void)
{
	NSDisplayModeEntry m[NS_DISPLAY_MAX_MODES];
	int n = NSDisplayBuildModeList(640, 480, 0, 0, m, NS_DISPLAY_MAX_MODES, NS_DISPLAY_FILTER_AUTHENTIC_ONLY);

	CHECK(n > 1);
	CHECK(index_of(m, n, 800, 600) > 0);
	CHECK(index_of(m, n, 1024, 768) > 0);
	CHECK(index_of(m, n, 1280, 1024) > 0);
	CHECK(index_of(m, n, 1600, 1200) > 0);
	/* Widescreen modes must NOT be present when authentic filter is active */
	CHECK(index_of(m, n, 1280, 720) < 0);
	CHECK(index_of(m, n, 1440, 900) < 0);
	CHECK(index_of(m, n, 1920, 1080) < 0);
	CHECK(index_of(m, n, 2560, 1440) < 0);
}

static void test_aspect_lock_gating(void)
{
	/* Free Follow Window Size (windowed, !seamless, !locked, dynamic, !manual) -> unlocked. */
	CHECK(!NSDisplayShouldLockAspect(false, false, false, true, false));

	/* Windowed + any lock reason -> locked. */
	CHECK(NSDisplayShouldLockAspect(false, false, true, true, false));   /* resolution_locked */
	CHECK(NSDisplayShouldLockAspect(false, false, false, false, false)); /* !dynamic_resize */
	CHECK(NSDisplayShouldLockAspect(false, false, false, true, true));   /* manual size pick */

	/* Fullscreen and Seamless always unlock aspect ratio regardless of lock flags. */
	CHECK(!NSDisplayShouldLockAspect(true, false, true, false, true));
	CHECK(!NSDisplayShouldLockAspect(false, true, true, false, true));
	CHECK(!NSDisplayShouldLockAspect(true, true, true, false, true));
}

static void test_fullscreen_mode_selection_and_sync(void)
{
	/* 16:9 1920x1080 and 16:10 1440x900 / 1680x1050 fullscreen selection. */
	NSDisplayModeEntry m[NS_DISPLAY_MAX_MODES];
	int n = NSDisplayBuildModeList(800, 600, 1920, 1080, m, NS_DISPLAY_MAX_MODES);
	int pick = NSDisplayNearestMode(m, n, 1920, 1080);
	CHECK(pick >= 0 && m[pick].width == 1920 && m[pick].height == 1080);

	n = NSDisplayBuildModeList(800, 600, 1680, 1050, m, NS_DISPLAY_MAX_MODES);
	pick = NSDisplayNearestMode(m, n, 1680, 1050);
	CHECK(pick >= 0 && m[pick].width == 1680 && m[pick].height == 1050);

	n = NSDisplayBuildModeList(800, 600, 1512, 982, m, NS_DISPLAY_MAX_MODES);
	pick = NSDisplayNearestMode(m, n, 1512, 982);
	CHECK(pick >= 0 && m[pick].width == 1440 && m[pick].height == 900);

	/* Fullscreen sync lifecycle: standalone dynamic resize enters & restores. */
	NSDisplayFullscreenSync fs;
	NSDisplayFullscreenSyncReset(&fs);
	int req_w = 0, req_h = 0;

	/* Console-managed / seamless / locked / !dynamic must not request mode sync. */
	CHECK(!NSDisplayFullscreenOnEnter(&fs, true, false, true, false, 800, 600, 1920, 1080, &req_w, &req_h));
	CHECK(!fs.switched_mode);
	CHECK(!NSDisplayFullscreenOnEnter(&fs, false, true, true, false, 800, 600, 1920, 1080, &req_w, &req_h));
	CHECK(!NSDisplayFullscreenOnEnter(&fs, false, false, false, false, 800, 600, 1920, 1080, &req_w, &req_h));
	CHECK(!NSDisplayFullscreenOnEnter(&fs, false, false, true, true, 800, 600, 1920, 1080, &req_w, &req_h));

	/* Enter fullscreen from 800x600 -> requests 1920x1080. */
	CHECK(NSDisplayFullscreenOnEnter(&fs, false, false, true, false, 800, 600, 1920, 1080, &req_w, &req_h));
	CHECK(fs.switched_mode);
	CHECK(req_w == 1920 && req_h == 1080);
	CHECK(fs.pre_fs_guest_w == 800 && fs.pre_fs_guest_h == 600);
	NSDisplayFullscreenNoteGuestMode(&fs, true, 1920, 1080);

	/* Duplicate enter while already fullscreen must not overwrite pre-FS dims. */
	CHECK(!NSDisplayFullscreenOnEnter(&fs, false, false, true, false, 1920, 1080, 1920, 1080, &req_w, &req_h));
	CHECK(fs.pre_fs_guest_w == 800 && fs.pre_fs_guest_h == 600);

	/* Exit fullscreen -> restores 800x600. */
	CHECK(NSDisplayFullscreenOnExit(&fs, false, &req_w, &req_h));
	CHECK(!fs.switched_mode);
	CHECK(fs.restore_pending);
	CHECK(req_w == 800 && req_h == 600);

	/* Rapid re-toggle before DM finishes restoring 800x600 (guest still 1920x1080):
	 * must preserve original 800x600 restore target! */
	CHECK(NSDisplayFullscreenOnEnter(&fs, false, false, true, false, 1920, 1080, 1920, 1080, &req_w, &req_h));
	CHECK(fs.switched_mode);
	CHECK(fs.pre_fs_guest_w == 800 && fs.pre_fs_guest_h == 600);
	CHECK(NSDisplayFullscreenOnExit(&fs, false, &req_w, &req_h));
	CHECK(req_w == 800 && req_h == 600);

	/* Once DM finishes restoring 800x600, a later resize to 1024x768 becomes the new saved dims. */
	NSDisplayFullscreenNoteGuestMode(&fs, false, 800, 600);
	CHECK(!fs.restore_pending);
	CHECK(NSDisplayFullscreenOnEnter(&fs, false, false, true, false, 1024, 768, 1440, 900, &req_w, &req_h));
	CHECK(fs.pre_fs_guest_w == 1024 && fs.pre_fs_guest_h == 768);
	CHECK(req_w == 1440 && req_h == 900);
	/* Console-managed exit does not emit dynamic restore. */
	CHECK(!NSDisplayFullscreenOnExit(&fs, true, &req_w, &req_h));
}

int main(void)
{
	test_small_boot_still_offers_larger();
	test_configured_mode_leads();
	test_ids_are_distinct();
	test_vmodes_budget();
	test_host_bound();
	test_degenerate_inputs();
	test_nearest_mode();
	test_authentic_filter();
	test_aspect_lock_gating();
	test_fullscreen_mode_selection_and_sync();

	if (failures) {
		printf("test_display_modes: %d FAILURE(S)\n", failures);
		return 1;
	}
	printf("test_display_modes: all tests passed\n");
	return 0;
}
