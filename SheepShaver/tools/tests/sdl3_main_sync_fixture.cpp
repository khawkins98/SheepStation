// Actual production scheduler is substituted below. Queue boundaries are stubs;
// the threads, mutex/CV, callback cancellation, and callable lifetime are real.
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

using Uint64 = uint64_t;
static const std::thread::id main_thread = std::this_thread::get_id();
static std::atomic<bool> active{false};
static bool queue_failure = false;
static unsigned queue_calls = 0;
static std::atomic<unsigned> wake_calls{0}, fn_calls{0}, live_tokens{0};
static std::mutex queue_mu;
static std::condition_variable queue_cv;
static void (*pending)(void *) = nullptr;
static void *pending_data = nullptr;
// Normal queued calls keep the production deadline; cancellation alone uses a
// short fixture deadline without changing the extracted production function.
static Uint64 SDL_MAIN_SYNC_TIMEOUT_MS = 5000;
static bool SDL_IsMainThread() { return std::this_thread::get_id() == main_thread; }
static bool SDLVideoMainLoopActive() { return active.load(); }
static const char *SDL_GetError() { return "fixture queue refusal"; }
static void SDLVideoWakeMainLoop() { ++wake_calls; }
static bool SDL_RunOnMainThread(void (*callback)(void *), void *data, bool wait) {
    assert(!SDL_IsMainThread() && !wait);
    ++queue_calls;
    if (queue_failure) return false;
    {
        std::lock_guard<std::mutex> lock(queue_mu);
        assert(!pending);
        pending = callback;
        pending_data = data;
    }
    queue_cv.notify_all();
    return true;
}
@PRODUCTION@

static void consume_on_main() {
    assert(SDL_IsMainThread());
    void (*callback)(void *) = nullptr;
    void *data = nullptr;
    {
        std::unique_lock<std::mutex> lock(queue_mu);
        bool ready = queue_cv.wait_for(lock, std::chrono::seconds(5), [] { return pending != nullptr; });
        assert(ready);
        callback = pending; data = pending_data;
        pending = nullptr; pending_data = nullptr;
    }
    callback(data);
}
struct Token {
    Token() { ++live_tokens; }
    ~Token() { --live_tokens; }
};
int main(int argc, char **argv) {
    assert(argc == 2);
    const char *mode = argv[1];
    if (strcmp(mode, "main-inactive") == 0 || strcmp(mode, "main-active") == 0) {
        active = strcmp(mode, "main-active") == 0;
        bool result = run_sdl_main_sync([] { assert(SDL_IsMainThread()); ++fn_calls; });
        assert(result && fn_calls == 1 && queue_calls == 0 && wake_calls == 0);
    } else {
        active = strcmp(mode, "worker-inactive") != 0;
        queue_failure = strcmp(mode, "queue-failure") == 0;
        const bool late_cancel = strcmp(mode, "late-cancel") == 0;
        const bool queued_main = strcmp(mode, "queued-main") == 0;
        if (late_cancel) SDL_MAIN_SYNC_TIMEOUT_MS = 20;
        bool result = false;
        std::thread worker([&] {
            result = run_sdl_main_sync([token = std::make_unique<Token>()] {
                assert(SDL_IsMainThread() && live_tokens == 1);
                ++fn_calls;
            });
        });
        if (queued_main) consume_on_main();
        worker.join();
        assert(live_tokens == 0);
        if (late_cancel) consume_on_main(); // callable is gone; callback must not touch it
        assert(result == queued_main);
        assert(fn_calls == (queued_main ? 1u : 0u));
        assert(queue_calls == (active ? 1u : 0u));
        assert(wake_calls == (late_cancel || queued_main ? 1u : 0u));
        assert(!pending && !pending_data);
    }
    printf("PASS %s\n", mode);
}
