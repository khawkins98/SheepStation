/* SDL2 Cocoa window calls must identify the process main thread (#1221).
 *
 * This is intentionally a tiny shared seam: video_sdl2.cpp uses it to take
 * the direct path before any GCD queue/wait handoff, and the companion fixture
 * exercises the identical predicate on the real Darwin pthread API. */
#ifndef SHEEPSHAVER_SDL2_MAINTHREAD_H
#define SHEEPSHAVER_SDL2_MAINTHREAD_H

#include <pthread.h>

static inline bool sdl2_on_process_main_thread()
{
	return pthread_main_np() != 0;
}

#endif
