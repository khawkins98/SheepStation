/*
 *  test_dev_usb_ohci.cpp - Unit tests for the OHCI host controller and HID transport.
 *
 *  Register-level, no emulator / no boot. Vectors pin VALUES, not echoes: the
 *  power-on signature (revision, functional state, frame interval), the root-hub
 *  descriptor derived from NDP, the self-clearing HCR reset, RW1C interrupt-status
 *  and set/clear interrupt-enable semantics, the clock-driven frame counter and
 *  frame-remaining downcounter, and -- the load-bearing ones -- the EMPTY-BUS
 *  INVARIANTS: no port ever reports a connection, HcDoneHead is always 0, and a
 *  driver doorbell (CLF/BLF) completes nothing. With an explicitly bound mouse they
 *  additionally drive EP0 enumeration and periodic EP1 reports through real LE ED/TDs,
 *  including ACK/NAK/STALL, HCCA done-head/WDH, and malformed-list bounds.
 */
#include "dev_usb_ohci.h"
#include "usb_mass_storage.h"
#include "../../include/usb_hid_mouse.h"
#include "../../include/native_pointer_trace.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

#define BASE USB_OHCI_CORE99_BASE

/* Injectable clock: tests drive time explicitly, so every read is deterministic. */
static uint64_t g_now_ns = 0;
static uint64_t test_now_ns(void *opaque) { (void)opaque; return g_now_ns; }
static int g_irq_edges = 0;
static bool g_irq_level = false;
static uint8_t g_dma[0x10000];
static uint32_t g_dma_base = 0x00100000u;
static void test_irq(void *, bool asserted)
{
	g_irq_edges++;
	g_irq_level = asserted;
}
static int test_memory(void *, uint32_t addr, void *buf, size_t len, int write)
{
	if (addr < g_dma_base || addr + len < addr ||
	    addr + len > g_dma_base + sizeof g_dma)
		return -1;
	uint8_t *p = g_dma + (addr - g_dma_base);
	if (write) memcpy(p, buf, len);
	else       memcpy(buf, p, len);
	return 0;
}

static uint32_t rd(UsbOhci *u, uint32_t off)
{
	return (uint32_t)UsbOhciRead(u, BASE + off, 4);
}
static void wr(UsbOhci *u, uint32_t off, uint32_t v)
{
	UsbOhciWrite(u, BASE + off, 4, v);
}

