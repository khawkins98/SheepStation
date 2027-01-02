/*
 *  test_newworld_device_save_restore.cpp - Canonical save/restore unit tests
 *  covering all 14 NewWorld dev_* models, VirtClock, GuestClock, EventScheduler,
 *  ADBStub, and NewWorldMachine.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>

#include "device_state_codec.h"
#include "event_sched.h"
#include "virt_clock.h"
#include "guest_clock.h"
#include "adb_stub.h"
#include "newworld_machine.h"
#include "dev_gmac.h"
#include "dev_pci_config.h"
#include "dev_ati_rage128_probe.h"
#include "dev_awacs.h"
#include "audio_awacs_dispatch.h"

namespace {

struct FakeClock {
	uint64_t now_ns;
	uint32_t mac_sec;
};

static uint64_t fake_now_ns(void *opaque)
{
	return static_cast<FakeClock *>(opaque)->now_ns;
}

static uint64_t fake_via_ticks(void *opaque)
{
	const uint64_t ns = static_cast<FakeClock *>(opaque)->now_ns;
	return (uint64_t)(((unsigned __int128)ns * VIA_CLOCK_HZ) / 1000000000ull);
}

static uint32_t fake_now_mac(void *opaque)
{
	return static_cast<FakeClock *>(opaque)->mac_sec;
}

static bool direct_locked_call(uint32_t, void (*fn)(void *), void *opaque)
{
	fn(opaque);
	return true;
}

struct DummyCallbacks {
	int openpic_asserts;
	int openpic_deasserts;
	bool openpic_level;
	int via_irqs;
	int scc_irqs;
	int gpio_irqs;
	int display_irqs;
	int usb_irqs;
	int ata_irqs;
	int atapi_irqs;
	int dbdma_irqs;
	int sr_latches;
	int sr_schedules;
	int adb_calls;
	int backlight_calls;
	int gmac_irqs;
	int ati_irqs;
	EventScheduler *sched;
};

static void cb_openpic_out(void *opaque, bool asserted)
{
	DummyCallbacks *cb = static_cast<DummyCallbacks *>(opaque);
	cb->openpic_level = asserted;
	if (asserted)
		cb->openpic_asserts++;
	else
		cb->openpic_deasserts++;
}

static void cb_via_irq(void *opaque, bool asserted)
{
	DummyCallbacks *cb = static_cast<DummyCallbacks *>(opaque);
	if (asserted)
		cb->via_irqs++;
}

static void cb_scc_irq(void *opaque, int, bool asserted)
{
	DummyCallbacks *cb = static_cast<DummyCallbacks *>(opaque);
	if (asserted)
		cb->scc_irqs++;
}

static void cb_gpio_irq(void *opaque, bool asserted)
{
	DummyCallbacks *cb = static_cast<DummyCallbacks *>(opaque);
	if (asserted)
		cb->gpio_irqs++;
}

static void cb_display_irq(void *opaque, bool asserted)
{
	DummyCallbacks *cb = static_cast<DummyCallbacks *>(opaque);
	if (asserted)
		cb->display_irqs++;
}

static void cb_usb_irq(void *opaque, bool asserted)
{
	DummyCallbacks *cb = static_cast<DummyCallbacks *>(opaque);
	if (asserted)
		cb->usb_irqs++;
}

static void cb_ata_irq(void *opaque, bool asserted)
{
	DummyCallbacks *cb = static_cast<DummyCallbacks *>(opaque);
	if (asserted)
		cb->ata_irqs++;
}

static void cb_atapi_irq(void *opaque, bool asserted)
{
	DummyCallbacks *cb = static_cast<DummyCallbacks *>(opaque);
	if (asserted)
		cb->atapi_irqs++;
}

static void cb_dbdma_irq(void *opaque)
{
	static_cast<DummyCallbacks *>(opaque)->dbdma_irqs++;
}

static void cb_sr_schedule(void *sched_opaque, uint64_t delay_ns,
                           void (*fn)(void *), void *fn_opaque)
{
	DummyCallbacks *cb = static_cast<DummyCallbacks *>(sched_opaque);
	cb->sr_schedules++;
	if (cb->sched) {
		cb->sched->schedule_in(delay_ns, [fn, fn_opaque]() {
			fn(fn_opaque);
		}, true);
	}
}

struct SrLatchCtx {
	VIA6522 *via;
	DummyCallbacks *cb;
};

static void cb_sr_latch(void *opaque, uint8_t ifr_bits)
{
	SrLatchCtx *ctx = static_cast<SrLatchCtx *>(opaque);
	ctx->cb->sr_latches++;
	VIALatchIFRBits(ctx->via, ifr_bits);
}

static int cb_sr_ier_ready(void *opaque)
{
	SrLatchCtx *ctx = static_cast<SrLatchCtx *>(opaque);
	return VIAIERHasSR(ctx->via);
}

static int cb_adb_handler(void *opaque, uint8_t cmd, const uint8_t *listen_data,
                          int listen_len, uint8_t *reply, int reply_max)
{
	NewWorldMachine *m = static_cast<NewWorldMachine *>(opaque);
	return ADBStubCommand(&m->adb(), cmd, listen_data, listen_len, reply, reply_max);
}

static void cb_backlight(void *opaque, uint8_t, bool)
{
	static_cast<DummyCallbacks *>(opaque)->backlight_calls++;
}

static void cb_gmac_irq(void *opaque, bool asserted)
{
	DummyCallbacks *cb = static_cast<DummyCallbacks *>(opaque);
	if (asserted)
		cb->gmac_irqs++;
}

static void cb_ati_irq(void *opaque, bool asserted)
{
	DummyCallbacks *cb = static_cast<DummyCallbacks *>(opaque);
	if (asserted)
		cb->ati_irqs++;
}

static int dummy_mem_fn(void *, uint32_t, void *buf, size_t len, int write)
{
	if (!write && buf && len)
		memset(buf, 0, len);
	return 0;
}

static int dummy_dbdma_xfer(DbdmaChannel *, void *, int, uint32_t, uint32_t,
                            int, uint32_t *residual)
{
	if (residual)
		*residual = 0;
	return DBDMA_XFER_OK;
}

static void configure_full_machine(NewWorldMachine &m, FakeClock &clk,
                                   EventScheduler &sched, DummyCallbacks &cb,
                                   SrLatchCtx &sr_ctx, bool use_pmu,
                                   HostBatteryStore *bat_store)
{
	cb.sched = &sched;
	sr_ctx.via = &m.via();
	sr_ctx.cb = &cb;
	sched.set_clock_source([&clk]() { return clk.now_ns; });

	NewWorldCoreConfig core = {};
	core.openpic_enabled = true;
	core.via_now_ticks = fake_via_ticks;
	core.via_clock_opaque = &clk;
	core.cuda_now_mac = fake_now_mac;
	core.cuda_clock_opaque = &clk;
	core.scheduler = &sched;
	core.locked_call = direct_locked_call;
	core.cuda_adb = cb_adb_handler;
	core.cuda_adb_opaque = &m;
	core.cuda_timer_delivery_enabled = true;
	core.cuda_timer_delivery_passive = false;
	core.cuda_schedule = cb_sr_schedule;
	core.cuda_schedule_opaque = &cb;
	core.cuda_latch = cb_sr_latch;
	core.cuda_latch_opaque = &sr_ctx;
	core.cuda_ier_ready = cb_sr_ier_ready;
	core.openpic_output = cb_openpic_out;
	core.openpic_output_opaque = &cb;
	core.scc_irq_output = cb_scc_irq;
	core.scc_irq_output_opaque = &cb;
	core.via_irq_output = cb_via_irq;
	core.via_irq_output_opaque = &cb;
	core.use_pmu = use_pmu;
	core.pmu_battery_store = bat_store;
	core.gpio_irq_output = cb_gpio_irq;
	core.gpio_irq_output_opaque = &cb;
	core.pmu_backlight = cb_backlight;
	core.pmu_backlight_opaque = &cb;
	assert(m.ConfigureCore(core));

	NewWorldStorageConfig st = {};
	st.ata_enabled = true;
	st.shared_atapi_requested = true;
	st.shared_atapi_slave = true;
	st.standalone_atapi_enabled = true;
	st.standalone_atapi_base = ATAPI_CORE99_BASE;
	st.dbdma_enabled = true;
	st.dbdma_bind_enabled = true;
	st.dbdma_memory = dummy_mem_fn;
	st.dbdma_transfer = dummy_dbdma_xfer;
	st.irq_enabled = true;
	st.ata_irq_output = cb_ata_irq;
	st.ata_irq_output_opaque = &cb;
	st.atapi_irq_output = cb_atapi_irq;
	st.atapi_irq_output_opaque = &cb;
	st.dbdma_irq = cb_dbdma_irq;
	st.dbdma_irq_opaque = &cb;
	assert(m.ConfigureStorage(st));

	NewWorldUSBConfig uc = {};
	uc.enabled = true;
	uc.hid_mouse_enabled = true;
	uc.mass_storage_enabled = true;
	uc.now_ns = fake_now_ns;
	uc.clock_opaque = &clk;
	uc.memory = dummy_mem_fn;
	assert(m.ConfigureUSB(uc));

	NewWorldDisplayConfig dc = {};
	dc.enabled = true;
	assert(m.ConfigureDisplay(dc));

	NewWorldAwacsConfig ac = {};
	ac.enabled = true;
	ac.dbdma_memory = dummy_mem_fn;
	assert(m.ConfigureAwacs(ac));

	NewWorldProducerConfig pc = {};
	pc.scheduler = &sched;
	pc.now_ns = fake_now_ns;
	pc.clock_opaque = &clk;
	pc.locked_call = direct_locked_call;
	assert(m.ConfigureProducers(pc));

	NewWorldRuntimeConfig rc = {};
	rc.display_irq = cb_display_irq;
	rc.display_irq_opaque = &cb;
	rc.usb_irq = cb_usb_irq;
	rc.usb_irq_opaque = &cb;
	assert(m.ConfigureRuntime(rc));
	m.BindRuntime();
}

static uint32_t bswap32(uint32_t v)
{
	return __builtin_bswap32(v);
}

/* ---- Test 1: VirtClock save -> restore (different host_now_ns) -> save ---- */
static void test_virt_clock_roundtrip()
{
	FakeClock c1 = { 1000000000ull, 0 };
	struct DecCbState {
		int calls;
		uint64_t last_ns;
		uint32_t last_gen;
	} dcb1 = { 0, 0, 0 }, dcb2 = { 0, 0, 0 };

	auto on_dec = [](void *op, uint64_t ns, uint32_t gen) {
		DecCbState *s = static_cast<DecCbState *>(op);
		s->calls++;
		s->last_ns = ns;
		s->last_gen = gen;
	};

	VirtClock v1;
	VirtClockInit(&v1, 25000000u, fake_now_ns, &c1);
	v1.on_dec_write = on_dec;
	v1.cb_opaque = &dcb1;

	VirtClockSetTimeScale(&v1, 2);
	c1.now_ns += 5000000ull; /* +10 ms guest time */
	VirtClockWriteTBL(&v1, 0x12345678u);
	VirtClockWriteTBU(&v1, 0x00000003u);
	VirtClockWriteDEC(&v1, 50000u); /* 2 ms at 25 MHz */
	assert(dcb1.calls == 1);
	/* Advance half a millisecond host = 1 ms guest (25000 TB ticks) */
	c1.now_ns += 500000ull;

	const uint64_t expect_guest_ns = VirtClockNowNS(&v1);
	const uint64_t expect_tb = VirtClockTB(&v1);
	const uint32_t expect_dec = VirtClockReadDEC(&v1);

	DeviceStateWriter w1;
	assert(v1.SaveState(w1) && w1.Finalized());

	/* Restore into a brand-new VirtClock with a completely shifted host clock. */
	FakeClock c2 = { 987654321000ull, 0 };
	VirtClock v2;
	VirtClockInit(&v2, 1000000u, fake_now_ns, &c2);
	v2.on_dec_write = on_dec;
	v2.cb_opaque = &dcb2;

	DeviceStateReader r1(w1.Data());
	assert(v2.LoadState(r1, c2.now_ns) && r1.AtEnd());

	/* Host callbacks must be preserved and DEC re-armed with remaining ns. */
	assert(v2.now_ns == fake_now_ns && v2.opaque == &c2);
	assert(v2.on_dec_write == on_dec && v2.cb_opaque == &dcb2);
	assert(dcb2.calls == 1);
	assert(dcb2.last_gen == dcb1.last_gen);
	/* Remaining ticks should be ~25001 -> ~1,000,040 ns. */
	assert(dcb2.last_ns >= 999000ull && dcb2.last_ns <= 1001000ull);

	/* Immediate re-save at same fresh_host_now_ns must be byte-identical. */
	DeviceStateWriter w2;
	assert(v2.SaveState(w2) && w2.Finalized());
	assert(w1.Data() == w2.Data());

	/* Observed guest clock/TB/DEC values match exactly. */
	assert(VirtClockNowNS(&v2) == expect_guest_ns);
	assert(VirtClockTB(&v2) == expect_tb);
	assert(VirtClockReadDEC(&v2) == expect_dec);

	/* Corrupt/truncated fail-closed checks. */
	if (w1.Size() > 4) {
		DeviceStateReader rtrunc(w1.Bytes(), w1.Size() - 1);
		assert(!v2.LoadState(rtrunc, c2.now_ns));
	}
	std::vector<uint8_t> bad_ver = w1.Data();
	bad_ver[4] ^= 0x01u;
	DeviceStateReader rver(bad_ver);
	assert(!v2.LoadState(rver, c2.now_ns));
}

