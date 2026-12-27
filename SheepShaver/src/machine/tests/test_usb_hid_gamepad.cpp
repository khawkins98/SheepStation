/*
 *  test_usb_hid_gamepad.cpp - Unit tests for USB HID gamepad device and OHCI Port 2 transport.
 *
 *  Covers:
 *    - USB 1.1 full-speed HID Gamepad device, config, string, HID, and report descriptors
 *      (neutral VID/PID 0x1209:0x5353, 9-byte report payload, EP 0x81 wMaxPacketSize=9);
 *    - EP0 control requests and EP1 interrupt IN idle-NAK vs dirty-report delivery;
 *    - Full OHCI enumeration of Port 2 Gamepad alongside Port 1 HID Mouse;
 *    - Hotplug connect/disconnect toggling CCS/CSC/PES/PRS + INT_RHSC + wake_fn;
 *    - Mass-storage Port 2 precedence when storage_live;
 *    - "OHCI" SaveState/LoadState round-trip compatibility.
 */

#include "../../include/usb_hid_gamepad.h"
#include "../../include/usb_hid_mouse.h"
#include "dev_usb_ohci.h"
#include "usb_mass_storage.h"
#include "device_state_codec.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

#define BASE USB_OHCI_CORE99_BASE

static uint64_t g_now_ns = 0;
static uint64_t test_now_ns(void *) { return g_now_ns; }
static unsigned g_wake_count = 0;
static void test_wake(void *) { g_wake_count++; }
static int g_irq_edges = 0;
static bool g_irq_level = false;
static void test_irq(void *, bool asserted)
{
	g_irq_edges++;
	g_irq_level = asserted;
}

static uint8_t g_dma[0x10000];
static const uint32_t g_dma_base = 0x00100000u;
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

static const uint32_t HCCA = 0x00100000u;
static const uint32_t ED   = 0x00100200u;
static const uint32_t TD0  = 0x00100300u;
static const uint32_t BUF  = 0x00101000u;

static void put_ed(uint32_t ed_addr, uint32_t control, uint32_t head,
                   uint32_t tail, uint32_t next)
{
	le32(ed_addr, control);
	le32(ed_addr + 4u, tail);
	le32(ed_addr + 8u, head);
	le32(ed_addr + 12u, next);
}

static void put_td(uint32_t addr, uint32_t control, uint32_t cbp,
                   uint32_t next, uint32_t be)
{
	le32(addr, control);
	le32(addr + 4u, cbp);
	le32(addr + 8u, next);
	le32(addr + 12u, be);
}

static void queue_control(UsbOhci *u, unsigned address, const uint8_t setup[8],
                          unsigned data_len)
{
	memcpy(g_dma + (BUF - g_dma_base), setup, 8);
	if (data_len)
		memset(g_dma + (BUF + 0x100u - g_dma_base), 0xA5, data_len);
	const uint32_t data_td = TD0 + 0x10u;
	const uint32_t status_td = TD0 + (data_len ? 0x20u : 0x10u);
	const uint32_t tail = status_td + 0x10u;
	put_td(TD0, 0x02000000u, BUF, data_len ? data_td : status_td, BUF + 7u);
	if (data_len)
		put_td(data_td, 0x03100000u, BUF + 0x100u, status_td,
		       BUF + 0x100u + data_len - 1u);
	put_td(status_td, data_len ? 0x03080000u : 0x03100000u, 0, tail, 0);
	put_ed(ED, address | (8u << 16), TD0, tail, 0);
	wr(u, OHCI_CTRLHEADED, ED);
	wr(u, OHCI_CMDSTATUS, OHCI_CMDSTATUS_CLF);
	UsbOhciFrameTick(u);
	wr(u, OHCI_INTSTATUS, OHCI_INT_WDH);
}

static bool has_subseq(const uint8_t *buf, int len, const uint8_t *pat, int pat_len)
{
	for (int i = 0; i + pat_len <= len; ++i) {
		if (memcmp(buf + i, pat, (size_t)pat_len) == 0)
			return true;
	}
	return false;
}

