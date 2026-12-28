/*
 *  usb_hid_mouse.h - a USB HID mouse device (descriptors + reports), host-side.
 *
 *  WHY THIS EXISTS (#416). Captured-pointer motion on the NewWorld path is limited by
 *  the emulated ADB mouse, not by anything on the host:
 *
 *    - an ADB Talk R0 report carries +/-63 units/axis (the guest runs handler 2;
 *      MEASURED, and it never negotiates anything else -- R3 TALK 0 / LISTEN 0);
 *    - at ~50 delivering polls/s that ceilings the cursor near 740 px/s REGARDLESS of
 *      host gain, which is why every host-side knob only traded hopping for slowness;
 *    - asserting handler 4 (+/-511) was tried and REFUTED: the guest decodes 7 bits, so
 *      deltas above 63 alias negative and the pointer cannot travel in a straight line.
 *
 *  USB HID is the only route that removes the ADB bottleneck instead of pretending the
 *  guest negotiated a wider ADB handler, and it is
 *  what the emulated machine actually had -- NewWorld begins with the 1998 iMac, which
 *  shipped USB input and had no ADB port at all. A HID mouse polls up to 1 kHz and, with
 *  an 8-bit boot-mouse-compatible descriptor, carries +/-127 per axis at 100 Hz. Excess
 *  is retained for the next poll, unlike the measured ADB path which discarded it.
 *
 *  SCOPE, HONESTLY. This dependency-free unit is the USB device: descriptors, control
 *  requests, motion accumulation and report encoding. The OHCI machine model owns DMA,
 *  scheduling and interrupts. Keeping that boundary lets unit tests drive the device
 *  without an emulator while live boots prove the complete native Mac OS path.
 *
 *  REPORT FORMAT. #270 keeps the boot interface for Apple driver matching.
 *  Report protocol defaults to signed 16-bit X/Y on 9.2.2. Boot protocol
 *  and the rollback descriptor retain the three-byte 9.2.1 layout.
 *
 *  ⚠ THAT CLAIM IS MEDIA-DEPENDENT, AND THE OMISSION COST A DAY (#574).
 *
 *  It holds on an INSTALLED System Folder. It does NOT hold on the write-locked
 *  9.2.1 installer-CD volume that the default diagnostic profiles boot, where
 *  enumeration stops after the device descriptor and `configured` stays 0
 *  forever. Someone reading the paragraph above, seeing a dead mouse, and
 *  concluding "the descriptor must have regressed" will burn a day on this file.
 *  It is not this file. Verified 2026-08-01 on one build, two volumes:
 *  installed -> configured=1, 11,880 reports; installer -> configured=0, zero.
 *
 *  BEFORE SUSPECTING THIS UNIT, CHECK THE BOOT VOLUME. See the triage note at
 *  the setup-trace recorder in dev_usb_ohci.cpp.
 */

#ifndef USB_HID_MOUSE_H
#define USB_HID_MOUSE_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "mouse_button_queue.h"
#include "usb_pointer_convergence.h"

/* ---- USB constants used below (kept local: this header has no USB stack) ---- */
#define UHM_DESC_DEVICE          0x01
#define UHM_DESC_CONFIG          0x02
#define UHM_DESC_STRING          0x03
#define UHM_DESC_INTERFACE       0x04
#define UHM_DESC_ENDPOINT        0x05
#define UHM_DESC_HID             0x21
#define UHM_DESC_HID_REPORT      0x22

#define UHM_REQ_GET_STATUS       0x00
#define UHM_REQ_CLEAR_FEATURE    0x01
#define UHM_REQ_SET_FEATURE      0x03
#define UHM_FEATURE_REMOTE_WAKEUP 1

#define UHM_REQ_GET_DESCRIPTOR   0x06
#define UHM_REQ_SET_ADDRESS      0x05
#define UHM_REQ_SET_CONFIG       0x09
#define UHM_REQ_GET_CONFIG       0x08
#define UHM_REQ_SET_IDLE         0x0A   /* HID class */
#define UHM_REQ_SET_PROTOCOL     0x0B   /* HID class: 0=boot, 1=report */
#define UHM_REQ_GET_PROTOCOL     0x03

