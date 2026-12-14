// Exercise production queue ownership without depending on an AppKit desktop.
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>

#define SDLCALL
#define SDL_PLATFORM_MACOS
#define SHEEPSHAVER
static std::atomic<bool> s_refresh_driven_present{false}, s_native_window_visible{true},
    s_sdl_video_driver_headless{false};
static std::atomic<uint32_t> s_refresh_present_generation{0}, s_refresh_present_queued_generation{0};
static bool sdl_update_video_mutex = true, sdl_update_video_rect = false;
static bool main_thread = false, active = true, accept = true;
static int wakes = 0, draws = 0, queued = 0;
using Callback = void (*)(void *);
static Callback wake, pending;
static void *token;
static bool SDL_IsMainThread() { return main_thread; }
static bool SDLVideoMainLoopActive() { return active; }
static void SDL_LockMutex(bool) {}
static void SDL_UnlockMutex(bool) {}
static bool SDL_RectEmpty(bool *dirty) { return !*dirty; }
static int dispatch_get_main_queue() { return 1; }
static void dispatch_async_f(int queue, void *payload, Callback fn)
{
    assert(queue == 1 && !payload);
    wake = fn;
    ++wakes;
}
static bool SDL_RunOnMainThread(Callback fn, void *data, bool wait)
{
    assert(!wait);
    if (!accept) return false;
    if (main_thread) fn(data);
    else { ++queued; pending = fn; token = data; }
    return true;
}
static void present_sdl_video()
{
    assert(main_thread);
    sdl_update_video_rect = false;
    ++draws;
}
static void schedule_refresh_present();
@PRODUCTION@

int main(int argc, char **argv)
{
    assert(argc == 2);
    const int expected = std::atoi(argv[1]);
    enable_refresh_driven_present();
    schedule_refresh_present();
    assert(!queued && !wakes);
    sdl_update_video_rect = true;
    accept = false;
    schedule_refresh_present();
    assert(!queued && !wakes && !s_refresh_present_queued_generation);
    accept = true;
    schedule_refresh_present();
    schedule_refresh_present();
    assert(queued == 1 && wakes == expected && !draws);
    Callback retired = pending;
    void *old = token;
    disable_refresh_driven_present();
    enable_refresh_driven_present();
    schedule_refresh_present();
    assert(queued == 2 && wakes == 2 * expected);
    main_thread = true;
    if (wake) wake(nullptr);
    retired(old);
    assert(!draws && s_refresh_present_queued_generation);
    pending(token);
    assert(draws == 1 && !s_refresh_present_queued_generation);
    sdl_update_video_rect = true;
    schedule_refresh_present();
    assert(draws == 2 && wakes == 2 * expected);

    // Non-visible or inactive loops still get ordinary SDL queuing.
    for (int i = 0; i < 3; ++i) {
        main_thread = false;
        s_native_window_visible = i != 0;
        s_sdl_video_driver_headless = i == 1;
        active = i != 2;
        sdl_update_video_rect = true;
        schedule_refresh_present();
        assert(wakes == 2 * expected && queued == 3 + i);
        main_thread = true;
        pending(token);
    }
    disable_refresh_driven_present();
}
