/*
 *  host_battery.h - Read-only host battery telemetry & deterministic test feed
 *  (Issue #10: PowerBook profile with via-pmu and battery).
 *
 *  THREADING / FAULT-PATH CONTRACT (§2g):
 *    - HostBatteryRefresh() runs ONLY on a safe host thread (startup or 1 Hz
 *      host tick). It may read the test-feed file or query macOS IOKit
 *      IOPowerSources.
 *    - HostBatteryStore::Read() is lock-free, allocation-free, and stdio-free
 *      (seqlock over POD HostBatterySnapshot), safe to call from dev_pmu under
 *      the VIA bus region lock on the Mach exception-handler thread.
 */

#ifndef HOST_BATTERY_H
#define HOST_BATTERY_H

#include <atomic>
#include <stddef.h>
#include <stdint.h>

struct HostBatterySnapshot {
	uint64_t sequence;
	bool     telemetry_available;
	bool     battery_present;
	bool     ac_connected;
	bool     is_charging;
	bool     is_charged;
	int32_t  charge_percent;     /* 0..100, or -1 when unavailable/absent */
	int32_t  current_mah;
	int32_t  max_mah;
	int32_t  current_ma;         /* >0 charging, <0 discharging, 0 idle */
	int32_t  voltage_mv;
	int32_t  time_remaining_min; /* -1 when unknown/calculating */
	bool     lid_closed;
};

/* Lock-free atomic ring slot so Read() is data-race-free under C++11 (§2g). */
struct AtomicBatterySlot {
	std::atomic<uint64_t> sequence;
	std::atomic<uint8_t>  telemetry_available;
	std::atomic<uint8_t>  battery_present;
	std::atomic<uint8_t>  ac_connected;
	std::atomic<uint8_t>  is_charging;
	std::atomic<uint8_t>  is_charged;
	std::atomic<uint8_t>  lid_closed;
	std::atomic<int32_t>  charge_percent;
	std::atomic<int32_t>  current_mah;
	std::atomic<int32_t>  max_mah;
	std::atomic<int32_t>  current_ma;
	std::atomic<int32_t>  voltage_mv;
	std::atomic<int32_t>  time_remaining_min;
};

/* Lock-free single-writer / multi-reader snapshot store (safe on fault path). */
class HostBatteryStore {
public:
	HostBatteryStore();

	void Reset();
	/* Publish a new snapshot if any observable field changed. Returns true iff
	 * the observable state changed (sequence incremented). Safe host threads only. */
	bool Publish(const HostBatterySnapshot &next);
	/* Lock-free consistent snapshot read. Returns false only if never published. */
	bool Read(HostBatterySnapshot *out) const;

private:
	std::atomic<uint64_t> seq_;
	AtomicBatterySlot     slots_[4];
	HostBatterySnapshot   last_published_; /* writer-only cache */
};

/* Initialize a snapshot to explicit unavailable fallback defaults. */
extern void HostBatteryInitUnavailable(HostBatterySnapshot *out);

/* Normalize/derive missing capacity/current/voltage fields consistently. */
extern void HostBatteryNormalizeSnapshot(HostBatterySnapshot *snap);

/* True iff observable fields (everything except `sequence`) are equal. */
extern bool HostBatteryObservableEqual(const HostBatterySnapshot &a,
                                       const HostBatterySnapshot &b);

/* Parse key=value lines or comma/semicolon-separated tokens into `out`.
 * Returns true if at least one recognized key was parsed. */
extern bool HostBatteryParseKeyValueText(const char *text,
                                         HostBatterySnapshot *out);

/* Read and parse a deterministic test-feed file (`NS_BATTERY_TEST_FEED`). */
extern bool HostBatteryReadTestFeedFile(const char *path,
                                        HostBatterySnapshot *out);

/* Query the host power source (NS_BATTERY_TEST_FEED > NS_BATTERY_TEST_STATE >
 * macOS IOPowerSources internal battery; explicit unavailable fallback when
 * absent). Safe host threads only. */
extern void HostBatteryQueryHost(HostBatterySnapshot *out);

/* Refresh `store` from HostBatteryQueryHost(). Returns true iff state changed. */
extern bool HostBatteryRefresh(HostBatteryStore *store);

/* True iff unplugged idle CPU nap throttling should apply (laptop form factor,
 * env allowed, time_scale <= 1, valid present battery, and AC unplugged). */
extern bool HostBatteryShouldThrottleIdle(bool is_laptop,
                                          const HostBatterySnapshot &snap,
                                          uint32_t time_scale,
                                          bool env_allow);

/* True iff wall clock or sleep gap jumped > 5s relative to monotonic uptime. */
extern bool HostBatteryDetectSleepWakeJump(int64_t prev_wall_s,
                                           int64_t now_wall_s,
                                           int64_t prev_uptime_s,
                                           int64_t now_uptime_s);

/* Global runtime store shared with NewWorldMachine / dev_pmu. */
extern HostBatteryStore *HostBatteryGlobalStore(void);

#endif /* HOST_BATTERY_H */