static void le32(uint32_t addr, uint32_t v)
{
	uint8_t *p = g_dma + (addr - g_dma_base);
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint32_t get32(uint32_t addr)
{
	const uint8_t *p = g_dma + (addr - g_dma_base);
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static const uint32_t HCCA = 0x00100000u;
static const uint32_t ED = 0x00100200u;
static const uint32_t TD0 = 0x00100300u;
static const uint32_t BUF = 0x00101000u;

static void put_ed(uint32_t control, uint32_t head, uint32_t tail, uint32_t next)
{
	le32(ED, control); le32(ED + 4, tail); le32(ED + 8, head); le32(ED + 12, next);
}
static void put_td(uint32_t addr, uint32_t control, uint32_t cbp,
	               uint32_t next, uint32_t be)
{
	/* Mac OS's live UIM initializes CC to zero; ED HeadP != TailP is ownership. */
	le32(addr, control); le32(addr + 4, cbp);
	le32(addr + 8, next); le32(addr + 12, be);
}

/* Queue one complete EP0 transaction. The setup packet is at BUF; an optional IN
 * data stage follows, then the opposite-direction zero-length status TD. */
static void queue_control(UsbOhci *u, unsigned address, const uint8_t setup[8],
	                      unsigned data_len)
{
	memcpy(g_dma + (BUF - g_dma_base), setup, 8);
	const uint32_t data_td = TD0 + 0x10u;
	const uint32_t status_td = TD0 + (data_len ? 0x20u : 0x10u);
	const uint32_t tail = status_td + 0x10u;
	put_td(TD0, 0x02000000u, BUF, data_len ? data_td : status_td, BUF + 7u);
	if (data_len)
		put_td(data_td, 0x03100000u, BUF + 0x100u, status_td,
		       BUF + 0x100u + data_len - 1u); /* DATA1, IN */
	put_td(status_td, data_len ? 0x03080000u : 0x03100000u,
	       0, tail, 0); /* status OUT after IN data; otherwise IN */
	put_ed(address | (8u << 16), TD0, tail, 0);
	wr(u, OHCI_CTRLHEADED, ED);
	wr(u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_CLF);
	UsbOhciFrameTick(u);
}

static void test_hid_report_dma_transaction(void)
{
	// Healthy delivery, first-page failure, and partial write before second-page
	// failure must converge to the same two reports, without losing a rapid click.
	for (int failure = -1; failure < 2; ++failure) {
		UsbOhci u; UsbHidMouse mouse;
		memset(g_dma, 0, sizeof g_dma);
		UsbOhciReset(&u, BASE, test_now_ns, NULL);
		UsbOhciBindMemory(&u, test_memory, NULL);
		UsbOhciBindHidMouse(&u, &mouse, 0);
		UsbOhciSetPortConnected(&u, 0, true, false);
		wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_PES);
		// Explicit configured-device fixture; enumeration is covered separately.
		mouse.address = 3;
		mouse.configured = 1;
		NsPointerTrace trace = {};
		NsNativePointerToken token = { 45, 1000, 7, 9, true };
		ns_pointer_trace_target(&trace, &token, 200, -150, true, 0);
		mouse.pointer_trace = &trace;
		wr(&u, OHCI_HCCA, HCCA);
		wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL | 0x04u);
		for (unsigned i = 0; i < 32; ++i) le32(HCCA + i * 4u, ED);
		usb_hid_mouse_motion(&mouse, 200, -150);
		usb_hid_mouse_buttons(&mouse, 1);
		usb_hid_mouse_buttons(&mouse, 0);
		const UsbHidMouse before = mouse;
		const uint32_t tail = TD0 + 0x10u;
		const uint32_t ed_control = 3u | (1u << 7) | (2u << 11) | (8u << 16);
		const uint32_t buffer = BUF + 0x300u;
		if (usb_hid_mouse_wide()) {
			// A stale three-byte TD must NAK without consuming the click.
			memset(g_dma + buffer - g_dma_base, 0xa5, 6);
			put_td(TD0, 0x03140000u, buffer, tail, buffer + 2u);
			put_ed(ed_control, TD0, tail, 0);
			UsbOhciFrameTick(&u);
			CHECK(u.tds_completed == 0 && !memcmp(&mouse, &before, sizeof mouse));
			CHECK(g_dma[buffer - g_dma_base] == 0xa5 && trace.commits == 0);
			put_td(TD0, 0x03140000u, buffer, tail, buffer + 4u);
			UsbOhciFrameTick(&u);
			const uint8_t bytes[] = {1, 200, 0, 106, 255, 0xa5};
			CHECK(!memcmp(g_dma + buffer - g_dma_base, bytes, sizeof bytes));
			CHECK(mouse.last_td_len == 5 && mouse.reports_sent == 1 && trace.commits == 1);
			CHECK(trace.rows[trace.used - 1].dy_hi == 255);
			return;
		}
		if (failure >= 0) {
			const uint32_t outside = g_dma_base + sizeof g_dma;
			const uint32_t cbp = failure == 0 ? outside : BUF + 0xfffu;
			const uint32_t be = failure == 0 ? outside + 2u : outside + 1u;
			put_td(TD0, 0x03140000u, cbp, tail, be);
			put_ed(ed_control, TD0, tail, 0);
			UsbOhciFrameTick(&u);
			CHECK(u.dma_failures == 1);
			CHECK(u.tds_completed == 0);
			CHECK((get32(ED + 8u) & ~0xfu) == TD0);
			CHECK(memcmp(&mouse, &before, sizeof mouse) == 0);
			CHECK(mouse.reports_sent == 0 && mouse.button_queue.transitions_out == 0);
			CHECK(trace.commits == 0 && trace.committed_report == 0);
			if (failure == 1)
				CHECK(g_dma[cbp - g_dma_base] == 1); // partial DMA is not report consumption
		}
		UsbHidMouse expected = before;
		expected.last_td_len = 8;
		uint8_t expected_report[3];
		CHECK(usb_hid_mouse_report(&expected, expected_report, 3) == 3);
		CHECK(expected_report[0] == 1 && (int8_t)expected_report[1] == 127 &&
		      (int8_t)expected_report[2] == -127);
		put_td(TD0, 0x03140000u, buffer, tail, buffer + 7u);
		put_ed(ed_control, TD0, tail, 0);
		UsbOhciFrameTick(&u);
		CHECK(memcmp(g_dma + buffer - g_dma_base, expected_report, 3) == 0);
		CHECK(memcmp(&mouse, &expected, sizeof mouse) == 0);
		CHECK(mouse.reports_sent == 1 && mouse.button_queue.transitions_out == 1);
		CHECK(trace.commits == 1 && trace.committed_report == 1);
		const NsPointerTraceRecord &committed = trace.rows[trace.used - 1];
		CHECK(committed.kind == NS_PTR_COMMIT && committed.report_length == 3);
		CHECK(committed.buttons == expected_report[0] && committed.dx_byte == expected_report[1] &&
		      committed.dy_byte == expected_report[2]);
		CHECK(committed.pending_x == 200 && committed.pending_y == -150 &&
		      committed.remaining_x == 73 && committed.remaining_y == -23);
		CHECK(mouse.dx == 73 && mouse.dy == -23 && mouse.last_buttons == 1);
		CHECK(u.tds_completed == 1);

		CHECK(usb_hid_mouse_report(&expected, expected_report, 3) == 3);
		CHECK(expected_report[0] == 0 && (int8_t)expected_report[1] == 73 &&
		      (int8_t)expected_report[2] == -23);
		put_td(TD0, 0x03140000u, buffer, tail, buffer + 7u);
		put_ed(ed_control, TD0, tail, 0);
		UsbOhciFrameTick(&u);
		CHECK(memcmp(g_dma + buffer - g_dma_base, expected_report, 3) == 0);
		CHECK(memcmp(&mouse, &expected, sizeof mouse) == 0);
		CHECK(mouse.reports_sent == 2 && mouse.button_queue.transitions_out == 2);
		CHECK(trace.commits == 2 && trace.committed_report == 2);
		CHECK(mouse.dx == 0 && mouse.dy == 0 && mouse.last_buttons == 0);
		CHECK(mouse.units_out == 350);

		memset(g_dma + buffer - g_dma_base, 0xa5, 3);
		put_td(TD0, 0x03140000u, buffer, tail, buffer + 7u);
		put_ed(ed_control, TD0, tail, 0);
		UsbOhciFrameTick(&u);
		CHECK(u.td_naks == 1 && u.tds_completed == 2);
		CHECK(memcmp(&mouse, &expected, sizeof mouse) == 0);
		CHECK(g_dma[buffer - g_dma_base] == 0xa5);

		if (failure == -1) {
			// An overflowed queue can drain to its current state. The next quiet
			// NAK clears needs_convergence even though it emits no report. Losing
			// that maintenance would cause the following rapid click to overflow
			// again and disappear without ever reaching the guest.
			const uint64_t reports_before = mouse.reports_sent;
			for (unsigned edge = 0; edge < MOUSE_BUTTON_QUEUE_CAPACITY + 2; ++edge)
				usb_hid_mouse_buttons(&mouse, edge % 2 == 0 ? 1 : 0);
			CHECK(mouse.button_queue.needs_convergence && mouse.button_queue.current == 0);
			auto poll_buttons = [&]() {
				memset(g_dma + buffer - g_dma_base, 0xa5, 3);
				put_td(TD0, 0x03140000u, buffer, tail, buffer + 7u);
				put_ed(ed_control, TD0, tail, 0);
				UsbOhciFrameTick(&u);
				return g_dma[buffer - g_dma_base];
			};
			for (unsigned edge = 0; edge < MOUSE_BUTTON_QUEUE_CAPACITY; ++edge)
				CHECK(poll_buttons() == (edge % 2 == 0 ? 1 : 0));
			CHECK(mouse.button_queue.count == 0 && mouse.button_queue.needs_convergence);
			CHECK(poll_buttons() == 0xa5); // no DMA on the quiet NAK
			CHECK(!mouse.button_queue.needs_convergence);
			CHECK(mouse.reports_sent == reports_before + MOUSE_BUTTON_QUEUE_CAPACITY);
			const uint64_t dropped_before = mouse.button_queue.overflow_dropped;
			usb_hid_mouse_buttons(&mouse, 1);
			usb_hid_mouse_buttons(&mouse, 0);
			CHECK(poll_buttons() == 1);
			CHECK(poll_buttons() == 0);
			CHECK(mouse.button_queue.overflow_dropped == dropped_before);
			CHECK(mouse.reports_sent == reports_before + MOUSE_BUTTON_QUEUE_CAPACITY + 2);
		}
		wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_HCR);
		CHECK(!trace.active && mouse.pointer_trace == &trace);
		CHECK(trace.rows[trace.used - 1].reason == NS_PTR_RESET);
		// Ignored reset/disable requests do not create transport generations.
		token.sequence = 46;
		ns_pointer_trace_target(&trace, &token, 45, 88, true, 0);
		const unsigned before_port = trace.generation;
		wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_CCS); // PES is already clear
		CHECK(trace.active && trace.generation == before_port);
		wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_LSDA); // power off: real transition
		CHECK(!trace.active);
		token.sequence = 47;
		ns_pointer_trace_target(&trace, &token, 50, 90, true, 0);
		const unsigned unpowered = trace.generation;
		wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_PRS); // ignored while unpowered
		CHECK(trace.active && trace.generation == unpowered && mouse.pointer_trace == &trace);
		wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_PPS);
		wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_PRS); // actual initialized HID reset
		CHECK(!trace.active && mouse.pointer_trace == &trace && mouse.configured == 0);
		CHECK(trace.rows[trace.used - 1].reason == NS_PTR_PORT);
		wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL);
		for (unsigned tick = 0; tick < 10; ++tick) UsbOhciFrameTick(&u);
		mouse.address = 3; mouse.configured = 1;
		token.sequence = 48;
		ns_pointer_trace_target(&trace, &token, 60, 100, true, 0);
		wr(&u, OHCI_HCCA, HCCA); wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL | 0x04u);
		for (unsigned slot = 0; slot < 32; ++slot) le32(HCCA + slot * 4u, ED);
		usb_hid_mouse_motion(&mouse, 1, 3);
		put_td(TD0, 0x03140000u, buffer, tail, buffer + 7u); put_ed(ed_control, TD0, tail, 0);
		UsbOhciFrameTick(&u);
		CHECK(trace.commits == 1 && trace.rows[trace.used - 1].kind == NS_PTR_COMMIT);
		CHECK(trace.rows[trace.used - 1].dx_byte == 1 && trace.rows[trace.used - 1].dy_byte == 3);
	}
}

