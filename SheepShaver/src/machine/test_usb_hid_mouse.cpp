/*
 *  test_usb_hid_mouse.cpp - drive the USB HID mouse device as a real driver would.
 *
 *  This began as the #416 Route 3 device proof and remains the dependency-free unit
 *  boundary beneath the now-live native path. Live boots prove ROM-UIM binding,
 *  enumeration, and Finder input; this test isolates descriptor/control/report semantics
 *  so regressions do not require a full guest boot to diagnose.
 *
 *  What it proves, and what it does not:
 *    PROVES  - enumeration answers correctly (device/config/HID report descriptors,
 *              SET_ADDRESS, SET_CONFIGURATION, HID protocol requests, STALL on
 *              unsupported requests rather than silently succeeding);
 *            - reports carry motion that the ADB path discarded: a delta of 5163 units
 *              is split into conventional +/-127 packets and survives intact;
 *            - no motion is lost: units_in == units_out across a stream, including a
 *              deliberate overflow of many 8-bit packets.
 *    DOES NOT PROVE - guest binding or OHCI scheduling; those are covered by the live
 *              boot controls and test_dev_usb_ohci respectively.
 */
#include "../../../shared/include/usb_hid_mouse.h"

#include <assert.h>
#include <stdio.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

/* ---- Enumeration, in the order a host controller driver actually performs it ---- */

static void test_enumeration_sequence(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	uint8_t buf[128];

	/* GET_DESCRIPTOR(device) before an address is assigned -- address 0 is legal here. */
	int n = usb_hid_mouse_control(&m, 0x80, UHM_REQ_GET_DESCRIPTOR, 0x0100, 0, 18,
	                              buf, sizeof(buf));
	CHECK(n == 18);
	CHECK(buf[0] == 18 && buf[1] == UHM_DESC_DEVICE);
	CHECK(buf[7] == UHM_EP0_MAXPKT);         /* bMaxPacketSize0 */
	CHECK(buf[17] == 1);                     /* bNumConfigurations */

	/* SET_ADDRESS */
	CHECK(m.address == 0);
	n = usb_hid_mouse_control(&m, 0x00, UHM_REQ_SET_ADDRESS, 3, 0, 0, buf, sizeof(buf));
	CHECK(n == 0);
	CHECK(m.address == 3);

	/* GET_DESCRIPTOR(config) -- the driver first asks for 9 bytes to learn wTotalLength,
	 * then re-asks for the whole thing. Both must work, and the short read must be
	 * honoured rather than overrunning the caller's buffer. */
	n = usb_hid_mouse_control(&m, 0x80, UHM_REQ_GET_DESCRIPTOR, 0x0200, 0, 9,
	                          buf, sizeof(buf));
	CHECK(n == 9);
	const int total = buf[2] | (buf[3] << 8);
	CHECK(total == UHM_CONFIG_TOTAL_LEN);
	n = usb_hid_mouse_control(&m, 0x80, UHM_REQ_GET_DESCRIPTOR, 0x0200, 0,
	                          (uint16_t)total, buf, sizeof(buf));
	CHECK(n == total);

	/* The interface must present as HID / boot / mouse -- this is what a generic HID
	 * driver matches on, and the reason the descriptor does not claim an Apple VID. */
	CHECK(buf[9 + 5] == 0x03);               /* bInterfaceClass    HID   */
	CHECK(buf[9 + 6] == 0x01);               /* bInterfaceSubClass boot  */
	CHECK(buf[9 + 7] == 0x02);               /* bInterfaceProtocol mouse */

	/* Endpoint descriptor: interrupt IN, and the interval the driver will schedule at. */
	const int ep = 9 + 9 + 9;
	CHECK(buf[ep + 1] == UHM_DESC_ENDPOINT);
	CHECK(buf[ep + 2] == UHM_EP_IN);
	CHECK((buf[ep + 3] & 3) == 0x03);        /* interrupt */
	CHECK(buf[ep + 4] == UHM_EP_MAXPKT);     /* wMaxPacketSize */
	CHECK(buf[ep + 6] == UHM_EP_INTERVAL_MS);

	/* SET_CONFIGURATION, then confirm via GET_CONFIGURATION. */
	CHECK(m.configured == 0);
	n = usb_hid_mouse_control(&m, 0x00, UHM_REQ_SET_CONFIG, 1, 0, 0, buf, sizeof(buf));
	CHECK(n == 0);
	CHECK(m.configured == 1);
	n = usb_hid_mouse_control(&m, 0x80, UHM_REQ_GET_CONFIG, 0, 0, 1, buf, sizeof(buf));
	CHECK(n == 1 && buf[0] == 1);
}