/* ---- Test 2: GuestClock save -> restore (CLAMP, CPU, WORK) ---- */
static void test_guest_clock_roundtrip()
{
	/* Mode CLAMP with a pre-save freeze span. */
	GuestClock g1;
	GuestClockInit(&g1, 100000000ull, 500000000ull, 10000000ull, 0, 0);
	GuestClockConfigureClamp(&g1, 1000000ull, 500000ull, 2000000ull);
	GuestClockHeartbeat(&g1, 500500000ull);
	/* Simulate a 10ms freeze before save. */
	GuestClockHeartbeat(&g1, 510500000ull);
	const uint64_t t_before_save = GuestClockReadOwner(&g1, 510500000ull);
	assert(g1.clamp_clips.load() == 1);
	assert(g1.fz_count.load() == 1);

	DeviceStateWriter w1;
	assert(g1.SaveState(w1) && w1.Finalized());

	/* Restore into a brand-new GuestClock at a huge fresh wall offset (1000s later). */
	GuestClock g2;
	GuestClockInit(&g2, 0, 0, 0, 0, 0);
	const uint64_t fresh_wall = 1000000000000ull;
	const uint64_t fresh_cpu = 42000000ull;
	DeviceStateReader r1(w1.Data());
	assert(g2.LoadState(r1, fresh_wall, fresh_cpu) && r1.AtEnd());

	/* Immediate re-save must be byte-identical. */
	DeviceStateWriter w2;
	assert(g2.SaveState(w2) && w2.Finalized());
	assert(w1.Data() == w2.Data());

	/* Guest time stays frozen at save point across the 1000s disk gap, and a
	 * normal post-restore step incurs ZERO false clamp clips. */
	assert(GuestClockReadPublished(&g2) == t_before_save);
	assert(GuestClockReadOwner(&g2, fresh_wall) == t_before_save);
	const uint64_t clips_before = g2.clamp_clips.load();
	GuestClockHeartbeat(&g2, fresh_wall + 500000ull);
	const uint64_t t_after = GuestClockReadOwner(&g2, fresh_wall + 600000ull);
	assert(t_after == t_before_save + 600000ull);
	assert(g2.clamp_clips.load() == clips_before);

	/* Also verify CPU mode and WORK mode round-trip cleanly. */
	GuestClock gc_cpu;
	GuestClockInit(&gc_cpu, 5000000ull, 10000000ull, 2000000ull, 2000000ull, 2000000ull);
	GuestClockNoteIdle(&gc_cpu, GUEST_CLOCK_IDLE_NAP, 500000ull);
	GuestClockCheckpoint(&gc_cpu, 11000000ull, 2400000ull);
	DeviceStateWriter wc1;
	assert(gc_cpu.SaveState(wc1) && wc1.Finalized());
	GuestClock gc_cpu2;
	GuestClockInit(&gc_cpu2, 0, 0, 0, 0, 0);
	DeviceStateReader rc1(wc1.Data());
	assert(gc_cpu2.LoadState(rc1, 900000000ull, 7777777ull) && rc1.AtEnd());
	DeviceStateWriter wc2;
	assert(gc_cpu2.SaveState(wc2) && wc2.Finalized());
	assert(wc1.Data() == wc2.Data());

	const uint64_t init_u[GUEST_CLOCK_WORK_LANES] = { 10, 20, 30, 40, 0 };
	const uint64_t ps[GUEST_CLOCK_WORK_LANES] = { 1000, 2000, 3000, 4000, 0 };
	const uint64_t next_u[GUEST_CLOCK_WORK_LANES] = { 110, 120, 130, 140, 0 };
	GuestClock gc_work;
	GuestClockInit(&gc_work, 1000ull, 5000ull, 1000ull, 0, 0);
	GuestClockConfigureWork(&gc_work, init_u, ps, 50000000ull, true, true);
	GuestClockCheckpointAt(&gc_work, 15000ull, 5000ull, next_u);
	DeviceStateWriter ww1;
	assert(gc_work.SaveState(ww1) && ww1.Finalized());
	GuestClock gc_work2;
	GuestClockInit(&gc_work2, 0, 0, 0, 0, 0);
	const uint64_t fresh_u[GUEST_CLOCK_WORK_LANES] = { 0, 0, 0, 0, 0 };
	DeviceStateReader rw1(ww1.Data());
	assert(gc_work2.LoadState(rw1, 500000000ull, 99999ull, fresh_u) && rw1.AtEnd());
	DeviceStateWriter ww2;
	assert(gc_work2.SaveState(ww2) && ww2.Finalized());
	assert(ww1.Data() == ww2.Data());
}

