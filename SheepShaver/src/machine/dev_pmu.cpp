/*
 *  dev_pmu.cpp - KeyLargo via-pmu (Apple PMU99) protocol & command engine
 *
 *  The handshake and byte-transfer state machine is adapted from QEMU hw/misc/macio/pmu.c
 *  (MIT). Its copyright and permission notice are in the top-level COPYRIGHT file.
 */

#include "dev_pmu.h"
#include "device_state_codec.h"

#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VIA_IFR_SR_BIT  0x04u
#define VIA_ACR_SR_OUT  0x10u

/*
 * How many bytes follow each command, and how many come back. kCounted means a count byte
 * leads the data. The wire carries no framing, so a wrong length stalls the guest's driver;
 * commands this model does not act on need their lengths too.
 *
 * SOURCE: the length data in Apple's own via-pmu driver (the power-mgt parcel of the v02.28
 * ROM), read together with the code that uses it. That driver stores a fixed reply of N bytes
 * as N + 1, and a lone status byte as 1. These are the decoded wire lengths.
 *
 * Commands follow a pattern: arguments are counted, and bit 3 says whether a counted reply
 * comes back. Only the exceptions are listed.
 */
static const int kCounted = -1;

struct PmuPacketShape {
	int args;
	int reply;
};

static PmuPacketShape pmu_packet_shape(uint8_t cmd)
{
	switch (cmd) {
	case PMU_INT_ACK: case 0x28u: case 0x5Cu: case 0x6Cu: case 0x6Du: case 0x79u: case 0xDDu:
	case 0xECu:
		return {0, kCounted};
	case PMU_ADB_POLL_OFF: case PMU_CLR_WAKEUP_TIME: case PMU_RESET: case 0x1Fu: case 0x51u:
	case 0xA5u: case 0xEFu:
		return {0, 0};
	case PMU_POWER_READ0: case PMU_POWER_READ: case PMU_GET_VOLBUTTON: case PMU_GET_BACKLIGHT:
	case PMU_GET_COVER: case PMU_DOWNLOAD_STATUS: case PMU_GET_VERSION: case 0x58u:
	case 0x98u: case 0x99u:
		return {0, 1};
	case 0x5Au: case 0x5Bu: case 0x6Au:
		return {0, 2};
	case 0x68u: case 0x69u:
		return {0, 3};
	case PMU_READ_RTC:
		return {0, 4};
	case PMU_GET_WAKEUP_TIME:
		return {0, 5};
	case PMU_BATTERY_STATE:
		return {0, 8};
	case PMU_READ_PRAM:
		return {0, 20};
	case PMU_POWER_CTRL0: case PMU_POWER_CTRL: case PMU_SET_VOLBUTTON:
	case PMU_BACKLIGHT_BRIGHT: case PMU_PCEJECT: case PMU_SET_INTR_MASK: case 0x23u:
	case 0x24u: case 0x4Bu: case 0x50u: case 0x55u: case 0x57u: case 0x59u: case 0x71u:
	case 0x72u: case 0x90u: case 0xA9u:
		return {1, 0};
	case PMU_GET_BRIGHTBUTTON: case 0xA8u: case 0xD8u:
		return {1, 1};
	case PMU_READ_XPRAM:
		return {2, kCounted};
	case 0x22u: case 0x52u: case 0x53u: case 0x60u: case 0x91u: case 0xA0u: case 0xA1u:
	case 0xA2u: case 0xABu:
		return {2, 0};
	case PMU_READ_NVRAM:
		return {2, 1};
	case PMU_READ_PMU_RAM: case 0x3Cu:
		return {3, kCounted};
	case PMU_WRITE_NVRAM: case 0x56u: case 0xAAu:
		return {3, 0};
	case 0x3Fu:
		return {4, kCounted};
	case PMU_SET_RTC: case PMU_SET_WAKEUP_TIME: case 0xA3u: case 0xE1u: case 0xE6u:
		return {4, 0};
	case PMU_SHUTDOWN: case PMU_SLEEP:
		return {4, 1};
	case PMU_CPU_SPEED:
		return {5, 1};
	case PMU_WRITE_PRAM:
		return {20, 0};
	default:
		return {kCounted, (cmd & 0x08u) ? kCounted : 0};
	}
}

/* ---- Capture-only NS_PMU_TRACE ring (§2g-safe) ---- */
#define PMU_TRACE_CAP 128
struct PmuTraceEntry {
	uint8_t cmd;
	uint8_t in_len;
	uint8_t out_len;
	uint8_t in_bytes[16];
	uint8_t out_bytes[16];
};
static PmuTraceEntry g_pmu_trace[PMU_TRACE_CAP];
static unsigned g_pmu_trace_n = 0;
static PmuDevice *g_pmu_diag_instance = NULL;

static std::atomic<int> g_pmu_trace_cached{-1};
static std::atomic<uint8_t> g_pmu_host_color_mod{255u};
static std::atomic<bool> g_pmu_backlight_sleep_blackout{false};

static bool pmu_trace_enabled(void)
{
	int v = g_pmu_trace_cached.load(std::memory_order_relaxed);
	if (v < 0) {
		const char *e = getenv("NS_PMU_TRACE");
		v = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
		g_pmu_trace_cached.store(v, std::memory_order_relaxed);
	}
	return v != 0;
}

static void pmu_trace_record(uint8_t cmd, const uint8_t *in_b, uint8_t in_l,
                             const uint8_t *out_b, uint8_t out_l)
{
	if (!pmu_trace_enabled() || g_pmu_trace_n >= PMU_TRACE_CAP)
		return;
	PmuTraceEntry &e = g_pmu_trace[g_pmu_trace_n++];
	e.cmd = cmd;
	e.in_len = in_l;
	e.out_len = out_l;
	memset(e.in_bytes, 0, sizeof(e.in_bytes));
	memset(e.out_bytes, 0, sizeof(e.out_bytes));
	if (in_b && in_l)
		memcpy(e.in_bytes, in_b, in_l < 16 ? in_l : 16);
	if (out_b && out_l)
		memcpy(e.out_bytes, out_b, out_l < 16 ? out_l : 16);
}

static void warn_latch(PmuDevice *p, const char *what)
{
	if (p && !p->warn_what) {
		p->warned = 1;
		p->warn_what = what;
	}
}

static void pmu_update_extirq(PmuDevice *p)
{
	const uint8_t asserted = ((p->intbits & p->intmask) != 0) ? 1u : 0u;
	if (asserted == p->extirq_asserted)
		return;
	p->extirq_asserted = asserted;
	if (asserted)
		p->extirq_raises++;
	else
		p->extirq_lowers++;
	if (p->extirq_fn)
		p->extirq_fn(p->extirq_opaque, asserted != 0);
}