// The HID report descriptor must be the fixed relative 8-bit X/Y mouse shape that
// the shipped Mac OS 9 USBHIDMouseModule consumes.
static void test_hid_report_descriptor_declares_mouse_axes(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	uint8_t buf[256];
	int n = usb_hid_mouse_control(&m, 0x81, UHM_REQ_GET_DESCRIPTOR, 0x2200, 0,
	                              sizeof(uhm_report_descriptor), buf, sizeof(buf));
	CHECK(n == (int)sizeof(uhm_report_descriptor));

	int found_size8 = 0, found_count2 = 0, found_logmin = 0, found_logmax = 0;
	for (int i = 0; i + 1 < n; i++) {
		if (buf[i] == 0x75 && buf[i + 1] == 0x08) found_size8 = 1;
		if (buf[i] == 0x95 && buf[i + 1] == 0x02) found_count2 = 1;
		if (buf[i] == 0x15 && buf[i + 1] == 0x81) found_logmin = 1;
		if (buf[i] == 0x25 && buf[i + 1] == 0x7F) found_logmax = 1;
	}
	CHECK(found_size8);
	CHECK(found_count2);
	CHECK(found_logmin);
	CHECK(found_logmax);
}

// HID class requests the guest issues during binding.
static void test_hid_class_requests(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	uint8_t buf[8];
	CHECK(m.protocol == 1);                  /* report protocol is the spec default */
	CHECK(usb_hid_mouse_control(&m, 0x21, UHM_REQ_SET_PROTOCOL, 0, 0, 0, buf, 8) == 0);
	CHECK(m.protocol == 0);                  /* boot protocol */
	CHECK(usb_hid_mouse_control(&m, 0xA1, UHM_REQ_GET_PROTOCOL, 0, 0, 1, buf, 8) == 1);
	CHECK(buf[0] == 0);
	CHECK(usb_hid_mouse_control(&m, 0x21, UHM_REQ_SET_IDLE, 0x0A00, 0, 0, buf, 8) == 0);
	CHECK(m.idle_rate == 0x0A);
}

/* SET_PROTOCOL(0) changes the interrupt packet itself: boot mice send exactly
 * buttons, X8, Y8.  Treating the first three bytes of the report-protocol packet as
 * boot format makes Y read X's high byte, so exercise both axes and a carried tail. */
static void test_boot_protocol_report_layout_and_carry(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	uint8_t r[UHM_REPORT_LEN] = {};
	uint8_t control[1];
	CHECK(usb_hid_mouse_control(&m, 0x21, UHM_REQ_SET_PROTOCOL, 0, 0, 0,
	                            control, sizeof(control)) == 0);
	usb_hid_mouse_buttons(&m, 5);
	usb_hid_mouse_motion(&m, 300, -260);
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_BOOT_REPORT_LEN);
	CHECK(r[0] == 5);
	CHECK((int8_t)r[1] == 127);
	CHECK((int8_t)r[2] == -127);
	CHECK(m.dx == 173 && m.dy == -133);
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_BOOT_REPORT_LEN);
	CHECK((int8_t)r[1] == 127);
	CHECK((int8_t)r[2] == -127);
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_BOOT_REPORT_LEN);
	CHECK((int8_t)r[1] == 46);
	CHECK((int8_t)r[2] == -6);
	CHECK(m.dx == 0 && m.dy == 0);
	CHECK(m.units_out == m.units_in);
}

// An unsupported request must STALL. Silently returning success would let a driver
// believe a request took effect when it did not -- the same class of lie as an
// instrument reporting a measured zero it never measured.
static void test_unsupported_requests_stall(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	uint8_t buf[8];
	CHECK(usb_hid_mouse_control(&m, 0x80, UHM_REQ_GET_DESCRIPTOR, 0x0300, 0, 8,
	                            buf, 8) == -1);   /* string descriptor: not implemented */
	CHECK(usb_hid_mouse_control(&m, 0x00, 0x7F, 0, 0, 0, buf, 8) == -1);  /* bogus */
}