static void test_descriptors_and_bounds(void)
{
	UsbHidGamepad g;
	usb_hid_gamepad_init(&g);
	uint8_t buf[256];

	/* Device descriptor: USB 1.1, per-interface class, VID 0x1209 / PID 0x5353 (not Apple 0x05AC) */
	int n = usb_hid_gamepad_control(&g, 0x80, UHG_REQ_GET_DESCRIPTOR, 0x0100, 0, 18,
	                                buf, sizeof(buf));
	CHECK(n == 18);
	CHECK(buf[0] == 18 && buf[1] == UHG_DESC_DEVICE);
	CHECK(buf[2] == 0x10 && buf[3] == 0x01);
	CHECK(buf[4] == 0x00 && buf[5] == 0x00 && buf[6] == 0x00);
	CHECK(buf[7] == UHG_EP0_MAXPKT && UHG_EP0_MAXPKT == 8);
	const uint16_t vid = (uint16_t)(buf[8] | (buf[9] << 8));
	const uint16_t pid = (uint16_t)(buf[10] | (buf[11] << 8));
	CHECK(vid == 0x1209u && vid != 0x05ACu);
	CHECK(pid == 0x5353u);
	CHECK(buf[15] != 0); /* iProduct */
	CHECK(buf[17] == 1); /* bNumConfigurations */

	/* Config descriptor: 34 bytes, HID non-boot (0x03/0x00/0x00), EP 0x81 maxPkt=9 interval=10 */
	n = usb_hid_gamepad_control(&g, 0x80, UHG_REQ_GET_DESCRIPTOR, 0x0200, 0, 9,
	                            buf, sizeof(buf));
	CHECK(n == 9);
	const int total = buf[2] | (buf[3] << 8);
	CHECK(total == UHG_CONFIG_TOTAL_LEN && total == 34);
	n = usb_hid_gamepad_control(&g, 0x80, UHG_REQ_GET_DESCRIPTOR, 0x0200, 0,
	                            (uint16_t)total, buf, sizeof(buf));
	CHECK(n == 34);
	CHECK(buf[9 + 5] == 0x03 && buf[9 + 6] == 0x00 && buf[9 + 7] == 0x00);
	CHECK(buf[18 + 1] == UHG_DESC_HID);
	const int rdesc_len = buf[18 + 7] | (buf[18 + 8] << 8);
	CHECK(rdesc_len == (int)sizeof(uhg_report_descriptor));
	const int ep = 27;
	CHECK(buf[ep + 1] == UHG_DESC_ENDPOINT);
	CHECK(buf[ep + 2] == UHG_EP_IN && UHG_EP_IN == 0x81);
	CHECK((buf[ep + 3] & 3) == 0x03);
	CHECK((buf[ep + 4] | (buf[ep + 5] << 8)) == UHG_EP_MAXPKT && UHG_EP_MAXPKT == 9);
	CHECK(buf[ep + 6] == UHG_EP_INTERVAL_MS && UHG_EP_INTERVAL_MS == 10);

	/* String descriptors: LangID 0x0409 and product string "SheepStation USB Gamepad" */
	n = usb_hid_gamepad_control(&g, 0x80, UHG_REQ_GET_DESCRIPTOR, 0x0300, 0, 4,
	                            buf, sizeof(buf));
	CHECK(n == 4 && buf[1] == UHG_DESC_STRING && buf[2] == 0x09 && buf[3] == 0x04);

	const uint8_t prod_idx = 2;
	n = usb_hid_gamepad_control(&g, 0x80, UHG_REQ_GET_DESCRIPTOR,
	                            (uint16_t)(0x0300u | prod_idx), 0x0409, 255,
	                            buf, sizeof(buf));
	static const char kExpectedProd[] = "SheepStation USB Gamepad";
	CHECK(n == 2 + 2 * (int)(sizeof(kExpectedProd) - 1));
	CHECK(buf[0] == n && buf[1] == UHG_DESC_STRING);
	for (size_t i = 0; i < sizeof(kExpectedProd) - 1; ++i) {
		CHECK(buf[2 + i * 2] == (uint8_t)kExpectedProd[i]);
		CHECK(buf[2 + i * 2 + 1] == 0);
	}
	CHECK(usb_hid_gamepad_control(&g, 0x80, UHG_REQ_GET_DESCRIPTOR, 0x0309, 0, 64,
	                              buf, sizeof(buf)) == -1);

	/* HID descriptor (0x21) & Report descriptor (0x22) */
	n = usb_hid_gamepad_control(&g, 0x81, UHG_REQ_GET_DESCRIPTOR, 0x2100, 0, 9,
	                            buf, sizeof(buf));
	CHECK(n == 9 && buf[1] == UHG_DESC_HID);

	n = usb_hid_gamepad_control(&g, 0x81, UHG_REQ_GET_DESCRIPTOR, 0x2200, 0,
	                            sizeof(uhg_report_descriptor), buf, sizeof(buf));
	CHECK(n == (int)sizeof(uhg_report_descriptor));

	static const uint8_t kGamePadHeader[] = { 0x05, 0x01, 0x09, 0x05, 0xA1, 0x01 };
	static const uint8_t kFourAxes[] = { 0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35,
	                                     0x15, 0x81, 0x25, 0x7F, 0x75, 0x08, 0x95, 0x04 };
	static const uint8_t kTwoTriggers[] = { 0x09, 0x33, 0x09, 0x34,
	                                        0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x02 };
	static const uint8_t kHatNull[] = { 0x09, 0x39, 0x15, 0x00, 0x25, 0x07,
	                                    0x65, 0x00, 0x75, 0x04, 0x95, 0x01, 0x81, 0x42 };
	static const uint8_t kButtons16[] = { 0x05, 0x09, 0x19, 0x01, 0x29, 0x10,
	                                      0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x10 };
	CHECK(has_subseq(buf, n, kGamePadHeader, sizeof(kGamePadHeader)));
	CHECK(has_subseq(buf, n, kFourAxes, sizeof(kFourAxes)));
	CHECK(has_subseq(buf, n, kTwoTriggers, sizeof(kTwoTriggers)));
	CHECK(has_subseq(buf, n, kHatNull, sizeof(kHatNull)));
	CHECK(has_subseq(buf, n, kButtons16, sizeof(kButtons16)));
	CHECK(buf[n - 1] == 0xC0);
}