#define UHM_EP0_MAXPKT           8
#define UHM_EP_IN                0x81
#define UHM_EP_MAXPKT            3
#define UHM_EP_INTERVAL_MS       10

/* Legacy and boot reports share the narrow layout. */
#define UHM_WIDE_REPORT_LEN      5
#define UHM_REPORT_LEN           3
#define UHM_BOOT_REPORT_LEN      3

typedef struct {
	uint8_t  address;          /* assigned by SET_ADDRESS; 0 until then */
	uint8_t  configured;       /* SET_CONFIGURATION seen */
	uint8_t  protocol;         /* 0 = boot, 1 = report (default 1 per spec) */
	uint8_t  idle_rate;
	bool remote_wakeup;       /* host SET_FEATURE permission; reset/config clears it */

	/* Pending motion, in guest units. Accumulated by the input thread, drained into
	 * reports. int32 so a fast flick cannot overflow before it is reported -- the
	 * whole point of this device is that motion is not silently discarded. */
	int32_t  dx, dy;
	int8_t   wheel;            /* reserved until a compatible wheel report is proven */
	uint8_t  buttons;          /* bit0 left, bit1 right, bit2 middle */
	uint8_t  last_buttons;     /* last REPORTED buttons, for change detection */
	MouseButtonQueue button_queue;

	/* Diagnostics: no motion may vanish without being counted (the ADB path had a
	 * loss channel counted NOWHERE, and a 120532-unit loss read as zero for it). */
	uint64_t units_in, units_out, reports_sent;
	uint64_t units_superseded; /* pending target correction replaced/retired */
	uint64_t clamped_reports;  /* an axis exceeded the active field this poll */
	struct NsPointerTrace *pointer_trace; /* optional observer; never touched by report generation */
	int16_t  last_report_dx;   /* last motion deltas emitted by usb_hid_mouse_report */
	int16_t  last_report_dy;
	uint32_t last_td_len;      /* successful interrupt IN capacity, diagnostics only */
	UsbPtrConvergence conv;
} UsbHidMouse;

/* ---------------------------------------------------------------------------
 * HID report descriptor: conventional relative boot mouse.
 * ------------------------------------------------------------------------- */
static const uint8_t uhm_report_descriptor[] = {
	0x05, 0x01,        /* Usage Page (Generic Desktop)      */
	0x09, 0x02,        /* Usage (Mouse)                     */
	0xA1, 0x01,        /* Collection (Application)          */
	0x09, 0x01,        /*   Usage (Pointer)                 */
	0xA1, 0x00,        /*   Collection (Physical)           */
	0x05, 0x09,        /*     Usage Page (Button)           */
	0x19, 0x01,        /*     Usage Minimum (1)             */
	0x29, 0x03,        /*     Usage Maximum (3)             */
	0x15, 0x00,        /*     Logical Minimum (0)           */
	0x25, 0x01,        /*     Logical Maximum (1)           */
	0x95, 0x03,        /*     Report Count (3)              */
	0x75, 0x01,        /*     Report Size (1)               */
	0x81, 0x02,        /*     Input (Data,Var,Abs)          */
	0x95, 0x01,        /*     Report Count (1)              */
	0x75, 0x05,        /*     Report Size (5)               */
	0x81, 0x03,        /*     Input (Cnst,Var,Abs) padding  */
	0x05, 0x01,        /*     Usage Page (Generic Desktop)  */
	0x09, 0x30,        /*     Usage (X)                     */
	0x09, 0x31,        /*     Usage (Y)                     */
	0x15, 0x81,        /*     Logical Minimum (-127)        */
	0x25, 0x7F,        /*     Logical Maximum (127)         */
	0x75, 0x08,        /*     Report Size (8)               */
	0x95, 0x02,        /*     Report Count (2)              */
	0x81, 0x06,        /*     Input (Data,Var,Rel)          */
	0xC0,              /*   End Collection                  */
	0xC0               /* End Collection                    */
};