static void test_transfer_engine(void)
{
	UsbOhci u; UsbHidMouse mouse;
	memset(g_dma, 0, sizeof g_dma);
	usb_hid_mouse_reset(&mouse);
	g_now_ns = 0;
	UsbOhciReset(&u, BASE, test_now_ns, NULL);
	UsbOhciBindMemory(&u, test_memory, NULL);
	g_irq_edges = 0; g_irq_level = false;
	UsbOhciBindIRQOutput(&u, test_irq, NULL);
	UsbOhciBindHidMouse(&u, &mouse, 0);
	CHECK((u.portstatus[0] & OHCI_PORT_CCS) == 0); /* binding is not early hotplug */
	UsbOhciSetPortConnected(&u, 0, true, false);
	/* Guest acknowledges connect-change and resets/enables the physical port. */
	wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_CSC);
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL | 0x14u); /* CLE + PLE */
	wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_PRS);
	for (unsigned i = 0; i < 10; i++) UsbOhciFrameTick(&u);
	wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_PRSC | OHCI_PORT_PESC);
	wr(&u, OHCI_HCCA, HCCA);
	wr(&u, OHCI_INTENABLE, OHCI_INT_MIE | OHCI_INT_WDH);

	/* GET_DESCRIPTOR(device): setup/data/status all ACK, bytes land in guest DMA,
	 * done head is written to HCCA and WDH is asserted. */
	const uint8_t get_device[8] = {0x80, UHM_REQ_GET_DESCRIPTOR, 0, 1, 0, 0, 18, 0};
	queue_control(&u, 0, get_device, 18);
	CHECK(g_dma[BUF + 0x100u - g_dma_base] == 18);
	CHECK(g_dma[BUF + 0x101u - g_dma_base] == UHM_DESC_DEVICE);
	CHECK(((get32(TD0) >> 28) & 15u) == 0);
	CHECK(((get32(TD0 + 0x10u) >> 28) & 15u) == 0);
	CHECK(((get32(TD0 + 0x20u) >> 28) & 15u) == 0);
	CHECK(get32(HCCA + 0x84u) == TD0 + 0x20u);
	CHECK((u.intstatus & OHCI_INT_WDH) != 0 && g_irq_level);
	CHECK(u.tds_completed == 3 && u.td_stalls == 0);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);

	/* SET_ADDRESS is accepted at address zero through its status stage. */
	const uint8_t set_address[8] = {0x00, UHM_REQ_SET_ADDRESS, 3, 0, 0, 0, 0, 0};
	/* An enabled auxiliary interrupt is encoded in HCCA DoneHead bit 0 so the
	 * HCD's fast ISR path knows to read HcInterruptStatus as well. */
	u.intstatus |= OHCI_INT_RHSC;
	wr(&u, OHCI_INTENABLE, OHCI_INT_RHSC);
	queue_control(&u, 0, set_address, 0);
	CHECK(mouse.address == 3);
	CHECK(((get32(TD0 + 0x10u) >> 28) & 15u) == 0);
	CHECK(get32(HCCA + 0x84u) == (TD0 + 0x10u) + 1u);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_RHSC);
	wr(&u, OHCI_INTDISABLE, OHCI_INT_RHSC);

	/* Fetch the full configuration at the assigned address, then configure it. */
	const uint8_t get_config[8] = {0x80, UHM_REQ_GET_DESCRIPTOR, 0, 2, 0, 0,
	                               UHM_CONFIG_TOTAL_LEN, 0};
	queue_control(&u, 3, get_config, UHM_CONFIG_TOTAL_LEN);
	CHECK(g_dma[BUF + 0x100u - g_dma_base] == 9);
	CHECK(g_dma[BUF + 0x101u - g_dma_base] == UHM_DESC_CONFIG);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);

	/* CurrentED is an HC continuation, not an echo of CLF. Software may initialize
	 * it while CLE=0; after CLE is enabled, the list runs with CLF clear. */
	const uint32_t resume_td = TD0 + 0x40u, resume_tail = resume_td + 0x10u;
	memcpy(g_dma + (BUF - g_dma_base), get_device, 8);
	put_td(resume_td, 0x02000000u, BUF, resume_tail, BUF + 7u);
	put_ed(3u | (8u << 16), resume_td, resume_tail, 0);
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL); /* CLE off permits CurrentED write */
	wr(&u, OHCI_CTRLCURRENTED, ED);
	CHECK((rd(&u, OHCI_CMDSTATUS) & OHCI_CMDSTATUS_CLF) == 0);
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL | 0x10u);
	UsbOhciFrameTick(&u);
	CHECK(((get32(resume_td) >> 28) & 15u) == 0);
	CHECK(rd(&u, OHCI_CTRLCURRENTED) == 0);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);

	/* A NAK advances CurrentED to list end and re-sets CLF. Fixing only the ED's
	 * address makes the next frame restart at Head without another HCD doorbell. */
	const uint32_t retry_td = TD0 + 0x60u, retry_tail = retry_td + 0x10u;
	put_td(retry_td, 0x02000000u, BUF, retry_tail, BUF + 7u);
	put_ed(4u | (8u << 16), retry_td, retry_tail, 0); /* mouse address is 3 */
	wr(&u, OHCI_CTRLHEADED, ED);
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_CLF);
	UsbOhciFrameTick(&u);
	CHECK((get32(ED + 8u) & ~0xfu) == retry_td);
	CHECK(rd(&u, OHCI_CTRLCURRENTED) == 0);
	CHECK((rd(&u, OHCI_CMDSTATUS) & OHCI_CMDSTATUS_CLF) != 0);
	le32(ED, 3u | (8u << 16));
	UsbOhciFrameTick(&u);
	CHECK(((get32(retry_td) >> 28) & 15u) == 0);
	CHECK((rd(&u, OHCI_CMDSTATUS) & OHCI_CMDSTATUS_CLF) == 0);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);

	const uint8_t set_config[8] = {0x00, UHM_REQ_SET_CONFIG, 1, 0, 0, 0, 0, 0};
	queue_control(&u, 3, set_config, 0);
	CHECK(mouse.configured == 1);

	// wLength requests a full report, but the control data TD has only three
	// bytes. The next guest byte must survive and EP0 must not drain EP1.
	const uint8_t get_report[8] = {0xa1, 1, 0, 1, 0, 0, 5, 0};
	uint8_t *reply = g_dma + (BUF + 0x100u - g_dma_base);
	memset(reply, 0xa5, 5);
	usb_hid_mouse_buttons(&mouse, 1);
	queue_control(&u, 3, get_report, 3);
	CHECK(reply[0] == 1 && !reply[1] && !reply[2] && reply[3] == 0xa5);
	CHECK(mouse.button_queue.count == 1 && mouse.reports_sent == 0);
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL | 0x14u); /* restore CLE + PLE */
	const uint32_t config_done = get32(HCCA + 0x84u);
	const uint64_t deferrals_before = u.done_write_deferrals;

	/* Periodic endpoint 1 IN: a real report ACKs and completes. All 32 HCCA slots
	 * point at the ED so the test is independent of frame-number selection. */
	for (unsigned i = 0; i < 32; i++) le32(HCCA + i * 4u, ED);
	const uint32_t int_td = TD0 + 0x80u, int_tail = int_td + 0x10u;
	put_td(int_td, 0x03140000u, BUF + 0x200u, int_tail, BUF + 0x207u);
	put_ed(3u | (1u << 7) | (2u << 11) | (8u << 16), int_td, int_tail, 0);
	usb_hid_mouse_motion(&mouse, 50, -40);
	UsbOhciFrameTick(&u);
	CHECK(((get32(int_td) >> 28) & 15u) == 0);
	CHECK((int8_t)g_dma[BUF + 0x201u - g_dma_base] == 50);
	const unsigned report_len = usb_hid_mouse_wide() ? 5 : 3;
	CHECK((int8_t)g_dma[BUF + 0x200u + (report_len == 5 ? 3 : 2) - g_dma_base] == -40);
	/* The report is shorter than an eight-byte TD. Rounding accepts the short
	 * packet, while CBP preserves its exact actual length for the Apple UIM. */
	CHECK(get32(int_td + 4u) == BUF + 0x200u + report_len);
	CHECK(mouse.units_out == mouse.units_in);
	/* The previous control DoneHead remains guest-owned while WDH is set. The
	 * interrupt TD stays in the controller's new queue instead of overwriting it. */
	CHECK(get32(HCCA + 0x84u) == config_done);
	CHECK(u.done_head == int_td);
	CHECK(u.done_write_deferrals > deferrals_before);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);
	UsbOhciFrameTick(&u);
	CHECK(get32(HCCA + 0x84u) == int_td);
	CHECK(u.done_head == 0);
	CHECK((u.intstatus & OHCI_INT_WDH) != 0);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);

	/* With no input, endpoint 1 NAKs: TD/ED ownership and done head do not move. */
	put_td(int_td, 0x03100000u, BUF + 0x200u, int_tail, BUF + 0x207u);
	put_ed(3u | (1u << 7) | (2u << 11) | (8u << 16), int_td, int_tail, 0);
	const uint64_t completed_before = u.tds_completed;
	const uint32_t hcca_done_before = get32(HCCA + 0x84u);
	UsbOhciFrameTick(&u);
	CHECK(((get32(int_td) >> 28) & 15u) == 0u); /* unchanged initial CC */
	CHECK((get32(ED + 8u) & ~0xfu) == int_td);
	CHECK(u.tds_completed == completed_before && u.td_naks != 0);
	CHECK(get32(HCCA + 0x84u) == hcca_done_before);

	/* DI=7 retires onto the internal Done Queue but neither publishes HCCA nor
	 * raises WDH. A later DI=0 TD links and publishes the whole queue. */
	const uint32_t di7_td = TD0 + 0xa0u, di0_td = TD0 + 0xc0u;
	const uint32_t di_tail = TD0 + 0xe0u;
	le32(HCCA + 0x84u, 0);
	put_td(di7_td, 0x03140000u | (7u << 21), BUF + 0x220u,
	       di_tail, BUF + 0x227u);
	put_ed(3u | (1u << 7) | (2u << 11) | (8u << 16), di7_td, di_tail, 0);
	usb_hid_mouse_motion(&mouse, 9, -4);
	UsbOhciFrameTick(&u);
	CHECK(u.done_head == di7_td && u.done_interrupt_delay == 7);
	CHECK(get32(HCCA + 0x84u) == 0 && (u.intstatus & OHCI_INT_WDH) == 0);
	UsbOhciFrameTick(&u);
	CHECK(u.done_head == di7_td && get32(HCCA + 0x84u) == 0);
	put_td(di0_td, 0x03140000u, BUF + 0x230u, di_tail, BUF + 0x237u);
	put_ed(3u | (1u << 7) | (2u << 11) | (8u << 16), di0_td, di_tail, 0);
	usb_hid_mouse_motion(&mouse, 2, 3);
	UsbOhciFrameTick(&u);
	CHECK(get32(HCCA + 0x84u) == di0_td);
	CHECK((get32(di0_td + 8u) & ~0xfu) == di7_td);
	CHECK((u.intstatus & OHCI_INT_WDH) != 0);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);

	/* DI=2 waits two following frame boundaries. The internal head remains visible
	 * through HcDoneHead but HCCA/WDH remain untouched until the counter expires. */
	const uint32_t di2_td = TD0 + 0x100u, di2_tail = di2_td + 0x10u;
	le32(HCCA + 0x84u, 0);
	put_td(di2_td, 0x03140000u | (2u << 21), BUF + 0x240u,
	       di2_tail, BUF + 0x247u);
	put_ed(3u | (1u << 7) | (2u << 11) | (8u << 16), di2_td, di2_tail, 0);
	usb_hid_mouse_motion(&mouse, 1, 1);
	UsbOhciFrameTick(&u);
	CHECK(u.done_head == di2_td && u.done_interrupt_delay == 2);
	CHECK(get32(HCCA + 0x84u) == 0);
	UsbOhciFrameTick(&u);
	CHECK(u.done_interrupt_delay == 1 && get32(HCCA + 0x84u) == 0);
	UsbOhciFrameTick(&u);
	CHECK(get32(HCCA + 0x84u) == di2_td);
	CHECK((u.intstatus & OHCI_INT_WDH) != 0);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);

	/* An unrounded short ACK retires as DATAUNDERRUN immediately even with DI=7.
	 * It advances CBP by the actual payload length and advances DATA1 carry to DATA0. */
	const uint32_t short_td = TD0 + 0x120u, short_tail = short_td + 0x10u;
	le32(HCCA + 0x84u, 0);
	put_td(short_td, (3u << 24) | (7u << 21), BUF + 0x260u,
	       short_tail, BUF + 0x267u);
	put_ed(3u | (1u << 7) | (2u << 11) | (8u << 16),
	       short_td | 2u, short_tail, 0);
	usb_hid_mouse_motion(&mouse, 5, -2);
	UsbOhciFrameTick(&u);
	CHECK(((get32(short_td) >> 28) & 15u) == 9u);
	CHECK(get32(short_td + 4u) == BUF + 0x260u + report_len);
	CHECK((get32(ED + 8u) & 3u) == 1u); /* Halt=1, Carry=DATA0 */
	CHECK(get32(HCCA + 0x84u) == short_td);
	CHECK((u.intstatus & OHCI_INT_WDH) != 0);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);

	/* Unsupported endpoint STALLs and halts its ED instead of silently succeeding. */
	put_td(int_td, 0x03100000u, BUF + 0x200u, int_tail, BUF + 0x207u);
	put_ed(3u | (2u << 7) | (2u << 11) | (8u << 16), int_td, int_tail, 0);
	UsbOhciFrameTick(&u);
	CHECK(((get32(int_td) >> 28) & 15u) == 4u); /* Stall */
	CHECK((get32(ED + 8u) & 1u) != 0);

	/* Malformed cyclic ED links are bounded; inaccessible DMA also returns without
	 * completing or following arbitrary memory. */
	put_ed(1u << 14, int_tail, int_tail, ED); /* skipped ED points to itself */
	const uint64_t malformed_before = u.malformed_lists;
	UsbOhciFrameTick(&u);
	CHECK(u.malformed_lists > malformed_before);
	for (unsigned i = 0; i < 32; i++) le32(HCCA + i * 4u, g_dma_base + sizeof g_dma);
	const uint64_t failures_before = u.dma_failures;
	UsbOhciFrameTick(&u);
	CHECK(u.dma_failures > failures_before);

	UsbOhciBindHidMouse(&u, NULL, 0);
	CHECK((u.portstatus[0] & OHCI_PORT_CCS) == 0);
}