static void pmu_sr_timer_fire(void *opaque)
{
	PmuDevice *p = (PmuDevice *)opaque;
	if (!p->sr_int_pending)
		return;
	if (p->sr_ier_ready && !p->sr_ier_ready(p->sr_via_opaque)) {
		p->sr_timer_reschedules++;
		if (p->sr_schedule)
			p->sr_schedule(p->sr_sched_opaque, PMU_SR_DELAY_NS,
			               pmu_sr_timer_fire, p);
		return;
	}
	p->sr_int_pending = 0;
	p->sr_timer_fires++;
	if (p->sr_latch)
		p->sr_latch(p->sr_via_opaque, VIA_IFR_SR_BIT);
}

static inline void arm_sr_int(PmuDevice *p)
{
	p->sr_int_pending = 1;
	if (p->sr_schedule) {
		p->sr_timer_arms++;
		p->sr_schedule(p->sr_sched_opaque, PMU_SR_DELAY_NS,
		               pmu_sr_timer_fire, p);
	}
}

static uint32_t current_mac_time(const PmuDevice *p)
{
	const uint32_t base = p->now_mac ? p->now_mac(p->now_opaque) : 0u;
	return base + p->time_delta;
}

uint32_t PmuCurrentMacTime(const PmuDevice *p)
{
	return p ? current_mac_time(p) : 0u;
}

static void read_battery_snapshot(const PmuDevice *p, HostBatterySnapshot *out)
{
	if (p->battery_store && p->battery_store->Read(out))
		return;
	HostBatteryInitUnavailable(out);
}

static uint8_t pmu_env_byte(const PmuDevice *p)
{
	HostBatterySnapshot snap;
	read_battery_snapshot(p, &snap);
	return (uint8_t)((snap.lid_closed ? PMU_ENV_LID_CLOSED : 0u) |
	                 (snap.ac_connected ? PMU_ENV_AC_POWER : 0u));
}

static void write_be16(uint8_t *dst, uint16_t v)
{
	dst[0] = (uint8_t)(v >> 8);
	dst[1] = (uint8_t)(v & 0xffu);
}

static void write_be32(uint8_t *dst, uint32_t v)
{
	dst[0] = (uint8_t)(v >> 24);
	dst[1] = (uint8_t)((v >> 16) & 0xffu);
	dst[2] = (uint8_t)((v >> 8) & 0xffu);
	dst[3] = (uint8_t)(v & 0xffu);
}

static void pmu_cmd_smart_battery_state(PmuDevice *p, uint8_t in_len)
{
	p->cmd_smart_battery++;
	const uint8_t bay = (in_len >= 1) ? p->cmd_buf[0] : 1u;

	HostBatterySnapshot snap;
	read_battery_snapshot(p, &snap);

	p->cmd_rsp_sz = 10;
	memset(p->cmd_rsp, 0, 10);
	p->cmd_rsp[0] = 0x05u; /* Smart battery Format 5 (16-bit BE values) */

	uint8_t flags = snap.ac_connected ? 0x01u : 0x00u;
	if (bay <= 1u && snap.telemetry_available && snap.battery_present) {
		flags |= 0x04u; /* Battery present */
		if (snap.is_charging && !snap.is_charged)
			flags |= 0x02u; /* Charging */
		p->cmd_rsp[1] = flags;
		const uint16_t cur = (uint16_t)(snap.current_mah < 0 ? 0 :
		                     (snap.current_mah > 0xffff ? 0xffff : snap.current_mah));
		const uint16_t mx  = (uint16_t)(snap.max_mah < 0 ? 0 :
		                     (snap.max_mah > 0xffff ? 0xffff : snap.max_mah));
		int32_t ma = snap.current_ma;
		if (ma < -32767) ma = -32767;
		if (ma > 32767)  ma = 32767;
		const uint16_t mv  = (uint16_t)(snap.voltage_mv < 0 ? 0 :
		                     (snap.voltage_mv > 0xffff ? 0xffff : snap.voltage_mv));
		write_be16(&p->cmd_rsp[2], cur);
		write_be16(&p->cmd_rsp[4], mx);
		write_be16(&p->cmd_rsp[6], (uint16_t)(int16_t)ma);
		write_be16(&p->cmd_rsp[8], mv);
	} else {
		/* Unavailable reading fallback or empty secondary bay: report AC bit
		 * only, battery-present clear, and zeroed metrics. */
		p->cmd_rsp[1] = flags;
	}
}

static void pmu_cmd_legacy_battery_state(PmuDevice *p)
{
	p->cmd_battery++;
	HostBatterySnapshot snap;
	read_battery_snapshot(p, &snap);

	p->cmd_rsp_sz = 8;
	memset(p->cmd_rsp, 0, 8);
	uint8_t flags = snap.ac_connected ? 0x01u : 0x00u;
	if (snap.telemetry_available && snap.battery_present) {
		flags |= 0x04u | 0x40u;
		if (snap.is_charging && !snap.is_charged)
			flags |= 0x02u;
		p->cmd_rsp[0] = flags;
		write_be16(&p->cmd_rsp[1], 330u);
		const uint8_t amp = (snap.current_ma <= -2550)
		    ? 255u
		    : ((snap.current_ma < 0) ? (uint8_t)((-snap.current_ma) / 10) : 0u);
		p->cmd_rsp[5] = amp;
		const int32_t pct = (snap.charge_percent < 0) ? 0 :
		                    (snap.charge_percent > 100 ? 100 : snap.charge_percent);
		const uint16_t pcharge = (uint16_t)(((100 - pct) * 6500) / 100);
		write_be16(&p->cmd_rsp[6], pcharge);
	} else {
		p->cmd_rsp[0] = flags;
	}
}

static void pmu_cmd_adb(PmuDevice *p, uint8_t in_len)
{
	p->cmd_adb++;
	p->cmd_rsp_sz = 0;

	if (in_len < 2) {
		warn_latch(p, "PMU_ADB_CMD short packet");
		return;
	}

	/* Autopoll configure packet: [0x00, 0x86, mask_hi, mask_lo] */
	if (p->cmd_buf[0] == 0x00u && p->cmd_buf[1] == 0x86u) {
		if (in_len >= 4) {
			const uint16_t mask = (uint16_t)(((uint16_t)p->cmd_buf[2] << 8) |
			                                 p->cmd_buf[3]);
			p->autopoll_mask = mask;
			p->autopoll_on = (mask != 0) ? 1u : 0u;
		}
		return;
	}

	const uint8_t adb_cmd = p->cmd_buf[0];
	const uint8_t adb_len = (in_len >= 3) ? p->cmd_buf[2] : 0u;
	if ((int)adb_len > (int)in_len - 3 || adb_len > 250) {
		p->adb_reply_size = 1;
		p->adb_reply[0] = 0x00u;
		p->adb_reply_auto = 0;
		p->intbits |= PMU_INT_ADB;
		pmu_update_extirq(p);
		return;
	}

	int rlen = -1;
	if (p->adb_fn) {
		uint8_t reply[250];
		rlen = p->adb_fn(p->adb_opaque, adb_cmd,
		                 (adb_len > 0) ? &p->cmd_buf[3] : NULL,
		                 (int)adb_len, reply, (int)sizeof(reply));
		if (rlen > 0) {
			if (rlen > (int)(PMU_RSP_BUF_SIZE - 2))
				rlen = (int)(PMU_RSP_BUF_SIZE - 2);
			p->adb_reply[0] = 0x01u;
			p->adb_reply[1] = (uint8_t)rlen;
			memcpy(&p->adb_reply[2], reply, (size_t)rlen);
			p->adb_reply_size = (uint8_t)(rlen + 2);
		} else {
			p->adb_reply[0] = 0x00u;
			p->adb_reply_size = 1;
		}
	} else {
		p->adb_reply[0] = 0x00u;
		p->adb_reply_size = 1;
	}

	p->adb_reply_auto = 0;
	p->intbits |= PMU_INT_ADB;
	pmu_update_extirq(p);
}