/* Share the button and usage prefix verbatim with the rollback descriptor. */
static const uint8_t uhm_wide_axes[] = {
	0x16, 0x00, 0x80,  /* Logical Minimum (-32768) */
	0x26, 0xff, 0x7f,  /* Logical Maximum (32767) */
	0x75, 0x10, 0x95, 0x02,  /* two 16-bit fields */
	0x81, 0x06, 0xc0, 0xc0   /* relative, end both collections */
};
enum { UHM_AXIS_OFFSET = 38, UHM_WIDE_DESC_LEN = UHM_AXIS_OFFSET + sizeof(uhm_wide_axes) };

/* External inline linkage shares one latch across OHCI and snapshot translation
 * units. A reset or SET_PROTOCOL must never change the enumerated endpoint. */
inline bool usb_hid_mouse_wide(bool guest_preference = true)
{
	// Startup supplies the per-Mac choice before publishing OHCI. Explicit
	// diagnostic overrides win for same-binary comparisons.
	static const bool enabled = [guest_preference] {
		const char *value = getenv("NS_USB_HID_16BIT");
		return value ? strcmp(value, "0") != 0 : guest_preference;
	}();
	return enabled;
}

/* DIAGNOSTIC-ONLY identity override (#574). NOT a fix, NOT default-on, and must
 * never be landed as one.
 *
 * The enumeration wall is: the guest reads this descriptor cleanly and then never
 * requests the CONFIG descriptor. In the Mac OS 9 USB family the config fetch
 * happens while the Expert looks for a driver to CLAIM the device, so "no claim"
 * and "rejected the bytes" produce the identical trace. The only cheap way to
 * tell them apart is to present an identity Apple's own match tables already
 * know, and see whether the config request appears.
 *
 * That is a MEASUREMENT, not a repair: if it works it tells us matching is the
 * wall, and the real fix is to make our own identity matchable honestly -- not
 * to ship a forged Apple VID/PID. Hence env-gated, loud, and off by default,
 * following the NS_M18_CFM_CONNECT diagnostic-poke precedent.
 */
static uint8_t uhm_device_descriptor[] = {
	18,                 /* bLength                                  */
	UHM_DESC_DEVICE,
	0x10, 0x01,         /* bcdUSB 1.10 (OHCI is a USB 1.1 controller) */
	0x00,               /* bDeviceClass: per-interface               */
	0x00, 0x00,
	UHM_EP0_MAXPKT,     /* bMaxPacketSize0                          */
	0x4B, 0x05,         /* idVendor  0x054B -- see the note below    */
	0x01, 0x00,         /* idProduct                                */
	0x00, 0x01,         /* bcdDevice                                */
	0x00, 0x00, 0x00,   /* no string descriptors are implemented     */
	0x01                /* bNumConfigurations                       */
};
/* NOTE on idVendor: deliberately NOT Apple's 0x05AC. Claiming to be a specific real
 * Apple product would be a fabricated identity, and a guest could bind an
 * Apple-product-specific driver on the strength of it. A generic HID mouse is matched
 * on its interface class (3/1/2), which is what we actually implement. */

#define UHM_CONFIG_TOTAL_LEN 34   /* 9 config + 9 interface + 9 HID + 7 endpoint */