/* ---- Test 3: Standalone frontend-owned devices (GMAC, PCI, ATI Rage128) ---- */
static void test_frontend_devices_roundtrip()
{
	/* 3a: GMAC + per-clone MAC override + HasInFlightDMA */
	DummyCallbacks cb1 = {}, cb2 = {};
	const uint8_t orig_mac[6] = { 0x52, 0x54, 0x00, 0xAA, 0xBB, 0xCC };
	const uint8_t clone_mac[6] = { 0x52, 0x54, 0x00, 0x11, 0x22, 0x33 };
	Gmac g1, g2;
	GmacReset(&g1, PCI_GMAC_BAR0_BASE, orig_mac);
	GmacBindIRQOutput(&g1, cb_gmac_irq, &cb1);
	GmacBindMemory(&g1, dummy_mem_fn, NULL);
	GmacWrite(&g1, PCI_GMAC_BAR0_BASE + GMAC_GREG_BASE + GREG_IMASK, 4, 0x0FFFFFF0u);
	GmacWrite(&g1, PCI_GMAC_BAR0_BASE + GMAC_MAC_BASE + MAC_RXCFG, 4, MAC_RXCFG_ENAB | MAC_RXCFG_PROM);
	GmacWrite(&g1, PCI_GMAC_BAR0_BASE + GMAC_TXDMA_BASE + TXDMA_DBLOW, 4, 0x00100000u);
	GmacWrite(&g1, PCI_GMAC_BAR0_BASE + GMAC_RXDMA_BASE + RXDMA_DBLOW, 4, 0x00200000u);
	GmacSetLinkUp(&g1, false);
	assert(!GmacHasInFlightDMA(&g1));
	g1.tx_size = 64;
	for (uint32_t i = 0; i < 64; ++i)
		g1.tx_data[i] = (uint8_t)(i ^ 0x5Au);
	g1.tx_first_ctl = GMAC_TXD_SOF | 64ull;
	assert(GmacHasInFlightDMA(&g1));

	DeviceStateWriter wg1;
	assert(g1.SaveState(wg1) && wg1.Finalized());

	GmacReset(&g2, 0, clone_mac);
	GmacBindIRQOutput(&g2, cb_gmac_irq, &cb2);
	GmacBindMemory(&g2, dummy_mem_fn, &cb2);
	DeviceStateReader rg1(wg1.Data());
	assert(g2.LoadState(rg1) && rg1.AtEnd());
	assert(g2.irq_fn == cb_gmac_irq && g2.irq_opaque == &cb2);
	assert(g2.memory == dummy_mem_fn && g2.memory_opaque == &cb2);
	assert(memcmp(g2.mac_addr, orig_mac, 6) == 0);
	assert(g2.tx_size == 64 && g2.tx_data[17] == (17 ^ 0x5Au));
	assert(!g2.link_up);

	DeviceStateWriter wg2;
	assert(g2.SaveState(wg2) && wg2.Finalized());
	assert(wg1.Data() == wg2.Data());

	/* Clone MAC override on LoadState */
	DeviceStateReader rg_clone(wg1.Data());
	assert(g2.LoadState(rg_clone, clone_mac) && rg_clone.AtEnd());
	assert(memcmp(g2.mac_addr, clone_mac, 6) == 0);
	assert(g2.macregs[MAC_ADDR0 >> 2] == 0x2233u);
	assert(g2.macregs[MAC_ADDR1 >> 2] == 0x0011u);
	assert(g2.macregs[MAC_ADDR2 >> 2] == 0x5254u);

	/* 3b: PciConfigDevice */
	PciConfigDevice p1, p2;
	PciConfigReset(&p1, 0xF2000000u);
	PciConfigSetUniNorthCfa0(&p1, true);
	PciConfigSetAgpBridgeEnabled(&p1, true);
	PciConfigSetDisplayEnabled(&p1, true);
	PciConfigSetDisplayAtiIdentity(&p1, true);
	PciConfigSetDisplayAtiDeviceId(&p1, PCI_ATI_R100_DISPLAY_DEVICE_ID);
	PciConfigSetDisplayAtiApertures(&p1, true);
	PciConfigSetUsbEnabled(&p1, true);
	PciConfigSetGmacEnabled(&p1, true);
	p1.config_addr = 0x80007010u;
	p1.agp_bridge_command = PCI_AGP_COMMAND_ORACLE;
	p1.agp_gart_base_valid = true;
	p1.agp_gart_base_reg = 0x01234003u;
	p1.display_bar0_probe = true;
	p1.gmac_command = 0x0147u;

	DeviceStateWriter wp1;
	assert(p1.SaveState(wp1) && wp1.Finalized());
	PciConfigReset(&p2, 0);
	DeviceStateReader rp1(wp1.Data());
	assert(p2.LoadState(rp1) && rp1.AtEnd());
	DeviceStateWriter wp2;
	assert(p2.SaveState(wp2) && wp2.Finalized());
	assert(wp1.Data() == wp2.Data());
	assert(p2.agp_gart_base_valid && p2.agp_gart_base_reg == 0x01234003u);
	assert(p2.display_ati_device_id == PCI_ATI_R100_DISPLAY_DEVICE_ID);
	assert(p2.gmac_command == 0x0147u);

	/* 3c: AtiRage128ProbeDevice (heap-allocated because struct is large) */
	AtiRage128ProbeDevice *a1 = new AtiRage128ProbeDevice();
	AtiRage128ProbeDevice *a2 = new AtiRage128ProbeDevice();
	AtiRage128ProbeInit(a1);
	AtiRage128ProbeSetCoherentApertures(a1, true);
	AtiRage128ProbeSetVBlankIRQRegisters(a1, true);
	AtiRage128ProbeBindIRQOutput(a1, cb_ati_irq, &cb1);
	AtiRage128ProbeWrite(a1, a1->base + ATI_RAGE128_GEN_INT_CNTL, 4, bswap32(1u));
	AtiRage128ProbeVBlankTick(a1);
	assert(a1->irq_asserted);
	/* Write guest-readback #681 registers + cursor + CRTC */
	AtiRage128ProbeWrite(a1, a1->base + 0x0208u, 4, bswap32(0x01DF020Du));
	AtiRage128ProbeWrite(a1, a1->base + 0x0228u, 4, bswap32(0x00001234u));
	AtiRage128ProbeWrite(a1, a1->base + 0x0704u, 4, bswap32(0x00005678u));
	AtiRage128ProbeWrite(a1, a1->base + 0x0260u, 4, bswap32(0x00010000u));
	const uint64_t expect_0208 = AtiRage128ProbeRead(a1, a1->base + 0x0208u, 4);
	const uint64_t expect_0228 = AtiRage128ProbeRead(a1, a1->base + 0x0228u, 4);
	const uint64_t expect_0704 = AtiRage128ProbeRead(a1, a1->base + 0x0704u, 4);
	assert(expect_0208 != 0xFFFFFFFFu && expect_0228 != 0xFFFFFFFFu && expect_0704 != 0xFFFFFFFFu);
	a1->pci_gart_page_valid = true;
	a1->pci_gart_page = 0x03456000u;
	a1->r2d_gui = 0x11223344u;
	a1->r2d_valid = 0x1Fu;

	DeviceStateWriter wa1;
	assert(a1->SaveState(wa1) && wa1.Finalized());

	AtiRage128ProbeInit(a2);
	AtiRage128ProbeBindIRQOutput(a2, cb_ati_irq, &cb2);
	DeviceStateReader ra1(wa1.Data());
	assert(a2->LoadState(ra1) && ra1.AtEnd());
	assert(a2->irq_fn == cb_ati_irq && a2->irq_opaque == &cb2);

	DeviceStateWriter wa2;
	assert(a2->SaveState(wa2) && wa2.Finalized());
	assert(wa1.Data() == wa2.Data());

	/* Verify #681 readback registers return restored values, not census 0xFFFFFFFF */
	assert(AtiRage128ProbeRead(a2, a2->base + 0x0208u, 4) == expect_0208);
	assert(AtiRage128ProbeRead(a2, a2->base + 0x0228u, 4) == expect_0228);
	assert(AtiRage128ProbeRead(a2, a2->base + 0x0704u, 4) == expect_0704);
	assert(a2->pci_gart_page_valid && a2->pci_gart_page == 0x03456000u);
	assert(a2->r2d_gui == 0x11223344u && a2->r2d_valid == 0x1Fu);

	delete a1;
	delete a2;
}