/* ---- Reports: the part that actually beats ADB ---- */

// Nothing to say => no report. An interrupt endpoint must NAK rather than emit a
// stream of zero-motion events.
static void test_idle_produces_no_report(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	uint8_t r[UHM_REPORT_LEN];
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == 0);
	CHECK(m.reports_sent == 0);
}

// A button press with no motion must still be reported.
static void test_button_only_change_reports(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	uint8_t r[UHM_REPORT_LEN];
	usb_hid_mouse_buttons(&m, 1);
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_REPORT_LEN);
	CHECK(r[0] == 1);
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == 0);   /* no further change */
	usb_hid_mouse_buttons(&m, 0);
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_REPORT_LEN);  /* release */
	CHECK(r[0] == 0);
}

// A host can deliver both edges between two 10 ms interrupt polls. Each edge is
// guest-visible state, so the first report must not jump straight to the final
// released mask and make a fast click indistinguishable from no click at all.
static void test_burst_button_edges_are_ordered(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	uint8_t r[UHM_REPORT_LEN];
	usb_hid_mouse_buttons(&m, 1);
	usb_hid_mouse_buttons(&m, 0);
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_REPORT_LEN);
	CHECK(r[0] == 1);
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_REPORT_LEN);
	CHECK(r[0] == 0);
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == 0);
}

static void test_button_queue_is_bounded_and_converges(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	uint8_t r[UHM_REPORT_LEN];
	usb_hid_mouse_buttons(&m, 1);
	usb_hid_mouse_buttons(&m, 1); // duplicate producer update is not another edge
	CHECK(m.button_queue.count == 1);
	CHECK(m.button_queue.duplicates_coalesced == 1);
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_REPORT_LEN && r[0] == 1);

	usb_hid_mouse_reset(&m);
	for (int i = 0; i < MOUSE_BUTTON_QUEUE_CAPACITY + 1; i++)
		usb_hid_mouse_buttons(&m, (i & 1) ? 0 : 1);
	CHECK(m.button_queue.count == MOUSE_BUTTON_QUEUE_CAPACITY);
	CHECK(m.button_queue.overflow_dropped == 1);
	for (int i = 0; i < MOUSE_BUTTON_QUEUE_CAPACITY; i++) {
		CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_REPORT_LEN);
		CHECK(r[0] == ((i & 1) ? 0 : 1));
	}
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_REPORT_LEN);
	CHECK(r[0] == 1); // authoritative final state after the preserved prefix
	CHECK(m.button_queue.transitions_in == MOUSE_BUTTON_QUEUE_CAPACITY + 1);
	CHECK(m.button_queue.transitions_out == MOUSE_BUTTON_QUEUE_CAPACITY + 1);
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == 0);
}

// THE POINT OF THE WHOLE ROUTE. 5163 units is the measured live peak arrival in a
// single ~11ms ADB poll; ADB clipped it to 63 and discarded the other 5100. Here the
// conventional mouse packet carries it over multiple polls without loss.
static void test_the_delta_adb_could_not_carry(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	uint8_t r[UHM_REPORT_LEN];
	usb_hid_mouse_motion(&m, 5163, -4200);
	int delivered_x = 0, delivered_y = 0, reports = 0;
	while (usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_REPORT_LEN) {
		delivered_x += (int8_t)r[1];
		delivered_y += (int8_t)r[2];
		reports++;
	}
	CHECK(delivered_x == 5163);
	CHECK(delivered_y == -4200);
	CHECK(reports > 1 && m.clamped_reports > 0);
	CHECK(m.dx == 0 && m.dy == 0);
	/* For scale: ADB would have delivered 63 of 5163 and dropped the rest. */
	CHECK(m.units_out == m.units_in);
}

