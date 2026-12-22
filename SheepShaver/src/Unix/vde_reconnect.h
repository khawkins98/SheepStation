/*
 * Bounded retry policy for the Unix VDE backend.
 *
 * Kept independent of libvdeplug so the timing/state contract can be tested
 * without a switch or privileged guest network setup. The receive thread is
 * the sole consumer of due(); send/receive paths only call fail(). This is an
 * independent implementation; VirtualBuddy's BSD-2-Clause bridge lifecycle
 * (https://github.com/insidegui/VirtualBuddy/commit/638fa72ec01fd5a1f61a6f98b1db662b5324c24d)
 * was a design prompt, not a code donor.
 */
#ifndef VDE_RECONNECT_H
#define VDE_RECONNECT_H

#include <stdint.h>

class VdeReconnectPolicy {
public:
	VdeReconnectPolicy()
		: pending_(false), failed_state_(false), attempt_(0), due_us_(0) {}

	bool pending() const { return pending_; }
	bool failed_state() const { return failed_state_; }
	unsigned attempt() const { return attempt_; }
	uint64_t due_us() const { return due_us_; }

	// A transport failure starts one delayed retry cycle. Repeated writers must
	// not reset the deadline or turn an outage into a tight open loop.
	bool fail(uint64_t now_us)
	{
		if (pending_)
			return false;
		pending_ = true;
		failed_state_ = false;
		attempt_ = 1;
		due_us_ = now_us + delay_us(attempt_);
		return true;
	}

	bool due(uint64_t now_us) const
	{
		return pending_ && now_us >= due_us_;
	}

	// A guest reset retires the old transport generation but keeps the emulator
	// process alive. Let the receive owner reopen immediately: carrying the old
	// backoff into a new guest generation would make reset outcome depend on how
	// long the previous switch outage happened to last.
	void restart_now(uint64_t now_us)
	{
		pending_ = true;
		failed_state_ = false;
		attempt_ = 1;
		due_us_ = now_us;
	}

	// Failed opens continue forever because a restarted switch may return at any
	// time, but the 5 s ceiling bounds CPU/log pressure during long outages.
	void retry_failed(uint64_t now_us)
	{
		++attempt_;
		failed_state_ = attempt_ >= 6;
		due_us_ = now_us + delay_us(attempt_);
	}

	void connected()
	{
		pending_ = false;
		failed_state_ = false;
		attempt_ = 0;
		due_us_ = 0;
	}

	static uint64_t delay_us(unsigned attempt)
	{
		// 250 ms makes a local switch replacement feel prompt without retrying at
		// packet/poll cadence; 5 s caps long-outage CPU and log pressure. Powers of
		// two keep the intermediate schedule explainable and deterministic.
		uint64_t delay = UINT64_C(250000);
		for (unsigned n = 1; n < attempt && delay < UINT64_C(5000000); ++n)
			delay *= 2;
		return delay > UINT64_C(5000000) ? UINT64_C(5000000) : delay;
	}

private:
	bool pending_;
	bool failed_state_;
	unsigned attempt_;
	uint64_t due_us_;
};

#endif
