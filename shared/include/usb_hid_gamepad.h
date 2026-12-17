/*
 *  usb_hid_gamepad.h - USB 1.1 full-speed HID Gamepad device (descriptors + reports).
 *
 *  Exposes a standard non-boot USB HID Gamepad targeting Mac OS 9.2.2's native
 *  USB + HID Library + InputSprocket USB stack without guest extensions.
 *
 *  This dependency-free unit owns descriptors, EP0 control requests, input state,
 *  and 9-byte report encoding. The OHCI machine model owns DMA, scheduling,
 *  port attachment, and interrupts.
 */

#ifndef USB_HID_GAMEPAD_H
#define USB_HID_GAMEPAD_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* ---- USB constants (kept local so this header stays dependency-free) ---- */
#define UHG_DESC_DEVICE          0x01
#define UHG_DESC_CONFIG          0x02
#define UHG_DESC_STRING          0x03
#define UHG_DESC_INTERFACE       0x04
#define UHG_DESC_ENDPOINT        0x05
#define UHG_DESC_HID             0x21
#define UHG_DESC_HID_REPORT      0x22

#define UHG_REQ_GET_STATUS       0x00
#define UHG_REQ_CLEAR_FEATURE    0x01
#define UHG_REQ_SET_FEATURE      0x03
#define UHG_FEATURE_REMOTE_WAKEUP 1

#define UHG_REQ_SET_ADDRESS      0x05
#define UHG_REQ_GET_DESCRIPTOR   0x06
#define UHG_REQ_GET_CONFIG       0x08
#define UHG_REQ_SET_CONFIG       0x09

/* HID class requests (USB HID 1.11 section 7.2) */
#define UHG_REQ_GET_REPORT       0x01
#define UHG_REQ_GET_IDLE         0x02
#define UHG_REQ_GET_PROTOCOL     0x03
#define UHG_REQ_SET_IDLE         0x0A
#define UHG_REQ_SET_PROTOCOL     0x0B

#define UHG_EP0_MAXPKT           8
#define UHG_EP_IN                0x81
#define UHG_EP_MAXPKT            9
#define UHG_EP_INTERVAL_MS       10

#define UHG_REPORT_LEN           9
#define UHG_HAT_CENTERED         8

/* Neutral pid.codes-style vendor/product ID (never Apple's 0x05AC). */
#define UHG_VID_LO               0x09
#define UHG_VID_HI               0x12
#define UHG_PID_LO               0x53
#define UHG_PID_HI               0x53

typedef struct {
	uint8_t  address;          /* assigned by SET_ADDRESS; 0 until then */
	uint8_t  configured;       /* SET_CONFIGURATION seen */
	uint8_t  protocol;         /* 0 = boot, 1 = report (default 1 per spec) */
	uint8_t  idle_rate;
	bool     remote_wakeup;    /* host SET_FEATURE permission; reset/config clears it */

	/* Report payload state (9 bytes): 4 signed axes, 2 triggers, hat, 16 buttons. */
	int8_t   axes[4];          /* X, Y, Z, Rz (-127..127, 0 = centered) */
	uint8_t  triggers[2];      /* Rx, Ry (0..255) */
	uint8_t  hat;              /* 0..7 clockwise from N; 8 = null/centered */
	uint16_t buttons;          /* bits 0..15 -> HID buttons 1..16 */
	bool     dirty;            /* true on state change or initial poll after configure */

	/* Diagnostics */
	uint64_t reports_sent;
	uint64_t state_updates;
} UsbHidGamepad;

/* ---------------------------------------------------------------------------
 * HID report descriptor: 4 signed axes + 2 unsigned triggers + 4-bit hat + 16 buttons.
 * ------------------------------------------------------------------------- */
