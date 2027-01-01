#include "../../include/disk_mount_state.h"

#include <assert.h>
#include <stdio.h>

static NsM18DiskMountKey key(int drive, int refnum)
{
	NsM18DiskMountKey value = {
		static_cast<int16_t>(drive),
		static_cast<int16_t>(refnum)
	};
	return value;
}

int main()
{
	// A retained startup backing file may predate its guest drive. A
	// request must belong to this settled, post-Restart desktop throughout.
	const char *companion = "/private/setup/companion.dsk";
	NsOs93SetupMedia setup;
	assert(!setup.retired(""));
	assert(!setup.retired(nullptr));
	assert(!setup.can_detach(companion, true, 1, 1, 1));
	assert(!setup.can_detach(companion, true, 1, 0, 2));
	assert(!setup.can_detach(companion, true, 1, 2, 0));
	assert(!setup.can_detach(companion, true, 1, 2, 3));
	assert(!setup.can_detach(companion, false, 1, 2, 2));
	assert(!setup.can_detach(companion, true, 0, 2, 2));
	assert(setup.can_detach(companion, true, 1, 2, 2));
	// Restart back to the installer, then boot the target on another
	// Restart. Only a successful detach retires the startup path.
	assert(!setup.retired(companion));
	assert(setup.can_detach(companion, true, 1, 3, 3));
	setup.retire(companion);
	assert(setup.retired(companion));
	assert(!setup.retired(""));
	assert(!setup.retired(nullptr));
	assert(!setup.can_detach(companion, true, 1, 4, 4));
	assert(!setup.retired("/private/other/companion.dsk"));
	assert(!NsOs93SetupMedia().retired(companion));

	NsM18DiskMountRetryState state;
	const NsM18DiskMountKey volume = key(9, -54);
	const NsM18DiskMountKey other = key(10, -54);
	NsM18DiskMountKey discovered[] = { volume, other };

	// A failed initial PostEvent is still recorded and receives the full backoff.
	assert(state.should_attempt(volume, 100));
	state.record_attempt(volume, 100);
	assert(state.attempts(volume) == 1);
	assert(!state.should_attempt(volume, 399));
	assert(state.should_attempt(volume, 400));

	// Every attempt, successful or failed, advances the backoff; retries are bounded.
	state.record_attempt(volume, 400);
	assert(!state.should_attempt(volume, 699));
	assert(state.should_attempt(volume, 700));
	state.record_attempt(volume, 700);
	assert(state.attempts(volume) == NsM18DiskMountRetryState::kMaxAttempts);
	assert(!state.should_attempt(volume, 1000));
	// Polling the unchanged presentation must never replenish an exhausted
	// budget; only the explicit new-presentation seam below may do that.
	state.prune(0, 0, discovered, 2);
	assert(state.attempts(volume) == NsM18DiskMountRetryState::kMaxAttempts);
	assert(!state.should_attempt(volume, 2000));

	// A persistent DQE with no medium may remain detached for arbitrarily long.
	// Model sixteen one-second producer polls (>15 guest seconds): none may spend
	// budget or post an event while dsDiskInPlace is zero.
	state.forget(volume);
	assert(state.should_attempt(volume, 2060, true)); // producer would be live in-place
	unsigned detached_events = 0;
	for (uint32_t ticks = 2060; ticks <= 3020; ticks += 60) {
		if (state.should_attempt(volume, ticks, false)) {
			state.record_attempt(volume, ticks);
			++detached_events;
		}
	}
	assert(detached_events == 0);
	assert(state.attempts(volume) == 0);

	// PBUnmountVol removes the VCB before the host starts rewriting the image.
	// The DQE still says a medium exists, but that must not make the automount
	// producer post a diskEvt into the host-owned interval.
	unsigned host_window_events = 0;
	for (uint32_t ticks = 3080; ticks <= 4040; ticks += 60) {
		if (state.should_attempt(volume, ticks, true, true)) {
			state.record_attempt(volume, ticks);
			++host_window_events;
		}
	}
	assert(host_window_events == 0);
	assert(state.attempts(volume) == 0);

	// Re-present reuses the same (drive, refnum). Its authentic diskEvt is event
	// one of a fresh three-event episode, while another key is conserved.
	state.record_attempt(other, 2000);
	state.begin_presentation(volume, 3080);
	assert(state.attempts(volume) == 1);
	assert(!state.should_attempt(volume, 3379, true));
	assert(state.should_attempt(volume, 3380, true));
	assert(state.attempts(other) == 1);
	unsigned presentation_events = 1;
	state.record_attempt(volume, 3380);
	++presentation_events;
	state.record_attempt(volume, 3680);
	++presentation_events;
	assert(presentation_events == NsM18DiskMountRetryState::kMaxAttempts);
	assert(!state.should_attempt(volume, 3980, true));

	state.prune(0, 0, discovered, 2);
	assert(state.size() == 2);
	state.forget(other);

	// A matching VCB retires the entry.
	NsM18DiskMountKey mounted[] = { volume };
	state.prune(mounted, 1, discovered, 2);
	assert(state.size() == 0);

	// A removed DQE also retires it, allowing a later reappearance to start fresh.
	state.record_attempt(volume, 1100);
	NsM18DiskMountKey only_other[] = { other };
	state.prune(0, 0, only_other, 1);
	assert(state.size() == 0);
	assert(state.should_attempt(volume, 1101));

	// OP_RESET explicitly resets both exhausted and pending retry state.
	state.record_attempt(volume, 1200);
	state.reset();
	assert(state.size() == 0);
	assert(state.should_attempt(volume, 1201));

	puts("disk mount retry state: PASS");
	return 0;
}
