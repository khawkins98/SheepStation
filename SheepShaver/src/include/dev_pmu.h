/*
 *  dev_pmu.h - KeyLargo via-pmu (Apple PMU99 / Power Management Unit)
 *  protocol state machine + command dispatcher (Issue #10).
 *
 *  Pure module: NOT an MMIO device -- it sits behind VIA6522's shift-register
 *  and Port-B surface via narrow seam functions (VIABindPmu), plus an external
 *  interrupt output callback wired to KeyLargo extint-gpio1 (OpenPIC 0x2F).
 *
 *  PROVENANCE: the handshake and byte-transfer state machine is adapted from
 *  QEMU hw/misc/macio/pmu.c (MIT; notice in the top-level COPYRIGHT file).
 *  Command names follow QEMU's pmu.h (Paul Mackerras, Benjamin Herrenschmidt).
 *  Command lengths come from Apple's via-pmu driver in the v02.28 ROM. Linux
 *  drivers/macintosh/via-pmu.c was a reference for command meanings and
 *  smart-battery layouts; no Linux code or table is used.
 *
 *  VIA1 Port-B handshake lines (active-LOW):
 *    ORB bit 3 = PMU_TACK (0x08, PMU -> host, INPUT to host)
 *    ORB bit 4 = PMU_TREQ (0x10, host -> PMU, OUTPUT from host)
 *
 *  THREADING / FAULT-PATH CONTRACT (§2g):
 *    - All seam calls run under the VIA bus region lock; this module is
 *      lock-free and NEVER takes locks or calls malloc/stdio on any seam path.
 *    - Battery state is read from a lock-free HostBatteryStore snapshot;
 *      host IOKit / test-feed updates occur ONLY on safe host threads.
 */

#ifndef DEV_PMU_H
#define DEV_PMU_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "host_battery.h"

// VIA1 Port-B handshake bits (active-LOW)
#define PMU_TACK 0x08u   // ORB bit 3: PMU -> host (1 = idle, 0 = ack)
#define PMU_TREQ 0x10u   // ORB bit 4: host -> PMU (1 = idle, 0 = request)

// PMU command codes (Apple PMU / KeyLargo)
#define PMU_POWER_CTRL0         0x10u
#define PMU_POWER_CTRL          0x11u
#define PMU_POWER_READ0         0x18u
#define PMU_POWER_READ          0x19u
#define PMU_ADB_CMD             0x20u
#define PMU_ADB_POLL_OFF        0x21u
#define PMU_SET_RTC             0x30u
#define PMU_WRITE_PRAM          0x31u
#define PMU_WRITE_XPRAM         0x32u
#define PMU_WRITE_NVRAM         0x33u
#define PMU_READ_RTC            0x38u
#define PMU_READ_PRAM           0x39u
#define PMU_READ_XPRAM          0x3Au
#define PMU_READ_NVRAM          0x3Bu
#define PMU_SET_VOLBUTTON       0x40u
#define PMU_BACKLIGHT_BRIGHT    0x41u
#define PMU_GET_VOLBUTTON       0x48u
#define PMU_GET_BACKLIGHT       0x49u
#define PMU_PCEJECT             0x4Cu
#define PMU_BATTERY_STATE       0x6Bu
#define PMU_SMART_BATTERY_STATE 0x6Fu
#define PMU_SET_INTR_MASK       0x70u
#define PMU_INT_ACK             0x78u
#define PMU_CPU_SPEED           0x7Du
#define PMU_SHUTDOWN            0x7Eu
#define PMU_SLEEP               0x7Fu
#define PMU_SET_WAKEUP_TIME     0x80u
#define PMU_CLR_WAKEUP_TIME     0x82u
#define PMU_GET_WAKEUP_TIME     0x88u
#define PMU_WAKEUP_TIMER_CTRL   0x8Eu
#define PMU_POWER_EVENTS        0x8Fu
#define PMU_I2C_CMD             0x9Au
#define PMU_RESET               0xD0u
#define PMU_GET_BRIGHTBUTTON    0xD9u
#define PMU_GET_COVER           0xDCu
#define PMU_SYSTEM_READY        0xDFu
#define PMU_DOWNLOAD_STATUS     0xE2u
#define PMU_READ_PMU_RAM        0xE8u
#define PMU_GET_VERSION         0xEAu

// PMU_POWER_CTRL bits
#define PMU_POW_ON              0x80u
#define PMU_POW_BACKLIGHT       0x01u
#define PMU_POW_CHARGER         0x02u

