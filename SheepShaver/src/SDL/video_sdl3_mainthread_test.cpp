// Standalone regression test for #1129: SDL_CreateWindow/SDL_DestroyWindow must run on the
// main thread on Apple platforms, or Cocoa's NSWindow geometry assertion SIGABRTs the whole
// process ("NSWindow geometry should only be modified on the main thread!").
//
// Why this exists as a SEPARATE small program rather than a live --gui boot test: the bug is
// only reachable via a guest-driven display-mode change (cscSwitchMode) deep inside a running
// SheepShaver session, which would require scripting an interactive GUI session on the
// maintainer's real desktop to exercise for real. Instead, this program reproduces the exact
// race mechanically: it calls the window-creation/destruction marshaling helpers from a
// background thread (never the main thread) and asserts the process survives and gets back a
// valid window, i.e. it did NOT trip the Cocoa main-thread assertion.
//
// What this test PROVES:
//   - The create/destroy-on-main marshaling mechanism (SDL_RunOnMainThread + a refcounted
//     completion context, spun on with a bounded timeout) correctly moves SDL_CreateWindow /
//     SDL_DestroyWindow onto the main thread even when invoked from a background thread, and
//     the calling thread gets back a valid SDL_Window* / clean teardown without hanging or
//     crashing.
//   - The main thread genuinely performed the creation (checked via SDL_IsMainThread() inside
//     the queued callback, printed to stdout).
//
// What this test does NOT prove:
//   - It is not a live `--gui` SheepShaver session and does not exercise cscSwitchMode, the
//     redraw thread, or any emulator state. It is a mechanical reproduction of the threading
//     hazard the PR fixed, not an end-to-end acceptance test of guest display-mode changes.
//
// Why this is a COPY, not an #include of video_sdl3.cpp: unlike ui_introspect.cpp (a leaf,
// dependency-free module designed to be included by src/ui_introspect_serialize_test.cpp),
// video_sdl3.cpp pulls in most of the emulator's scaffolding at file scope (cpu_emulation.h,
// adb.h, prefs.h, video.h, display_modes.h, vnc_server.h, machine_profile.h, ...) before it
// ever reaches create_sdl_window_on_main()/destroy_window_on_main(). Stubbing that whole
// dependency graph just to reach two functions that are themselves emulator-independent
// (they touch only SDL3 API + <atomic>, no globals, no macros from the rest of the file)
// would not be a small test -- it would mean re-deriving most of video_sdl3.cpp's build
// environment. So the mechanism is copied here VERBATIM from SheepShaver/src/SDL/video_sdl3.cpp
// (as of commit e5ac32b8a, "fix(1129): marshal SDL2 window ops; bound SDL3 wait timeout") --
// see create_sdl_window_on_main()/destroy_window_on_main() there for the canonical version and
// its full design rationale. If that mechanism changes, re-sync this copy by eye; there is no
// automated drift check.
//
// Build/run: c++ -std=c++17 $(pkg-config --cflags sdl3) -o /tmp/video_sdl3_mainthread_test \
//              SheepShaver/src/SDL/video_sdl3_mainthread_test.cpp $(pkg-config --libs sdl3)
//            /tmp/video_sdl3_mainthread_test
//   (or: make -C SheepShaver test-sdl-mainthread)

#include <SDL3/SDL.h>

#include <atomic>
#include <cstdio>
#include <thread>

// ---- BEGIN verbatim copy of the marshaling mechanism (SheepShaver/src/SDL/video_sdl3.cpp) ----

static constexpr Uint64 CREATE_WINDOW_TIMEOUT_MS = 5000;

struct ns_create_window_ctx {
	std::atomic<bool> done{false};
	std::atomic<int> refcount{2};
	const char *title;
	int width, height;
	Uint64 flags;
	SDL_Window *result;

	bool release_if_last()
	{
		return refcount.fetch_sub(1, std::memory_order_acq_rel) == 1;
	}
};

// Test-only addition (not in the original): prove the callback really ran on the main thread.
static std::atomic<bool> g_create_ran_on_main_thread{false};

static void create_window_on_main(void *userdata)
{
	ns_create_window_ctx *ctx = (ns_create_window_ctx *)userdata;
	g_create_ran_on_main_thread.store(SDL_IsMainThread(), std::memory_order_relaxed);
	ctx->result = SDL_CreateWindow(ctx->title, ctx->width, ctx->height, ctx->flags);
	ctx->done.store(true, std::memory_order_release);
	if (ctx->release_if_last())
		delete ctx;
}

static SDL_Window *create_sdl_window_on_main(const char *title, int width, int height, Uint64 flags)
{
	ns_create_window_ctx *ctx = new ns_create_window_ctx();
	ctx->title = title;
	ctx->width = width;
	ctx->height = height;
	ctx->flags = flags;
	ctx->result = NULL;
	if (!SDL_RunOnMainThread(create_window_on_main, ctx, false)) {
		fprintf(stderr, "[VIDEO] SDL_RunOnMainThread failed for window creation (%s); "
		        "creating inline\n", SDL_GetError());
		SDL_Window *win = SDL_CreateWindow(title, width, height, flags);
		delete ctx;
		return win;
	}
	const Uint64 deadline = SDL_GetTicks() + CREATE_WINDOW_TIMEOUT_MS;
	while (!ctx->done.load(std::memory_order_acquire)) {
		if (SDL_GetTicks() >= deadline) {
			fprintf(stderr, "[VIDEO] SDL_RunOnMainThread window creation timed out after "
			        "%llu ms; main thread may be blocked. Reporting failure.\n",
			        (unsigned long long)CREATE_WINDOW_TIMEOUT_MS);
			if (ctx->release_if_last())
				delete ctx;
			return NULL;
		}
		SDL_Delay(1);
	}
	SDL_Window *result = ctx->result;
	delete ctx;
	return result;
}

