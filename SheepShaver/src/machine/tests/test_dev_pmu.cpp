/*
 *  test_dev_pmu.cpp - standalone unit test for dev_pmu + dev_keylargo_gpio
 */

#include "dev_pmu.h"
#include "dev_keylargo_gpio.h"

#include <cstdio>
#include <cstring>

static int failures = 0;

#define CHECK(cond) do { \
	if (cond) { printf("PASS: %s\n", #cond); } \
	else      { printf("FAIL: %s (line %d)\n", #cond, __LINE__); failures++; } \
} while (0)

struct FakeTime {
	uint32_t mac_sec;
};

static uint32_t fake_now_mac(void *opaque)
{
	return static_cast<FakeTime *>(opaque)->mac_sec;
}

struct FakeADB {
	int next_len;
	uint8_t next_reply[16];
	uint8_t last_cmd;
	uint8_t poll_reply[16];
	int poll_len;
};

static int fake_adb_handler(void *opaque, uint8_t cmd,
                            const uint8_t *listen_data, int listen_len,
                            uint8_t *reply, int reply_max)
{
	(void)listen_data;
	(void)listen_len;
	FakeADB *a = static_cast<FakeADB *>(opaque);
	a->last_cmd = cmd;
	if ((cmd & 0x0fu) == 0x0cu && listen_len == 0 && a->poll_len > 0) {
		int n = a->poll_len < reply_max ? a->poll_len : reply_max;
		memcpy(reply, a->poll_reply, (size_t)n);
		a->poll_len = 0;
		return n;
	}
	if (a->next_len < 0)
		return -1;
	int n = a->next_len < reply_max ? a->next_len : reply_max;
	if (n > 0)
		memcpy(reply, a->next_reply, (size_t)n);
	return n;
}

struct FakeSysCtrl {
	int count;
	uint8_t last_cmd;
};

static void fake_sysctrl(void *opaque, uint8_t cmd)
{
	FakeSysCtrl *s = static_cast<FakeSysCtrl *>(opaque);
	s->count++;
	s->last_cmd = cmd;
}

struct FakeTimer {
	int armed;
	void (*cb)(void *);
	void *cb_opaque;
	uint8_t latched_bits;
	int ier_ready;
};

static void fake_schedule(void *opaque, uint64_t delay_ns,
                          void (*cb)(void *), void *cb_opaque)
{
	(void)delay_ns;
	FakeTimer *t = static_cast<FakeTimer *>(opaque);
	t->armed++;
	t->cb = cb;
	t->cb_opaque = cb_opaque;
}

static void fake_latch(void *opaque, uint8_t bits)
{
	FakeTimer *t = static_cast<FakeTimer *>(opaque);
	t->latched_bits |= bits;
}

static int fake_ier_ready(void *opaque)
{
	return static_cast<FakeTimer *>(opaque)->ier_ready;
}

struct FakeBacklight {
	int calls;
	uint8_t level;
	bool on;
};

static void fake_backlight(void *opaque, uint8_t level, bool on)
{
	FakeBacklight *b = static_cast<FakeBacklight *>(opaque);
	b->calls++;
	b->level = level;
	b->on = on;
}

static void gpio_extint_cb(void *opaque, bool asserted)
{
	KeyLargoGPIOSetExtInt1(static_cast<KeyLargoGPIO *>(opaque), asserted);
}

struct FakePIC {
	int raises;
	int lowers;
	bool level;
};

static void pic_irq_cb(void *opaque, bool asserted)
{
	FakePIC *p = static_cast<FakePIC *>(opaque);
	p->level = asserted;
	if (asserted) p->raises++;
	else p->lowers++;
}

/* Helper: drive a full PMU command transaction using VIA SR + ORB.4/ORB.3. */
static void pmu_xfer(PmuDevice *p, uint8_t cmd,
                     const uint8_t *args, int arg_len, bool len_prefixed_in,
                     uint8_t *out, int *out_len, bool len_prefixed_out)
{
	uint8_t dummy = 0;
	/* Send command byte (ACR.4 = 1) */
	CHECK(PmuSRWritten(p, cmd) == PMU_SEAM_CLEAR_SR_INT);
	CHECK(PmuORBWritten(p, 0x00u, 0x10u) == PMU_SEAM_NONE);
	CHECK((PmuDeriveORB(p, 0x00u) & PMU_TACK) == 0u);
	CHECK(PmuSettle(p) == PMU_SEAM_RAISE_SR_INT);
	PmuORBWritten(p, PMU_TREQ, 0x10u);
	CHECK((PmuDeriveORB(p, PMU_TREQ) & PMU_TACK) == PMU_TACK);

	if (len_prefixed_in) {
		PmuSRWritten(p, (uint8_t)arg_len);
		PmuORBWritten(p, 0x00u, 0x10u);
		CHECK(PmuSettle(p) == PMU_SEAM_RAISE_SR_INT);
		PmuORBWritten(p, PMU_TREQ, 0x10u);
	}
	for (int i = 0; i < arg_len; ++i) {
		PmuSRWritten(p, args[i]);
		PmuORBWritten(p, 0x00u, 0x10u);
		CHECK(PmuSettle(p) == PMU_SEAM_RAISE_SR_INT);
		PmuORBWritten(p, PMU_TREQ, 0x10u);
	}

	int n_read = *out_len;
	if (len_prefixed_out) {
		PmuORBWritten(p, 0x00u, 0x00u);
		CHECK(PmuSettle(p) == PMU_SEAM_RAISE_SR_INT);
		uint8_t sz = 0;
		CHECK(PmuSRRead(p, &sz) == PMU_SEAM_CLEAR_SR_INT);
		PmuORBWritten(p, PMU_TREQ, 0x00u);
		n_read = sz;
		*out_len = sz;
	}
	for (int i = 0; i < n_read; ++i) {
		PmuORBWritten(p, 0x00u, 0x00u);
		CHECK(PmuSettle(p) == PMU_SEAM_RAISE_SR_INT);
		CHECK(PmuSRRead(p, &out[i]) == PMU_SEAM_CLEAR_SR_INT);
		PmuORBWritten(p, PMU_TREQ, 0x00u);
	}
	(void)dummy;
}

int main()
{
	PmuDevice p;
	FakeTime ft = { 3000000000u };
	HostBatteryStore batt;
	FakeADB adb;
	memset(&adb, 0, sizeof(adb));
	FakeSysCtrl sys = { 0, 0 };
	FakeBacklight bl = { 0, 0, false };
	KeyLargoGPIO gpio;
	FakePIC pic = { 0, 0, false };

	KeyLargoGPIOReset(&gpio, KEYLARGO_GPIO_BASE);
	KeyLargoGPIOBindIRQOutput(&gpio, pic_irq_cb, &pic);
	CHECK((KeyLargoGPIORead(&gpio, KEYLARGO_GPIO_BASE + 9u, 1) & KEYLARGO_GPIO_IN_DATA) != 0);

	PmuReset(&p, fake_now_mac, &ft);
	PmuBindBatteryStore(&p, &batt);
	PmuBindADB(&p, fake_adb_handler, &adb);
	PmuBindSystemControl(&p, fake_sysctrl, &sys);
	PmuBindExtIrq(&p, gpio_extint_cb, &gpio);
	PmuBindBacklight(&p, fake_backlight, &bl);

	/* 1. Version & Download status */
	uint8_t rsp[32];
	int rlen = 1;
	pmu_xfer(&p, PMU_GET_VERSION, NULL, 0, false, rsp, &rlen, false);
	CHECK(rsp[0] == 0x0Cu);

	rlen = 1;
	pmu_xfer(&p, PMU_DOWNLOAD_STATUS, NULL, 0, false, rsp, &rlen, false);
	CHECK(rsp[0] == 0x62u);

	/* 2. Smart Battery State: unavailable -> charging -> discharging */
	uint8_t bay1 = 1u;
	rlen = 0;
	pmu_xfer(&p, PMU_SMART_BATTERY_STATE, &bay1, 1, true, rsp, &rlen, true);
	CHECK(rlen == 10 && rsp[0] == 0x05u && rsp[1] == 0x01u &&
	      rsp[2] == 0 && rsp[3] == 0 && rsp[4] == 0 && rsp[5] == 0);

	HostBatterySnapshot s;
	CHECK(HostBatteryParseKeyValueText(
	    "available=1,present=1,ac=1,charging=1,percent=65,time_min=45", &s));
	CHECK(batt.Publish(s));
	rlen = 0;
	pmu_xfer(&p, PMU_SMART_BATTERY_STATE, &bay1, 1, true, rsp, &rlen, true);
	CHECK(rlen == 10 && rsp[0] == 0x05u && rsp[1] == 0x07u);
	int16_t ma = (int16_t)((rsp[6] << 8) | rsp[7]);
	CHECK(ma > 0);

	CHECK(HostBatteryParseKeyValueText(
	    "available=1,present=1,ac=0,charging=0,percent=42,time_min=95", &s));
	CHECK(batt.Publish(s));
	rlen = 0;
	pmu_xfer(&p, PMU_SMART_BATTERY_STATE, &bay1, 1, true, rsp, &rlen, true);
	CHECK(rlen == 10 && rsp[0] == 0x05u && rsp[1] == 0x04u);
	ma = (int16_t)((rsp[6] << 8) | rsp[7]);
	CHECK(ma < 0);

	/* Bay 2 is always absent */
	uint8_t bay2 = 2u;
	rlen = 0;
	pmu_xfer(&p, PMU_SMART_BATTERY_STATE, &bay2, 1, true, rsp, &rlen, true);
	CHECK(rlen == 10 && rsp[0] == 0x05u && (rsp[1] & 0x04u) == 0u);

	/* Legacy 8-byte battery state */
	rlen = 8;
	pmu_xfer(&p, PMU_BATTERY_STATE, NULL, 0, false, rsp, &rlen, false);
	CHECK((rsp[0] & 0x05u) == 0x04u);

	/* 3. Battery change notification + lid cover + AC bit + sequential INT_ACK */
	uint8_t mask = PMU_INT_ADB | PMU_INT_BATTERY | PMU_INT_ENVIRONMENT | PMU_INT_TICK;
	rlen = 0;
	pmu_xfer(&p, PMU_SET_INTR_MASK, &mask, 1, false, rsp, &rlen, false);

	/* AC connected updates PMU_GET_COVER (0xDC) with PMU_ENV_AC_POWER */
	CHECK(HostBatteryParseKeyValueText(
	    "available=1,present=1,ac=1,charging=1,percent=80,lid_closed=0", &s));
	CHECK(batt.Publish(s));
	batt.Read(&s);
	rlen = 1;
	pmu_xfer(&p, PMU_GET_COVER, NULL, 0, false, rsp, &rlen, false);
	CHECK(rsp[0] == PMU_ENV_AC_POWER);
	PmuNotifyBatteryChange(&p, s);
	PmuOneSecTick(&p); /* Queue a concurrent tick to verify single-bit ACK ordering */
	CHECK(pic.level == true);
	CHECK((KeyLargoGPIORead(&gpio, KEYLARGO_GPIO_BASE + 9u, 1) & KEYLARGO_GPIO_IN_DATA) == 0);

	rlen = 0;
	pmu_xfer(&p, PMU_INT_ACK, NULL, 0, false, rsp, &rlen, true);
	CHECK(rlen == 2 && rsp[0] == PMU_INT_ENVIRONMENT && rsp[1] == PMU_ENV_AC_POWER);
	/* PMU_INT_TICK must still keep extirq asserted until a second PMU_INT_ACK */
	CHECK(pic.level == true);
	rlen = 0;
	pmu_xfer(&p, PMU_INT_ACK, NULL, 0, false, rsp, &rlen, true);
	CHECK(rlen == 1 && rsp[0] == PMU_INT_TICK);
	CHECK(pic.level == false);

	/* Lid closed off AC */
	CHECK(HostBatteryParseKeyValueText(
	    "available=1,present=1,ac=0,charging=0,percent=10,lid_closed=1", &s));
	CHECK(batt.Publish(s));
	batt.Read(&s);
	PmuNotifyBatteryChange(&p, s);
	CHECK(pic.level == true);
	CHECK((KeyLargoGPIORead(&gpio, KEYLARGO_GPIO_BASE + 9u, 1) & KEYLARGO_GPIO_IN_DATA) == 0);

	rlen = 0;
	pmu_xfer(&p, PMU_INT_ACK, NULL, 0, false, rsp, &rlen, true);
	CHECK(rlen == 2 && rsp[0] == PMU_INT_ENVIRONMENT && rsp[1] == PMU_ENV_LID_CLOSED);
	CHECK(pic.level == false);
	CHECK((KeyLargoGPIORead(&gpio, KEYLARGO_GPIO_BASE + 9u, 1) & KEYLARGO_GPIO_IN_DATA) != 0);

	rlen = 1;
	pmu_xfer(&p, PMU_GET_COVER, NULL, 0, false, rsp, &rlen, false);
	CHECK(rsp[0] == PMU_ENV_LID_CLOSED);

	/* 4. RTC read/set + PmuResyncRTC */
	uint8_t new_rtc[4] = { 0xB3, 0x00, 0x00, 0x64 }; /* 3003121764 */
	rlen = 0;
	pmu_xfer(&p, PMU_SET_RTC, new_rtc, 4, false, rsp, &rlen, false);
	rlen = 4;
	pmu_xfer(&p, PMU_READ_RTC, NULL, 0, false, rsp, &rlen, false);
	CHECK(rsp[0] == 0xB3 && rsp[3] == 0x64);
	PmuResyncRTC(&p);
	rlen = 4;
	pmu_xfer(&p, PMU_READ_RTC, NULL, 0, false, rsp, &rlen, false);
	uint32_t read_t = ((uint32_t)rsp[0] << 24) | ((uint32_t)rsp[1] << 16) |
	                  ((uint32_t)rsp[2] << 8) | rsp[3];
	CHECK(read_t == ft.mac_sec);

	/* 5. XPRAM write/read */
	uint8_t xpw[5] = { 0x10u, 3u, 0xAAu, 0xBBu, 0xCCu };
	rlen = 0;
	pmu_xfer(&p, PMU_WRITE_XPRAM, xpw, 5, true, rsp, &rlen, false);
	uint8_t xpr[2] = { 0x10u, 3u };
	rlen = 0;
	pmu_xfer(&p, PMU_READ_XPRAM, xpr, 2, false, rsp, &rlen, true);
	CHECK(rlen == 3 && rsp[0] == 0xAAu && rsp[1] == 0xBBu && rsp[2] == 0xCCu);

	/* 6. Solicited ADB + autopoll ADB */
	adb.next_len = 2;
	adb.next_reply[0] = 0x62u;
	adb.next_reply[1] = 0x02u;
	uint8_t adb_pkt[3] = { 0x2Cu, 0x00u, 0x00u };
	rlen = 0;
	pmu_xfer(&p, PMU_ADB_CMD, adb_pkt, 3, true, rsp, &rlen, false);
	CHECK(pic.level == true);
	rlen = 0;
	pmu_xfer(&p, PMU_INT_ACK, NULL, 0, false, rsp, &rlen, true);
	CHECK(rlen == 5 && rsp[0] == PMU_INT_ADB && rsp[1] == 0x01u &&
	      rsp[2] == 2u && rsp[3] == 0x62u && rsp[4] == 0x02u);
	CHECK(pic.level == false);

	/* Enable autopoll for addr 2 & 3 */
	uint8_t ap_pkt[4] = { 0x00u, 0x86u, 0x00u, 0x0Cu };
	rlen = 0;
	pmu_xfer(&p, PMU_ADB_CMD, ap_pkt, 4, true, rsp, &rlen, false);
	adb.poll_len = 2;
	adb.poll_reply[0] = 0x11u;
	adb.poll_reply[1] = 0xFFu;
	PmuAutopollTick(&p);
	CHECK(pic.level == true);
	rlen = 0;
	pmu_xfer(&p, PMU_INT_ACK, NULL, 0, false, rsp, &rlen, true);
	CHECK(rlen == 4 && rsp[0] == (PMU_INT_ADB | PMU_INT_ADB_AUTO) &&
	      rsp[1] == 0x2Cu && rsp[2] == 0x11u && rsp[3] == 0xFFu);

	/* 7. Backlight brightness & power */
	uint8_t br = 64u;
	rlen = 0;
	pmu_xfer(&p, PMU_BACKLIGHT_BRIGHT, &br, 1, false, rsp, &rlen, false);
	CHECK(bl.calls == 1 && bl.level == 64u && bl.on == true);
	rlen = 1;
	pmu_xfer(&p, PMU_GET_BACKLIGHT, NULL, 0, false, rsp, &rlen, false);
	CHECK(rsp[0] == 64u);
	uint8_t pwr_off = PMU_POW_BACKLIGHT;
	rlen = 0;
	pmu_xfer(&p, PMU_POWER_CTRL, &pwr_off, 1, false, rsp, &rlen, false);
	CHECK(bl.calls == 2 && bl.on == false);

	/* 8. Shutdown MATT + Reset */
	uint8_t bad_matt[4] = { 'B', 'A', 'D', '!' };
	rlen = 1;
	pmu_xfer(&p, PMU_SHUTDOWN, bad_matt, 4, false, rsp, &rlen, false);
	CHECK(sys.count == 0);
	uint8_t matt[4] = { 'M', 'A', 'T', 'T' };
	rlen = 1;
	pmu_xfer(&p, PMU_SHUTDOWN, matt, 4, false, rsp, &rlen, false);
	CHECK(sys.count == 1 && sys.last_cmd == PMU_SHUTDOWN);

	rlen = 0;
	pmu_xfer(&p, PMU_RESET, NULL, 0, false, rsp, &rlen, false);
	CHECK(sys.count == 2 && sys.last_cmd == PMU_RESET);

	/* 9. Wakeup timer commands (0x80 / 0x82 / 0x88 / 0x8E) */
	uint8_t wt[4] = { 0xE7u, 0x40u, 0x05u, 0x79u };
	rlen = 0;
	pmu_xfer(&p, PMU_SET_WAKEUP_TIME, wt, 4, false, rsp, &rlen, false);
	rlen = 5;
	pmu_xfer(&p, PMU_GET_WAKEUP_TIME, NULL, 0, false, rsp, &rlen, false);
	CHECK(rsp[0] == 1u && rsp[1] == 0xE7u && rsp[2] == 0x40u && rsp[3] == 0x05u && rsp[4] == 0x79u);
	rlen = 0;
	pmu_xfer(&p, PMU_CLR_WAKEUP_TIME, NULL, 0, false, rsp, &rlen, false);
	rlen = 5;
	pmu_xfer(&p, PMU_GET_WAKEUP_TIME, NULL, 0, false, rsp, &rlen, false);
	CHECK(rsp[0] == 0u);
	uint8_t wctrl[5] = { 0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu };
	rlen = 0;
	pmu_xfer(&p, PMU_WAKEUP_TIMER_CTRL, wctrl, 5, true, rsp, &rlen, true);
	CHECK(rlen == 0 && p.cmd_unknown == 0u);

	/* 9b. Red-team regressions: intmask/ADB-auto isolation, INT32_MIN/INT16_MIN, PCEJECT */
	uint8_t ej = 0x01u;
	rlen = 0;
	pmu_xfer(&p, PMU_PCEJECT, &ej, 1, false, rsp, &rlen, false);
	CHECK(p.cmd_unknown == 0u);

	/* Auto-poll reply sets PMU_INT_ADB_AUTO in ACK reply, not PMU_INT_PCEJECT in intbits */
	uint8_t pce_only = PMU_INT_PCEJECT;
	rlen = 0;
	pmu_xfer(&p, PMU_SET_INTR_MASK, &pce_only, 1, false, rsp, &rlen, false);
	adb.poll_len = 2;
	adb.poll_reply[0] = 0x22u;
	adb.poll_reply[1] = 0x33u;
	PmuAutopollTick(&p);
	CHECK(pic.level == false); /* ADB masked; must not trigger PMU_INT_PCEJECT */

	/* Masked high-priority intbits must not preempt unmasked lower-priority tick */
	PmuOneSecTick(&p);
	uint8_t tick_mask = PMU_INT_TICK;
	rlen = 0;
	pmu_xfer(&p, PMU_SET_INTR_MASK, &tick_mask, 1, false, rsp, &rlen, false);
	CHECK(pic.level == true);
	rlen = 0;
	pmu_xfer(&p, PMU_INT_ACK, NULL, 0, false, rsp, &rlen, true);
	CHECK(rlen == 1 && rsp[0] == PMU_INT_TICK);
	/* Unmask ADB -> pending autopoll reply still delivers with PMU_INT_ADB_AUTO */
	rlen = 0;
	pmu_xfer(&p, PMU_SET_INTR_MASK, &mask, 1, false, rsp, &rlen, false);
	CHECK(pic.level == true);
	rlen = 0;
	pmu_xfer(&p, PMU_INT_ACK, NULL, 0, false, rsp, &rlen, true);
	CHECK(rlen == 4 && rsp[0] == (PMU_INT_ADB | PMU_INT_ADB_AUTO));

	/* Signed current clamps: smart battery [-32767, 32767], legacy extreme negative safe
	 * (note: INT32_MIN itself is reserved as kUnsetCurrentMa sentinel in HostBatteryNormalizeSnapshot). */
	HostBatterySnapshot ext_s;
	HostBatteryInitUnavailable(&ext_s);
	ext_s.telemetry_available = true;
	ext_s.battery_present = true;
	ext_s.ac_connected = false;
	ext_s.charge_percent = 50;
	ext_s.current_ma = -2147483647;
	CHECK(batt.Publish(ext_s));
	rlen = 0;
	pmu_xfer(&p, PMU_SMART_BATTERY_STATE, &bay1, 1, true, rsp, &rlen, true);
	CHECK(rlen == 10 && (int16_t)((rsp[6] << 8) | rsp[7]) == -32767);
	rlen = 8;
	pmu_xfer(&p, PMU_BATTERY_STATE, NULL, 0, false, rsp, &rlen, false);
	CHECK(rsp[5] == 255u);

	/* 10. Timer delivery seam + IER.SR reschedule */
	FakeTimer tm = { 0, NULL, NULL, 0, 0 };
	PmuBindTimerDelivery(&p, fake_schedule, &tm, fake_latch, &tm);
	PmuBindIERReady(&p, fake_ier_ready);
	PmuSRWritten(&p, PMU_GET_VERSION);
	PmuORBWritten(&p, 0x00u, 0x10u);
	CHECK(tm.armed == 1 && tm.cb != NULL);
	if (tm.cb) tm.cb(tm.cb_opaque);
	CHECK(tm.latched_bits == 0u && tm.armed == 2); /* rescheduled while IER.SR == 0 */
	tm.ier_ready = 1;
	if (tm.cb) tm.cb(tm.cb_opaque);
	CHECK(tm.latched_bits == 0x04u);

	/* 11. Backlight dimming color-mod mapping and host atomic reset */
	CHECK(PmuBacklightColorMod(127u, false, 0u) == 255u); /* before first guest write */
	CHECK(PmuBacklightColorMod(12u, false, 1u) == 0u);    /* backlight off */
	CHECK(PmuBacklightColorMod(0u, true, 1u) == 255u);
	CHECK(PmuBacklightColorMod(12u, true, 1u) == 255u);   /* AC max brightness (0x0c) */
	CHECK(PmuBacklightColorMod(25u, true, 2u) == 230u);   /* unplugged dim (0x19) */
	CHECK(PmuBacklightColorMod(70u, true, 3u) == 143u);   /* midpoint */
	CHECK(PmuBacklightColorMod(127u, true, 4u) == 32u);   /* minimum visible floor */
	CHECK(PmuBacklightColorMod(200u, true, 5u) == 32u);   /* clamped > 127 */
	CHECK(PmuBacklightColorMod(25u, true, 2u) > PmuBacklightColorMod(70u, true, 3u));
	PmuBacklightPublishHostMod(PmuBacklightColorMod(25u, true, 2u));
	CHECK(PmuBacklightHostColorMod() == 230u);
	/* Orthogonal sleep blackout masks any brightness without clobbering the underlying mod */
	PmuBacklightSetSleepBlackout(true);
	CHECK(PmuBacklightHostColorMod() == 0u);
	PmuBacklightPublishHostMod(180u);
	CHECK(PmuBacklightHostColorMod() == 0u);
	PmuBacklightSetSleepBlackout(false);
	CHECK(PmuBacklightHostColorMod() == 180u);
	PmuBacklightSetSleepBlackout(true);
	PmuReset(&p, fake_now_mac, NULL);
	CHECK(PmuBacklightHostColorMod() == 255u);

	/* Packet lengths: a wrong one leaves the state machine waiting and the guest hangs.
	 * Lengths are Apple's v02.28 via-pmu driver values; -1 means a count byte leads. */
	{
		static const struct { uint8_t cmd; int args; int reply; } kShapes[] = {
			{ PMU_POWER_CTRL, 1, 0 },      { PMU_POWER_READ, 0, 1 },
			{ PMU_ADB_CMD, -1, 0 },        { PMU_SET_RTC, 4, 0 },
			{ PMU_READ_RTC, 0, 4 },        { PMU_READ_PRAM, 0, 20 },
			{ PMU_WRITE_PRAM, 20, 0 },     { PMU_READ_XPRAM, 2, -1 },
			{ PMU_READ_NVRAM, 2, 1 },      { PMU_BATTERY_STATE, 0, 8 },
			{ PMU_SMART_BATTERY_STATE, -1, -1 }, { PMU_INT_ACK, 0, -1 },
			{ PMU_SHUTDOWN, 4, 1 },        { PMU_SLEEP, 4, 1 },
			{ PMU_GET_WAKEUP_TIME, 0, 5 }, { PMU_DOWNLOAD_STATUS, 0, 1 },
			/* Not acted on, but still on the wire. */
			{ 0x07u, -1, 0 }, { 0x08u, -1, -1 }, { 0x29u, -1, -1 }, { 0x2Fu, -1, -1 },
			{ 0x3Fu, 4, -1 }, { 0xE5u, -1, 0 },  { 0xE6u, 4, 0 },
		};
		for (const auto &s : kShapes) {
			PmuReset(&p, fake_now_mac, &ft);
			PmuSRWritten(&p, s.cmd);
			PmuORBWritten(&p, 0x00u, 0x10u);
			if (p.cmd_len != s.args || p.rsp_len != s.reply)
				printf("  command 0x%02x: args=%d reply=%d\n", s.cmd, p.cmd_len, p.rsp_len);
			CHECK(p.cmd_len == s.args && p.rsp_len == s.reply);
		}
	}

	/* Every command, sent with the lengths the model asks for, ends back at idle. */
	for (int cmd = 0; cmd < 256; ++cmd) {
		PmuReset(&p, fake_now_mac, &ft);
		PmuSRWritten(&p, (uint8_t)cmd);
		PmuORBWritten(&p, 0x00u, 0x10u);
		const int args = p.cmd_len;
		const int reply = p.rsp_len;
		PmuReset(&p, fake_now_mac, &ft);
		const uint8_t zeros[32] = { 0 };
		uint8_t out[256];
		int out_len = reply < 0 ? 0 : reply;
		pmu_xfer(&p, (uint8_t)cmd, zeros, args < 0 ? 2 : args, args < 0,
		         out, &out_len, reply < 0);
		if (p.cmd_state != PMU_STATE_IDLE)
			printf("  command 0x%02x did not finish\n", cmd);
		CHECK(p.cmd_state == PMU_STATE_IDLE);
	}

	/* Core99 CPU / timebase / interrupt GPIO offsets + multi-byte BE reads/writes. */
	KeyLargoGPIOReset(&gpio, KEYLARGO_GPIO_BASE);
	gpio.levels[0] = 0x12u; gpio.levels[1] = 0x34u;
	gpio.levels[2] = 0x56u; gpio.levels[3] = 0x78u;
	CHECK(KeyLargoGPIORead(&gpio, KEYLARGO_GPIO_BASE, 4) == 0x12345678u);
	KeyLargoGPIOWrite(&gpio, KEYLARGO_GPIO_BASE + 0x0bu, 1, KEYLARGO_GPIO_OUT_ENABLE); /* 0x5b */
	CHECK((KeyLargoGPIORead(&gpio, KEYLARGO_GPIO_BASE + 0x0bu, 1) & KEYLARGO_GPIO_IN_DATA) == 0);
	KeyLargoGPIOWrite(&gpio, KEYLARGO_GPIO_BASE + 0x23u, 1, KEYLARGO_GPIO_OUT_ENABLE | KEYLARGO_GPIO_OUT_DATA); /* 0x73 */
	CHECK((KeyLargoGPIORead(&gpio, KEYLARGO_GPIO_BASE + 0x23u, 1) & KEYLARGO_GPIO_IN_DATA) != 0);
	KeyLargoGPIOWrite(&gpio, KEYLARGO_GPIO_BASE + 0x24u, 1, KEYLARGO_GPIO_OUT_ENABLE); /* 0x74 */
	CHECK((KeyLargoGPIORead(&gpio, KEYLARGO_GPIO_BASE + 0x24u, 1) & KEYLARGO_GPIO_IN_DATA) == 0);
	/* Multi-byte BE write + readback across GPIO registers (0x78..0x7b, off=0x28..0x2b). */
	KeyLargoGPIOWrite(&gpio, KEYLARGO_GPIO_BASE + 0x28u, 4,
	                  ((uint64_t)(KEYLARGO_GPIO_OUT_ENABLE | KEYLARGO_GPIO_OUT_DATA) << 24) |
	                  ((uint64_t)KEYLARGO_GPIO_OUT_ENABLE << 16) |
	                  ((uint64_t)0x04u << 8) | 0x05u);
	CHECK(KeyLargoGPIORead(&gpio, KEYLARGO_GPIO_BASE + 0x28u, 4) ==
	      ((uint64_t)(KEYLARGO_GPIO_OUT_ENABLE | KEYLARGO_GPIO_OUT_DATA | KEYLARGO_GPIO_IN_DATA) << 24) |
	      ((uint64_t)KEYLARGO_GPIO_OUT_ENABLE << 16) |
	      ((uint64_t)(0x04u | KEYLARGO_GPIO_IN_DATA) << 8) |
	      (0x05u | KEYLARGO_GPIO_IN_DATA));
	KeyLargoGPIOWrite(&gpio, KEYLARGO_GPIO_BASE + 0x28u, 2,
	                  ((uint64_t)KEYLARGO_GPIO_OUT_ENABLE << 8) |
	                  (KEYLARGO_GPIO_OUT_ENABLE | KEYLARGO_GPIO_OUT_DATA));
	CHECK(KeyLargoGPIORead(&gpio, KEYLARGO_GPIO_BASE + 0x28u, 2) ==
	      (((uint64_t)KEYLARGO_GPIO_OUT_ENABLE << 8) |
	       (KEYLARGO_GPIO_OUT_ENABLE | KEYLARGO_GPIO_OUT_DATA | KEYLARGO_GPIO_IN_DATA)));
	/* Overflow guard when reading/writing near UINT32_MAX with base=0. */
	CHECK(KeyLargoGPIORead(&gpio, 0xFFFFFFFCu, 8) == 0u);
	KeyLargoGPIOWrite(&gpio, 0xFFFFFFFCu, 8, 0x1122334455667788ULL);

	printf(failures ? "RESULT: %d FAILURES\n" : "RESULT: ALL PASS\n", failures);
	return failures ? 1 : 0;
}