static void test_device_control_and_reports(void)
{
	UsbHidGamepad g;
	usb_hid_gamepad_init(&g);
	uint8_t buf[16];
	uint8_t r[UHG_REPORT_LEN];

	CHECK(UHG_REPORT_LEN == 9);
	CHECK(g.hat == UHG_HAT_CENTERED && UHG_HAT_CENTERED == 8);
	CHECK(g.protocol == 1);
	CHECK(usb_hid_gamepad_poll_report(&g, r, sizeof(r)) == 0);

	/* Identical neutral state does not mark dirty */
	const int8_t zero_axes[4] = { 0, 0, 0, 0 };
	const uint8_t zero_trigs[2] = { 0, 0 };
	CHECK(!usb_hid_gamepad_set_state(&g, zero_axes, zero_trigs, 8, 0));
	CHECK(usb_hid_gamepad_poll_report(&g, r, sizeof(r)) == 0);

	/* SET_ADDRESS, SET_CONFIGURATION -> initial poll sends 9-byte report */
	CHECK(usb_hid_gamepad_control(&g, 0x00, UHG_REQ_SET_ADDRESS, 2, 0, 0, buf, sizeof(buf)) == 0);
	CHECK(g.address == 2);
	CHECK(usb_hid_gamepad_control(&g, 0x00, UHG_REQ_SET_CONFIG, 1, 0, 0, buf, sizeof(buf)) == 0);
	CHECK(g.configured == 1);
	CHECK(usb_hid_gamepad_control(&g, 0x80, UHG_REQ_GET_CONFIG, 0, 0, 1, buf, sizeof(buf)) == 1);
	CHECK(buf[0] == 1);

	/* Remote wakeup feature & status */
	CHECK(usb_hid_gamepad_control(&g, 0x80, UHG_REQ_GET_STATUS, 0, 0, 2, buf, sizeof(buf)) == 2);
	CHECK(buf[0] == 0 && buf[1] == 0);
	CHECK(usb_hid_gamepad_control(&g, 0x00, UHG_REQ_SET_FEATURE, UHG_FEATURE_REMOTE_WAKEUP, 0, 0,
	                              buf, sizeof(buf)) == 0);
	CHECK(usb_hid_gamepad_control(&g, 0x80, UHG_REQ_GET_STATUS, 0, 0, 2, buf, sizeof(buf)) == 2);
	CHECK(buf[0] == 2 && buf[1] == 0);
	CHECK(usb_hid_gamepad_control(&g, 0x00, UHG_REQ_CLEAR_FEATURE, UHG_FEATURE_REMOTE_WAKEUP, 0, 0,
	                              buf, sizeof(buf)) == 0);
	CHECK(!g.remote_wakeup);

	/* HID class requests: SET_IDLE / GET_IDLE / SET_PROTOCOL / GET_PROTOCOL */
	CHECK(usb_hid_gamepad_control(&g, 0x21, UHG_REQ_SET_IDLE, 0x0500, 0, 0, buf, sizeof(buf)) == 0);
	CHECK(usb_hid_gamepad_control(&g, 0xA1, UHG_REQ_GET_IDLE, 0, 0, 1, buf, sizeof(buf)) == 1);
	CHECK(buf[0] == 5);
	CHECK(usb_hid_gamepad_control(&g, 0x21, UHG_REQ_SET_PROTOCOL, 0, 0, 0, buf, sizeof(buf)) == 0);
	CHECK(usb_hid_gamepad_control(&g, 0xA1, UHG_REQ_GET_PROTOCOL, 0, 0, 1, buf, sizeof(buf)) == 1);
	CHECK(buf[0] == 0);

	/* Initial poll after configure produces neutral 9-byte report; next poll is idle (0) */
	CHECK(usb_hid_gamepad_poll_report(&g, r, sizeof(r)) == 9);
	CHECK(r[0] == 0 && r[1] == 0 && r[2] == 0 && r[3] == 0);
	CHECK(r[4] == 0 && r[5] == 0 && r[6] == 8 && r[7] == 0 && r[8] == 0);
	CHECK(usb_hid_gamepad_poll_report(&g, r, sizeof(r)) == 0);

	/* State update encodes 4 signed axes, 2 unsigned triggers, 4-bit hat, 16-bit LE buttons */
	const int8_t axes[4] = { -128, 127, -64, 33 }; /* -128 clamps to -127 */
	const uint8_t trigs[2] = { 10, 255 };
	CHECK(usb_hid_gamepad_set_state(&g, axes, trigs, 3, 0xA503u));
	CHECK(!usb_hid_gamepad_set_state(&g, axes, trigs, 3, 0xA503u));

	/* GET_REPORT reflects current state without clearing dirty */
	CHECK(usb_hid_gamepad_control(&g, 0xA1, UHG_REQ_GET_REPORT, 0x0100, 0, 9, buf, sizeof(buf)) == 9);
	CHECK((int8_t)buf[0] == -127 && (int8_t)buf[1] == 127);
	CHECK((int8_t)buf[2] == -64 && (int8_t)buf[3] == 33);
	CHECK(buf[4] == 10 && buf[5] == 255);
	CHECK(buf[6] == 3 && buf[7] == 0x03 && buf[8] == 0xA5);

	CHECK(usb_hid_gamepad_poll_report(&g, r, sizeof(r)) == 9);
	CHECK(memcmp(r, buf, 9) == 0);
	CHECK(usb_hid_gamepad_poll_report(&g, r, sizeof(r)) == 0);

	/* Unsupported request STALLs */
	CHECK(usb_hid_gamepad_control(&g, 0x00, 0x7E, 0, 0, 0, buf, sizeof(buf)) == -1);
}