// Motion beyond one 8-bit packet is CARRIED, never dropped. This is the
// structural difference from ADB, where the surplus was discarded (measured 120532
// units lost in one session, ~52% of input).
static void test_overflow_is_carried_not_dropped(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	uint8_t r[UHM_REPORT_LEN];
	usb_hid_mouse_motion(&m, 40000, 0);
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_REPORT_LEN);
	CHECK((int8_t)r[1] == 127);
	CHECK(m.clamped_reports == 1);
	CHECK(m.dx == 40000 - 127);               /* remainder retained */

	while (usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_REPORT_LEN) {}
	CHECK(m.dx == 0);
	CHECK(m.units_out == m.units_in);
}

/* Absolute-pointer feedback is a target correction, not another relative-motion
 * arrival. A fresh guest observation must replace an undelivered tail so repeated
 * host events cannot bank the same distance twice. */
static void test_target_correction_supersedes_pending_motion(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	uint8_t r[UHM_REPORT_LEN];

	usb_hid_mouse_replace_motion(&m, 400, -300);
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_REPORT_LEN);
	CHECK(m.dx == 273 && m.dy == -173);
	usb_hid_mouse_replace_motion(&m, 90, -40);
	CHECK(m.dx == 90 && m.dy == -40);
	CHECK(m.units_superseded == 446);
	CHECK(usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_REPORT_LEN);
	CHECK((int8_t)r[1] == 90 && (int8_t)r[2] == -40);
	CHECK(m.dx == 0 && m.dy == 0);
	CHECK(m.units_in == m.units_out + m.units_superseded);
}

static void test_absolute_correction_is_damped_with_deadband(void)
{
	CHECK(usb_hid_mouse_absolute_correction(143) == 71);
	CHECK(usb_hid_mouse_absolute_correction(-137) == -68);
	CHECK(usb_hid_mouse_absolute_correction(2) == 1);
	CHECK(usb_hid_mouse_absolute_correction(-2) == -1);
	CHECK(usb_hid_mouse_absolute_correction(1) == 0);
	CHECK(usb_hid_mouse_absolute_correction(0) == 0);
	CHECK(usb_hid_mouse_absolute_correction(-1) == 0);
}

static void test_auto_fallback_requires_unconfigured_guest_and_auto_mode(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	CHECK(usb_hid_mouse_auto_fallback_needed(&m, true, true, true));
	/* A noVNC hover can precede guest enumeration. It supplies a useful latest
	 * target but does not require immediate delivery and must not permanently
	 * downgrade the session before capability is known. */
	CHECK(!usb_hid_mouse_auto_fallback_needed(&m, true, true, false));
	CHECK(!usb_hid_mouse_auto_fallback_needed(&m, false, true, true)); /* explicit USB */
	CHECK(!usb_hid_mouse_auto_fallback_needed(&m, true, false, true)); /* already ADB */
	m.configured = 1;
	CHECK(!usb_hid_mouse_auto_fallback_needed(&m, true, true, true));
}

// A long stream must conserve motion exactly -- the invariant ADB could not hold.
static void test_stream_conserves_all_motion(void)
{
	UsbHidMouse m;
	usb_hid_mouse_reset(&m);
	uint8_t r[UHM_REPORT_LEN];
	int64_t sent_x = 0, sent_y = 0;
	for (int i = 0; i < 500; i++) {
		/* Alternating direction, varying magnitude: includes reversals, which is where
		 * a net accumulator can legitimately cancel and a naive ratio misleads. */
		const int dx = ((i % 7) - 3) * (i % 137);
		const int dy = ((i % 5) - 2) * (i % 91);
		usb_hid_mouse_motion(&m, dx, dy);
		if (usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_REPORT_LEN) {
			sent_x += (int8_t)r[1];
			sent_y += (int8_t)r[2];
		}
	}
	/* Drain whatever a final reversal left pending. */
	while (usb_hid_mouse_report(&m, r, sizeof(r)) == UHM_REPORT_LEN) {
		sent_x += (int8_t)r[1];
		sent_y += (int8_t)r[2];
	}
	/* Every unit accumulated was delivered: position is exact, not approximate. */
	int64_t want_x = 0, want_y = 0;
	for (int i = 0; i < 500; i++) {
		want_x += ((i % 7) - 3) * (i % 137);
		want_y += ((i % 5) - 2) * (i % 91);
	}
	CHECK(sent_x == want_x);
	CHECK(sent_y == want_y);
	CHECK(m.dx == 0 && m.dy == 0);
}

