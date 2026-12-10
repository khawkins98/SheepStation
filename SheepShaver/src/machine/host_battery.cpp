/*
 *  host_battery.cpp - Read-only host battery telemetry & deterministic test feed
 *  (Issue #10: PowerBook profile with via-pmu and battery).
 */

#include "host_battery.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#if defined(__APPLE__) && !defined(MACHINE_PROFILE_STANDALONE_TEST)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/ps/IOPowerSources.h>
#include <IOKit/ps/IOPSKeys.h>
#endif

static const int32_t kDefaultMaxMah = 4400;
static const int32_t kUnsetCurrentMa = INT32_MIN;

void HostBatteryInitUnavailable(HostBatterySnapshot *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	out->telemetry_available = false;
	out->battery_present = false;
	out->ac_connected = true;
	out->is_charging = false;
	out->is_charged = false;
	out->charge_percent = -1;
	out->current_mah = 0;
	out->max_mah = 0;
	out->current_ma = 0;
	out->voltage_mv = 0;
	out->time_remaining_min = -1;
	out->lid_closed = false;
}

bool HostBatteryObservableEqual(const HostBatterySnapshot &a,
                                const HostBatterySnapshot &b)
{
	return a.telemetry_available == b.telemetry_available &&
	       a.battery_present == b.battery_present &&
	       a.ac_connected == b.ac_connected &&
	       a.is_charging == b.is_charging &&
	       a.is_charged == b.is_charged &&
	       a.charge_percent == b.charge_percent &&
	       a.current_mah == b.current_mah &&
	       a.max_mah == b.max_mah &&
	       a.current_ma == b.current_ma &&
	       a.voltage_mv == b.voltage_mv &&
	       a.time_remaining_min == b.time_remaining_min &&
	       a.lid_closed == b.lid_closed;
}

void HostBatteryNormalizeSnapshot(HostBatterySnapshot *snap)
{
	if (!snap)
		return;
	if (!snap->telemetry_available) {
		const bool ac = snap->ac_connected;
		const bool lid = snap->lid_closed;
		HostBatteryInitUnavailable(snap);
		snap->ac_connected = ac;
		snap->lid_closed = lid;
		return;
	}
	if (!snap->battery_present) {
		snap->is_charging = false;
		snap->is_charged = false;
		snap->charge_percent = -1;
		snap->current_mah = 0;
		snap->max_mah = 0;
		snap->current_ma = 0;
		snap->voltage_mv = 0;
		snap->time_remaining_min = -1;
		return;
	}

	if (snap->max_mah <= 0)
		snap->max_mah = kDefaultMaxMah;
	if (snap->charge_percent < 0 && snap->current_mah >= 0 && snap->max_mah > 0) {
		const int64_t pct =
		    ((int64_t)snap->current_mah * 100 + snap->max_mah / 2) / snap->max_mah;
		snap->charge_percent = (pct > 100) ? 100 : (int32_t)pct;
	}
	if (snap->charge_percent < 0)
		snap->charge_percent = 0;
	if (snap->charge_percent > 100)
		snap->charge_percent = 100;

	if (snap->current_mah < 0)
		snap->current_mah =
		    (int32_t)(((int64_t)snap->charge_percent * snap->max_mah + 50) / 100);
	if (snap->current_mah > snap->max_mah)
		snap->current_mah = snap->max_mah;

	if (snap->voltage_mv <= 0)
		snap->voltage_mv = 11100 + snap->charge_percent * 15;

	if (snap->is_charged)
		snap->is_charging = false;

	if (snap->current_ma == kUnsetCurrentMa) {
		if (snap->ac_connected && snap->is_charging && !snap->is_charged) {
			const int64_t rem_mah = (int64_t)snap->max_mah - snap->current_mah;
			if (snap->time_remaining_min > 0 && rem_mah > 0) {
				int64_t ma = (rem_mah * 60) / snap->time_remaining_min;
				if (ma < 100) ma = 100;
				if (ma > 32767) ma = 32767;
				snap->current_ma = (int32_t)ma;
			} else {
				snap->current_ma = 1500;
			}
		} else if (!snap->ac_connected) {
			if (snap->time_remaining_min > 0 && snap->current_mah > 0) {
				int64_t ma = ((int64_t)snap->current_mah * 60) / snap->time_remaining_min;
				if (ma < 100) ma = 100;
				if (ma > 32767) ma = 32767;
				snap->current_ma = -(int32_t)ma;
			} else {
				snap->current_ma = -1200;
			}
		} else {
			snap->current_ma = 0;
		}
	}
}