/* ---- Test 4: Full NewWorldMachine round-trip + byte-identical re-save ---- */
static void test_newworld_machine_roundtrip_and_timers()
{
	FakeClock clk1 = { 5000000000ull, 3800000000u };
	EventScheduler sched1;
	DummyCallbacks cb1 = {};
	SrLatchCtx sr_ctx1 = {};
	HostBatteryStore bat1;
	NewWorldMachine m1;
	configure_full_machine(m1, clk1, sched1, cb1, sr_ctx1, false, &bat1);
	assert(m1.StartRuntime());

	/* Mutate EVERY device owned by NewWorldMachine */
	/* 1. SCC8530 */
	SCCWrite(&m1.scc(), 0xF3012002u, 1, 9);
	SCCWrite(&m1.scc(), 0xF3012002u, 1, 0x08); /* WR9 MIE */
	SCCWrite(&m1.scc(), 0xF3012002u, 1, 1);
	SCCWrite(&m1.scc(), 0xF3012002u, 1, 0x18); /* WR1 Rx int */
	SCCInjectRx(&m1.scc(), SCC_CH_A, 0x41);
	SCCInjectRx(&m1.scc(), SCC_CH_A, 0x42);

	/* 2. ADBStub: move keyboard addr 2 -> 5 and mouse handler 2 -> 4 */
	uint8_t adb_reply[ADB_STUB_MAX_REPLY];
	uint8_t move_kbd[2] = { 0x05u, 0xFEu };
	assert(ADBStubCommand(&m1.adb(), 0x2Bu, move_kbd, 2, adb_reply, sizeof(adb_reply)) == 0);
	uint8_t ext_mouse[2] = { 0x03u, 0x04u };
	assert(ADBStubCommand(&m1.adb(), 0x3Bu, ext_mouse, 2, adb_reply, sizeof(adb_reply)) == 0);
	m1.adb().autopoll_on = true;
	m1.adb().autopoll_rate = 11;

	/* 3. Cuda: write PRAM/MCU RAM, set time_delta, enable VIA IER.SR, trigger SR shift-out */
	m1.cuda().pram[0x10] = 0xDE;
	m1.cuda().pram[0x11] = 0xAD;
	m1.cuda().mcu_ram[0xA1] = 0x5A;
	m1.cuda().time_delta = 12345u;
	m1.cuda().autopoll_on = 1;
	/* Enable VIA IER for T1 (0x40), T2 (0x20), SR (0x04) */
	VIAWrite(&m1.via(), 0xF3016000u + 14u * 0x200u, 1, 0x80u | 0x40u | 0x20u | 0x04u);
	/* Put VIA ACR into shift-out (0x10) and write SR to arm Cuda 20us SR timer */
	VIAWrite(&m1.via(), 0xF3016000u + 11u * 0x200u, 1, 0x10u);
	VIAWrite(&m1.via(), 0xF3016000u + 10u * 0x200u, 1, 0x01u);
	assert(m1.cuda().sr_int_pending == 1);

	/* 4. VIA T1 & T2 timers armed (~1 ms and ~2 ms) */
	VIAWrite(&m1.via(), 0xF3016000u + 4u * 0x200u, 1, 0x0Fu);  /* T1CL = 0x030F (~1 ms) */
	VIAWrite(&m1.via(), 0xF3016000u + 5u * 0x200u, 1, 0x03u);  /* T1CH -> start T1 */
	VIAWrite(&m1.via(), 0xF3016000u + 8u * 0x200u, 1, 0x1Eu);  /* T2CL = 0x061E (~2 ms) */
	VIAWrite(&m1.via(), 0xF3016000u + 9u * 0x200u, 1, 0x06u);  /* T2CH -> start T2 */
	assert(m1.via().t1_state == VIA_TIMER_RUNNING);
	assert(m1.via().t2_state == VIA_TIMER_RUNNING);

	/* 5. PMU & KeyLargoGPIO mutated state (also verify sleep blackout excluded!) */
	m1.pmu().pram[0x22] = 0x77;
	m1.pmu().nvram[0x33] = 0x88;
	m1.pmu().backlight_level = 42;
	m1.pmu().backlight_on = 1;
	m1.pmu().time_delta = 5555u;
	m1.pmu().wakeup_time = 99999u;
	m1.pmu().wakeup_enabled = 1;
	KeyLargoGPIOSetExtInt1(&m1.gpio(), true);

	/* 6. OpenPIC: unmask source 0x19 (prio 8, vector 0x55) and raise pending interrupt */
	OpenPICWrite(&m1.openpic(), OPENPIC_CORE99_BASE + 0x20080u, 4, 0u); /* CTPR = 0 */
	OpenPICWrite(&m1.openpic(), OPENPIC_CORE99_BASE + 0x10000u + 0x19u * 0x20u + 0x10u, 4, 1u); /* IDR CPU0 */
	OpenPICWrite(&m1.openpic(), OPENPIC_CORE99_BASE + 0x10000u + 0x19u * 0x20u, 4,
	             (8u << OPENPIC_IVPR_PRIO_SHIFT) | 0x55u); /* unmasked, edge, prio 8, vec 0x55 */
	OpenPICRaiseInput(&m1.openpic(), 0x19u);
	assert(OpenPICOutputAsserted(&m1.openpic()));

	/* 7. Display: enable VBL + mask */
	NSDisplayWrite(&m1.display(), NS_DISPLAY_BAR1_BASE + NS_DISPLAY_REG_CONTROL, 4, NS_DISPLAY_CONTROL_ENABLE);
	NSDisplayWrite(&m1.display(), NS_DISPLAY_BAR1_BASE + NS_DISPLAY_REG_IRQ_MASK, 4, NS_DISPLAY_IRQ_VBL);

	/* 8. USB OHCI + HID mouse + Mass Storage */
	UsbOhciWrite(&m1.usb_ohci(), USB_OHCI_CORE99_BASE + OHCI_HCCA, 4, 0x00400000u);
	UsbOhciWrite(&m1.usb_ohci(), USB_OHCI_CORE99_BASE + OHCI_INTENABLE, 4,
	             OHCI_INT_MIE | OHCI_INT_SF | OHCI_INT_RHSC);
	UsbOhciWrite(&m1.usb_ohci(), USB_OHCI_CORE99_BASE + OHCI_CONTROL, 4, OHCI_HCFS_OPERATIONAL);
	UsbOhciSetPortConnected(&m1.usb_ohci(), 0, true, false);
	m1.usb_hid_mouse().address = 2;
	m1.usb_hid_mouse().configured = 1;
	m1.usb_hid_mouse().protocol = 0;
	usb_hid_mouse_motion(&m1.usb_hid_mouse(), 300, -250);
	usb_hid_mouse_buttons(&m1.usb_hid_mouse(), 1);
	m1.usb_hid_gamepad().address = 40;
	m1.usb_hid_gamepad().configured = 1;
	m1.usb_hid_gamepad().protocol = 0;
	m1.usb_hid_gamepad().idle_rate = 5;
	m1.usb_hid_gamepad().remote_wakeup = true;
	const int8_t gp_axes[4] = { 12, -34, 56, -78 };
	const uint8_t gp_trigs[2] = { 100, 200 };
	assert(usb_hid_gamepad_set_state(&m1.usb_hid_gamepad(), gp_axes, gp_trigs, 3, 0x05A3u));
	m1.usb_mass_storage().address = 3;
	m1.usb_mass_storage().configured = 1;
	m1.usb_mass_storage().sense_key = 0x06;

	/* 9. ATA + embedded ATAPI + standalone ATAPI + DBDMA */
	AtaWrite(&m1.ata(), ATA_CORE99_BASE + ATA_REG_FEATURES, 1, 0x33u);
	AtaWrite(&m1.ata(), ATA_CORE99_BASE + ATA_REG_SECCOUNT, 1, 0x04u);
	AtaWrite(&m1.ata(), ATA_CORE99_BASE + ATA_REG_LBA_LOW, 1, 0x12u);
	AtaWrite(&m1.ata(), ATA_CORE99_BASE + ATA_REG_LBA_MID, 1, 0x34u);
	AtaWrite(&m1.ata(), ATA_CORE99_BASE + ATA_REG_LBA_HIGH, 1, 0x56u);
	m1.ata().atapi.media_generation = 7;
	m1.ata().atapi.prevent_removal = 1;
	m1.atapi().sense_key = ATAPI_SK_UNIT_ATTENTION;
	m1.atapi().sense_asc = 0x28;
	DbdmaWrite(&m1.ata_dbdma(), DBDMA_ATA_CORE99_BASE + DBDMA_REG_CMDPTR_LO, 4, bswap32(0x00300000u));
	DevAwacsWrite(&m1.awacs(), AWACS_CORE99_BASE + AWACS_REG_FRAME_COUNT, 4, bswap32(0x2468ACE0u));
	DevAwacsWrite(&m1.awacs(), AWACS_CORE99_BASE + AWACS_REG_BYTESWAP, 4, bswap32(1u));
	DbdmaWrite(&m1.awacs_tx_dbdma(), DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_CMDPTR_LO, 4, bswap32(0x00440000u));

	/* Advance clock slightly (10 us: before Cuda 20 us, before OHCI 1 ms, before VIA T1/T2, before VBL) */
	clk1.now_ns += 10000ull;

	/* Verify host-only PMU sleep blackout does NOT change canonical snapshot bytes! */
	PmuBacklightSetSleepBlackout(false);
	DeviceStateWriter w_blackout_off;
	assert(m1.SaveState(w_blackout_off) && w_blackout_off.Finalized());
	PmuBacklightSetSleepBlackout(true);
	DeviceStateWriter w_blackout_on;
	assert(m1.SaveState(w_blackout_on) && w_blackout_on.Finalized());
	PmuBacklightSetSleepBlackout(false);
	assert(w_blackout_off.Data() == w_blackout_on.Data());

	/* Restore into a BRAND-NEW NewWorldMachine + fresh EventScheduler at a different fresh_now_ns */
	FakeClock clk2 = { 90000000000ull, 3800000000u };
	EventScheduler sched2;
	DummyCallbacks cb2 = {};
	SrLatchCtx sr_ctx2 = {};
	HostBatteryStore bat2;
	NewWorldMachine m2;
	configure_full_machine(m2, clk2, sched2, cb2, sr_ctx2, false, &bat2);

	/* Plant a stale dummy timer on sched2 to prove LoadState clears old queue entries. */
	int stale_fired = 0;
	sched2.schedule_in(1000ull, [&stale_fired]() { stale_fired++; }, true);
	assert(sched2.PendingCount() == 1);

	/* A wake time from before the load belongs to another guest: it must not hold back the
	 * Power key of the loaded one. */
	m2.usb_ohci().resumed_ns = clk2.now_ns;

	DeviceStateReader r1(w_blackout_off.Data());
	assert(m2.LoadState(r1, clk2.now_ns) && r1.AtEnd());
	assert(UsbOhciAwakeFor(&m2.usb_ohci(), 10000000000ull));

	assert(m2.usb_hid_mouse().protocol == 0 && m2.usb_hid_mouse().dx == 300);

	/* Immediate re-save at same fresh_now_ns must be BYTE-FOR-BYTE IDENTICAL! */
	assert(m2.awacs().frame_count == 0x2468ACE0u && m2.awacs().byteswap == 1u);
	assert(m2.awacs_tx_dbdma().regs[DBDMA_REG_CMDPTR_LO >> 2] == 0x00440000u);
	DeviceStateWriter w_resave;
	assert(m2.SaveState(w_resave) && w_resave.Finalized());
	assert(w_blackout_off.Data() == w_resave.Data());

	/* Verify v1 "NWMC" backward compatibility (14 sub-blocks, no GPAD). */
	{
		std::vector<uint8_t> v1_stream = w_blackout_off.Data();
		/* Walk outer NWMC header(12) + 11 scalar fields(38) + 14 sub-blocks. */
		size_t pos = 50u;
		for (int i = 0; i < 14; ++i) {
			assert(pos + 12u <= v1_stream.size());
			const uint32_t sub_sz =
			    (uint32_t)v1_stream[pos + 8u] |
			    ((uint32_t)v1_stream[pos + 9u] << 8) |
			    ((uint32_t)v1_stream[pos + 10u] << 16) |
			    ((uint32_t)v1_stream[pos + 11u] << 24);
			pos += 12u + sub_sz;
		}
		assert(pos + 12u <= v1_stream.size());
		assert(v1_stream[pos] == 'G' && v1_stream[pos + 1u] == 'P' &&
		       v1_stream[pos + 2u] == 'A' && v1_stream[pos + 3u] == 'D');
		v1_stream.resize(pos);
		v1_stream[4] = 1u;
		v1_stream[5] = 0u;
		const uint32_t new_sz = (uint32_t)(v1_stream.size() - 12u);
		v1_stream[8] = (uint8_t)(new_sz & 0xFFu);
		v1_stream[9] = (uint8_t)((new_sz >> 8) & 0xFFu);
		v1_stream[10] = (uint8_t)((new_sz >> 16) & 0xFFu);
		v1_stream[11] = (uint8_t)((new_sz >> 24) & 0xFFu);

		FakeClock clk_v1 = { 90000000000ull, 3800000000u };
		EventScheduler sched_v1;
		DummyCallbacks cb_v1 = {};
		SrLatchCtx sr_ctx_v1 = {};
		HostBatteryStore bat_v1;
		NewWorldMachine m_v1;
		configure_full_machine(m_v1, clk_v1, sched_v1, cb_v1, sr_ctx_v1, false, &bat_v1);
		m_v1.usb_hid_gamepad().address = 77;
		m_v1.usb_hid_gamepad().configured = 1;
		m_v1.usb_hid_gamepad().protocol = 0;
		DevAwacsWrite(&m_v1.awacs(), AWACS_CORE99_BASE + AWACS_REG_FRAME_COUNT, 4, bswap32(0x13572468u));
		DevAwacsWrite(&m_v1.awacs(), AWACS_CORE99_BASE + AWACS_REG_BYTESWAP, 4, bswap32(1u));
		m_v1.awacs_tx_dbdma().descriptor_fetches = 42;

		DeviceStateReader rv1(v1_stream);
		assert(m_v1.LoadState(rv1, clk_v1.now_ns) && rv1.AtEnd());
		assert(m_v1.awacs().frame_count == 0);
		assert(m_v1.awacs().byteswap == 0);
		assert(m_v1.awacs().codec_regs[1] == AUDIO_AWACS_REGISTER_1_MUTE_MASK);
		assert(m_v1.awacs_tx_dbdma().descriptor_fetches == 0);
		assert(m_v1.usb_hid_gamepad().address == 0);
		assert(m_v1.usb_hid_gamepad().configured == 0);
		assert(m_v1.usb_hid_gamepad().protocol == 1);
		assert(m_v1.usb_hid_gamepad().hat == UHG_HAT_CENTERED);
		assert(m_v1.usb_hid_gamepad().buttons == 0);
		assert(m_v1.usb_hid_gamepad().reports_sent == 0);
		assert(m_v1.usb_hid_gamepad().state_updates == 0);
	}

	/* Verify host callbacks were preserved and NOT overwritten with m1's pointers. */
	assert(m2.openpic().out_opaque == &cb2);
	assert(m2.via().irq_opaque == &cb2);
	assert(m2.via().sched == &sched2);
	assert(m2.via().cuda == &m2.cuda());
	assert(m2.cuda().sr_sched_opaque == &cb2);
	assert(m2.cuda().sr_via_opaque == &sr_ctx2);
	assert(m2.display().irq_opaque == &cb2);
	assert(m2.usb_ohci().irq_opaque == &cb2);

	/* Verify Port 2 HID gamepad configuration & input state survived LoadState. */
	assert(m2.usb_hid_gamepad().address == 40);
	assert(m2.usb_hid_gamepad().configured == 1);
	assert(m2.usb_hid_gamepad().protocol == 0);
	assert(m2.usb_hid_gamepad().idle_rate == 5);
	assert(m2.usb_hid_gamepad().remote_wakeup == true);
	assert(m2.usb_hid_gamepad().axes[0] == 12 && m2.usb_hid_gamepad().axes[1] == -34);
	assert(m2.usb_hid_gamepad().axes[2] == 56 && m2.usb_hid_gamepad().axes[3] == -78);
	assert(m2.usb_hid_gamepad().triggers[0] == 100 && m2.usb_hid_gamepad().triggers[1] == 200);
	assert(m2.usb_hid_gamepad().hat == 3);
	assert(m2.usb_hid_gamepad().buttons == 0x05A3u);
	assert(m2.usb_hid_gamepad().dirty == true);

	/* Verify restored pending OpenPIC interrupt asserted fresh output wire ONCE
	 * and delivers vector 0x55 EXACTLY ONCE on IACK. */
	assert(cb2.openpic_asserts == 1 && cb2.openpic_level == true);
	assert(OpenPICRead(&m2.openpic(), OPENPIC_CORE99_BASE + 0x200A0u, 4) == 0x55u);
	assert(OpenPICRead(&m2.openpic(), OPENPIC_CORE99_BASE + 0x200A0u, 4) == 0xFFu); /* SPVE */
	OpenPICWrite(&m2.openpic(), OPENPIC_CORE99_BASE + 0x200B0u, 4, 0u); /* EOI */
	assert(cb2.openpic_deasserts == 1 && cb2.openpic_level == false);

	/* Verify SCC8530 restored Rx queue bytes. */
	assert(SCCRead(&m2.scc(), 0xF3012006u, 1) == 0x41u);
	assert(SCCRead(&m2.scc(), 0xF3012006u, 1) == 0x42u);

	/* Verify ADBStub restored moved addresses & handlers. */
	assert(ADBStubCommand(&m2.adb(), 0x5Fu, NULL, 0, adb_reply, sizeof(adb_reply)) == 2);
	assert(adb_reply[0] == 5 && adb_reply[1] == 1);
	assert(ADBStubCommand(&m2.adb(), 0x3Fu, NULL, 0, adb_reply, sizeof(adb_reply)) == 2);
	assert(adb_reply[0] == 3 && adb_reply[1] == 4);

	/* Verify restored timers fire EXACTLY ONCE (not 0x, not 2x) as EventScheduler advances! */
	/* Advance +20 us -> Cuda SR timer fires ONCE; stale timer must NEVER fire! */
	clk2.now_ns += CUDA_SR_DELAY_NS;
	sched2.run_due_events();
	assert(stale_fired == 0);
	assert(cb2.sr_latches == 1);
	assert((m2.via().ifr_latched & 0x04u) != 0);
	/* Run again at same time -> must NOT double-fire */
	sched2.run_due_events();
	assert(cb2.sr_latches == 1);

	/* Advance to +990 us (1000 us total from original StartProducers) -> OHCI frame fires ONCE */
	const uint64_t hcca_before = m2.usb_ohci().hcca_frame_writes;
	clk2.now_ns += (1000000ull - 10000ull - CUDA_SR_DELAY_NS);
	sched2.run_due_events();
	assert(m2.usb_ohci().hcca_frame_writes == hcca_before + 1);
	assert((m2.usb_ohci().intstatus & OHCI_INT_SF) != 0);

	/* Advance past VIA T1 (~1 ms) -> T1 latches IFR_T1 (0x40) ONCE */
	m2.via().ifr_latched &= ~(0x40u | 0x20u);
	clk2.now_ns += 50000ull; /* total ~1.05 ms */
	sched2.run_due_events();
	assert(m2.via().t1_state == VIA_TIMER_FIRED);
	assert((m2.via().ifr_latched & 0x40u) != 0);
	assert(m2.via().t2_state == VIA_TIMER_RUNNING);
	/* Acknowledge T1 and advance another 50 us -> T1 must NOT double-fire! */
	VIAWrite(&m2.via(), 0xF3016000u + 13u * 0x200u, 1, 0x40u);
	clk2.now_ns += 50000ull;
	sched2.run_due_events();
	assert((m2.via().ifr_latched & 0x40u) == 0);

	/* Advance past VIA T2 (~2 ms) -> T2 latches IFR_T2 (0x20) ONCE */
	clk2.now_ns += 1000000ull; /* total ~2.1 ms */
	sched2.run_due_events();
	assert(m2.via().t2_state == VIA_TIMER_FIRED);
	assert((m2.via().ifr_latched & 0x20u) != 0);
	VIAWrite(&m2.via(), 0xF3016000u + 13u * 0x200u, 1, 0x20u);
	clk2.now_ns += 100000ull;
	sched2.run_due_events();
	assert((m2.via().ifr_latched & 0x20u) == 0);

	/* Advance to Display VBL deadline (16,625,000 ns - 10,000 ns elapsed before save) */
	const uint64_t vbl_before = m2.display().vbl_ticks;
	clk2.now_ns = 90000000000ull + (16625000ull - 10000ull);
	sched2.run_due_events();
	assert(m2.display().vbl_ticks == vbl_before + 1);
	assert(NSDisplayIRQAsserted(&m2.display()));
	assert(cb2.display_irqs == 1);

	/* Verify EventScheduler::ResetAndClearAll clears everything cleanly */
	assert(sched2.PendingCount() > 0);
	sched2.ResetAndClearAll();
	assert(sched2.PendingCount() == 0);
	assert(sched2.CurrentTimeNS() == clk2.now_ns);
}

