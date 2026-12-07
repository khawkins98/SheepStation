// Executable companion to sdl2_mainthread.h (#1221). The production predicate
// must distinguish the Darwin process main thread from a worker: otherwise the
// SDL2 window code either self-queues and waits forever, or invokes Cocoa from
// the worker. This is not a window/boot test; it validates the small seam that
// selects the production path. The SDL2 Finder journey validates the window.

#include "sdl2_mainthread.h"

#include <atomic>
#include <cstdio>
#include <thread>

int main()
{
	if (!sdl2_on_process_main_thread()) {
		std::fprintf(stderr, "FAIL: process entry is not the main thread\n");
		return 1;
	}

	std::atomic<bool> worker_is_not_main{false};
	std::thread worker([&] {
		worker_is_not_main.store(!sdl2_on_process_main_thread(), std::memory_order_release);
	});
	worker.join();
	if (!worker_is_not_main.load(std::memory_order_acquire)) {
		std::fprintf(stderr, "FAIL: worker was classified as the main thread\n");
		return 1;
	}

	std::puts("SDL2 main-thread predicate: PASS (main=inline worker=dispatch)");
	return 0;
}