static void write_slot(AtomicBatterySlot *slot, const HostBatterySnapshot &s)
{
	slot->sequence.store(s.sequence, std::memory_order_relaxed);
	slot->telemetry_available.store(s.telemetry_available ? 1u : 0u, std::memory_order_relaxed);
	slot->battery_present.store(s.battery_present ? 1u : 0u, std::memory_order_relaxed);
	slot->ac_connected.store(s.ac_connected ? 1u : 0u, std::memory_order_relaxed);
	slot->is_charging.store(s.is_charging ? 1u : 0u, std::memory_order_relaxed);
	slot->is_charged.store(s.is_charged ? 1u : 0u, std::memory_order_relaxed);
	slot->lid_closed.store(s.lid_closed ? 1u : 0u, std::memory_order_relaxed);
	slot->charge_percent.store(s.charge_percent, std::memory_order_relaxed);
	slot->current_mah.store(s.current_mah, std::memory_order_relaxed);
	slot->max_mah.store(s.max_mah, std::memory_order_relaxed);
	slot->current_ma.store(s.current_ma, std::memory_order_relaxed);
	slot->voltage_mv.store(s.voltage_mv, std::memory_order_relaxed);
	slot->time_remaining_min.store(s.time_remaining_min, std::memory_order_relaxed);
}

static void read_slot(const AtomicBatterySlot &slot, HostBatterySnapshot *out)
{
	out->sequence = slot.sequence.load(std::memory_order_relaxed);
	out->telemetry_available = slot.telemetry_available.load(std::memory_order_relaxed) != 0;
	out->battery_present = slot.battery_present.load(std::memory_order_relaxed) != 0;
	out->ac_connected = slot.ac_connected.load(std::memory_order_relaxed) != 0;
	out->is_charging = slot.is_charging.load(std::memory_order_relaxed) != 0;
	out->is_charged = slot.is_charged.load(std::memory_order_relaxed) != 0;
	out->lid_closed = slot.lid_closed.load(std::memory_order_relaxed) != 0;
	out->charge_percent = slot.charge_percent.load(std::memory_order_relaxed);
	out->current_mah = slot.current_mah.load(std::memory_order_relaxed);
	out->max_mah = slot.max_mah.load(std::memory_order_relaxed);
	out->current_ma = slot.current_ma.load(std::memory_order_relaxed);
	out->voltage_mv = slot.voltage_mv.load(std::memory_order_relaxed);
	out->time_remaining_min = slot.time_remaining_min.load(std::memory_order_relaxed);
}

HostBatteryStore::HostBatteryStore() : seq_(0)
{
	HostBatteryInitUnavailable(&last_published_);
	for (unsigned i = 0; i < 4; ++i)
		write_slot(&slots_[i], last_published_);
}

void HostBatteryStore::Reset()
{
	HostBatteryInitUnavailable(&last_published_);
	last_published_.sequence = 0;
	write_slot(&slots_[0], last_published_);
	seq_.store(0, std::memory_order_release);
}

bool HostBatteryStore::Publish(const HostBatterySnapshot &next_in)
{
	HostBatterySnapshot next = next_in;
	HostBatteryNormalizeSnapshot(&next);

	const uint64_t cur = seq_.load(std::memory_order_relaxed);
	if (cur != 0 && HostBatteryObservableEqual(last_published_, next))
		return false;

	const uint64_t next_seq = cur + 1u;
	next.sequence = next_seq;
	last_published_ = next;
	write_slot(&slots_[next_seq & 3u], next);
	seq_.store(next_seq, std::memory_order_release);
	return true;
}

bool HostBatteryStore::Read(HostBatterySnapshot *out) const
{
	if (!out)
		return false;
	for (unsigned tries = 0; tries < 8u; ++tries) {
		const uint64_t s1 = seq_.load(std::memory_order_acquire);
		HostBatterySnapshot copy;
		read_slot(slots_[s1 & 3u], &copy);
		std::atomic_thread_fence(std::memory_order_acquire);
		const uint64_t s2 = seq_.load(std::memory_order_acquire);
		if (copy.sequence == s1 && (s2 - s1) < 3u) {
			*out = copy;
			return true;
		}
	}
	const uint64_t s_last = seq_.load(std::memory_order_acquire);
	read_slot(slots_[s_last & 3u], out);
	return true;
}