static void test_ohci_port2_enum_alongside_mouse_and_hotplug(void)
{
	UsbOhci u;
	UsbHidMouse mouse;
	UsbHidGamepad gamepad;
	g_now_ns = 0;
	g_wake_count = 0;
	g_irq_edges = 0;
	g_irq_level = false;
	memset(g_dma, 0, sizeof g_dma);

	UsbOhciReset(&u, BASE, test_now_ns, NULL);
	UsbOhciBindMemory(&u, test_memory, NULL);
	UsbOhciBindIRQOutput(&u, test_irq, NULL);
	UsbOhciBindWakeOutput(&u, test_wake, NULL);
	UsbOhciBindHidMouse(&u, &mouse, 0);
	UsbOhciBindHidGamepad(&u, &gamepad, 1);

	/* Forge line: both ports start disconnected CCS=0 even though devices are bound */
	CHECK((rd(&u, OHCI_RHPORTSTATUS1) & OHCI_PORT_CCS) == 0);
	CHECK((rd(&u, OHCI_RHPORTSTATUS1 + 4u) & OHCI_PORT_CCS) == 0);

	wr(&u, OHCI_HCCA, HCCA);
	wr(&u, OHCI_INTENABLE, OHCI_INT_MIE | OHCI_INT_RHSC);
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL | 0x14u); /* PLE | CLE */

	/* Attach and enumerate Mouse on Port 1 (index 0) -> address 1 */
	UsbOhciSetPortConnected(&u, 0, true, false);
	wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_CSC);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_RHSC);
	wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_PRS);
	for (unsigned i = 0; i < 10; ++i) UsbOhciFrameTick(&u);
	wr(&u, OHCI_RHPORTSTATUS1, OHCI_PORT_PRSC);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_RHSC);
	{
		static const uint8_t set_addr1[8] = { 0x00, 0x05, 0x01, 0x00, 0, 0, 0, 0 };
		static const uint8_t set_cfg1[8]  = { 0x00, 0x09, 0x01, 0x00, 0, 0, 0, 0 };
		queue_control(&u, 0, set_addr1, 0);
		queue_control(&u, 1, set_cfg1, 0);
	}
	CHECK(mouse.address == 1 && mouse.configured == 1);

	/* Hotplug Gamepad on Port 2 (index 1) via UsbOhciAttachPortDevice */
	const unsigned wakes_before = g_wake_count;
	UsbOhciAttachPortDevice(&u, 1, true);
	CHECK((rd(&u, OHCI_RHPORTSTATUS1 + 4u) & (OHCI_PORT_CCS | OHCI_PORT_CSC)) ==
	      (OHCI_PORT_CCS | OHCI_PORT_CSC));
	CHECK((rd(&u, OHCI_INTSTATUS) & OHCI_INT_RHSC) != 0);
	CHECK(g_wake_count > wakes_before);
	wr(&u, OHCI_RHPORTSTATUS1 + 4u, OHCI_PORT_CSC);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_RHSC);

	/* Port 2 reset takes 10 ms frames and sets PES + PRSC */
	wr(&u, OHCI_RHPORTSTATUS1 + 4u, OHCI_PORT_PRS);
	for (unsigned i = 0; i < 10; ++i) UsbOhciFrameTick(&u);
	CHECK((rd(&u, OHCI_RHPORTSTATUS1 + 4u) & (OHCI_PORT_CCS | OHCI_PORT_PES | OHCI_PORT_PRSC)) ==
	      (OHCI_PORT_CCS | OHCI_PORT_PES | OHCI_PORT_PRSC));
	wr(&u, OHCI_RHPORTSTATUS1 + 4u, OHCI_PORT_PRSC);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_RHSC);

	/* Enumerate Port 2 Gamepad -> address 2 */
	{
		static const uint8_t get_dev[8]   = { 0x80, 0x06, 0x00, 0x01, 0, 0, 18, 0 };
		static const uint8_t set_addr2[8] = { 0x00, 0x05, 0x02, 0x00, 0, 0, 0, 0 };
		static const uint8_t get_cfg[8]   = { 0x80, 0x06, 0x00, 0x02, 0, 0, 34, 0 };
		static const uint8_t get_str2[8]  = { 0x80, 0x06, 0x02, 0x03, 0x09, 0x04, 64, 0 };
		static const uint8_t get_rdesc[8] = { 0x81, 0x06, 0x00, 0x22, 0, 0,
		                                      (uint8_t)sizeof(uhg_report_descriptor), 0 };
		static const uint8_t set_idle[8]  = { 0x21, 0x0A, 0x00, 0x00, 0, 0, 0, 0 };
		static const uint8_t set_cfg1[8]  = { 0x00, 0x09, 0x01, 0x00, 0, 0, 0, 0 };
		static const uint8_t get_rep[8]   = { 0xA1, 0x01, 0x00, 0x01, 0, 0, 9, 0 };

		queue_control(&u, 0, get_dev, 18);
		const uint8_t *d = g_dma + (BUF + 0x100u - g_dma_base);
		CHECK(d[8] == 0x09 && d[9] == 0x12 && d[10] == 0x53 && d[11] == 0x53);

		queue_control(&u, 0, set_addr2, 0);
		CHECK(gamepad.address == 2 && mouse.address == 1);

		queue_control(&u, 2, get_cfg, 34);
		CHECK(g_dma[BUF + 0x100u + 14 - g_dma_base] == 0x03); /* HID */
		CHECK(g_dma[BUF + 0x100u + 29 - g_dma_base] == 0x81); /* EP IN */
		CHECK(g_dma[BUF + 0x100u + 31 - g_dma_base] == 9);    /* wMaxPacketSize */

		queue_control(&u, 2, get_str2, 50);
		CHECK(g_dma[BUF + 0x100u + 2 - g_dma_base] == 'S');

		queue_control(&u, 2, get_rdesc, sizeof(uhg_report_descriptor));
		CHECK(memcmp(g_dma + (BUF + 0x100u - g_dma_base),
		             uhg_report_descriptor, sizeof(uhg_report_descriptor)) == 0);

		queue_control(&u, 2, set_idle, 0);
		queue_control(&u, 2, set_cfg1, 0);
		CHECK(gamepad.configured == 1 && !UsbOhciIsQuiet(&u));

		queue_control(&u, 2, get_rep, 9);
		CHECK(g_dma[BUF + 0x100u + 6 - g_dma_base] == 8);
	}

	/* Periodic EP1 IN polling for both Mouse (ED) and Gamepad (ED2) */
	const uint32_t ED2 = ED + 0x40u;
	const uint32_t TD_G = TD0 + 0x80u;
	const uint32_t TD_G_TAIL = TD_G + 0x10u;
	const uint32_t TD_M = TD0 + 0xA0u;
	const uint32_t TD_M_TAIL = TD_M + 0x10u;
	const uint32_t G_BUF = BUF + 0x300u;
	const uint32_t M_BUF = BUF + 0x340u;

	for (unsigned i = 0; i < 32; ++i) le32(HCCA + i * 4u, ED);

	/* Initial gamepad report poll delivers 9 bytes, then next poll NAKs */
	memset(g_dma + (G_BUF - g_dma_base), 0x5A, 16);
	put_td(TD_G, 0x03100000u, G_BUF, TD_G_TAIL, G_BUF + 8u);
	put_ed(ED, 2u | (1u << 7) | (2u << 11) | (9u << 16), TD_G, TD_G_TAIL, ED2);
	put_ed(ED2, 1u | (1u << 7) | (2u << 11) | (8u << 16), TD_M_TAIL, TD_M_TAIL, 0);

	UsbOhciFrameTick(&u);
	CHECK(gamepad.reports_sent == 1);
	CHECK(g_dma[G_BUF - g_dma_base + 6] == 8);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);
	CHECK(UsbOhciIsQuiet(&u));

	/* Idle poll NAKs cleanly without overwriting DMA buffer */
	const uint64_t naks_before = u.td_naks;
	memset(g_dma + (G_BUF - g_dma_base), 0xC3, 9);
	put_td(TD_G, 0x03100000u, G_BUF, TD_G_TAIL, G_BUF + 8u);
	put_ed(ED, 2u | (1u << 7) | (2u << 11) | (9u << 16), TD_G, TD_G_TAIL, ED2);
	UsbOhciFrameTick(&u);
	CHECK(u.td_naks > naks_before);
	CHECK(gamepad.reports_sent == 1);
	CHECK(g_dma[G_BUF - g_dma_base] == 0xC3);

	/* Update both mouse & gamepad state; both deliver on the same periodic schedule */
	const int8_t axes[4] = { 50, -90, 127, -127 };
	const uint8_t trigs[2] = { 200, 15 };
	CHECK(usb_hid_gamepad_set_state(&gamepad, axes, trigs, 5, 0x1234u));
	usb_hid_mouse_motion(&mouse, 12, -7);
	CHECK(!UsbOhciIsQuiet(&u));

	const unsigned mouse_len = usb_hid_mouse_wide() ? 5 : 3;
	put_td(TD_M, 0x03100000u, M_BUF, TD_M_TAIL, M_BUF + mouse_len - 1);
	put_ed(ED2, 1u | (1u << 7) | (2u << 11) | (8u << 16), TD_M, TD_M_TAIL, 0);
	UsbOhciFrameTick(&u);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);
	CHECK(gamepad.reports_sent == 2);
	CHECK(mouse.reports_sent == 1);
	CHECK((int8_t)g_dma[G_BUF - g_dma_base + 0] == 50);
	CHECK((int8_t)g_dma[G_BUF - g_dma_base + 1] == -90);
	CHECK((int8_t)g_dma[G_BUF - g_dma_base + 2] == 127);
	CHECK((int8_t)g_dma[G_BUF - g_dma_base + 3] == -127);
	CHECK(g_dma[G_BUF - g_dma_base + 4] == 200);
	CHECK(g_dma[G_BUF - g_dma_base + 5] == 15);
	CHECK(g_dma[G_BUF - g_dma_base + 6] == 5);
	CHECK(g_dma[G_BUF - g_dma_base + 7] == 0x34);
	CHECK(g_dma[G_BUF - g_dma_base + 8] == 0x12);
	CHECK((int8_t)g_dma[M_BUF - g_dma_base + 1] == 12);
	CHECK((int8_t)g_dma[M_BUF - g_dma_base + (mouse_len == 5 ? 3 : 2)] == -7);
	if (mouse_len == 5) {
		CHECK(g_dma[M_BUF - g_dma_base + 2] == 0);
		CHECK(g_dma[M_BUF - g_dma_base + 4] == 0xff);
	}
	CHECK(UsbOhciIsQuiet(&u));

	/* Failed DMA on gamepad report leaves dirty intact for retry */
	const int8_t axes2[4] = { 1, 2, 3, 4 };
	CHECK(usb_hid_gamepad_set_state(&gamepad, axes2, trigs, 8, 0x0001u));
	const uint32_t bad_addr = g_dma_base + sizeof(g_dma);
	put_td(TD_G, 0x03100000u, bad_addr, TD_G_TAIL, bad_addr + 8u);
	put_ed(ED, 2u | (1u << 7) | (2u << 11) | (9u << 16), TD_G, TD_G_TAIL, ED2);
	UsbOhciFrameTick(&u);
	CHECK(gamepad.reports_sent == 2 && gamepad.dirty);
	put_td(TD_G, 0x03100000u, G_BUF, TD_G_TAIL, G_BUF + 8u);
	UsbOhciFrameTick(&u);
	wr(&u, OHCI_INTSTATUS, OHCI_INT_WDH);
	CHECK(gamepad.reports_sent == 3 && !gamepad.dirty);

	/* Hotplug disconnect clears CCS/PES/PRS, sets CSC, raises RHSC, wakes wake_fn */
	const unsigned wakes_before_unplug = g_wake_count;
	UsbOhciAttachPortDevice(&u, 1, false);
	const uint32_t ps2 = rd(&u, OHCI_RHPORTSTATUS1 + 4u);
	CHECK((ps2 & (OHCI_PORT_CCS | OHCI_PORT_PES | OHCI_PORT_PRS)) == 0);
	CHECK((ps2 & OHCI_PORT_CSC) != 0);
	CHECK((rd(&u, OHCI_INTSTATUS) & OHCI_INT_RHSC) != 0);
	CHECK(g_wake_count > wakes_before_unplug);

	/* Disconnected gamepad NAKs even if state changes */
	const int8_t axes3[4] = { 10, 20, 30, 40 };
	usb_hid_gamepad_set_state(&gamepad, axes3, trigs, 0, 0xFFFFu);
	put_td(TD_G, 0x03100000u, G_BUF, TD_G_TAIL, G_BUF + 8u);
	put_ed(ED, 2u | (1u << 7) | (2u << 11) | (9u << 16), TD_G, TD_G_TAIL, ED2);
	const uint64_t naks_after_unplug = u.td_naks;
	UsbOhciFrameTick(&u);
	CHECK(u.td_naks > naks_after_unplug);
	CHECK(gamepad.reports_sent == 3);
}