static const uint8_t uhg_report_descriptor[] = {
	0x05, 0x01,        /* Usage Page (Generic Desktop)      */
	0x09, 0x05,        /* Usage (Game Pad)                  */
	0xA1, 0x01,        /* Collection (Application)          */
	0x05, 0x01,        /*   Usage Page (Generic Desktop)    */
	0x09, 0x30,        /*   Usage (X)                       */
	0x09, 0x31,        /*   Usage (Y)                       */
	0x09, 0x32,        /*   Usage (Z)                       */
	0x09, 0x35,        /*   Usage (Rz)                      */
	0x15, 0x81,        /*   Logical Minimum (-127)          */
	0x25, 0x7F,        /*   Logical Maximum (127)           */
	0x75, 0x08,        /*   Report Size (8)                 */
	0x95, 0x04,        /*   Report Count (4)                */
	0x81, 0x02,        /*   Input (Data,Var,Abs)            */
	0x09, 0x33,        /*   Usage (Rx)                      */
	0x09, 0x34,        /*   Usage (Ry)                      */
	0x15, 0x00,        /*   Logical Minimum (0)             */
	0x26, 0xFF, 0x00,  /*   Logical Maximum (255)           */
	0x75, 0x08,        /*   Report Size (8)                 */
	0x95, 0x02,        /*   Report Count (2)                */
	0x81, 0x02,        /*   Input (Data,Var,Abs)            */
	0x09, 0x39,        /*   Usage (Hat Switch)              */
	0x15, 0x00,        /*   Logical Minimum (0)             */
	0x25, 0x07,        /*   Logical Maximum (7)             */
	0x65, 0x00,        /*   Unit (None)                     */
	0x75, 0x04,        /*   Report Size (4)                 */
	0x95, 0x01,        /*   Report Count (1)                */
	0x81, 0x42,        /*   Input (Data,Var,Abs,Null)       */
	0x75, 0x04,        /*   Report Size (4)                 */
	0x95, 0x01,        /*   Report Count (1)                */
	0x81, 0x03,        /*   Input (Cnst,Var,Abs) padding    */
	0x05, 0x09,        /*   Usage Page (Button)             */
	0x19, 0x01,        /*   Usage Minimum (1)               */
	0x29, 0x10,        /*   Usage Maximum (16)              */
	0x15, 0x00,        /*   Logical Minimum (0)             */
	0x25, 0x01,        /*   Logical Maximum (1)             */
	0x75, 0x01,        /*   Report Size (1)                 */
	0x95, 0x10,        /*   Report Count (16)               */
	0x81, 0x02,        /*   Input (Data,Var,Abs)            */
	0xC0               /* End Collection                    */
};

static const uint8_t uhg_device_descriptor[] = {
	18,                 /* bLength                                  */
	UHG_DESC_DEVICE,
	0x10, 0x01,         /* bcdUSB 1.10 (OHCI is a USB 1.1 controller) */
	0x00,               /* bDeviceClass: per-interface              */
	0x00, 0x00,         /* bDeviceSubClass, bDeviceProtocol         */
	UHG_EP0_MAXPKT,     /* bMaxPacketSize0                          */
	UHG_VID_LO, UHG_VID_HI, /* idVendor  0x1209 (non-Apple neutral) */
	UHG_PID_LO, UHG_PID_HI, /* idProduct 0x5353                     */
	0x00, 0x01,         /* bcdDevice 1.00                           */
	0x01,               /* iManufacturer                            */
	0x02,               /* iProduct ("SheepStation USB Gamepad")    */
	0x00,               /* iSerialNumber                            */
	0x01                /* bNumConfigurations                       */
};

#define UHG_CONFIG_TOTAL_LEN 34   /* 9 config + 9 interface + 9 HID + 7 endpoint */

static const uint8_t uhg_config_descriptor[UHG_CONFIG_TOTAL_LEN] = {
	/* Configuration */
	9, UHG_DESC_CONFIG,
	UHG_CONFIG_TOTAL_LEN, 0x00,
	0x01,               /* bNumInterfaces                     */
	0x01,               /* bConfigurationValue                */
	0x00,               /* iConfiguration                     */
	0xA0,               /* bus-powered, remote wakeup capable */
	50,                 /* bMaxPower: 100 mA                  */
	/* Interface: HID / non-boot / none */
	9, UHG_DESC_INTERFACE,
	0x00, 0x00,
	0x01,               /* bNumEndpoints                      */
	0x03,               /* bInterfaceClass: HID               */
	0x00,               /* bInterfaceSubClass: none           */
	0x00,               /* bInterfaceProtocol: none           */
	0x00,
	/* HID descriptor */
	9, UHG_DESC_HID,
	0x10, 0x01,         /* bcdHID 1.10                        */
	0x00,               /* bCountryCode                       */
	0x01,               /* bNumDescriptors                    */
	UHG_DESC_HID_REPORT,
	(uint8_t)(sizeof(uhg_report_descriptor) & 0xFF),
	(uint8_t)(sizeof(uhg_report_descriptor) >> 8),
	/* Endpoint 1 IN, interrupt */
	7, UHG_DESC_ENDPOINT,
	UHG_EP_IN,
	0x03,               /* bmAttributes: interrupt            */
	UHG_EP_MAXPKT, 0x00,
	UHG_EP_INTERVAL_MS
};

/* String descriptor 0: Language ID 0x0409 (English US). */
static const uint8_t uhg_string_langid[] = {
	4, UHG_DESC_STRING, 0x09, 0x04
};

/* String descriptor 1: "SheepStation". */
static const uint8_t uhg_string_manufacturer[] = {
	26, UHG_DESC_STRING,
	'S', 0, 'h', 0, 'e', 0, 'e', 0, 'p', 0, 'S', 0,
	't', 0, 'a', 0, 't', 0, 'i', 0, 'o', 0, 'n', 0
};