static bool parse_bool_val(const char *val, bool *out)
{
	if (!val || !out)
		return false;
	if (strcmp(val, "1") == 0 || strcasecmp(val, "true") == 0 ||
	    strcasecmp(val, "yes") == 0 || strcasecmp(val, "on") == 0) {
		*out = true;
		return true;
	}
	if (strcmp(val, "0") == 0 || strcasecmp(val, "false") == 0 ||
	    strcasecmp(val, "no") == 0 || strcasecmp(val, "off") == 0) {
		*out = false;
		return true;
	}
	return false;
}

static bool parse_int32_val(const char *val, int32_t *out)
{
	if (!val || !*val || !out)
		return false;
	char *end = NULL;
	long v = strtol(val, &end, 10);
	if (end == val || *end != '\0')
		return false;
	if (v < INT32_MIN) v = INT32_MIN;
	if (v > INT32_MAX) v = INT32_MAX;
	*out = (int32_t)v;
	return true;
}

static char *trim_ws(char *s)
{
	while (*s && isspace((unsigned char)*s))
		s++;
	size_t len = strlen(s);
	while (len > 0 && isspace((unsigned char)s[len - 1]))
		s[--len] = '\0';
	return s;
}

bool HostBatteryParseKeyValueText(const char *text, HostBatterySnapshot *out)
{
	if (!text || !out)
		return false;

	HostBatterySnapshot snap;
	HostBatteryInitUnavailable(&snap);
	snap.telemetry_available = true;
	snap.battery_present = true;
	snap.charge_percent = -1;
	snap.current_mah = -1;
	snap.max_mah = kDefaultMaxMah;
	snap.current_ma = kUnsetCurrentMa;
	snap.voltage_mv = 0;
	snap.time_remaining_min = -1;

	size_t len = strlen(text);
	char *buf = (char *)malloc(len + 1);
	if (!buf)
		return false;
	memcpy(buf, text, len + 1);

	int parsed_keys = 0;
	char *p = buf;
	while (*p) {
		while (*p && (*p == '\n' || *p == '\r' || *p == ',' || *p == ';' ||
		              isspace((unsigned char)*p))) {
			p++;
		}
		if (!*p)
			break;
		if (*p == '#') {
			while (*p && *p != '\n' && *p != '\r')
				p++;
			continue;
		}
		char *tok = p;
		while (*p && *p != '\n' && *p != '\r' && *p != ',' && *p != ';')
			p++;
		if (*p)
			*p++ = '\0';

		char *eq = strchr(tok, '=');
		if (!eq)
			continue;
		*eq = '\0';
		char *key = trim_ws(tok);
		char *val = trim_ws(eq + 1);
		if (!*key || !*val)
			continue;

		bool b = false;
		int32_t iv = 0;
		if (strcasecmp(key, "available") == 0 && parse_bool_val(val, &b)) {
			snap.telemetry_available = b;
			parsed_keys++;
		} else if (strcasecmp(key, "present") == 0 && parse_bool_val(val, &b)) {
			snap.battery_present = b;
			parsed_keys++;
		} else if (strcasecmp(key, "ac") == 0 && parse_bool_val(val, &b)) {
			snap.ac_connected = b;
			parsed_keys++;
		} else if (strcasecmp(key, "charging") == 0 && parse_bool_val(val, &b)) {
			snap.is_charging = b;
			parsed_keys++;
		} else if (strcasecmp(key, "charged") == 0 && parse_bool_val(val, &b)) {
			snap.is_charged = b;
			parsed_keys++;
		} else if (strcasecmp(key, "percent") == 0 && parse_int32_val(val, &iv)) {
			snap.charge_percent = iv;
			parsed_keys++;
		} else if (strcasecmp(key, "current_mah") == 0 && parse_int32_val(val, &iv)) {
			snap.current_mah = iv;
			parsed_keys++;
		} else if (strcasecmp(key, "max_mah") == 0 && parse_int32_val(val, &iv)) {
			snap.max_mah = iv;
			parsed_keys++;
		} else if (strcasecmp(key, "current_ma") == 0 && parse_int32_val(val, &iv)) {
			snap.current_ma = iv;
			parsed_keys++;
		} else if (strcasecmp(key, "voltage_mv") == 0 && parse_int32_val(val, &iv)) {
			snap.voltage_mv = iv;
			parsed_keys++;
		} else if (strcasecmp(key, "time_min") == 0 && parse_int32_val(val, &iv)) {
			snap.time_remaining_min = iv;
			parsed_keys++;
		} else if (strcasecmp(key, "lid_closed") == 0 && parse_bool_val(val, &b)) {
			snap.lid_closed = b;
			parsed_keys++;
		}
	}

	free(buf);
	if (parsed_keys == 0)
		return false;
	HostBatteryNormalizeSnapshot(&snap);
	*out = snap;
	return true;
}