/* ---- Test 5: PMU profile SR timer fires exactly once after LoadState ---- */
static void test_pmu_timer_exact_once()
{
	FakeClock clk1 = { 2000000000ull, 3800000000u };
	EventScheduler sched1;
	DummyCallbacks cb1 = {};
	SrLatchCtx sr_ctx1 = {};
	HostBatteryStore bat1;
	NewWorldMachine m1;
	configure_full_machine(m1, clk1, sched1, cb1, sr_ctx1, true, &bat1);

	/* Enable VIA IER.SR, write PMU command to SR, and pull TREQ low on ORB to arm PMU SR timer */
	VIAWrite(&m1.via(), 0xF3016000u + 14u * 0x200u, 1, 0x80u | 0x04u);
	VIAWrite(&m1.via(), 0xF3016000u + 11u * 0x200u, 1, 0x10u);
	VIAWrite(&m1.via(), 0xF3016000u + 10u * 0x200u, 1, PMU_GET_VERSION);
	VIAWrite(&m1.via(), 0xF3016000u + 0u * 0x200u, 1, 0x00u);
	assert(m1.pmu().sr_int_pending == 1);

	DeviceStateWriter w1;
	assert(m1.SaveState(w1) && w1.Finalized());

	FakeClock clk2 = { 70000000000ull, 3800000000u };
	EventScheduler sched2;
	DummyCallbacks cb2 = {};
	SrLatchCtx sr_ctx2 = {};
	HostBatteryStore bat2;
	NewWorldMachine m2;
	configure_full_machine(m2, clk2, sched2, cb2, sr_ctx2, true, &bat2);

	DeviceStateReader r1(w1.Data());
	assert(m2.LoadState(r1, clk2.now_ns) && r1.AtEnd());

	DeviceStateWriter w2;
	assert(m2.SaveState(w2) && w2.Finalized());
	assert(w1.Data() == w2.Data());

	/* Advance past PMU_SR_DELAY_NS -> fires EXACTLY ONCE */
	assert(cb2.sr_latches == 0);
	clk2.now_ns += PMU_SR_DELAY_NS;
	sched2.run_due_events();
	assert(cb2.sr_latches == 1);
	assert(m2.pmu().sr_int_pending == 0);
	assert((m2.via().ifr_latched & 0x04u) != 0);
	clk2.now_ns += PMU_SR_DELAY_NS;
	sched2.run_due_events();
	assert(cb2.sr_latches == 1);
}