static int storage_read(void *, uint64_t lba, uint8_t *buf)
{
	if (lba >= 8) return -1;
	memset(buf, (int)lba, USB_MSD_BLOCK_SIZE);
	return 0;
}
static int storage_read_fail(void *, uint64_t, uint8_t *) { return -1; }

static void test_mass_storage_bulk_adapter(void)
{
	UsbOhci u; UsbMassStorage storage;
	UsbMassStorageBackend backend = { NULL, storage_read, NULL, 8, false };
	memset(g_dma, 0, sizeof g_dma);
	UsbMassStorageReset(&storage, &backend);
	UsbOhciReset(&u, BASE, test_now_ns, NULL);
	UsbOhciBindMemory(&u, test_memory, NULL);
	/* Bulk registers may contain guest state even on the established HID-only
	 * path. Without a bound device, the controller must not consume BLF or touch
	 * guest DMA merely because bulk scheduling support is compiled in. */
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL | 0x20u);
	wr(&u, OHCI_BULKHEADED, g_dma_base + sizeof g_dma);
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_BLF);
	const uint64_t unbound_failures = u.dma_failures;
	UsbOhciFrameTick(&u);
	CHECK(u.dma_failures == unbound_failures);
	CHECK((u.cmdstatus & OHCI_CMDSTATUS_BLF) != 0 && u.bulk_current_ed == 0);
	/* End the isolated unbound control before constructing the bound schedule. */
	u.cmdstatus &= ~OHCI_CMDSTATUS_BLF;
	u.bulk_head_ed = 0;
	UsbOhciBindMassStorage(&u, &storage, 1);
	UsbOhciSetPortConnected(&u, 1, true, false);
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL | 0x20u); /* BLE */
	wr(&u, OHCI_RHPORTSTATUS1 + 4u, OHCI_PORT_PRS);
	for (unsigned i = 0; i < 10; i++) UsbOhciFrameTick(&u);
	/* Port reset returns the device to address/configuration zero. This adapter
	 * test begins after the separately tested control-enumeration sequence. */
	storage.address = 4; storage.configured = 1;

	const uint32_t bulk_ed = ED + 0x100u;
	const uint32_t cbw_td = TD0 + 0x200u, cbw_tail = cbw_td + 0x10u;
	uint8_t *cbw = g_dma + (BUF - g_dma_base);
	memset(cbw, 0, 31); memcpy(cbw, "USBC", 4);
	cbw[4] = 0x44; cbw[14] = 6; /* TEST UNIT READY, no data */
	put_td(cbw_td, 0, BUF, cbw_tail, BUF + 30u);
	/* Function 4, endpoint 1, OUT, 64-byte max packet. */
	le32(bulk_ed, 4u | (1u << 7) | (1u << 11) | (64u << 16));
	le32(bulk_ed + 4u, cbw_tail); le32(bulk_ed + 8u, cbw_td);
	le32(bulk_ed + 12u, 0);
	wr(&u, OHCI_BULKHEADED, bulk_ed);
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_BLF);
	UsbOhciFrameTick(&u);
	CHECK(storage.cbws == 1 && storage.command_status == 0);
	CHECK(((get32(cbw_td) >> 28) & 15u) == 0);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);

	const uint32_t csw_td = TD0 + 0x220u, csw_tail = csw_td + 0x10u;
	put_td(csw_td, 1u << 18, BUF + 0x100u, csw_tail, BUF + 0x13fu);
	/* Function 4, endpoint 2, IN, 64-byte max packet. */
	le32(bulk_ed, 4u | (2u << 7) | (2u << 11) | (64u << 16));
	le32(bulk_ed + 4u, csw_tail); le32(bulk_ed + 8u, csw_td);
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_BLF);
	UsbOhciFrameTick(&u);
	const uint8_t *csw = g_dma + (BUF + 0x100u - g_dma_base);
	CHECK(memcmp(csw, "USBS", 4) == 0 && csw[4] == 0x44 && csw[12] == 0);
	CHECK(storage.csws == 1 && get32(csw_td + 4u) == BUF + 0x10du);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);

	/* A backend read failure short-completes the data TD. Its CSW must remain
	 * reserved for the following IN TD instead of overwriting the retained data
	 * request on a retry. */
	UsbMassStorageBackend failed = { NULL, storage_read_fail, NULL, 8, false };
	UsbMassStorageReset(&storage, &failed); storage.address = 4; storage.configured = 1;
	memset(cbw, 0, 31); memcpy(cbw, "USBC", 4);
	cbw[4] = 0x55; cbw[8] = 0x00; cbw[9] = 0x02; cbw[12] = 0x80;
	cbw[14] = 10; cbw[15] = 0x28; cbw[22] = 0; cbw[23] = 1;
	put_td(cbw_td, 0, BUF, cbw_tail, BUF + 30u);
	le32(bulk_ed, 4u | (1u << 7) | (1u << 11) | (64u << 16));
	le32(bulk_ed + 4u, cbw_tail); le32(bulk_ed + 8u, cbw_td);
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_BLF); UsbOhciFrameTick(&u);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);

	const uint32_t data_td = TD0 + 0x240u, data_tail = data_td + 0x10u;
	memset(g_dma + (BUF + 0x180u - g_dma_base), 0xa5, 64);
	put_td(data_td, 1u << 18, BUF + 0x180u, data_tail, BUF + 0x1bfu);
	le32(bulk_ed, 4u | (2u << 7) | (2u << 11) | (64u << 16));
	le32(bulk_ed + 4u, data_tail); le32(bulk_ed + 8u, data_td);
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_BLF); UsbOhciFrameTick(&u);
	CHECK(((get32(data_td) >> 28) & 15u) == 0);
	CHECK(get32(data_td + 4u) == BUF + 0x180u);
	CHECK(memcmp(g_dma + (BUF + 0x180u - g_dma_base), "USBS", 4) != 0);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);

	put_td(csw_td, 1u << 18, BUF + 0x1c0u, csw_tail, BUF + 0x1ffu);
	le32(bulk_ed + 4u, csw_tail); le32(bulk_ed + 8u, csw_td);
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_BLF); UsbOhciFrameTick(&u);
	csw = g_dma + (BUF + 0x1c0u - g_dma_base);
	CHECK(memcmp(csw, "USBS", 4) == 0 && csw[4] == 0x55 && csw[12] == 1);
	CHECK(storage.backend_errors == 1 && storage.csws == 1);
}