static const uint8_t uhm_config_descriptor[UHM_CONFIG_TOTAL_LEN] = {
	/* Configuration */
	9, UHM_DESC_CONFIG,
	UHM_CONFIG_TOTAL_LEN, 0x00,
	0x01,               /* bNumInterfaces                     */
	0x01,               /* bConfigurationValue                */
	0x00,               /* iConfiguration                     */
	0xa0,               /* bus-powered, device remote wake supported (#2804) */
	50,                 /* bMaxPower: 100 mA                  */
	/* Interface: HID / boot / mouse */
	9, UHM_DESC_INTERFACE,
	0x00, 0x00,
	0x01,               /* bNumEndpoints                      */
	0x03,               /* bInterfaceClass: HID               */
	0x01,               /* bInterfaceSubClass: boot interface */
	0x02,               /* bInterfaceProtocol: mouse          */
	0x00,
	/* HID descriptor */
	9, UHM_DESC_HID,
	0x10, 0x01,         /* bcdHID 1.10                        */
	0x00,               /* bCountryCode                       */
	0x01,               /* bNumDescriptors                    */
	UHM_DESC_HID_REPORT,
	(uint8_t)(sizeof(uhm_report_descriptor) & 0xFF),
	(uint8_t)(sizeof(uhm_report_descriptor) >> 8),
	/* Endpoint 1 IN, interrupt */
	7, UHM_DESC_ENDPOINT,
	UHM_EP_IN,
	0x03,               /* bmAttributes: interrupt            */
	UHM_EP_MAXPKT, 0x00,
	UHM_EP_INTERVAL_MS
};

static inline void usb_hid_mouse_reset(UsbHidMouse *m)
{
	memset(m, 0, sizeof(*m));
	m->protocol = 1;            /* report protocol is the spec default */
	mouse_button_queue_reset(&m->button_queue, 0);
	usb_ptr_conv_reset(&m->conv, 0);
}

/* Accumulate host motion. Never drops: the accumulator is 32-bit and the report
 * clamps, carrying the remainder forward (see usb_hid_mouse_report). */
static inline void usb_hid_mouse_motion(UsbHidMouse *m, int dx, int dy)
{
	m->dx += dx;
	m->dy += dy;
	m->units_in += (uint64_t)((dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy));
}

/* Replace, rather than accumulate, a pending closed-loop correction. Relative
 * mouse motion is a stream and must use usb_hid_mouse_motion(); an absolute host
 * pointer supplies a target, so a newer target or guest-position observation
 * supersedes any undelivered remainder from the older observation. Accounting
 * the retired units keeps that intentional replacement visible. */
static inline void usb_hid_mouse_replace_motion(UsbHidMouse *m, int dx, int dy)
{
	m->units_superseded +=
	    (uint64_t)((m->dx < 0 ? -m->dx : m->dx) + (m->dy < 0 ? -m->dy : m->dy));
	m->dx = dx;
	m->dy = dy;
	m->units_in += (uint64_t)((dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy));
}

/* Convert an absolute-target position error into one relative USB report.
 * Mac OS applies its own tracking curve after consuming HID deltas, so feeding
 * the full error back is an unstable controller: a measured Finder run
 * alternated forever between (757,237) and (1004,0) for target (900,100).
 * Half gain is conservative under that measured ~2x guest response. A one-pixel
 * deadband prevents integer rounding from creating a final +/-1 oscillation. */
static inline int usb_hid_mouse_absolute_correction(int error)
{
	if (error >= -1 && error <= 1)
		return 0;
	return error / 2;
}

static inline void usb_hid_mouse_buttons(UsbHidMouse *m, unsigned mask)
{
	m->buttons = (uint8_t)(mask & 7u);
	mouse_button_queue_set(&m->button_queue, m->buttons);
}

/* Pure non-consuming predicate for OHCI quiet-batching (NS_USB_OHCI_QUIET):
 * true iff the next interrupt IN poll would emit a report rather than NAK. */
static inline bool usb_hid_mouse_has_pending(const UsbHidMouse *m)
{
	if (!m)
		return false;
	return m->dx != 0 || m->dy != 0 || m->wheel != 0 ||
	       mouse_button_queue_pending(&m->button_queue, m->last_buttons);
}

/* `auto` is a capability policy, not a hardware-presence assertion. Input that
 * needs delivery now may stay on USB only after the guest has completed
 * SET_CONFIGURATION. Passive absolute targets are different: a VNC viewer can
 * publish one merely because the pointer entered its canvas, so callers pass
 * delivery_required_now=false and retain USB while capability is still unknown.
 * Explicit USB is represented by auto_mode=false and never falls back,
 * preserving the strict bring-up/control route. */
