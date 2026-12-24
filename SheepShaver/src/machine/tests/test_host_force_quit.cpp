#include <atomic>
#include <stdio.h>
#include <thread>

#include "../../include/host_force_quit.h"

int main()
{
	HostForceQuitLatch latch;
	if (latch.requested() || latch.consume()) return 1;

	latch.request();
	if (!latch.requested() || !latch.consume()) return 2;
	if (latch.requested() || latch.consume()) return 3;

	/* Model the real pre-init race: the producer publishes first, its attempt to
	 * wake a nonexistent CPU changes nothing, then CPU construction's pre-entry
	 * check must still see the request and skip guest execution. */
	bool cpu_exists = false;
	bool guest_entered = false;
	latch.request();
	if (cpu_exists) return 5; // stand-in for the necessarily no-op wake request
	cpu_exists = true;
	if (!latch.requested())
		guest_entered = true;
	if (!cpu_exists || guest_entered || !latch.consume()) return 6;

	/* Repeated concurrent requests coalesce into one terminal intent. The
	 * consumer does not select or synthesize a guest outcome; it only learns
	 * that host teardown was requested after its execution boundary returns. */
	std::atomic<bool> start(false);
	std::thread publishers[8];
	for (unsigned i = 0; i < 8; ++i) {
		publishers[i] = std::thread([&]() {
			while (!start.load(std::memory_order_acquire)) {}
			for (unsigned j = 0; j < 10000; ++j)
				latch.request();
		});
	}
	start.store(true, std::memory_order_release);
	for (auto &publisher : publishers)
		publisher.join();
	if (!latch.consume() || latch.consume()) return 4;

	puts("PASS: host force-quit lifecycle latch");
	return 0;
}