static std::atomic<bool> g_destroy_ran_on_main_thread{false};

static void destroy_window_on_main(void *window)
{
	g_destroy_ran_on_main_thread.store(SDL_IsMainThread(), std::memory_order_relaxed);
	if (window)
		SDL_DestroyWindow((SDL_Window *)window);
}

// ---- END verbatim copy ----

static int failures = 0;
static void check(bool ok, const char *what)
{
	if (!ok) {
		printf("FAIL: %s\n", what);
		failures++;
	} else {
		printf("ok: %s\n", what);
	}
}

// The main thread must be pumping SDL's event queue for a queued SDL_RunOnMainThread
// callback (wait_complete=false) to ever actually run -- see SDL_init.h: "this callback is
// queued for execution on the main thread during event processing." This helper runs that
// pump loop until either the background thread's work item finishes or a generous timeout
// elapses (guards against this test itself hanging in CI if something regresses).
static void pump_main_thread_until(std::atomic<bool> &flag, Uint64 timeout_ms)
{
	const Uint64 deadline = SDL_GetTicks() + timeout_ms;
	while (!flag.load(std::memory_order_acquire) && SDL_GetTicks() < deadline) {
		SDL_PumpEvents();
		SDL_Delay(1);
	}
}

int main()
{
	if (!SDL_Init(SDL_INIT_VIDEO)) {
		printf("FAIL: SDL_Init(SDL_INIT_VIDEO) failed: %s\n", SDL_GetError());
		return 1;
	}

	// --- Phase 1: create the window from a BACKGROUND thread, never the main thread. ---
	std::atomic<bool> create_thread_done{false};
	SDL_Window *created_window = nullptr;
	std::thread creator([&]() {
		// SDL_WINDOW_HIDDEN: this test only cares about the threading mechanism, not
		// about flashing a real window on the developer's desktop.
		created_window = create_sdl_window_on_main("video_sdl3_mainthread_test", 320, 240,
		                                            SDL_WINDOW_HIDDEN);
		create_thread_done.store(true, std::memory_order_release);
	});

	// Main thread: pump events so the queued SDL_RunOnMainThread callback can run, exactly
	// as SheepShaver's real main/event thread does via its normal event loop.
	pump_main_thread_until(create_thread_done, CREATE_WINDOW_TIMEOUT_MS + 2000);
	creator.join();

	check(create_thread_done.load(), "background thread's create_sdl_window_on_main() returned "
	                                  "(did not hang)");
	check(created_window != nullptr, "create_sdl_window_on_main() from a background thread "
	                                  "returned a non-null SDL_Window*");
	check(g_create_ran_on_main_thread.load(), "SDL_CreateWindow actually executed on the main "
	                                           "thread (SDL_IsMainThread() was true inside the "
	                                           "queued callback)");

	// If we get here at all -- no SIGABRT, no NSInternalInconsistencyException -- the #1129
	// hazard (calling SDL_CreateWindow off the main thread) has been avoided.
	printf("no crash: process is still alive after background-thread window creation\n");

	// --- Phase 2: destroy the window from a BACKGROUND thread, never the main thread. ---
	if (created_window) {
		std::atomic<bool> destroy_thread_done{false};
		SDL_Window *window_to_destroy = created_window;
		std::thread destroyer([&]() {
			if (!SDL_RunOnMainThread(destroy_window_on_main, window_to_destroy, false)) {
				fprintf(stderr, "[VIDEO] SDL_RunOnMainThread failed for window teardown (%s); "
				        "destroying inline\n", SDL_GetError());
				destroy_window_on_main(window_to_destroy);
			}
			destroy_thread_done.store(true, std::memory_order_release);
		});

		pump_main_thread_until(destroy_thread_done, 5000);
		destroyer.join();

		check(destroy_thread_done.load(), "background-thread window teardown completed "
		                                   "(did not hang)");

		// destroy_window_on_main is dispatched fire-and-forget (wait_complete=false, same as
		// the real code -- see delete_sdl_video_window()'s comment on why teardown does not
		// block): destroy_thread_done flips as soon as the callback is QUEUED, not once it has
		// actually run on the main thread. So keep pumping a little longer specifically for
		// the queued callback to be serviced before asserting it ran on the main thread.
		pump_main_thread_until(g_destroy_ran_on_main_thread, 2000);
		check(g_destroy_ran_on_main_thread.load(), "SDL_DestroyWindow actually executed on the "
		                                            "main thread");
		printf("no crash: process is still alive after background-thread window teardown\n");
	}

	SDL_Quit();

	if (failures == 0) {
		printf("PASS\n");
		return 0;
	} else {
		printf("FAIL: %d check(s) failed\n", failures);
		return 1;
	}
}