// PMU interrupt / mask bits (PMU_INT_ACK / PMU_SET_INTR_MASK)
#define PMU_INT_PCEJECT         0x04u
#define PMU_INT_SNDBRT          0x08u
#define PMU_INT_ADB             0x10u
#define PMU_INT_BATTERY         0x20u
#define PMU_INT_ENVIRONMENT     0x40u
#define PMU_INT_TICK            0x80u

// Sub-bits inside PMU_INT_ACK reply byte 0 when PMU_INT_ADB is set
#define PMU_INT_ADB_AUTO        0x04u

// Environment byte bits (PMU_GET_COVER / PMU_INT_ENVIRONMENT)
#define PMU_ENV_LID_CLOSED      0x01u
#define PMU_ENV_AC_POWER        0x04u

// PMU_POWER_EVENTS subcommands
#define PMU_PWR_GET_POWERUP_EVENTS 0x00u
#define PMU_PWR_SET_POWERUP_EVENTS 0x01u
#define PMU_PWR_CLR_POWERUP_EVENTS 0x02u
#define PMU_PWR_GET_WAKEUP_EVENTS  0x03u
#define PMU_PWR_SET_WAKEUP_EVENTS  0x04u
#define PMU_PWR_CLR_WAKEUP_EVENTS  0x05u

// Seam return flags: VIA applies these to ifr_latched bit 2 (IFR_SR)
enum {
	PMU_SEAM_NONE         = 0,
	PMU_SEAM_CLEAR_SR_INT = 1,
	PMU_SEAM_RAISE_SR_INT = 2,
};

#define PMU_PRAM_SIZE     256
#define PMU_NVRAM_SIZE    256
#define PMU_CMD_BUF_SIZE  264
#define PMU_RSP_BUF_SIZE  264
#define PMU_SR_DELAY_NS   20000u

enum PmuCmdState {
	PMU_STATE_IDLE = 0,
	PMU_STATE_CMD  = 1,
	PMU_STATE_RSP  = 2,
};

typedef void (*PmuScheduleFn)(void *sched_opaque, uint64_t delay_ns,
                              void (*cb)(void *), void *cb_opaque);
typedef void (*PmuLatchFn)(void *via_opaque, uint8_t ifr_bits);
typedef int  (*PmuIERReadyFn)(void *via_opaque);
typedef void (*PmuExtIrqFn)(void *opaque, bool asserted);
typedef int  (*PmuADBHandler)(void *opaque, uint8_t cmd,
                              const uint8_t *listen_data, int listen_len,
                              uint8_t *reply, int reply_max);
typedef void (*PmuSystemControlHandler)(void *opaque, uint8_t command);
typedef void (*PmuBacklightFn)(void *opaque, uint8_t brightness, bool powered);

class DeviceStateWriter;
class DeviceStateReader;

struct PmuDevice {
	// --- Handshake / SR protocol state ---
	uint8_t  sr;
	uint8_t  last_b;
	uint8_t  tack_low;         // 1 => TACK low => ORB bit 3 reads 0
	uint8_t  sr_int_pending;   // consume-once raise latch
	uint8_t  cmd_state;        // PmuCmdState
	uint8_t  cmd;
	int      cmd_len;          // expected arg bytes (-1 = first arg is length)
	int      rsp_len;          // expected rsp bytes (-1 = first rsp byte is length)
	uint8_t  cmd_buf[PMU_CMD_BUF_SIZE];
	int      cmd_buf_pos;
	uint8_t  cmd_rsp[PMU_RSP_BUF_SIZE];
	uint8_t  cmd_rsp_sz;
	uint8_t  cmd_rsp_pos;

	// --- Interrupts & extint-gpio1 ---
	uint8_t  intbits;
	uint8_t  intmask;
	uint8_t  extirq_asserted;
	uint8_t  adb_reply[PMU_RSP_BUF_SIZE];
	uint8_t  adb_reply_size;
	uint8_t  adb_reply_auto;

	// --- ADB autopoll ---
	uint8_t  autopoll_on;
	uint8_t  autopoll_index;
	uint16_t autopoll_mask;
	uint8_t  hle_adb_active;

	// --- RTC / PRAM / power / backlight state ---
	uint32_t time_delta;
	uint8_t  pram[PMU_PRAM_SIZE];
	uint8_t  nvram[PMU_NVRAM_SIZE];
	uint8_t  power_ctrl0;
	uint8_t  power_ctrl;
	uint8_t  vol_button;
	uint8_t  backlight_level;
	uint8_t  backlight_on;
	uint16_t powerup_events;
	uint16_t wakeup_events;
	uint64_t last_battery_seq;
	uint8_t  last_lid_closed;
	uint8_t  last_ac_connected;