static void test_mouse_remote_wakeup(void)
{
	UsbOhci u;
	UsbHidMouse m;
	uint8_t b[8];
	UsbOhciReset(&u, BASE, test_now_ns, NULL);
	usb_hid_mouse_reset(&m);
	UsbOhciBindHidMouse(&u, &m, 0);
	UsbOhciSetPortConnected(&u, 0, true, false);
	wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_PES);
	wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_CSC | OHCI_PORT_PESC);
	wr(&u, OHCI_INTSTATUS, 0xffffffffu);
	wr(&u, OHCI_INTENABLE, OHCI_INT_MIE | OHCI_INT_RD | OHCI_INT_RHSC);
	wr(&u, OHCI_CONTROL, OHCI_HCFS_SUSPEND);
	CHECK(!UsbOhciHidMouseWakeup(&u)); /* unconfigured */
	usb_hid_mouse_control(&m, 0, 9, 1, 0, 0, b, sizeof b);
	CHECK(!UsbOhciHidMouseWakeup(&u)); /* capability alone is not permission */
	usb_hid_mouse_control(&m, 0, 3, 1, 0, 0, b, sizeof b);
	usb_hid_mouse_buttons(&m, 1);
	usb_hid_mouse_motion(&m, 12, -7);
	CHECK(!UsbOhciHidMouseWakeup(&u)); /* less than 5 ms idle */
	g_now_ns += 5000000;
	CHECK(UsbOhciHidMouseWakeup(&u));
	CHECK((rd(&u, OHCI_CONTROL) & OHCI_HCFS_MASK) == OHCI_HCFS_RESUME);
	CHECK(rd(&u, OHCI_INTSTATUS) == OHCI_INT_RD);
	CHECK(u.irq_asserted);
	CHECK(u.remote_wakeups == 1);
	CHECK(!UsbOhciHidMouseWakeup(&u)); /* RESUME does not retrigger */
	CHECK(m.dx == 12 && m.dy == -7 && m.button_queue.count == 1);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_RD);
	CHECK(!u.irq_asserted);
	wr(&u, OHCI_CONTROL, OHCI_HCFS_RESET);
	CHECK(!UsbOhciHidMouseWakeup(&u));
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL);
	CHECK(!UsbOhciHidMouseWakeup(&u)); /* awake input is ordinary polling */
	u.portstatus[0] |= OHCI_PORT_PSS; /* isolate port-wake state; suspend command unmodelled */
	CHECK(rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_PSS);
	CHECK(UsbOhciHidMouseWakeup(&u));
	CHECK(!(rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_PSS));
	CHECK(rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_PSSC);
	CHECK(rd(&u, OHCI_INTSTATUS) == OHCI_INT_RHSC);
	wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_PSSC);
	u.portstatus[0] |= OHCI_PORT_PSS; /* isolate port-wake state; suspend command unmodelled */
	wr(&u, OHCI_CONTROL, OHCI_HCFS_SUSPEND);
	g_now_ns += 5000000;
	CHECK(UsbOhciHidMouseWakeup(&u));
	CHECK(rd(&u, OHCI_INTSTATUS) == OHCI_INT_RD); /* controller suspend wins */
	wr(&u, OHCI_CONTROL, OHCI_HCFS_SUSPEND);
	UsbOhciSetPortConnected(&u, 0, false, false);
	CHECK(!UsbOhciHidMouseWakeup(&u));
	UsbOhciBindHidMouse(&u, NULL, 0);
	CHECK(!UsbOhciHidMouseWakeup(&u));
}