static void pmu_dispatch_cmd(PmuDevice *p)
{
	p->commands++;
	p->cmd_rsp_sz = 0;
	p->cmd_rsp_pos = 0;
	const uint8_t in_len = (uint8_t)p->cmd_buf_pos;

	switch (p->cmd) {
	case PMU_POWER_CTRL0:
		if (in_len >= 1) {
			const uint8_t arg = p->cmd_buf[0];
			if (arg & PMU_POW_ON) p->power_ctrl0 |= (uint8_t)(arg & 0x7fu);
			else                  p->power_ctrl0 &= (uint8_t)~(arg & 0x7fu);
		}
		break;

	case PMU_POWER_CTRL:
		if (in_len >= 1) {
			const uint8_t arg = p->cmd_buf[0];
			if (arg & PMU_POW_ON) p->power_ctrl |= (uint8_t)(arg & 0x7fu);
			else                  p->power_ctrl &= (uint8_t)~(arg & 0x7fu);
			p->backlight_on = (p->power_ctrl & PMU_POW_BACKLIGHT) ? 1u : 0u;
			if (p->backlight_fn)
				p->backlight_fn(p->backlight_opaque, p->backlight_level,
				                p->backlight_on != 0);
		}
		break;

	case PMU_POWER_READ0:
		p->cmd_rsp[0] = p->power_ctrl0;
		p->cmd_rsp_sz = 1;
		break;

	case PMU_POWER_READ:
		p->cmd_rsp[0] = p->power_ctrl;
		p->cmd_rsp_sz = 1;
		break;

	case PMU_ADB_CMD:
		pmu_cmd_adb(p, in_len);
		break;

	case PMU_ADB_POLL_OFF:
		p->autopoll_on = 0;
		break;

	case PMU_READ_RTC: {
		p->cmd_get_rtc++;
		const uint32_t t = current_mac_time(p);
		write_be32(p->cmd_rsp, t);
		p->cmd_rsp_sz = 4;
		break;
	}

	case PMU_SET_RTC:
		if (in_len >= 4) {
			p->cmd_set_rtc++;
			const uint32_t target =
			    ((uint32_t)p->cmd_buf[0] << 24) |
			    ((uint32_t)p->cmd_buf[1] << 16) |
			    ((uint32_t)p->cmd_buf[2] << 8)  |
			    (uint32_t)p->cmd_buf[3];
			const uint32_t base = p->now_mac ? p->now_mac(p->now_opaque) : 0u;
			p->time_delta = target - base;
		}
		break;

	case PMU_WRITE_PRAM:
		p->cmd_pram_write++;
		if (in_len >= 20)
			memcpy(p->pram, p->cmd_buf, 20);
		break;

	case PMU_READ_PRAM:
		p->cmd_pram_read++;
		memcpy(p->cmd_rsp, p->pram, 20);
		p->cmd_rsp_sz = 20;
		break;

	case PMU_WRITE_XPRAM:
		p->cmd_pram_write++;
		if (in_len >= 2) {
			const uint8_t addr = p->cmd_buf[0];
			const uint8_t cnt = p->cmd_buf[1];
			for (uint8_t i = 0; i < cnt && (2u + i) < in_len; ++i)
				p->pram[(uint8_t)(addr + i)] = p->cmd_buf[2u + i];
		}
		break;

	case PMU_READ_XPRAM:
		p->cmd_pram_read++;
		if (in_len >= 2) {
			const uint8_t addr = p->cmd_buf[0];
			const uint8_t cnt = p->cmd_buf[1];
			for (uint8_t i = 0; i < cnt; ++i)
				p->cmd_rsp[i] = p->pram[(uint8_t)(addr + i)];
			p->cmd_rsp_sz = cnt;
		}
		break;

	case PMU_WRITE_NVRAM:
		p->cmd_pram_write++;
		if (in_len >= 3) {
			const uint16_t addr =
			    (uint16_t)(((uint16_t)p->cmd_buf[0] << 8) | p->cmd_buf[1]);
			p->nvram[addr % PMU_NVRAM_SIZE] = p->cmd_buf[2];
		}
		break;

	case PMU_READ_NVRAM:
		p->cmd_pram_read++;
		if (in_len >= 2) {
			const uint16_t addr =
			    (uint16_t)(((uint16_t)p->cmd_buf[0] << 8) | p->cmd_buf[1]);
			p->cmd_rsp[0] = p->nvram[addr % PMU_NVRAM_SIZE];
			p->cmd_rsp_sz = 1;
		}
		break;

	case PMU_SET_VOLBUTTON:
		if (in_len >= 1)
			p->vol_button = p->cmd_buf[0];
		break;

	case PMU_GET_VOLBUTTON:
		p->cmd_rsp[0] = p->vol_button;
		p->cmd_rsp_sz = 1;
		break;

	case PMU_BACKLIGHT_BRIGHT:
		if (in_len >= 1) {
			p->backlight_level = p->cmd_buf[0] & 0x7fu;
			if (p->backlight_fn)
				p->backlight_fn(p->backlight_opaque, p->backlight_level,
				                p->backlight_on != 0);
		}
		break;

	case PMU_GET_BACKLIGHT:
		p->cmd_rsp[0] = p->backlight_level;
		p->cmd_rsp_sz = 1;
		break;

	case PMU_PCEJECT:
		break;

	case PMU_BATTERY_STATE:
		pmu_cmd_legacy_battery_state(p);
		break;

	case PMU_SMART_BATTERY_STATE:
		pmu_cmd_smart_battery_state(p, in_len);
		break;

	case PMU_SET_INTR_MASK:
		if (in_len >= 1) {
			p->intmask = p->cmd_buf[0];
			pmu_update_extirq(p);
		}
		break;

	case PMU_INT_ACK: {
		p->cmd_int_ack++;
		/* Honor intmask so masked higher-priority sources never preempt an unmasked
		 * lower-priority source, and keep ADB auto-poll separate from PMU_INT_PCEJECT. */
		const uint8_t active = (uint8_t)(p->intbits & p->intmask);
		if (active & PMU_INT_ADB) {
			p->cmd_rsp[0] = (uint8_t)(PMU_INT_ADB | (p->adb_reply_auto ? PMU_INT_ADB_AUTO : 0u));
			const uint8_t rsz = p->adb_reply_size;
			if (rsz > 0)
				memcpy(&p->cmd_rsp[1], p->adb_reply, rsz);
			p->cmd_rsp_sz = (uint8_t)(1u + rsz);
			p->intbits &= (uint8_t)~PMU_INT_ADB;
			p->adb_reply_size = 0;
			p->adb_reply_auto = 0;
		} else if (active & PMU_INT_ENVIRONMENT) {
			/* PMU-99's P99InterruptHandler dispatches a single interrupt source per
			 * PMU_INT_ACK using a 256-byte lookup table; bit combinations like 0xC0
			 * are dropped (>6). Deliver strictly one bit at a time so remaining
			 * sources stay asserted on extirq for the next PMU_INT_ACK. */
			p->cmd_rsp[0] = PMU_INT_ENVIRONMENT;
			p->cmd_rsp[1] = pmu_env_byte(p);
			p->cmd_rsp_sz = 2;
			p->intbits &= (uint8_t)~PMU_INT_ENVIRONMENT;
		} else if (active & PMU_INT_BATTERY) {
			p->cmd_rsp[0] = PMU_INT_BATTERY;
			p->cmd_rsp_sz = 1;
			p->intbits &= (uint8_t)~PMU_INT_BATTERY;
		} else if (active & PMU_INT_SNDBRT) {
			p->cmd_rsp[0] = PMU_INT_SNDBRT;
			p->cmd_rsp_sz = 1;
			p->intbits &= (uint8_t)~PMU_INT_SNDBRT;
		} else if (active & PMU_INT_PCEJECT) {
			p->cmd_rsp[0] = PMU_INT_PCEJECT;
			p->cmd_rsp_sz = 1;
			p->intbits &= (uint8_t)~PMU_INT_PCEJECT;
		} else if (active & PMU_INT_TICK) {
			p->cmd_rsp[0] = PMU_INT_TICK;
			p->cmd_rsp_sz = 1;
			p->intbits &= (uint8_t)~PMU_INT_TICK;
		} else {
			p->cmd_rsp[0] = 0x00u;
			p->cmd_rsp_sz = 1;
		}
		pmu_update_extirq(p);
		break;
	}

	case PMU_CPU_SPEED:
		p->cmd_rsp[0] = 0;
		p->cmd_rsp_sz = 1;
		break;

	case PMU_SHUTDOWN:
		p->cmd_rsp[0] = 0;
		p->cmd_rsp_sz = 1;
		if (in_len == 4 && p->cmd_buf[0] == 'M' && p->cmd_buf[1] == 'A' &&
		    p->cmd_buf[2] == 'T' && p->cmd_buf[3] == 'T') {
			p->powerdowns_latched++;
			if (p->system_control_fn)
				p->system_control_fn(p->system_control_opaque, PMU_SHUTDOWN);
		} else {
			warn_latch(p, "PMU_SHUTDOWN without MATT signature");
		}
		break;

	case PMU_SLEEP:
		p->cmd_rsp[0] = 0;
		p->cmd_rsp_sz = 1;
		break;

	case PMU_SET_WAKEUP_TIME:
		if (in_len >= 4) {
			p->wakeup_time =
			    ((uint32_t)p->cmd_buf[0] << 24) |
			    ((uint32_t)p->cmd_buf[1] << 16) |
			    ((uint32_t)p->cmd_buf[2] << 8)  |
			    (uint32_t)p->cmd_buf[3];
			p->wakeup_enabled = 1u;
		}
		break;

	case PMU_CLR_WAKEUP_TIME:
		p->wakeup_enabled = 0u;
		break;

	case PMU_GET_WAKEUP_TIME:
		p->cmd_rsp[0] = p->wakeup_enabled ? 0x01u : 0x00u;
		write_be32(&p->cmd_rsp[1], p->wakeup_time);
		p->cmd_rsp_sz = 5;
		break;

	case PMU_WAKEUP_TIMER_CTRL:
		if (in_len >= 5) {
			p->wakeup_enabled = p->cmd_buf[0] ? 1u : 0u;
			p->wakeup_time =
			    ((uint32_t)p->cmd_buf[1] << 24) |
			    ((uint32_t)p->cmd_buf[2] << 16) |
			    ((uint32_t)p->cmd_buf[3] << 8)  |
			    (uint32_t)p->cmd_buf[4];
		} else if (in_len >= 1) {
			p->wakeup_enabled = (p->cmd_buf[0] != 0u) ? 1u : 0u;
		}
		break;

	case PMU_POWER_EVENTS:
		if (in_len >= 1) {
			const uint8_t sub = p->cmd_buf[0];
			const uint16_t bits = (in_len >= 3)
			    ? (uint16_t)(((uint16_t)p->cmd_buf[1] << 8) | p->cmd_buf[2])
			    : 0u;
			if (sub == PMU_PWR_GET_POWERUP_EVENTS) {
				write_be16(p->cmd_rsp, p->powerup_events);
				p->cmd_rsp_sz = 2;
			} else if (sub == PMU_PWR_SET_POWERUP_EVENTS) {
				p->powerup_events |= bits;
			} else if (sub == PMU_PWR_CLR_POWERUP_EVENTS) {
				p->powerup_events &= (uint16_t)~bits;
			} else if (sub == PMU_PWR_GET_WAKEUP_EVENTS) {
				write_be16(p->cmd_rsp, p->wakeup_events);
				p->cmd_rsp_sz = 2;
			} else if (sub == PMU_PWR_SET_WAKEUP_EVENTS) {
				p->wakeup_events |= bits;
			} else if (sub == PMU_PWR_CLR_WAKEUP_EVENTS) {
				p->wakeup_events &= (uint16_t)~bits;
			}
		}
		break;

	case PMU_I2C_CMD:
		/* Minimal clean status response for PMU I2C sub-transactions. */
		p->cmd_rsp[0] = 0x00u;
		p->cmd_rsp_sz = 1;
		break;

	case PMU_RESET:
		p->resets_latched++;
		if (p->system_control_fn)
			p->system_control_fn(p->system_control_opaque, PMU_RESET);
		break;

	case PMU_GET_BRIGHTBUTTON:
		p->cmd_rsp[0] = 0x00u;
		p->cmd_rsp_sz = 1;
		break;

	case PMU_GET_COVER:
		p->cmd_rsp[0] = pmu_env_byte(p);
		p->cmd_rsp_sz = 1;
		break;

	case PMU_SYSTEM_READY:
		break;

	case PMU_DOWNLOAD_STATUS:
		p->cmd_rsp[0] = 0x62u;
		p->cmd_rsp_sz = 1;
		break;

	case PMU_READ_PMU_RAM:
		if (in_len >= 3) {
			const uint8_t cnt = p->cmd_buf[2];
			memset(p->cmd_rsp, 0, cnt);
			p->cmd_rsp_sz = cnt;
		}
		break;

	case PMU_GET_VERSION:
		p->cmd_rsp[0] = 0x0Cu; /* KeyLargo PMU firmware version */
		p->cmd_rsp_sz = 1;
		break;

	default:
		p->cmd_unknown++;
		p->last_unknown_cmd = p->cmd;
		warn_latch(p, "Unknown PMU command");
		if (p->rsp_len > 0 && p->rsp_len <= PMU_RSP_BUF_SIZE) {
			memset(p->cmd_rsp, 0, (size_t)p->rsp_len);
			p->cmd_rsp_sz = (uint8_t)p->rsp_len;
		}
		break;
	}

	pmu_trace_record(p->cmd, p->cmd_buf, in_len, p->cmd_rsp, p->cmd_rsp_sz);
}

