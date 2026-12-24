#ifndef NS_M18_VNC_EVENT_SCHEDULER_H
#define NS_M18_VNC_EVENT_SCHEDULER_H

#include <atomic>
#include <chrono>
#include <cstddef>
#include <rfb/rfb.h>
#include <sys/select.h>

// Owned by the VNC thread, like rfbProcessEvents itself. Do not use its return
// value as an input count: LibVNCServer 0.9.15 main.c returns client update/
// cleanup activity, even when it consumed ordinary input and returns FALSE.
// Source contract: LibVNCServer-0.9.15/src/libvncserver/{main,sockets}.c.
static inline bool ns_m18_vnc_socket_ready(rfbScreenInfoPtr screen)
{
	fd_set ready = screen->allFds;
	// A held client cannot make progress in rfbCheckFds. Excluding it avoids
	// spending every batch on readiness the library deliberately does not serve.
	rfbClientIteratorPtr it = rfbGetClientIterator(screen);
	rfbClientPtr client;
	while ((client = rfbClientIteratorNext(it)))
		if (client->onHold && client->sock != RFB_INVALID_SOCKET)
			FD_CLR(client->sock, &ready);
	rfbReleaseClientIterator(it);
	timeval timeout = {0, 0};
	return select(screen->maxFd + 1, &ready, NULL, NULL, &timeout) > 0;
}

static constexpr unsigned ns_m18_vnc_max_event_passes = 32;
static constexpr unsigned ns_m18_vnc_event_budget_ms = 4;

// One pass serves every ready ordinary client once with eager handling OFF.
// Repeat only a bounded number of passes: bursts no longer pay one idle wait
// per message, while continuous input returns to frame publication/shutdown.
// The budget bounds admission of calls, NOT a parser/encoder call's duration:
// partial messages, WebSocket buffering and slow output retain library limits.
// Readiness proves bytes/EOF, not a complete message or a guest input outcome.
// Keep the caller's idle condition wait; this helper must never busy-poll idle.
// Clock/readiness are replaceable solely for deterministic budget regressions.
template<class Clock = std::chrono::steady_clock,
	bool (*SocketReady)(rfbScreenInfoPtr) = ns_m18_vnc_socket_ready>
static unsigned ns_m18_vnc_process_event_batch(rfbScreenInfoPtr screen,
	const std::atomic<bool> &quit)
{
	const auto deadline = Clock::now() +
		std::chrono::milliseconds(ns_m18_vnc_event_budget_ms);
	unsigned passes = 0;
	while (passes < ns_m18_vnc_max_event_passes &&
		!quit.load(std::memory_order_acquire)) {
		// Readiness itself can consume time. Check the deadline and shutdown
		// AFTER it, immediately before admitting any additional library call.
		if (passes && (!SocketReady(screen) || Clock::now() >= deadline ||
			quit.load(std::memory_order_acquire)))
			break;
		rfbProcessEvents(screen, 0);
		++passes;
	}
	return passes;
}

#endif