/* A host power request must know that the guest sleeps or has just woken: Mac OS ignores
 * the Power key then. The register order is the one a 9.2.2 guest wrote at Sleep and wake. */
static void test_awake_for(void)
{
	const uint64_t settle = 10000000000ull;
	UsbOhci u;
	g_now_ns = 0;
	UsbOhciReset(&u, BASE, test_now_ns, NULL);
	CHECK(UsbOhciAwakeFor(&u, settle));           /* never started: nothing to wait for */
	g_now_ns = 1000000000ull;
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL);
	CHECK(UsbOhciAwakeFor(&u, settle));           /* start of a boot is not a wake */
	g_now_ns += 60000000000ull;
	wr(&u, OHCI_CONTROL, OHCI_HCFS_SUSPEND);
	CHECK(!UsbOhciAwakeFor(&u, 0));
	g_now_ns += 60000000000ull;                   /* time asleep is not time awake */
	CHECK(!UsbOhciAwakeFor(&u, settle));
	wr(&u, OHCI_CONTROL, OHCI_HCFS_RESUME);
	CHECK(!UsbOhciAwakeFor(&u, 0));
	g_now_ns += 20000000ull;
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL);
	CHECK(UsbOhciAwakeFor(&u, 0));
	CHECK(!UsbOhciAwakeFor(&u, settle));
	g_now_ns += settle - 1;
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL);  /* a rewrite does not restart the count */
	CHECK(!UsbOhciAwakeFor(&u, settle));
	g_now_ns += 1;
	CHECK(UsbOhciAwakeFor(&u, settle));
	wr(&u, OHCI_CONTROL, OHCI_HCFS_SUSPEND);      /* and again */
	CHECK(!UsbOhciAwakeFor(&u, 0));
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL);
	CHECK(!UsbOhciAwakeFor(&u, settle));
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_HCR);
	CHECK(UsbOhciAwakeFor(&u, settle));
}

static unsigned g_wake_count = 0;
static void test_wake(void *) { g_wake_count++; }

static void test_quiet_predicate_wake_and_hcca_coherence(void)
{
	UsbOhci u;
	UsbHidMouse m;
	UsbMassStorage s;
	UsbMassStorageBackend sb = {};
	g_now_ns = 0;
	g_wake_count = 0;
	memset(g_dma, 0, sizeof g_dma);
	UsbOhciReset(&u, BASE, test_now_ns, NULL);
	UsbOhciBindMemory(&u, test_memory, NULL);
	UsbOhciBindWakeOutput(&u, test_wake, NULL);
	UsbOhciBindHidMouse(&u, &m, 0);
	UsbMassStorageReset(&s, &sb);
	UsbOhciBindMassStorage(&u, &s, 1);

	/* Booted Mac OS 9.2.2 steady state: OPERATIONAL with PLE/CLE/BLE all enabled,
	 * HcInterruptEnable = MIE|WDH|RHSC (SF bit 2 MASKED OFF!). */
	wr(&u, OHCI_HCCA, g_dma_base);
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL | 0x3Cu);
	CHECK(g_wake_count == 1); /* RESET -> OPERATIONAL wakes */
	wr(&u, OHCI_INTENABLE, OHCI_INT_MIE | OHCI_INT_WDH | OHCI_INT_RHSC);
	CHECK(g_wake_count == 1); /* SF not set -> no wake */
	CHECK(UsbOhciIsQuiet(&u));

	/* Setting SF in HcInterruptEnable exits quiet and fires wake hook immediately. */
	wr(&u, OHCI_INTENABLE, OHCI_INT_SF);
	CHECK(g_wake_count == 2);
	CHECK(!UsbOhciIsQuiet(&u));
	wr(&u, OHCI_INTDISABLE, OHCI_INT_SF);
	CHECK(UsbOhciIsQuiet(&u));

	/* CLF / BLF doorbells exit quiet and fire wake hook immediately. */
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_CLF);
	CHECK(g_wake_count == 3);
	CHECK(!UsbOhciIsQuiet(&u));
	u.cmdstatus &= ~OHCI_CMDSTATUS_CLF;
	CHECK(UsbOhciIsQuiet(&u));

	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_BLF);
	CHECK(g_wake_count == 4);
	CHECK(!UsbOhciIsQuiet(&u));
	u.cmdstatus &= ~OHCI_CMDSTATUS_BLF;
	CHECK(UsbOhciIsQuiet(&u));

	/* Port reset (PRS) exits quiet and fires wake hook immediately. */
	UsbOhciSetPortConnected(&u, 0, true, false);
	CHECK(g_wake_count == 5);
	wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_PRS);
	CHECK(g_wake_count == 6);
	CHECK(!UsbOhciIsQuiet(&u));
	for (unsigned i = 0; i < 10; i++) UsbOhciFrameTick(&u);
	CHECK(UsbOhciIsQuiet(&u));

	/* Pending done_head prevents quiet entry. */
	u.done_head = TD0;
	CHECK(!UsbOhciIsQuiet(&u));
	u.done_head = 0;
	CHECK(UsbOhciIsQuiet(&u));

	/* Pending HID mouse motion or button transition prevents quiet entry. */
	usb_hid_mouse_motion(&m, 5, 0);
	CHECK(!UsbOhciIsQuiet(&u));
	usb_hid_mouse_replace_motion(&m, 0, 0);
	CHECK(UsbOhciIsQuiet(&u));
	usb_hid_mouse_buttons(&m, 1);
	CHECK(!UsbOhciIsQuiet(&u));
	uint8_t rep[UHM_WIDE_REPORT_LEN];
	CHECK(usb_hid_mouse_report(&m, rep, sizeof rep) > 0);
	CHECK(UsbOhciIsQuiet(&u));

	/* Active MSD transfer phase prevents quiet entry. */
	s.phase = 1;
	CHECK(!UsbOhciIsQuiet(&u));
	s.phase = 0;
	CHECK(UsbOhciIsQuiet(&u));

	/* HccaFrameNumber coherence during quiet batching: clock advances 16 ms without
	 * a FrameTick, and reading HcFmNumber or HcFmRemaining syncs HCCA+0x80 first. */
	g_now_ns = 100ull * 1000000ull;
	UsbOhciFrameTick(&u);
	CHECK(g_dma[0x80] == 100 && g_dma[0x81] == 0);
	g_now_ns = 116ull * 1000000ull; /* 16 ms batched jump, no FrameTick yet */
	CHECK(rd(&u, OHCI_FMNUMBER) == 116);
	CHECK(g_dma[0x80] == 116 && g_dma[0x81] == 0);
	g_now_ns = 132ull * 1000000ull + 250000ull;
	(void)rd(&u, OHCI_FMREMAINING);
	CHECK(g_dma[0x80] == 132 && g_dma[0x81] == 0);

	/* Wake hook survives HCR reset. */
	const unsigned before_hcr = g_wake_count;
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_HCR);
	CHECK(g_wake_count > before_hcr);
	CHECK(u.wake_fn == test_wake);
}