/* ---- Test 6: HasInFlightDMA() accuracy ---- */
static void test_has_inflight_dma()
{
	FakeClock clk = { 1000000ull, 3800000000u };
	EventScheduler sched;
	DummyCallbacks cb = {};
	SrLatchCtx sr_ctx = {};
	HostBatteryStore bat;
	NewWorldMachine m;
	configure_full_machine(m, clk, sched, cb, sr_ctx, false, &bat);

	/* Idle machine: no DMA in flight */
	assert(!m.HasInFlightDMA());

	/* 1. ATA fixed-disk DMA active */
	m.ata().dma_active = 1;
	assert(m.HasInFlightDMA());
	m.ata().dma_active = 0;
	assert(!m.HasInFlightDMA());

	/* 2. Embedded ATAPI packet DMA active */
	m.ata().atapi.dma_mode = 1;
	m.ata().atapi.xfer_active = 1;
	assert(m.HasInFlightDMA());
	m.ata().atapi.dma_mode = 0;
	m.ata().atapi.xfer_active = 0;
	assert(!m.HasInFlightDMA());

	/* 3. DBDMA channel RUN|ACTIVE */
	m.ata_dbdma().regs[DBDMA_REG_STATUS >> 2] = DBDMA_RUN | DBDMA_ACTIVE;
	assert(m.HasInFlightDMA());
	/* Paused DBDMA channel is NOT actively executing */
	m.ata_dbdma().regs[DBDMA_REG_STATUS >> 2] = DBDMA_RUN | DBDMA_ACTIVE | DBDMA_PAUSE;
	assert(!m.HasInFlightDMA());
	/* Waiting DBDMA completion IS in flight */
	m.ata_dbdma().waiting = 1;
	assert(m.HasInFlightDMA());
	m.ata_dbdma().waiting = 0;
	m.ata_dbdma().regs[DBDMA_REG_STATUS >> 2] = 0;
	assert(!m.HasInFlightDMA());

	/* 4. OHCI pending done_head / active control transfer */
	m.usb_ohci().done_head = 0x00500000u;
	assert(m.HasInFlightDMA());
	m.usb_ohci().done_head = 0;
	m.usb_ohci().control_active = 1;
	assert(m.HasInFlightDMA());
	m.usb_ohci().control_active = 0;
	assert(!m.HasInFlightDMA());
}