static inline bool usb_hid_mouse_auto_fallback_needed(const UsbHidMouse *m,
                                                       bool auto_mode,
                                                       bool usb_selected,
                                                       bool delivery_required_now)
{
	return auto_mode && usb_selected && !m->configured && delivery_required_now;
}

static inline int usb_hid_mouse_report_length(const UsbHidMouse *m)
{
	return m->protocol == 1 && usb_hid_mouse_wide() ? UHM_WIDE_REPORT_LEN : UHM_BOOT_REPORT_LEN;
}

/* NAK idle or undersized polls before consuming any button edge or motion.
 * Excess motion is carried to the next poll in either protocol. */
static inline int usb_hid_mouse_report(UsbHidMouse *m, uint8_t *out, int out_max)
{
	const int report_len = usb_hid_mouse_report_length(m);
	const bool wide = report_len == UHM_WIDE_REPORT_LEN;
	if (out_max < report_len)
		return 0;
	/* Report on motion OR a button transition. Reporting only on motion would swallow
	 * a click made without moving; reporting unconditionally would flood the guest with
	 * no-op events, which is what an interrupt endpoint NAKs to avoid. */
	const int moved = (m->dx != 0 || m->dy != 0 || m->wheel != 0);
	uint8_t report_buttons = m->last_buttons;
	const int buttons_changed = mouse_button_queue_next(&m->button_queue,
		m->last_buttons, &report_buttons);
	if (!moved && !buttons_changed)
		return 0;

	const int32_t LO = wide ? -32768 : -127;
	const int32_t HI = wide ? 32767 : 127;
	int32_t sx = m->dx, sy = m->dy;
	if (sx > HI) { sx = HI; m->clamped_reports++; }
	if (sx < LO) { sx = LO; m->clamped_reports++; }
	if (sy > HI) { sy = HI; m->clamped_reports++; }
	if (sy < LO) { sy = LO; m->clamped_reports++; }

	out[0] = report_buttons;
	out[1] = (uint8_t)sx;
	if (wide) {
		out[2] = (uint8_t)((uint16_t)sx >> 8);
		out[3] = (uint8_t)sy;
		out[4] = (uint8_t)((uint16_t)sy >> 8);
	} else {
		out[2] = (uint8_t)sy;
	}

	m->dx -= sx;                /* carry the remainder, never discard it */
	m->dy -= sy;
	m->wheel = 0;
	m->last_buttons = report_buttons;
	m->last_report_dx = (int16_t)sx;
	m->last_report_dy = (int16_t)sy;
	m->units_out += (uint64_t)((sx < 0 ? -sx : sx) + (sy < 0 ? -sy : sy));
	m->reports_sent++;
	return report_len;
}

/* Handle a control (SETUP) transfer. Returns the number of bytes placed in `out` for
 * an IN transfer, 0 for a handled no-data request, or -1 for an unsupported request
 * (which the caller must STALL -- silently succeeding would let a driver believe a
 * request took effect when it did not). */