int main(void)
{
	test_mouse_remote_wakeup();
	test_awake_for();
	UsbOhci u;

	/* --- power-on signature ------------------------------------------------ */
	g_now_ns = 0;
	UsbOhciReset(&u, BASE, test_now_ns, NULL);

	CHECK(rd(&u, OHCI_REV) == 0x10);                       /* OHCI 1.0 */
	CHECK((rd(&u, OHCI_CONTROL) & OHCI_HCFS_MASK) == OHCI_HCFS_RESET);
	CHECK(rd(&u, OHCI_FMINTERVAL) == 0x00002EDFu);         /* FI = 11999 */
	CHECK(rd(&u, OHCI_DONEHEAD) == 0);
	CHECK(rd(&u, OHCI_INTSTATUS) == 0);
	/* MIE is a real stored enable bit, not part of the event mask. */
	wr(&u, OHCI_INTENABLE, OHCI_INT_MIE | OHCI_INT_RHSC);
	CHECK(rd(&u, OHCI_INTENABLE) == (OHCI_INT_MIE | OHCI_INT_RHSC));
	wr(&u, OHCI_INTDISABLE, OHCI_INT_MIE | OHCI_INT_RHSC);
	CHECK(rd(&u, OHCI_INTENABLE) == 0);
	/* Start-of-frame latches only while operational and obeys MIE/SF gating. */
	g_irq_edges = 0; g_irq_level = false;
	UsbOhciBindIRQOutput(&u, test_irq, NULL);
	UsbOhciFrameTick(&u);
	CHECK((rd(&u, OHCI_INTSTATUS) & OHCI_INT_SF) == 0);
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL);
	UsbOhciFrameTick(&u);
	CHECK((rd(&u, OHCI_INTSTATUS) & OHCI_INT_SF) != 0);
	CHECK(g_irq_edges == 0);
	wr(&u, OHCI_INTENABLE, OHCI_INT_MIE | OHCI_INT_SF);
	CHECK(g_irq_edges == 1 && g_irq_level);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_SF);
	CHECK(g_irq_edges == 2 && !g_irq_level);

	/* --- root-hub descriptor A is DERIVED from NDP (not a magic constant) --- */
	{
		uint32_t a = rd(&u, OHCI_RHDESCRIPTORA);
		CHECK((a & 0xFFu) == USB_OHCI_NDP);                /* port count */
		CHECK((a & 0x00000200u) != 0);                     /* NPS: always powered */
		CHECK((a & 0x00001000u) != 0);                     /* NOCP */
		CHECK(rd(&u, OHCI_RHDESCRIPTORB) == 0);
	}

	/* --- EMPTY-BUS INVARIANT: every port is powered, nothing is connected ---- */
	for (unsigned i = 0; i < USB_OHCI_NDP; i++) {
		uint32_t ps = rd(&u, OHCI_RHPORTSTATUS1 + i * 4);
		CHECK((ps & OHCI_PORT_CCS) == 0);                  /* nothing plugged in */
		CHECK((ps & OHCI_PORT_PPS) != 0);                  /* port is powered */
	}

	/* --- HCR reset self-clears (a driver's "spin until HCR clears" terminates) */
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL);
	CHECK((rd(&u, OHCI_CONTROL) & OHCI_HCFS_MASK) == OHCI_HCFS_OPERATIONAL);
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_HCR);
	CHECK((rd(&u, OHCI_CMDSTATUS) & OHCI_CMDSTATUS_HCR) == 0);   /* already complete */
	CHECK(u.resets == 1);
	/* reset returned the controller to the power-on functional state ... */
	CHECK((rd(&u, OHCI_CONTROL) & OHCI_HCFS_MASK) == OHCI_HCFS_RESET);
	/* ... and the empty-bus invariant survives a reset */
	for (unsigned i = 0; i < USB_OHCI_NDP; i++)
		CHECK((rd(&u, OHCI_RHPORTSTATUS1 + i * 4) & OHCI_PORT_CCS) == 0);

	/* --- interrupt enable: write-1-to-set / separate write-1-to-clear -------- */
	wr(&u, OHCI_INTENABLE, 0x00000042u);
	CHECK(rd(&u, OHCI_INTENABLE) == 0x00000042u);
	wr(&u, OHCI_INTDISABLE, 0x00000002u);
	CHECK(rd(&u, OHCI_INTENABLE) == 0x00000040u);

	/* HcCommandStatus commands are write-to-set: unrelated/zero writes cannot
	 * erase a pending list-filled request. */
	UsbOhciSetProducerTrace(&u, true);
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_CLF);
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_BLF);
	wr(&u, OHCI_CMDSTATUS, 0);
	CHECK((rd(&u, OHCI_CMDSTATUS) &
	       (OHCI_CMDSTATUS_CLF | OHCI_CMDSTATUS_BLF)) ==
	      (OHCI_CMDSTATUS_CLF | OHCI_CMDSTATUS_BLF));
	CHECK(u.cmd_trace_count == 3);
	CHECK(u.cmd_trace[0][1] == OHCI_CMDSTATUS_CLF);
	/* Standalone device tests have no CPU context. The weak producer hooks must
	 * therefore fail closed instead of reading a fabricated register or stack. */
	for (unsigned i = 7; i < 88; i++)
		CHECK(u.cmd_trace[0][i] == 0);

	/* --- interrupt status is RW1C ------------------------------------------- */
	u.intstatus = 0x0000000Fu;                 /* pretend some events latched */
	wr(&u, OHCI_INTSTATUS, 0x00000005u);
	CHECK(rd(&u, OHCI_INTSTATUS) == 0x0000000Au);

	/* --- frame counter advances with the clock (1 kHz) ----------------------- */
	UsbOhciReset(&u, BASE, test_now_ns, NULL);
	g_now_ns = 0;
	CHECK(UsbOhciFrameNumber(&u) == 0);
	g_now_ns = 1000000ull;                     /* +1 ms = 1 frame */
	CHECK(rd(&u, OHCI_FMNUMBER) == 1);
	g_now_ns = 500000000ull;                   /* +500 ms = 500 frames */
	CHECK(rd(&u, OHCI_FMNUMBER) == 500);
	/* A frozen counter would hang a driver that waits for frames; prove it moves. */
	CHECK(rd(&u, OHCI_FMNUMBER) != 0);

	/* The controller also publishes FrameNumber into HCCA+0x80 as LE16. */
	memset(g_dma, 0xa5, sizeof g_dma);
	UsbOhciBindMemory(&u, test_memory, NULL);
	wr(&u, OHCI_HCCA, g_dma_base);
	UsbOhciFrameTick(&u);                         /* RESET: no DMA */
	CHECK(g_dma[0x80] == 0xa5 && g_dma[0x81] == 0xa5);
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL);
	g_now_ns = 0x1234ull * 1000000ull;
	UsbOhciFrameTick(&u);
	CHECK(g_dma[0x80] == 0x34 && g_dma[0x81] == 0x12);
	CHECK(u.hcca_frame_writes == 1 && u.hcca_frame_failures == 0);
	wr(&u, OHCI_HCCA, g_dma_base + sizeof g_dma); /* aligned, out of bounds */
	UsbOhciFrameTick(&u);
	CHECK(u.hcca_frame_writes == 1 && u.hcca_frame_failures == 1);

	/* --- HcFmRemaining counts DOWN within the frame -------------------------- */
	g_now_ns = 0;
	UsbOhciReset(&u, BASE, test_now_ns, NULL);
	{
		uint32_t at_start = rd(&u, OHCI_FMREMAINING);
		g_now_ns = 900000ull;                  /* 90% through the 1 ms frame */
		uint32_t near_end = rd(&u, OHCI_FMREMAINING);
		CHECK(at_start > near_end);
		CHECK(near_end <= (0x2EDFu & 0x3FFF) / 5);   /* ~10% of FI left */
	}

	/* --- EMPTY-BUS INVARIANT: a doorbell completes nothing (the forge line) --- */
	UsbOhciReset(&u, BASE, test_now_ns, NULL);
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL);
	wr(&u, OHCI_CTRLHEADED, 0x00100000u);      /* driver queues a control ED ... */
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_CLF); /* ... and rings the doorbell */
	CHECK(u.doorbells == 1);                   /* we RECORD the attempt ... */
	CHECK(rd(&u, OHCI_DONEHEAD) == 0);         /* ... but nothing ever completes */
	CHECK(rd(&u, OHCI_INTSTATUS) == 0);        /* and no completion IRQ is faked */
	for (unsigned i = 0; i < USB_OHCI_NDP; i++)
		CHECK((rd(&u, OHCI_RHPORTSTATUS1 + i * 4) & OHCI_PORT_CCS) == 0);

	/* --- a driver cannot WRITE a device into existence ------------------------ */
	wr(&u, OHCI_RHPORTSTATUS1, 0xFFFFFFFFu);   /* set every feature bit it can */
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_CCS) == 0);   /* still empty */

	/* --- attached full-speed device: honest root-hub state and IRQ gating ----- */
	UsbOhciReset(&u, BASE, test_now_ns, NULL);
	g_irq_edges = 0; g_irq_level = false;
	UsbOhciBindIRQOutput(&u, test_irq, NULL);
	UsbOhciSetPortConnected(&u, 0, true, false);
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) &
	       (OHCI_PORT_CCS | OHCI_PORT_PPS | OHCI_PORT_CSC)) ==
	      (OHCI_PORT_CCS | OHCI_PORT_PPS | OHCI_PORT_CSC));
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_LSDA) == 0);
	CHECK((rd(&u, OHCI_INTSTATUS) & OHCI_INT_RHSC) != 0);
	CHECK(g_irq_edges == 0);                    /* event latched, interrupt disabled */
	wr(&u, OHCI_INTENABLE, OHCI_INT_RHSC);
	CHECK(g_irq_edges == 0);                    /* source alone is insufficient */
	wr(&u, OHCI_INTENABLE, OHCI_INT_MIE);
	CHECK(g_irq_edges == 1 && g_irq_level);     /* MIE opens the final gate */
	wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_CSC);
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_CSC) == 0);
	CHECK((rd(&u, OHCI_INTSTATUS) & OHCI_INT_RHSC) == 0);
	CHECK(g_irq_edges == 2 && !g_irq_level);

	/* Resetting a powered connected port holds PRS for 10 frames, then completes
	 * with PES+PRSC; the device remains physically connected across HCR. */
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL);
	wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_PRS);
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) &
	       (OHCI_PORT_PRS | OHCI_PORT_PES | OHCI_PORT_PRSC)) == OHCI_PORT_PRS);
	for (unsigned i = 0; i < 9; i++) UsbOhciFrameTick(&u);
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_PRS) != 0);
	UsbOhciFrameTick(&u);
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) &
	       (OHCI_PORT_CCS | OHCI_PORT_PES | OHCI_PORT_PRSC)) ==
	      (OHCI_PORT_CCS | OHCI_PORT_PES | OHCI_PORT_PRSC));
	CHECK(u.port_resets == 1);
	wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_PRSC);
	const uint32_t trace_before_hcr = u.write_trace_count;
	wr(&u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_HCR);
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_CCS) != 0);
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_PES) == 0);
	CHECK(u.port_resets == 1);
	CHECK(u.write_trace_count == trace_before_hcr + 1);
	CHECK(u.write_trace_off[u.write_trace_count - 1] == OHCI_CMDSTATUS);

	/* The guest cannot forge or erase physical attachment with port commands. */
	wr(&u, OHCI_RHPORTSTATUS1, 0xFFFFFFFFu);
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_CCS) != 0);
	UsbOhciSetPortConnected(&u, 0, false, false);
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_CCS) == 0);

	/* --- port power set/clear round-trips ------------------------------------ */
	wr(&u, OHCI_RHPORTSTATUS1, 0x00000200u);   /* ClearPortPower */
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_PPS) == 0);
	wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_PPS); /* SetPortPower */
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_PPS) != 0);
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_CCS) == 0);   /* still empty */

	/* --- frozen clock (no injected time source) is deterministic -------------- */
	UsbOhciReset(&u, BASE, NULL, NULL);
	CHECK(UsbOhciFrameNumber(&u) == 0);
	CHECK(rd(&u, OHCI_FMREMAINING) == 0);
	CHECK(rd(&u, OHCI_REV) == 0x10);

	/* Enumeration prefixes are setup requests, not port-reset counts. A late
	 * recovery reset with no following TD must therefore leave this at one. */
	{
		static const uint8_t dev8[8] = { 0x80, 0x06, 0x00, 0x01, 0, 0, 8, 0 };
		static const uint8_t dev18[8] = { 0x80, 0x06, 0x00, 0x01, 0, 0, 18, 0 };
		uint32_t frames[2] = { 0, 0 };
		memcpy(u.setup_trace[0], dev8, sizeof dev8);
		memcpy(u.setup_trace[1], dev18, sizeof dev18);
		u.setup_trace_frame[0] = 100;
		u.setup_trace_frame[1] = 110;
		u.setup_trace_count = 2;
		u.port_resets = 7; /* deliberately unrelated to the measured setup stream */
		CHECK(UsbOhciEnumerationPrefixes(&u, frames, 2) == 1);
		CHECK(frames[0] == 100);
		memcpy(u.setup_trace[2], dev8, sizeof dev8);
		u.setup_trace_frame[2] = 343;
		u.setup_trace_count = 3;
		CHECK(UsbOhciEnumerationPrefixes(&u, frames, 2) == 2);
		CHECK(frames[0] == 100 && frames[1] == 343);
		CHECK(UsbOhciEnumerationPrefixes(&u, frames, 1) == 2 && frames[0] == 100);
		CHECK(UsbOhciEnumerationPrefixes(NULL, frames, 2) == 0);
	}

	test_hid_report_dma_transaction();
	test_transfer_engine();
	test_mass_storage_bulk_adapter();
	test_quiet_predicate_wake_and_hcca_coherence();

	printf("test_dev_usb_ohci: %d checks passed\n", n_pass);
	return 0;
}