void PmuReset(PmuDevice *p, uint32_t (*now_mac)(void *opaque), void *now_opaque)
{
	if (!p)
		return;
	(void)pmu_trace_enabled();
	g_pmu_trace_n = 0;
	g_pmu_host_color_mod.store(255u, std::memory_order_relaxed);
	g_pmu_backlight_sleep_blackout.store(false, std::memory_order_relaxed);
	memset(p, 0, sizeof(*p));
	p->last_b = PMU_TACK | PMU_TREQ;
	p->tack_low = 0;
	p->cmd_state = PMU_STATE_IDLE;
	p->intmask = PMU_INT_ADB | PMU_INT_BATTERY | PMU_INT_ENVIRONMENT | PMU_INT_TICK;
	p->backlight_level = 100;
	p->backlight_on = 1;
	p->power_ctrl = PMU_POW_BACKLIGHT;
	p->last_ac_connected = 1;
	p->now_mac = now_mac;
	p->now_opaque = now_opaque;
}

void PmuBindADB(PmuDevice *p, PmuADBHandler fn, void *opaque)
{
	if (!p) return;
	p->adb_fn = fn;
	p->adb_opaque = opaque;
}

void PmuBindBatteryStore(PmuDevice *p, const HostBatteryStore *store)
{
	if (!p) return;
	p->battery_store = store;
	HostBatterySnapshot snap;
	read_battery_snapshot(p, &snap);
	p->last_battery_seq = snap.sequence;
	p->last_lid_closed = snap.lid_closed ? 1u : 0u;
	p->last_ac_connected = snap.ac_connected ? 1u : 0u;
}