static inline int usb_hid_mouse_control(UsbHidMouse *m,
                                        uint8_t bmRequestType, uint8_t bRequest,
                                        uint16_t wValue, uint16_t wIndex,
                                        uint16_t wLength, uint8_t *out, int out_max)
{
	const bool in = (bmRequestType & 0x80) != 0;
	const unsigned type = (bmRequestType >> 5) & 3;   /* 0 standard, 1 class */

	/* USB 2.0 9.4.1/9.4.5/9.4.9: capability is not permission. The host
	 * must enable device remote wake; otherwise mouse input cannot resume USB.
	 * Recipient/interface lookalikes must STALL, not grant device permission. */
	if (bmRequestType == 0x80 && bRequest == UHM_REQ_GET_STATUS &&
	    wValue == 0 && wIndex == 0 && wLength == 2) {
		uint8_t status[2] = { (uint8_t)(m->remote_wakeup ? 2 : 0), 0 };
		int n = 2;
		if (n > out_max) n = out_max;
		if (n < 0) return -1;
		memcpy(out, status, n);
		return n;
	}
	if (bmRequestType == 0x00 &&
	    (bRequest == UHM_REQ_SET_FEATURE || bRequest == UHM_REQ_CLEAR_FEATURE) &&
	    wValue == UHM_FEATURE_REMOTE_WAKEUP && wIndex == 0 && wLength == 0 &&
	    m->configured) {
		m->remote_wakeup = bRequest == UHM_REQ_SET_FEATURE;
		return 0;
	}
	if (type == 0 && bRequest == UHM_REQ_GET_DESCRIPTOR && in) {
		const uint8_t dt = (uint8_t)(wValue >> 8);
		if (out_max < 0) return -1;
		uint8_t descriptor[UHM_WIDE_DESC_LEN];
		const uint8_t *src = NULL;
		int len = 0;
		if (dt == UHM_DESC_DEVICE) {
			src = uhm_device_descriptor; len = (int)sizeof(uhm_device_descriptor);
		} else if (dt == UHM_DESC_CONFIG) {
			src = uhm_config_descriptor; len = (int)sizeof(uhm_config_descriptor);
			if (usb_hid_mouse_wide()) {
				memcpy(descriptor, src, len);
				descriptor[25] = UHM_WIDE_DESC_LEN;
				descriptor[31] = UHM_WIDE_REPORT_LEN;
				src = descriptor;
			}
		} else if (dt == UHM_DESC_HID_REPORT && usb_hid_mouse_wide()) {
			memcpy(descriptor, uhm_report_descriptor, UHM_AXIS_OFFSET);
			memcpy(descriptor + UHM_AXIS_OFFSET, uhm_wide_axes, sizeof(uhm_wide_axes));
			src = descriptor;
			len = sizeof(descriptor);
		} else if (dt == UHM_DESC_HID_REPORT) {
			src = uhm_report_descriptor; len = (int)sizeof(uhm_report_descriptor);
		} else {
			return -1;          /* strings etc: STALL rather than invent one */
		}
		if (len > (int)wLength) len = (int)wLength;
		if (len > out_max)      len = out_max;
		memcpy(out, src, (size_t)len);
		return len;
	}
	if (type == 0 && bRequest == UHM_REQ_SET_ADDRESS && !in) {
		m->address = (uint8_t)(wValue & 0x7F);
		return 0;
	}
	if (bmRequestType == 0 && bRequest == UHM_REQ_SET_CONFIG &&
	    wValue <= 1 && wIndex == 0 && wLength == 0) {
		m->configured = (wValue != 0) ? 1 : 0;
		m->remote_wakeup = false; /* SET_CONFIGURATION returns to default feature state */
		return 0;
	}
	if (type == 0 && bRequest == UHM_REQ_GET_CONFIG && in) {
		if (out_max < 1) return -1;
		out[0] = m->configured ? 1 : 0;
		return 1;
	}
	/* GET_REPORT samples current buttons. Relative axes have no persistent
	 * position, and EP0 must not steal pending interrupt motion or edges. */
	if (bmRequestType == 0xa1 && bRequest == 1 && wValue == 0x0100 && wIndex == 0) {
		int n = usb_hid_mouse_report_length(m);
		if (n > wLength) n = wLength;
		if (n > out_max) n = out_max;
		if (n <= 0) return -1;
		memset(out, 0, n);
		out[0] = m->buttons;
		return n;
	}
	if (bmRequestType == 0x21 && bRequest == UHM_REQ_SET_PROTOCOL &&
	    wValue <= 1 && wIndex == 0 && wLength == 0) {
		m->protocol = (uint8_t)(wValue & 1);
		return 0;
	}
	if (type == 1 && bRequest == UHM_REQ_GET_PROTOCOL && in) {
		if (out_max < 1) return -1;
		out[0] = m->protocol;
		return 1;
	}
	if (type == 1 && bRequest == UHM_REQ_SET_IDLE && !in) {
		m->idle_rate = (uint8_t)(wValue >> 8);
		return 0;
	}
	return -1;
}

#endif /* USB_HID_MOUSE_H */