// Throughput sanity: at the declared 10ms interval, one report per poll carries far
// more than the ADB wire's measured ~3150 units/s ceiling. This is arithmetic on the
// declared descriptor, not a benchmark -- it guards the descriptor from being edited
// into something that quietly reintroduces a ceiling.
static void test_declared_throughput_beats_adb(void)
{
	const int polls_per_sec = 1000 / UHM_EP_INTERVAL_MS;      /* 100 */
	const long per_report = 127;
	const long ceiling = (long)polls_per_sec * per_report;    /* 12,700 units/s */
	const long adb_measured_ceiling = 3150;                   /* 63 * ~50 polls/s */
	CHECK(ceiling > adb_measured_ceiling * 4);
}

static void test_remote_wakeup_permission(void)
{
	UsbHidMouse m;
	uint8_t b[64];
	usb_hid_mouse_reset(&m);
	CHECK(!m.remote_wakeup);
	CHECK(usb_hid_mouse_control(&m, 0x80, 6, 0x200, 0, 9, b, sizeof b) == 9);
	CHECK(b[7] == 0xa0); /* capability advertised together with implementation */
	CHECK(usb_hid_mouse_control(&m, 0, 3, 1, 0, 0, b, sizeof b) == -1);
	CHECK(usb_hid_mouse_control(&m, 0, 9, 1, 0, 0, b, sizeof b) == 0);
	CHECK(usb_hid_mouse_control(&m, 0x80, 0, 0, 0, 2, b, sizeof b) == 2);
	CHECK(b[0] == 0 && b[1] == 0);
	CHECK(usb_hid_mouse_control(&m, 0x01, 3, 1, 0, 0, b, sizeof b) == -1);
	CHECK(usb_hid_mouse_control(&m, 0, 3, 1, 1, 0, b, sizeof b) == -1);
	CHECK(usb_hid_mouse_control(&m, 0, 3, 1, 0, 1, b, sizeof b) == -1);
	CHECK(!m.remote_wakeup);
	CHECK(usb_hid_mouse_control(&m, 0, 3, 1, 0, 0, b, sizeof b) == 0);
	CHECK(m.remote_wakeup);
	CHECK(usb_hid_mouse_control(&m, 0x80, 0, 0, 0, 2, b, sizeof b) == 2);
	CHECK(b[0] == 2 && b[1] == 0);
	b[1] = 0x55;
	CHECK(usb_hid_mouse_control(&m, 0x80, 0, 0, 0, 1, b, sizeof b) == -1);
	CHECK(b[1] == 0x55);
	CHECK(usb_hid_mouse_control(&m, 0, 1, 1, 0, 0, b, sizeof b) == 0);
	CHECK(!m.remote_wakeup);
	CHECK(usb_hid_mouse_control(&m, 0, 3, 1, 0, 0, b, sizeof b) == 0);
	CHECK(usb_hid_mouse_control(&m, 0, 9, 0, 0, 0, b, sizeof b) == 0);
	CHECK(!m.remote_wakeup && !m.configured);
	usb_hid_mouse_control(&m, 0, 9, 1, 0, 0, b, sizeof b);
	usb_hid_mouse_control(&m, 0, 3, 1, 0, 0, b, sizeof b);
	usb_hid_mouse_reset(&m);
	CHECK(!m.remote_wakeup);
}

int main(void)
{
	test_remote_wakeup_permission();
	test_enumeration_sequence();
	test_hid_report_descriptor_declares_mouse_axes();
	test_hid_class_requests();
	test_boot_protocol_report_layout_and_carry();
	test_unsupported_requests_stall();
	test_idle_produces_no_report();
	test_button_only_change_reports();
	test_burst_button_edges_are_ordered();
	test_button_queue_is_bounded_and_converges();
	test_the_delta_adb_could_not_carry();
	test_overflow_is_carried_not_dropped();
	test_target_correction_supersedes_pending_motion();
	test_absolute_correction_is_damped_with_deadband();
	test_auto_fallback_requires_unconfigured_guest_and_auto_mode();
	test_stream_conserves_all_motion();
	test_declared_throughput_beats_adb();
	printf("test_usb_hid_mouse: %d checks passed\n", n_pass);
	return 0;
}