void PmuBindSystemControl(PmuDevice *p, PmuSystemControlHandler fn, void *opaque)
{
	if (!p) return;
	p->system_control_fn = fn;
	p->system_control_opaque = opaque;
}

void PmuBindExtIrq(PmuDevice *p, PmuExtIrqFn fn, void *opaque)
{
	if (!p) return;
	p->extirq_fn = fn;
	p->extirq_opaque = opaque;
}

void PmuBindBacklight(PmuDevice *p, PmuBacklightFn fn, void *opaque)
{
	if (!p) return;
	p->backlight_fn = fn;
	p->backlight_opaque = opaque;
}

void PmuBindTimerDelivery(PmuDevice *p, PmuScheduleFn schedule, void *sched_opaque,
                          PmuLatchFn latch, void *via_opaque)
{
	if (!p) return;
	p->sr_schedule = schedule;
	p->sr_sched_opaque = sched_opaque;
	p->sr_latch = latch;
	p->sr_via_opaque = via_opaque;
}

void PmuBindIERReady(PmuDevice *p, PmuIERReadyFn ready)
{
	if (!p) return;
	p->sr_ier_ready = ready;
}

uint8_t PmuDeriveORB(const PmuDevice *p, uint8_t stored_orb)
{
	if (!p)
		return stored_orb;
	if (p->tack_low)
		return (uint8_t)(stored_orb & ~PMU_TACK);
	return (uint8_t)(stored_orb | PMU_TACK);
}

uint8_t PmuSettle(PmuDevice *p)
{
	if (!p || !p->sr_int_pending)
		return PMU_SEAM_NONE;
	p->sr_int_pending = 0;
	return PMU_SEAM_RAISE_SR_INT;
}

uint8_t PmuSRWritten(PmuDevice *p, uint8_t value)
{
	if (!p)
		return PMU_SEAM_NONE;
	p->sr = value;
	p->sr_writes++;
	return PMU_SEAM_CLEAR_SR_INT;
}

uint8_t PmuSRRead(PmuDevice *p, uint8_t *value)
{
	if (!p)
		return PMU_SEAM_NONE;
	p->sr_reads++;
	if (value)
		*value = p->sr;
	return PMU_SEAM_CLEAR_SR_INT;
}

void PmuSRShiftOutStarted(PmuDevice *p)
{
	(void)p;
}

void PmuACRWritten(PmuDevice *p, uint8_t acr)
{
	(void)p;
	(void)acr;
}

uint8_t PmuORBWritten(PmuDevice *p, uint8_t orb, uint8_t acr)
{
	if (!p)
		return PMU_SEAM_NONE;
	p->orb_writes++;

	const uint8_t effective = PmuDeriveORB(p, orb);
	if (effective == p->last_b)
		return PMU_SEAM_NONE;
	p->last_b = effective;

	switch (effective & (PMU_TREQ | PMU_TACK)) {
	case PMU_TREQ:
		/* Host raised TREQ high while TACK was low -> release TACK high. */
		p->tack_low = 0;
		p->last_b = (uint8_t)(effective | PMU_TACK);
		return PMU_SEAM_NONE;

	case PMU_TACK:
		/* Host pulled TREQ low while TACK was high -> valid byte transfer. */
		break;

	case (PMU_TREQ | PMU_TACK):
		/* Idle */
		return PMU_SEAM_NONE;

	default:
		/* TREQ and TACK both low: invalid edge, ignore safely. */
		return PMU_SEAM_NONE;
	}

	p->tack_low = 1;
	p->last_b = (uint8_t)(effective & ~PMU_TACK);

	switch (p->cmd_state) {
	case PMU_STATE_IDLE:
		if (!(acr & VIA_ACR_SR_OUT)) {
			warn_latch(p, "PMU command byte with ACR not in shift-out");
			break;
		}
		p->cmd = p->sr;
		{
			const PmuPacketShape shape = pmu_packet_shape(p->cmd);
			p->cmd_len = shape.args;
			p->rsp_len = shape.reply;
		}
		p->cmd_buf_pos = 0;
		p->cmd_rsp_pos = 0;
		p->cmd_rsp_sz = 0;
		p->cmd_state = PMU_STATE_CMD;
		arm_sr_int(p);
		break;

	case PMU_STATE_CMD:
		if (!(acr & VIA_ACR_SR_OUT)) {
			warn_latch(p, "PMU arg byte with ACR not in shift-out");
			break;
		}
		if (p->cmd_len == -1) {
			p->cmd_len = p->sr;
			if (p->cmd_len > PMU_CMD_BUF_SIZE)
				p->cmd_len = PMU_CMD_BUF_SIZE;
		} else if (p->cmd_buf_pos < PMU_CMD_BUF_SIZE) {
			p->cmd_buf[p->cmd_buf_pos++] = p->sr;
		}
		arm_sr_int(p);
		break;

	case PMU_STATE_RSP:
		if (acr & VIA_ACR_SR_OUT) {
			warn_latch(p, "PMU response byte with ACR in shift-out");
			break;
		}
		if (p->rsp_len == -1) {
			p->sr = p->cmd_rsp_sz;
			p->rsp_len = p->cmd_rsp_sz;
		} else if (p->cmd_rsp_pos < p->cmd_rsp_sz) {
			p->sr = p->cmd_rsp[p->cmd_rsp_pos++];
		} else {
			p->sr = 0;
		}
		arm_sr_int(p);
		break;
	}

	if (p->cmd_state == PMU_STATE_CMD && p->cmd_len == p->cmd_buf_pos) {
		pmu_dispatch_cmd(p);
		p->cmd_state = PMU_STATE_RSP;
	}
	if (p->cmd_state == PMU_STATE_RSP && p->rsp_len == p->cmd_rsp_pos)
		p->cmd_state = PMU_STATE_IDLE;

	return PMU_SEAM_NONE;
}