	// --- Injected services ---
	uint32_t (*now_mac)(void *opaque);
	void     *now_opaque;
	const HostBatteryStore *battery_store;
	PmuADBHandler adb_fn;
	void     *adb_opaque;
	PmuSystemControlHandler system_control_fn;
	void     *system_control_opaque;
	PmuExtIrqFn extirq_fn;
	void     *extirq_opaque;
	PmuBacklightFn backlight_fn;
	void     *backlight_opaque;

	// --- Timer-delayed SR interrupt seam ---
	PmuScheduleFn sr_schedule;
	void         *sr_sched_opaque;
	PmuLatchFn    sr_latch;
	void         *sr_via_opaque;
	PmuIERReadyFn sr_ier_ready;

	// --- Warning latch (§2g) ---
	uint8_t     warned;
	const char *warn_what;

	// --- Telemetry ---
	uint64_t orb_writes;
	uint64_t sr_reads;
	uint64_t sr_writes;
	uint64_t commands;
	uint64_t cmd_adb;
	uint64_t cmd_battery;
	uint64_t cmd_smart_battery;
	uint64_t cmd_get_rtc;
	uint64_t cmd_set_rtc;
	uint64_t cmd_pram_read;
	uint64_t cmd_pram_write;
	uint64_t cmd_int_ack;
	uint64_t cmd_unknown;
	uint8_t  last_unknown_cmd;
	uint64_t extirq_raises;
	uint64_t extirq_lowers;
	uint64_t autopoll_pkts;
	uint64_t autopoll_polls;
	uint64_t battery_events;
	uint64_t env_events;
	uint64_t tick_events;
	uint64_t rtc_resyncs;
	uint64_t resets_latched;
	uint64_t powerdowns_latched;
	uint64_t sr_timer_arms;
	uint64_t sr_timer_fires;
	uint64_t sr_timer_reschedules;
	uint32_t wakeup_time;
	uint8_t  wakeup_enabled;

	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r);
};

extern void PmuReset(PmuDevice *p,
                     uint32_t (*now_mac)(void *opaque), void *now_opaque);
extern uint32_t PmuCurrentMacTime(const PmuDevice *p);
extern void PmuBindADB(PmuDevice *p, PmuADBHandler fn, void *opaque);
extern void PmuBindBatteryStore(PmuDevice *p, const HostBatteryStore *store);
extern void PmuBindSystemControl(PmuDevice *p,
                                 PmuSystemControlHandler fn, void *opaque);
extern void PmuBindExtIrq(PmuDevice *p, PmuExtIrqFn fn, void *opaque);
extern void PmuBindBacklight(PmuDevice *p, PmuBacklightFn fn, void *opaque);
extern uint8_t PmuBacklightColorMod(uint8_t level, bool on, uint64_t updates);
extern void PmuBacklightPublishHostMod(uint8_t mod);
extern void PmuBacklightSetSleepBlackout(bool sleeping);
extern uint8_t PmuBacklightHostColorMod(void);
extern void PmuBindTimerDelivery(PmuDevice *p,
                                 PmuScheduleFn schedule, void *sched_opaque,
                                 PmuLatchFn latch, void *via_opaque);
extern void PmuBindIERReady(PmuDevice *p, PmuIERReadyFn ready);

/* VIA seam entry points (run under the VIA bus region lock). */
extern uint8_t PmuORBWritten(PmuDevice *p, uint8_t orb, uint8_t acr);
extern uint8_t PmuSRWritten(PmuDevice *p, uint8_t value);
extern uint8_t PmuSRRead(PmuDevice *p, uint8_t *value);
extern uint8_t PmuDeriveORB(const PmuDevice *p, uint8_t stored_orb);
extern uint8_t PmuSettle(PmuDevice *p);
extern void    PmuSRShiftOutStarted(PmuDevice *p);
extern void    PmuACRWritten(PmuDevice *p, uint8_t acr);

/* Host-driven periodic ticks (run under the VIA bus region lock). */
extern void PmuSyncADBFromHLE(PmuDevice *p, int enabled, uint16_t mask);
extern int  PmuAutopollTickGated(PmuDevice *p, int retire_hold);
extern void PmuAutopollTick(PmuDevice *p);
extern void PmuOneSecTick(PmuDevice *p);
extern void PmuNotifyBatteryChange(PmuDevice *p, const HostBatterySnapshot &snap);
extern void PmuResyncRTC(PmuDevice *p);

/* Safe-thread diagnostics. */
extern const char *PmuTakePendingWarning(PmuDevice *p);
extern size_t PmuFormatStats(const PmuDevice *p, char *buf, size_t buflen);
extern void PmuRegisterDiagInstance(PmuDevice *p);
extern size_t PmuFormatStatsRegistered(char *buf, size_t buflen);
extern void PmuDumpPacketTrace(FILE *f);

#endif /* DEV_PMU_H */