bool HostBatteryReadTestFeedFile(const char *path, HostBatterySnapshot *out)
{
	if (!path || !*path || !out)
		return false;
	FILE *f = fopen(path, "rb");
	if (!f)
		return false;
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return false;
	}
	long sz = ftell(f);
	if (sz < 0 || sz > 64 * 1024) {
		fclose(f);
		return false;
	}
	fseek(f, 0, SEEK_SET);
	char *buf = (char *)malloc((size_t)sz + 1);
	if (!buf) {
		fclose(f);
		return false;
	}
	size_t n = fread(buf, 1, (size_t)sz, f);
	fclose(f);
	buf[n] = '\0';
	const bool ok = HostBatteryParseKeyValueText(buf, out);
	free(buf);
	return ok;
}

#if defined(__APPLE__) && !defined(MACHINE_PROFILE_STANDALONE_TEST)
static bool cf_dict_get_int32(CFDictionaryRef dict, CFStringRef key, int32_t *out)
{
	CFTypeRef v = CFDictionaryGetValue(dict, key);
	if (!v || CFGetTypeID(v) != CFNumberGetTypeID())
		return false;
	int val = 0;
	if (!CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &val))
		return false;
	*out = (int32_t)val;
	return true;
}

static bool cf_dict_get_bool(CFDictionaryRef dict, CFStringRef key, bool *out)
{
	CFTypeRef v = CFDictionaryGetValue(dict, key);
	if (!v || CFGetTypeID(v) != CFBooleanGetTypeID())
		return false;
	*out = CFBooleanGetValue((CFBooleanRef)v) ? true : false;
	return true;
}