void PmuSyncADBFromHLE(PmuDevice *p, int enabled, uint16_t mask)
{
	if (!p) return;
	p->hle_adb_active = enabled ? 1u : 0u;
	if (enabled) {
		p->autopoll_mask = mask;
		p->autopoll_on = (mask != 0) ? 1u : 0u;
	} else {
		p->autopoll_on = 0;
	}
}

int PmuAutopollTickGated(PmuDevice *p, int retire_hold)
{
	if (!p || retire_hold)
		return retire_hold ? 1 : 0;
	if (!p->autopoll_on || !p->adb_fn || !p->autopoll_mask)
		return 0;
	if (p->cmd_state != PMU_STATE_IDLE || (p->intbits & PMU_INT_ADB))
		return 0;

	uint8_t reply[250];
	for (unsigned step = 0; step < 16u; ++step) {
		const uint8_t addr = (uint8_t)((p->autopoll_index + step) & 0x0Fu);
		if (!(p->autopoll_mask & (uint16_t)(1u << addr)))
			continue;
		p->autopoll_polls++;
		const uint8_t cmd = (uint8_t)((addr << 4) | 0x0Cu); /* Talk R0 */
		const int rlen = p->adb_fn(p->adb_opaque, cmd, NULL, 0,
		                           reply, (int)sizeof(reply));
		if (rlen > 0) {
			const int max_data = (int)(PMU_RSP_BUF_SIZE - 1);
			const int copy_len = (rlen > max_data) ? max_data : rlen;
			p->adb_reply[0] = cmd;
			memcpy(&p->adb_reply[1], reply, (size_t)copy_len);
			p->adb_reply_size = (uint8_t)(copy_len + 1);
			p->adb_reply_auto = 1u;
			p->autopoll_index = addr;
			p->autopoll_pkts++;
			p->intbits |= PMU_INT_ADB;
			pmu_update_extirq(p);
			return 0;
		}
	}
	p->autopoll_index = (uint8_t)((p->autopoll_index + 1u) & 0x0Fu);
	return 0;
}

void PmuAutopollTick(PmuDevice *p)
{
	(void)PmuAutopollTickGated(p, 0);
}

void PmuOneSecTick(PmuDevice *p)
{
	if (!p) return;
	p->tick_events++;
	p->intbits |= PMU_INT_TICK;
	pmu_update_extirq(p);
}

void PmuNotifyBatteryChange(PmuDevice *p, const HostBatterySnapshot &snap)
{
	if (!p) return;
	if (snap.sequence == p->last_battery_seq)
		return;
	p->last_battery_seq = snap.sequence;
	p->battery_events++;
	/* PMU-99's P99InterruptHandler routes PMU_INT_ENVIRONMENT (0x40) with
	 * env_byte to UpdatePowerSources(), which re-reads CheckACplug (0xDC)
	 * and smart-battery status (0x6F). */
	p->intbits |= PMU_INT_ENVIRONMENT;
	const uint8_t lid = snap.lid_closed ? 1u : 0u;
	if (lid != p->last_lid_closed) {
		p->last_lid_closed = lid;
		p->env_events++;
	}
	p->last_ac_connected = snap.ac_connected ? 1u : 0u;
	pmu_update_extirq(p);
}

void PmuResyncRTC(PmuDevice *p)
{
	if (!p) return;
	/* When host wakes from sleep, zero out drift delta so current_mac_time()
	 * tracks the fresh host wall clock immediately. */
	p->time_delta = 0;
	p->rtc_resyncs++;
}

const char *PmuTakePendingWarning(PmuDevice *p)
{
	if (!p) return NULL;
	const char *w = p->warn_what;
	p->warn_what = NULL;
	return w;
}

size_t PmuFormatStats(const PmuDevice *p, char *buf, size_t buflen)
{
	if (!p || !buf || !buflen)
		return 0;
	int n = snprintf(
	    buf, buflen,
	    "cmds=%llu adb=%llu batt=%llu smart_batt=%llu rtc_r=%llu rtc_w=%llu "
	    "pram_r=%llu pram_w=%llu int_ack=%llu unknown=%llu extirq=%llu/%llu "
	    "batt_ev=%llu tick_ev=%llu resync=%llu rst=%llu pwr=%llu",
	    (unsigned long long)p->commands,
	    (unsigned long long)p->cmd_adb,
	    (unsigned long long)p->cmd_battery,
	    (unsigned long long)p->cmd_smart_battery,
	    (unsigned long long)p->cmd_get_rtc,
	    (unsigned long long)p->cmd_set_rtc,
	    (unsigned long long)p->cmd_pram_read,
	    (unsigned long long)p->cmd_pram_write,
	    (unsigned long long)p->cmd_int_ack,
	    (unsigned long long)p->cmd_unknown,
	    (unsigned long long)p->extirq_raises,
	    (unsigned long long)p->extirq_lowers,
	    (unsigned long long)p->battery_events,
	    (unsigned long long)p->tick_events,
	    (unsigned long long)p->rtc_resyncs,
	    (unsigned long long)p->resets_latched,
	    (unsigned long long)p->powerdowns_latched);
	return (n > 0) ? (size_t)n : 0u;
}

void PmuRegisterDiagInstance(PmuDevice *p)
{
	g_pmu_diag_instance = p;
}

size_t PmuFormatStatsRegistered(char *buf, size_t buflen)
{
	return PmuFormatStats(g_pmu_diag_instance, buf, buflen);
}