/* String descriptor 2: "SheepStation USB Gamepad". */
static const uint8_t uhg_string_product[] = {
	50, UHG_DESC_STRING,
	'S', 0, 'h', 0, 'e', 0, 'e', 0, 'p', 0, 'S', 0, 't', 0, 'a', 0,
	't', 0, 'i', 0, 'o', 0, 'n', 0, ' ', 0, 'U', 0, 'S', 0, 'B', 0,
	' ', 0, 'G', 0, 'a', 0, 'm', 0, 'e', 0, 'p', 0, 'a', 0, 'd', 0
};

static inline void usb_hid_gamepad_reset(UsbHidGamepad *g)
{
	if (!g)
		return;
	memset(g, 0, sizeof(*g));
	g->protocol = 1;            /* report protocol is the spec default */
	g->hat = UHG_HAT_CENTERED;  /* neutral null state */
}

static inline void usb_hid_gamepad_init(UsbHidGamepad *g)
{
	usb_hid_gamepad_reset(g);
}

/* Update gamepad state and mark dirty only when at least one field changes.
 * Clamps -128 axes to -127 (report logical minimum) and out-of-range hat to 8. */
static inline bool usb_hid_gamepad_set_state(UsbHidGamepad *g,
                                             const int8_t axes[4],
                                             const uint8_t triggers[2],
                                             uint8_t hat,
                                             uint16_t buttons)
{
	if (!g)
		return false;

	int8_t norm_axes[4] = { 0, 0, 0, 0 };
	uint8_t norm_triggers[2] = { 0, 0 };
	for (int i = 0; i < 4; ++i) {
		int8_t v = axes ? axes[i] : 0;
		if (v < -127)
			v = -127;
		norm_axes[i] = v;
	}
	for (int i = 0; i < 2; ++i)
		norm_triggers[i] = triggers ? triggers[i] : 0;

	const uint8_t norm_hat = (hat <= 7u) ? hat : UHG_HAT_CENTERED;

	if (memcmp(g->axes, norm_axes, sizeof(norm_axes)) == 0 &&
	    memcmp(g->triggers, norm_triggers, sizeof(norm_triggers)) == 0 &&
	    g->hat == norm_hat &&
	    g->buttons == buttons)
		return false;

	memcpy(g->axes, norm_axes, sizeof(norm_axes));
	memcpy(g->triggers, norm_triggers, sizeof(norm_triggers));
	g->hat = norm_hat;
	g->buttons = buttons;
	g->dirty = true;
	g->state_updates++;
	return true;
}

static inline bool usb_hid_gamepad_has_pending(const UsbHidGamepad *g)
{
	return g != NULL && g->configured != 0 && g->dirty;
}

static inline void usb_hid_gamepad_encode_report(const UsbHidGamepad *g,
                                                 uint8_t out[UHG_REPORT_LEN])
{
	out[0] = (uint8_t)g->axes[0];
	out[1] = (uint8_t)g->axes[1];
	out[2] = (uint8_t)g->axes[2];
	out[3] = (uint8_t)g->axes[3];
	out[4] = g->triggers[0];
	out[5] = g->triggers[1];
	out[6] = (uint8_t)(g->hat & 0x0Fu);
	out[7] = (uint8_t)(g->buttons & 0xFFu);
	out[8] = (uint8_t)(g->buttons >> 8);
}

/* Build one EP1 interrupt IN report when state changed or on the initial poll
 * after SET_CONFIGURATION. Returns 0 when idle so OHCI NAKs cleanly. */
static inline int usb_hid_gamepad_poll_report(UsbHidGamepad *g,
                                              uint8_t *out, int out_max)
{
	if (!g || !out || out_max < UHG_REPORT_LEN || !g->dirty)
		return 0;

	usb_hid_gamepad_encode_report(g, out);
	g->dirty = false;
	g->reports_sent++;
	return UHG_REPORT_LEN;
}