static void test_mass_storage_precedence_on_port2(void)
{
	UsbOhci u;
	UsbHidGamepad gamepad;
	UsbMassStorage storage;
	UsbMassStorageBackend backend = {};
	backend.total_blocks = 16;
	memset(g_dma, 0, sizeof g_dma);

	UsbOhciReset(&u, BASE, test_now_ns, NULL);
	UsbOhciBindMemory(&u, test_memory, NULL);
	UsbMassStorageReset(&storage, &backend);
	UsbOhciBindHidGamepad(&u, &gamepad, 1);
	UsbOhciBindMassStorage(&u, &storage, 1);
	UsbOhciAttachPortDevice(&u, 1, true);
	wr(&u, OHCI_HCCA, HCCA);
	wr(&u, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL | 0x10u);
	wr(&u, OHCI_RHPORTSTATUS1 + 4u, OHCI_PORT_PRS);
	for (unsigned i = 0; i < 10; ++i) UsbOhciFrameTick(&u);

	/* Address 0 GET_DESCRIPTOR(device) must be answered by Mass Storage, not Gamepad */
	static const uint8_t get_dev[8] = { 0x80, 0x06, 0x00, 0x01, 0, 0, 18, 0 };
	queue_control(&u, 0, get_dev, 18);
	const uint8_t *d = g_dma + (BUF + 0x100u - g_dma_base);
	const uint16_t vid = (uint16_t)(d[8] | (d[9] << 8));
	const uint16_t pid = (uint16_t)(d[10] | (d[11] << 8));
	CHECK(!(vid == 0x1209u && pid == 0x5353u));

	/* SET_ADDRESS(4) must address Mass Storage, leaving Gamepad at 0 */
	static const uint8_t set_addr4[8] = { 0x00, 0x05, 0x04, 0x00, 0, 0, 0, 0 };
	queue_control(&u, 0, set_addr4, 0);
	CHECK(storage.address == 4 && gamepad.address == 0);
}