void PmuDumpPacketTrace(FILE *f)
{
	if (!f || !pmu_trace_enabled() || g_pmu_trace_n == 0)
		return;
	fprintf(f, "[PMU-TRACE] %u packet(s):\n", g_pmu_trace_n);
	for (unsigned i = 0; i < g_pmu_trace_n; ++i) {
		const PmuTraceEntry &e = g_pmu_trace[i];
		fprintf(f, "  #%03u cmd=0x%02x in(%u):", i, e.cmd, e.in_len);
		for (unsigned j = 0; j < e.in_len && j < 16u; ++j)
			fprintf(f, " %02x", e.in_bytes[j]);
		fprintf(f, " -> out(%u):", e.out_len);
		for (unsigned j = 0; j < e.out_len && j < 16u; ++j)
			fprintf(f, " %02x", e.out_bytes[j]);
		fprintf(f, "\n");
	}
}

/*
 * Map Core99 PMU backlight writes (PMU_BACKLIGHT_BRIGHT 0x41 + PMU_POW_BACKLIGHT)
 * to an SDL texture color multiplier in [0..255].
 * Measured on PowerBook3,2 / Mac OS 9.2.2 BacklightDriver: scale is inverted
 * (0x0c = AC full brightness, 0x19 = unplugged battery dim, 0x7f = minimum).
 * Keep a visible 32/255 floor while enabled so accidental slider extremes stay legible.
 */
uint8_t PmuBacklightColorMod(uint8_t level, bool on, uint64_t updates)
{
	if (updates == 0u)
		return 255u;
	if (!on)
		return 0u;
	const uint8_t clamped = (level > 127u) ? 127u : level;
	if (clamped <= 12u)
		return 255u;
	const uint32_t num = (uint32_t)(clamped - 12u) * (255u - 32u) + 57u;
	return (uint8_t)(255u - (num / (127u - 12u)));
}

void PmuBacklightPublishHostMod(uint8_t mod)
{
	g_pmu_host_color_mod.store(mod, std::memory_order_relaxed);
}

void PmuBacklightSetSleepBlackout(bool sleeping)
{
	g_pmu_backlight_sleep_blackout.store(sleeping, std::memory_order_relaxed);
}

uint8_t PmuBacklightHostColorMod(void)
{
	if (g_pmu_backlight_sleep_blackout.load(std::memory_order_relaxed))
		return 0u;
	return g_pmu_host_color_mod.load(std::memory_order_relaxed);
}

static const uint32_t kPmuStateTag = 0x39554D50u; /* "PMU9" */
static const uint16_t kPmuStateVersion = 1u;

bool PmuDevice::SaveState(DeviceStateWriter &w) const
{
	/* Note: g_pmu_backlight_sleep_blackout and g_pmu_host_color_mod are
	 * host-only presentation state and intentionally excluded from canonical
	 * guest snapshot bytes; only guest brightness/power/battery/RTC/SR state
	 * is serialized here. */
	if (!w.BeginBlock(kPmuStateTag, kPmuStateVersion))
		return false;
	if (!w.WriteU8(this->sr) ||
	    !w.WriteU8(this->last_b) ||
	    !w.WriteU8(this->tack_low) ||
	    !w.WriteU8(this->sr_int_pending) ||
	    !w.WriteU8(this->cmd_state) ||
	    !w.WriteU8(this->cmd) ||
	    !w.WriteI32(this->cmd_len) ||
	    !w.WriteI32(this->rsp_len) ||
	    !w.WriteBytes(this->cmd_buf, sizeof(this->cmd_buf)) ||
	    !w.WriteI32(this->cmd_buf_pos) ||
	    !w.WriteBytes(this->cmd_rsp, sizeof(this->cmd_rsp)) ||
	    !w.WriteU8(this->cmd_rsp_sz) ||
	    !w.WriteU8(this->cmd_rsp_pos) ||
	    !w.WriteU8(this->intbits) ||
	    !w.WriteU8(this->intmask) ||
	    !w.WriteU8(this->extirq_asserted) ||
	    !w.WriteBytes(this->adb_reply, sizeof(this->adb_reply)) ||
	    !w.WriteU8(this->adb_reply_size) ||
	    !w.WriteU8(this->adb_reply_auto) ||
	    !w.WriteU8(this->autopoll_on) ||
	    !w.WriteU8(this->autopoll_index) ||
	    !w.WriteU16(this->autopoll_mask) ||
	    !w.WriteU8(this->hle_adb_active) ||
	    !w.WriteU32(this->time_delta) ||
	    !w.WriteBytes(this->pram, sizeof(this->pram)) ||
	    !w.WriteBytes(this->nvram, sizeof(this->nvram)) ||
	    !w.WriteU8(this->power_ctrl0) ||
	    !w.WriteU8(this->power_ctrl) ||
	    !w.WriteU8(this->vol_button) ||
	    !w.WriteU8(this->backlight_level) ||
	    !w.WriteU8(this->backlight_on) ||
	    !w.WriteU16(this->powerup_events) ||
	    !w.WriteU16(this->wakeup_events) ||
	    !w.WriteU64(this->last_battery_seq) ||
	    !w.WriteU8(this->last_lid_closed) ||
	    !w.WriteU8(this->last_ac_connected) ||
	    !w.WriteU32(this->wakeup_time) ||
	    !w.WriteU8(this->wakeup_enabled) ||
	    !w.WriteU8(this->warned) ||
	    !w.WriteU64(this->orb_writes) ||
	    !w.WriteU64(this->sr_reads) ||
	    !w.WriteU64(this->sr_writes) ||
	    !w.WriteU64(this->commands) ||
	    !w.WriteU64(this->cmd_adb) ||
	    !w.WriteU64(this->cmd_battery) ||
	    !w.WriteU64(this->cmd_smart_battery) ||
	    !w.WriteU64(this->cmd_get_rtc) ||
	    !w.WriteU64(this->cmd_set_rtc) ||
	    !w.WriteU64(this->cmd_pram_read) ||
	    !w.WriteU64(this->cmd_pram_write) ||
	    !w.WriteU64(this->cmd_int_ack) ||
	    !w.WriteU64(this->cmd_unknown) ||
	    !w.WriteU8(this->last_unknown_cmd) ||
	    !w.WriteU64(this->extirq_raises) ||
	    !w.WriteU64(this->extirq_lowers) ||
	    !w.WriteU64(this->autopoll_pkts) ||
	    !w.WriteU64(this->autopoll_polls) ||
	    !w.WriteU64(this->battery_events) ||
	    !w.WriteU64(this->env_events) ||
	    !w.WriteU64(this->tick_events) ||
	    !w.WriteU64(this->rtc_resyncs) ||
	    !w.WriteU64(this->resets_latched) ||
	    !w.WriteU64(this->powerdowns_latched) ||
	    !w.WriteU64(this->sr_timer_arms) ||
	    !w.WriteU64(this->sr_timer_fires) ||
	    !w.WriteU64(this->sr_timer_reschedules))
		return false;
	return w.EndBlock();
}