/* ---- Test 7: Corrupt / truncated / version-mismatched streams fail closed ---- */
static void test_corrupt_streams_fail_closed()
{
	FakeClock clk = { 1000000ull, 3800000000u };
	EventScheduler sched;
	DummyCallbacks cb = {};
	SrLatchCtx sr_ctx = {};
	HostBatteryStore bat;
	NewWorldMachine m;
	configure_full_machine(m, clk, sched, cb, sr_ctx, false, &bat);

	DeviceStateWriter w;
	assert(m.SaveState(w) && w.Finalized());
	const std::vector<uint8_t> good = w.Data();
	assert(good.size() > 64);

	/* Truncations at header, mid-stream, and 1 byte short */
	const size_t cut_points[] = { 0, 1, 4, 11, 12, 32, good.size() / 2, good.size() - 1 };
	for (size_t i = 0; i < sizeof(cut_points) / sizeof(cut_points[0]); ++i) {
		DeviceStateReader r(good.empty() ? NULL : &good[0], cut_points[i]);
		assert(!m.LoadState(r, clk.now_ns));
	}

	/* Legacy UHM0 v1 is valid only under rollback. A different descriptor
	 * version or malformed protocol must never reach live TD processing. */
	size_t pos = 0;
	while (pos + 15 <= good.size() && memcmp(&good[pos], "UHM0", 4)) ++pos;
	assert(pos + 15 <= good.size());
	assert(good[pos + 4] == (usb_hid_mouse_wide() ? 2 : 1));
	for (int field : {4, 14}) {
		std::vector<uint8_t> bad = good;
		bad[pos + field] = field == 4 ? 3 - good[pos + 4] : 2;
		DeviceStateReader r(bad);
		assert(!m.LoadState(r, clk.now_ns));
	}

	/* Outer tag mismatch */
	{
		std::vector<uint8_t> bad = good;
		bad[0] ^= 0xFFu;
		DeviceStateReader r(bad);
		assert(!m.LoadState(r, clk.now_ns));
	}

	/* Outer version mismatch */
	{
		std::vector<uint8_t> bad = good;
		bad[4] = 99u;
		DeviceStateReader r(bad);
		assert(!m.LoadState(r, clk.now_ns));
	}

	/* Invalid bool byte (0x02) inside outer payload */
	{
		std::vector<uint8_t> bad = good;
		/* Byte offset 12 (header) + 4 (usb_hid_ready_ticks_) = 16 (usb_hid_mouse_connected_) */
		bad[16] = 2u;
		DeviceStateReader r(bad);
		assert(!m.LoadState(r, clk.now_ns));
	}

	/* Nested sub-block version mismatch (first sub-block = SCC0) */
	{
		std::vector<uint8_t> bad = good;
		/* Outer header(12) + u32(4)+bool(1)+u32(4)+bool(1)+bool(1)+3*(bool+u64)(27) = 50;
		 * SCC0 tag at 50..53, version at 54..55 */
		assert(bad[50] == 'S' && bad[51] == 'C' && bad[52] == 'C' && bad[53] == '0');
		bad[54] = 2u;
		DeviceStateReader r(bad);
		assert(!m.LoadState(r, clk.now_ns));
	}

	/* GuestClock invalid mode rejected */
	{
		GuestClock g;
		GuestClockInit(&g, 0, 0, 0, 0, 0);
		DeviceStateWriter gw;
		assert(g.SaveState(gw) && gw.Finalized());
		std::vector<uint8_t> bad = gw.Data();
		bad[12] = GUEST_CLOCK_MODE_INVALID;
		DeviceStateReader r(bad);
		assert(!g.LoadState(r, 0, 0));
	}

	/* Standalone GMAC corrupt tx_size (> GMAC_MAX_PACKET) and mismatched masks rejected */
	{
		Gmac g;
		const uint8_t mac[6] = GMAC_DEFAULT_MAC_INIT;
		GmacReset(&g, PCI_GMAC_BAR0_BASE, mac);
		DeviceStateWriter gw;
		assert(g.SaveState(gw) && gw.Finalized());
		std::vector<uint8_t> bad = gw.Data();
		/* header(12) + base(4) + mac(6) + phy(4) + link(1) + irq(1) + rxm(4) + txm(4) = 36 */
		bad[36] = 0xFFu;
		bad[37] = 0xFFu;
		DeviceStateReader r(bad);
		assert(!g.LoadState(r));

		std::vector<uint8_t> bad_mask = gw.Data();
		bad_mask[32] = 0x02u; /* non-power-of-two tx_mask */
		bad_mask[33] = 0x00u;
		bad_mask[34] = 0x00u;
		bad_mask[35] = 0x00u;
		DeviceStateReader rm(bad_mask);
		assert(!g.LoadState(rm));
	}

	/* Standalone ATAPI corrupt static continuation (blocks_left==0 && bytes_remaining!=0)
	 * and invalid logical_block_size==0 on configured device rejected */
	{
		AtapiDevice a_src, a_dst;
		AtapiReset(&a_src, ATAPI_CORE99_BASE, NULL);
		AtapiReset(&a_dst, ATAPI_CORE99_BASE, NULL);
		a_src.xfer_active = 1;
		a_src.blocks_left = 0;
		a_src.bytes_remaining = 4096u;
		DeviceStateWriter aw;
		assert(a_src.SaveState(aw) && aw.Finalized());
		DeviceStateReader ar(aw.Data());
		assert(!a_dst.LoadState(ar));

		AtapiReset(&a_src, ATAPI_CORE99_BASE, NULL);
		a_src.logical_block_size = 0;
		DeviceStateWriter aw2;
		assert(a_src.SaveState(aw2) && aw2.Finalized());
		DeviceStateReader ar2(aw2.Data());
		assert(!a_dst.LoadState(ar2));
	}

	/* In-flight ATA fixed-disk DMA rejected by SaveState */
	{
		AtaDevice a;
		AtaReset(&a, ATA_CORE99_BASE, NULL);
		a.dma_active = 1;
		DeviceStateWriter aw;
		assert(!a.SaveState(aw));
	}
}

} // namespace

int main()
{
	test_virt_clock_roundtrip();
	test_guest_clock_roundtrip();
	test_frontend_devices_roundtrip();
	test_newworld_machine_roundtrip_and_timers();
	test_pmu_timer_exact_once();
	test_has_inflight_dma();
	test_corrupt_streams_fail_closed();
	printf("test_newworld_device_save_restore: PASS\n");
	return 0;
}
