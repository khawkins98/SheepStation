/*
 *  test_host_battery.cpp - unit test for host_battery telemetry parser,
 *  normalization, unavailable fallback, test-feed file reload, and seqlock store.
 */

#include "host_battery.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

static int failures = 0;

#define CHECK(cond) do { \
	if (cond) { printf("PASS: %s\n", #cond); } \
	else      { printf("FAIL: %s (line %d)\n", #cond, __LINE__); failures++; } \
} while (0)

int main()
{
	HostBatterySnapshot s;
	HostBatteryInitUnavailable(&s);
	CHECK(!s.telemetry_available);
	CHECK(!s.battery_present);
	CHECK(s.ac_connected);
	CHECK(s.charge_percent == -1);

	/* Comma-separated discharging state with time_min -> negative current_ma */
	CHECK(HostBatteryParseKeyValueText(
	    "available=1,present=1,ac=0,charging=0,percent=42,time_min=95", &s));
	CHECK(s.telemetry_available);
	CHECK(s.battery_present);
	CHECK(!s.ac_connected);
	CHECK(!s.is_charging);
	CHECK(s.charge_percent == 42);
	CHECK(s.max_mah == 4400);
	CHECK(s.current_mah > 1800 && s.current_mah < 1900);
	CHECK(s.current_ma < 0);
	CHECK(s.voltage_mv > 11000 && s.voltage_mv < 13000);
	CHECK(s.time_remaining_min == 95);

	/* AC charging state -> positive current_ma */
	CHECK(HostBatteryParseKeyValueText(
	    "available=1\npresent=1\nac=1\ncharging=1\npercent=65\ntime_min=45\n", &s));
	CHECK(s.telemetry_available);
	CHECK(s.battery_present);
	CHECK(s.ac_connected);
	CHECK(s.is_charging);
	CHECK(s.charge_percent == 65);
	CHECK(s.current_ma > 0);

	/* Clamping out-of-range percentage & charged clears charging */
	CHECK(HostBatteryParseKeyValueText(
	    "available=1,present=1,ac=1,charging=1,charged=1,percent=150", &s));
	CHECK(s.charge_percent == 100);
	CHECK(!s.is_charging);
	CHECK(s.is_charged);
	CHECK(s.current_ma == 0);

	/* Unavailable reading fallback (Laptop forced on a desktop) */
	CHECK(HostBatteryParseKeyValueText(
	    "available=0,present=1,ac=1,charging=1,percent=80", &s));
	CHECK(!s.telemetry_available);
	CHECK(!s.battery_present);
	CHECK(s.ac_connected);
	CHECK(!s.is_charging);
	CHECK(s.charge_percent == -1);
	CHECK(s.current_mah == 0);
	CHECK(s.max_mah == 0);

	/* Seqlock store: deduplicates unchanged state, increments sequence on change */
	HostBatteryStore store;
	HostBatterySnapshot r1, r2;
	CHECK(store.Read(&r1) && !r1.telemetry_available && r1.sequence == 0);

	char feed_path[256];
	snprintf(feed_path, sizeof(feed_path), "/tmp/test_host_battery_%d.cfg", (int)getpid());
	FILE *f = fopen(feed_path, "w");
	CHECK(f != NULL);
	fprintf(f, "# deterministic feed\navailable=1\npresent=1\nac=1\ncharging=1\npercent=55\n");
	fclose(f);

	setenv("NS_BATTERY_TEST_FEED", feed_path, 1);
	unsetenv("NS_BATTERY_TEST_STATE");
	CHECK(HostBatteryRefresh(&store) == true);
	CHECK(store.Read(&r1) && r1.sequence == 1 && r1.charge_percent == 55);
	/* Second refresh with identical file does NOT bump sequence */
	CHECK(HostBatteryRefresh(&store) == false);
	CHECK(store.Read(&r2) && r2.sequence == 1);

	/* Update feed file -> state changes, sequence increments */
	f = fopen(feed_path, "w");
	CHECK(f != NULL);
	fprintf(f, "available=1\npresent=1\nac=0\ncharging=0\npercent=12\ntime_min=15\nlid_closed=1\n");
	fclose(f);
	CHECK(HostBatteryRefresh(&store) == true);
	CHECK(store.Read(&r2) && r2.sequence == 2 && r2.charge_percent == 12 &&
	      !r2.ac_connected && r2.lid_closed);

	/* Remove feed file -> fails closed to unavailable */
	unlink(feed_path);
	CHECK(HostBatteryRefresh(&store) == true);
	CHECK(store.Read(&r2) && r2.sequence == 3 && !r2.telemetry_available);

	unsetenv("NS_BATTERY_TEST_FEED");
	setenv("NS_BATTERY_TEST_STATE", "available=1,present=1,ac=0,percent=33", 1);
	CHECK(HostBatteryRefresh(&store) == true);
	CHECK(store.Read(&r2) && r2.telemetry_available && r2.charge_percent == 33);
	unsetenv("NS_BATTERY_TEST_STATE");

	/* Idle-throttle gating policy */
	HostBatterySnapshot unplug_snap;
	CHECK(HostBatteryParseKeyValueText("available=1,present=1,ac=0,percent=50", &unplug_snap));
	CHECK(HostBatteryShouldThrottleIdle(true, unplug_snap, 1u, true) == true);
	CHECK(HostBatteryShouldThrottleIdle(false, unplug_snap, 1u, true) == false);  /* desktop */
	CHECK(HostBatteryShouldThrottleIdle(true, unplug_snap, 2u, true) == false);   /* timescale>1 */
	CHECK(HostBatteryShouldThrottleIdle(true, unplug_snap, 1u, false) == false);  /* env=0 */

	HostBatterySnapshot ac_snap;
	CHECK(HostBatteryParseKeyValueText("available=1,present=1,ac=1,percent=50", &ac_snap));
	CHECK(HostBatteryShouldThrottleIdle(true, ac_snap, 1u, true) == false);       /* on AC */

	HostBatterySnapshot unavail_snap;
	HostBatteryInitUnavailable(&unavail_snap);
	CHECK(HostBatteryShouldThrottleIdle(true, unavail_snap, 1u, true) == false);  /* unavailable */

	/* Large current_mah normalization (no signed overflow UB) */
	HostBatterySnapshot huge;
	CHECK(HostBatteryParseKeyValueText(
	    "available=1,present=1,ac=1,charging=1,current_mah=50000000,max_mah=4400", &huge));
	CHECK(huge.charge_percent == 100 && huge.current_mah == 4400);

	/* Sleep/wake jump detection (monotonic vs wall clock) */
	CHECK(HostBatteryDetectSleepWakeJump(0, 1000, 0, 10) == false);                /* initial baseline */
	CHECK(HostBatteryDetectSleepWakeJump(1000, 1001, 50, 51) == false);            /* normal 1s tick */
	CHECK(HostBatteryDetectSleepWakeJump(1000, 1003, 50, 53) == false);            /* <=5s jitter */
	CHECK(HostBatteryDetectSleepWakeJump(1000, 1020, 50, 70) == false);            /* 20s pause: uptime kept pace */
	CHECK(HostBatteryDetectSleepWakeJump(1000, 1030, 50, 51) == true);             /* 29s host sleep */
	CHECK(HostBatteryDetectSleepWakeJump(1000, 990, 50, 51) == true);              /* backward clock step */

	printf(failures ? "RESULT: %d FAILURES\n" : "RESULT: ALL PASS\n", failures);
	return failures ? 1 : 0;
}