bool PmuDevice::LoadState(DeviceStateReader &r)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kPmuStateTag, kPmuStateVersion, &sub))
		return false;

	PmuDevice tmp;
	memset(&tmp, 0, sizeof(tmp));
	int32_t cmd_len_v = 0, rsp_len_v = 0, cmd_buf_pos_v = 0;

	if (!sub.ReadU8(&tmp.sr) ||
	    !sub.ReadU8(&tmp.last_b) ||
	    !sub.ReadU8(&tmp.tack_low) ||
	    !sub.ReadU8(&tmp.sr_int_pending) ||
	    !sub.ReadU8(&tmp.cmd_state) ||
	    !sub.ReadU8(&tmp.cmd) ||
	    !sub.ReadI32(&cmd_len_v) ||
	    !sub.ReadI32(&rsp_len_v) ||
	    !sub.ReadBytes(tmp.cmd_buf, sizeof(tmp.cmd_buf)) ||
	    !sub.ReadI32(&cmd_buf_pos_v) ||
	    !sub.ReadBytes(tmp.cmd_rsp, sizeof(tmp.cmd_rsp)) ||
	    !sub.ReadU8(&tmp.cmd_rsp_sz) ||
	    !sub.ReadU8(&tmp.cmd_rsp_pos) ||
	    !sub.ReadU8(&tmp.intbits) ||
	    !sub.ReadU8(&tmp.intmask) ||
	    !sub.ReadU8(&tmp.extirq_asserted) ||
	    !sub.ReadBytes(tmp.adb_reply, sizeof(tmp.adb_reply)) ||
	    !sub.ReadU8(&tmp.adb_reply_size) ||
	    !sub.ReadU8(&tmp.adb_reply_auto) ||
	    !sub.ReadU8(&tmp.autopoll_on) ||
	    !sub.ReadU8(&tmp.autopoll_index) ||
	    !sub.ReadU16(&tmp.autopoll_mask) ||
	    !sub.ReadU8(&tmp.hle_adb_active) ||
	    !sub.ReadU32(&tmp.time_delta) ||
	    !sub.ReadBytes(tmp.pram, sizeof(tmp.pram)) ||
	    !sub.ReadBytes(tmp.nvram, sizeof(tmp.nvram)) ||
	    !sub.ReadU8(&tmp.power_ctrl0) ||
	    !sub.ReadU8(&tmp.power_ctrl) ||
	    !sub.ReadU8(&tmp.vol_button) ||
	    !sub.ReadU8(&tmp.backlight_level) ||
	    !sub.ReadU8(&tmp.backlight_on) ||
	    !sub.ReadU16(&tmp.powerup_events) ||
	    !sub.ReadU16(&tmp.wakeup_events) ||
	    !sub.ReadU64(&tmp.last_battery_seq) ||
	    !sub.ReadU8(&tmp.last_lid_closed) ||
	    !sub.ReadU8(&tmp.last_ac_connected) ||
	    !sub.ReadU32(&tmp.wakeup_time) ||
	    !sub.ReadU8(&tmp.wakeup_enabled) ||
	    !sub.ReadU8(&tmp.warned) ||
	    !sub.ReadU64(&tmp.orb_writes) ||
	    !sub.ReadU64(&tmp.sr_reads) ||
	    !sub.ReadU64(&tmp.sr_writes) ||
	    !sub.ReadU64(&tmp.commands) ||
	    !sub.ReadU64(&tmp.cmd_adb) ||
	    !sub.ReadU64(&tmp.cmd_battery) ||
	    !sub.ReadU64(&tmp.cmd_smart_battery) ||
	    !sub.ReadU64(&tmp.cmd_get_rtc) ||
	    !sub.ReadU64(&tmp.cmd_set_rtc) ||
	    !sub.ReadU64(&tmp.cmd_pram_read) ||
	    !sub.ReadU64(&tmp.cmd_pram_write) ||
	    !sub.ReadU64(&tmp.cmd_int_ack) ||
	    !sub.ReadU64(&tmp.cmd_unknown) ||
	    !sub.ReadU8(&tmp.last_unknown_cmd) ||
	    !sub.ReadU64(&tmp.extirq_raises) ||
	    !sub.ReadU64(&tmp.extirq_lowers) ||
	    !sub.ReadU64(&tmp.autopoll_pkts) ||
	    !sub.ReadU64(&tmp.autopoll_polls) ||
	    !sub.ReadU64(&tmp.battery_events) ||
	    !sub.ReadU64(&tmp.env_events) ||
	    !sub.ReadU64(&tmp.tick_events) ||
	    !sub.ReadU64(&tmp.rtc_resyncs) ||
	    !sub.ReadU64(&tmp.resets_latched) ||
	    !sub.ReadU64(&tmp.powerdowns_latched) ||
	    !sub.ReadU64(&tmp.sr_timer_arms) ||
	    !sub.ReadU64(&tmp.sr_timer_fires) ||
	    !sub.ReadU64(&tmp.sr_timer_reschedules) ||
	    !sub.ExpectEOF())
		return false;

	if (tmp.cmd_state > PMU_STATE_RSP ||
	    cmd_len_v < -1 || cmd_len_v > PMU_CMD_BUF_SIZE ||
	    rsp_len_v < -1 || rsp_len_v > PMU_RSP_BUF_SIZE ||
	    cmd_buf_pos_v < 0 || cmd_buf_pos_v > PMU_CMD_BUF_SIZE ||
	    tmp.cmd_rsp_pos > tmp.cmd_rsp_sz ||
	    tmp.extirq_asserted > 1u)
		return false;

	tmp.cmd_len = cmd_len_v;
	tmp.rsp_len = rsp_len_v;
	tmp.cmd_buf_pos = cmd_buf_pos_v;

	/* Preserve all wired host services and callbacks across restore. */
	tmp.now_mac = this->now_mac;
	tmp.now_opaque = this->now_opaque;
	tmp.battery_store = this->battery_store;
	tmp.adb_fn = this->adb_fn;
	tmp.adb_opaque = this->adb_opaque;
	tmp.system_control_fn = this->system_control_fn;
	tmp.system_control_opaque = this->system_control_opaque;
	tmp.extirq_fn = this->extirq_fn;
	tmp.extirq_opaque = this->extirq_opaque;
	tmp.backlight_fn = this->backlight_fn;
	tmp.backlight_opaque = this->backlight_opaque;
	tmp.sr_schedule = this->sr_schedule;
	tmp.sr_sched_opaque = this->sr_sched_opaque;
	tmp.sr_latch = this->sr_latch;
	tmp.sr_via_opaque = this->sr_via_opaque;
	tmp.sr_ier_ready = this->sr_ier_ready;
	tmp.warn_what = NULL;

	*this = tmp;

	/* Single timer ownership: re-arm SR delivery timer if pending and bound. */
	if (this->sr_int_pending && this->sr_schedule) {
		this->sr_schedule(this->sr_sched_opaque, PMU_SR_DELAY_NS,
		                  pmu_sr_timer_fire, this);
	}
	return true;
}