static inline int usb_hid_gamepad_control(UsbHidGamepad *g,
                                          uint8_t bmRequestType, uint8_t bRequest,
                                          uint16_t wValue, uint16_t wIndex,
                                          uint16_t wLength, uint8_t *out, int out_max)
{
	if (!g)
		return -1;
	const bool in = (bmRequestType & 0x80) != 0;
	const unsigned type = (bmRequestType >> 5) & 3;   /* 0 standard, 1 class */

	if (bmRequestType == 0x80 && bRequest == UHG_REQ_GET_STATUS &&
	    wValue == 0 && wIndex == 0 && wLength == 2) {
		uint8_t status[2] = { (uint8_t)(g->remote_wakeup ? 2 : 0), 0 };
		int n = 2;
		if (n > out_max) n = out_max;
		if (n < 0) return -1;
		memcpy(out, status, (size_t)n);
		return n;
	}
	if ((bmRequestType == 0x81 || bmRequestType == 0x82) &&
	    bRequest == UHG_REQ_GET_STATUS && wValue == 0 && wLength == 2 &&
	    (bmRequestType == 0x81 ? wIndex == 0 : (wIndex == 0 || wIndex == UHG_EP_IN))) {
		uint8_t status[2] = { 0, 0 };
		int n = 2;
		if (n > out_max) n = out_max;
		if (n < 0) return -1;
		memcpy(out, status, (size_t)n);
		return n;
	}
	if (bmRequestType == 0x00 &&
	    (bRequest == UHG_REQ_SET_FEATURE || bRequest == UHG_REQ_CLEAR_FEATURE) &&
	    wValue == UHG_FEATURE_REMOTE_WAKEUP && wIndex == 0 && wLength == 0 &&
	    g->configured) {
		g->remote_wakeup = (bRequest == UHG_REQ_SET_FEATURE);
		return 0;
	}
	if (type == 0 && bRequest == UHG_REQ_GET_DESCRIPTOR && in) {
		const uint8_t dt = (uint8_t)(wValue >> 8);
		const uint8_t di = (uint8_t)(wValue & 0xFF);
		const uint8_t *src = NULL;
		int len = 0;
		if (dt == UHG_DESC_DEVICE && di == 0) {
			src = uhg_device_descriptor;
			len = (int)sizeof(uhg_device_descriptor);
		} else if (dt == UHG_DESC_CONFIG && di == 0) {
			src = uhg_config_descriptor;
			len = (int)sizeof(uhg_config_descriptor);
		} else if (dt == UHG_DESC_STRING) {
			if (di == 0) {
				src = uhg_string_langid;
				len = (int)sizeof(uhg_string_langid);
			} else if (di == 1) {
				src = uhg_string_manufacturer;
				len = (int)sizeof(uhg_string_manufacturer);
			} else if (di == 2) {
				src = uhg_string_product;
				len = (int)sizeof(uhg_string_product);
			} else {
				return -1;
			}
		} else if (dt == UHG_DESC_HID && di == 0) {
			src = &uhg_config_descriptor[18];
			len = 9;
		} else if (dt == UHG_DESC_HID_REPORT && di == 0) {
			src = uhg_report_descriptor;
			len = (int)sizeof(uhg_report_descriptor);
		} else {
			return -1;
		}
		if (len > (int)wLength) len = (int)wLength;
		if (len > out_max)      len = out_max;
		if (len < 0)            return -1;
		memcpy(out, src, (size_t)len);
		return len;
	}
	if (type == 0 && bRequest == UHG_REQ_SET_ADDRESS && !in &&
	    wIndex == 0 && wLength == 0 && wValue <= 0x7Fu) {
		g->address = (uint8_t)(wValue & 0x7Fu);
		return 0;
	}
	if (bmRequestType == 0x00 && bRequest == UHG_REQ_SET_CONFIG &&
	    wValue <= 1 && wIndex == 0 && wLength == 0) {
		g->configured = (wValue != 0) ? 1 : 0;
		g->remote_wakeup = false;
		if (g->configured)
			g->dirty = true;
		return 0;
	}
	if (type == 0 && bRequest == UHG_REQ_GET_CONFIG && in &&
	    wValue == 0 && wIndex == 0 && wLength >= 1) {
		if (out_max < 1) return -1;
		out[0] = g->configured ? 1 : 0;
		return 1;
	}
	if (type == 1 && bRequest == UHG_REQ_GET_REPORT && in &&
	    (uint8_t)(wValue >> 8) == 1 && (uint8_t)(wValue & 0xFF) == 0) {
		uint8_t rep[UHG_REPORT_LEN];
		usb_hid_gamepad_encode_report(g, rep);
		int len = UHG_REPORT_LEN;
		if (len > (int)wLength) len = (int)wLength;
		if (len > out_max)      len = out_max;
		if (len < 0)            return -1;
		memcpy(out, rep, (size_t)len);
		return len;
	}
	if (type == 1 && bRequest == UHG_REQ_SET_IDLE && !in) {
		g->idle_rate = (uint8_t)(wValue >> 8);
		return 0;
	}
	if (type == 1 && bRequest == UHG_REQ_GET_IDLE && in && wLength >= 1) {
		if (out_max < 1) return -1;
		out[0] = g->idle_rate;
		return 1;
	}
	if (type == 1 && bRequest == UHG_REQ_SET_PROTOCOL && !in) {
		g->protocol = (uint8_t)(wValue & 1);
		return 0;
	}
	if (type == 1 && bRequest == UHG_REQ_GET_PROTOCOL && in && wLength >= 1) {
		if (out_max < 1) return -1;
		out[0] = g->protocol;
		return 1;
	}
	return -1;
}

#endif /* USB_HID_GAMEPAD_H */
