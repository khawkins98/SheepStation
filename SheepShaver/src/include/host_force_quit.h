/*
 *  host_force_quit.h - Cross-thread host force-quit request latch
 */

#ifndef HOST_FORCE_QUIT_H
#define HOST_FORCE_QUIT_H

#include <atomic>

/* A window close is a host lifecycle request, not a guest POWERDOWN event.
 * The UI thread may publish it, but only the emulation/main thread may consume
 * it after CPU execution has unwound and authorize process teardown. */
class HostForceQuitLatch {
public:
	HostForceQuitLatch() : pending(false) {}

	void request()
	{
		pending.store(true, std::memory_order_release);
	}

	bool consume()
	{
		return pending.exchange(false, std::memory_order_acquire);
	}

	bool requested() const
	{
		return pending.load(std::memory_order_acquire);
	}

private:
	std::atomic<bool> pending;
};

#endif