static bool query_macos_iops_battery(HostBatterySnapshot *out)
{
	HostBatteryInitUnavailable(out);
	CFTypeRef info = IOPSCopyPowerSourcesInfo();
	if (!info)
		return false;
	CFArrayRef list = IOPSCopyPowerSourcesList(info);
	if (!list) {
		CFRelease(info);
		return false;
	}

	bool found_internal = false;
	const CFIndex count = CFArrayGetCount(list);
	for (CFIndex i = 0; i < count; ++i) {
		CFTypeRef src = CFArrayGetValueAtIndex(list, i);
		if (!src)
			continue;
		CFDictionaryRef desc = IOPSGetPowerSourceDescription(info, src);
		if (!desc)
			continue;
		CFTypeRef type = CFDictionaryGetValue(desc, CFSTR(kIOPSTypeKey));
		if (!type || CFGetTypeID(type) != CFStringGetTypeID())
			continue;
		if (CFStringCompare((CFStringRef)type,
		                    CFSTR(kIOPSInternalBatteryType), 0) != kCFCompareEqualTo)
			continue;

		found_internal = true;
		out->telemetry_available = true;
		bool present = true;
		cf_dict_get_bool(desc, CFSTR(kIOPSIsPresentKey), &present);
		out->battery_present = present;

		CFTypeRef state = CFDictionaryGetValue(desc, CFSTR(kIOPSPowerSourceStateKey));
		out->ac_connected =
		    (state && CFGetTypeID(state) == CFStringGetTypeID() &&
		     CFStringCompare((CFStringRef)state, CFSTR(kIOPSACPowerValue), 0) ==
		         kCFCompareEqualTo);

		bool charging = false, charged = false;
		cf_dict_get_bool(desc, CFSTR(kIOPSIsChargingKey), &charging);
		cf_dict_get_bool(desc, CFSTR(kIOPSIsChargedKey), &charged);
		out->is_charging = charging;
		out->is_charged = charged;

		int32_t cur_cap = -1, max_cap = 0;
		cf_dict_get_int32(desc, CFSTR(kIOPSCurrentCapacityKey), &cur_cap);
		cf_dict_get_int32(desc, CFSTR(kIOPSMaxCapacityKey), &max_cap);
		if (max_cap > 0 && max_cap <= 100 && cur_cap >= 0) {
			out->charge_percent = (int32_t)(((int64_t)cur_cap * 100) / max_cap);
			out->max_mah = kDefaultMaxMah;
			out->current_mah = -1;
		} else if (max_cap > 100 && cur_cap >= 0) {
			out->max_mah = max_cap;
			out->current_mah = cur_cap;
			out->charge_percent = -1;
		} else {
			out->charge_percent = cur_cap;
			out->max_mah = kDefaultMaxMah;
			out->current_mah = -1;
		}

		int32_t tte = -1, ttf = -1;
		if (!out->ac_connected &&
		    cf_dict_get_int32(desc, CFSTR(kIOPSTimeToEmptyKey), &tte) && tte >= 0) {
			out->time_remaining_min = tte;
		} else if (out->ac_connected && out->is_charging &&
		           cf_dict_get_int32(desc, CFSTR(kIOPSTimeToFullChargeKey), &ttf) && ttf >= 0) {
			out->time_remaining_min = ttf;
		} else {
			out->time_remaining_min = -1;
		}

		int32_t ma = kUnsetCurrentMa, mv = 0;
		if (cf_dict_get_int32(desc, CFSTR(kIOPSCurrentKey), &ma))
			out->current_ma = ma;
		else
			out->current_ma = kUnsetCurrentMa;
		if (cf_dict_get_int32(desc, CFSTR(kIOPSVoltageKey), &mv) && mv > 0)
			out->voltage_mv = mv;
		else
			out->voltage_mv = 0;
		break;
	}

	CFRelease(list);
	CFRelease(info);
	if (!found_internal) {
		HostBatteryInitUnavailable(out);
		return false;
	}
	HostBatteryNormalizeSnapshot(out);
	return true;
}
#endif

void HostBatteryQueryHost(HostBatterySnapshot *out)
{
	if (!out)
		return;
	const char *feed_path = getenv("NS_BATTERY_TEST_FEED");
	if (feed_path && *feed_path) {
		if (HostBatteryReadTestFeedFile(feed_path, out))
			return;
		HostBatteryInitUnavailable(out);
		return;
	}
	const char *inline_state = getenv("NS_BATTERY_TEST_STATE");
	if (inline_state && *inline_state) {
		if (HostBatteryParseKeyValueText(inline_state, out))
			return;
		HostBatteryInitUnavailable(out);
		return;
	}
#if defined(__APPLE__) && !defined(MACHINE_PROFILE_STANDALONE_TEST)
	query_macos_iops_battery(out);
#else
	HostBatteryInitUnavailable(out);
#endif
}

bool HostBatteryRefresh(HostBatteryStore *store)
{
	if (!store)
		return false;
	HostBatterySnapshot next;
	HostBatteryQueryHost(&next);
	return store->Publish(next);
}

bool HostBatteryShouldThrottleIdle(bool is_laptop,
                                   const HostBatterySnapshot &snap,
                                   uint32_t time_scale,
                                   bool env_allow)
{
	return is_laptop && env_allow && time_scale <= 1u &&
	       snap.telemetry_available && snap.battery_present && !snap.ac_connected;
}

bool HostBatteryDetectSleepWakeJump(int64_t prev_wall_s,
                                    int64_t now_wall_s,
                                    int64_t prev_uptime_s,
                                    int64_t now_uptime_s)
{
	if (prev_wall_s <= 0)
		return false;
	const int64_t wall_delta = now_wall_s - prev_wall_s;
	const int64_t up_delta = now_uptime_s - prev_uptime_s;
	const int64_t diff = wall_delta - up_delta;
	return diff > 5 || diff < -5;
}

HostBatteryStore *HostBatteryGlobalStore(void)
{
	static HostBatteryStore g_store;
	return &g_store;
}