static void test_ohci_save_load_compatibility(void)
{
	CHECK(USB_OHCI_NDP == 2u);

	UsbOhci u1;
	UsbHidGamepad g1;
	g_now_ns = 12345000ull;
	UsbOhciReset(&u1, BASE, test_now_ns, NULL);
	UsbOhciBindMemory(&u1, test_memory, NULL);
	UsbOhciBindHidGamepad(&u1, &g1, 1);
	UsbOhciAttachPortDevice(&u1, 1, true);
	wr(&u1, OHCI_CONTROL, OHCI_HCFS_OPERATIONAL);
	wr(&u1, OHCI_RHPORTSTATUS1 + 4u, OHCI_PORT_PRS);
	for (unsigned i = 0; i < 5; ++i) UsbOhciFrameTick(&u1);

	DeviceStateWriter w1;
	CHECK(u1.SaveState(w1) && w1.Finalized());

	UsbOhci u2;
	UsbHidGamepad g2;
	g_now_ns = 99999000ull;
	UsbOhciReset(&u2, BASE, test_now_ns, NULL);
	UsbOhciBindMemory(&u2, test_memory, NULL);
	UsbOhciBindHidGamepad(&u2, &g2, 1);

	DeviceStateReader r1(w1.Data());
	CHECK(u2.LoadState(r1, g_now_ns) && r1.AtEnd());
	CHECK(u2.hid_gamepad == &g2 && u2.hid_gamepad_port == 1);
	CHECK((u2.portstatus[1] & (OHCI_PORT_CCS | OHCI_PORT_PRS)) ==
	      (OHCI_PORT_CCS | OHCI_PORT_PRS));
	CHECK(u2.port_reset_frames[1] == 5);

	DeviceStateWriter w2;
	CHECK(u2.SaveState(w2) && w2.Finalized());
	CHECK(w1.Data() == w2.Data());
}

int main(void)
{
	test_descriptors_and_bounds();
	test_device_control_and_reports();
	test_ohci_port2_enum_alongside_mouse_and_hotplug();
	test_mass_storage_precedence_on_port2();
	test_ohci_save_load_compatibility();
	printf("test_usb_hid_gamepad: %d checks passed\n", n_pass);
	return 0;
}
