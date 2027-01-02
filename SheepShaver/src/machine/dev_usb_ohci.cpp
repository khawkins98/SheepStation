/*
 *  dev_usb_ohci.cpp - OHCI USB host controller and root hub (Machine Layer).
 *
 *  Full rationale, aperture Rule-0 caveat, register map and the FORGE LINE are in
 *  dev_usb_ohci.h. Short version: #281 proved ExtValid1 bit 58 = USB-PRESENT, and the
 *  Core99 machine we claim to be really does have an OHCI -- so we model it. The root
 *  hub defaults empty. A bounded control/bulk/periodic ED/TD engine serves explicitly
 *  bound HID and Mass Storage contracts; arbitrary devices and isochronous transfers
 *  remain absent.
 *
 *  §2g: no malloc, no stdio on any path below -- these run on the Mach exception-handler
 *  thread under the bus region lock. Diagnostics are capture-only counters.
 */

#include "dev_usb_ohci.h"
#include "device_state_codec.h"
#include "usb_mass_storage.h"
#include "../include/usb_hid_mouse.h"
#include "../include/usb_hid_gamepad.h"
#include "../include/native_pointer_trace.h"
#include <string.h>

/* The controller unit test has no CPU or guest address space.  Production's strong
 * overrides snapshot the live DR register file at HcCommandStatus writes; weak zero/
 * refusal keeps this capture-only diagnostic inert in standalone device builds. */
extern "C" __attribute__((weak)) uint32_t ns_m18_usb_guest_gpr(unsigned) { return 0; }
extern "C" __attribute__((weak)) bool ns_m18_usb_guest_read_u32(uint32_t, uint32_t *)
{
	return false;
}

/* HcRevision: OHCI 1.0. */
#define OHCI_REVISION_10   0x00000010u

/* HcRhDescriptorA, built from USB_OHCI_NDP:
 *   bits 0-7   NDP     = port count
 *   bit  9     NPS     = 1  (no power switching: ports are always powered -- true of an
 *                            integrated KeyLargo root hub, and it keeps the driver from
 *                            waiting on a power-up sequence we do not model)
 *   bit  12    NOCP    = 1  (no over-current protection reporting)
 *   bits 24-31 POTPGT  = 1  (power-on to power-good, in 2ms units)
 */
#define OHCI_RHDESCA_VALUE  (0x01000000u | 0x00001000u | 0x00000200u | (USB_OHCI_NDP & 0xFFu))

/* HcRhDescriptorB: DeviceRemovable = 0 (all ports removable), PortPowerCtrlMask = 0. */
#define OHCI_RHDESCB_VALUE  0x00000000u

/* HcFmInterval power-on default: FI = 11999 (the standard 1 ms frame at 12 MHz). */
#define OHCI_FMINTERVAL_DEFAULT 0x00002EDFu

/* Frame period: OHCI frames are 1 ms. */
#define OHCI_FRAME_NS      1000000ull
#define OHCI_PORT_RESET_FRAMES 10u

/* The guest owns linked DMA objects, so every walk is bounded independently of their
 * contents. The HID device's largest descriptor is well below the transfer bound. */
#define OHCI_ED_BUDGET       64u
#define OHCI_TD_BUDGET       64u
#define OHCI_XFER_MAX       256u

enum {
	OHCI_CC_NO_ERROR = 0,
	OHCI_CC_STALL = 4,
	OHCI_CC_DATA_OVERRUN = 8,
	OHCI_CC_DATA_UNDERRUN = 9
};

static uint32_t get_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static bool dma_access(UsbOhci *u, uint32_t addr, void *buf, size_t len, int write)
{
	if (u->memory == NULL || len > OHCI_XFER_MAX || addr + len < addr ||
	    u->memory(u->memory_opaque, addr, buf, len, write) != 0) {
		u->dma_failures++;
		return false;
	}
	return true;
}

static bool dma_read_words(UsbOhci *u, uint32_t addr, uint32_t *words, unsigned count)
{
	uint8_t raw[16];
	if (count > 4 || !dma_access(u, addr, raw, count * 4u, 0))
		return false;
	for (unsigned i = 0; i < count; i++) words[i] = get_le32(raw + i * 4u);
	return true;
}

static bool dma_write_word(UsbOhci *u, uint32_t addr, uint32_t value)
{
	uint8_t raw[4]; put_le32(raw, value);
	return dma_access(u, addr, raw, sizeof raw, 1);
}

/* OHCI buffers may cross one 4 KiB page: CBP names the first byte and BE the last.
 * Return a bounded byte count; zero also represents the status-stage zero-length TD. */
static bool td_buffer_len(uint32_t cbp, uint32_t be, size_t *len)
{
	if (cbp == 0) { *len = 0; return true; }
	uint64_t n;
	if ((cbp & ~0xfffu) == (be & ~0xfffu))
		n = (uint64_t)be - cbp + 1u;
	else
		n = (uint64_t)(0x1000u - (cbp & 0xfffu)) + (be & 0xfffu) + 1u;
	if (n == 0 || n > OHCI_XFER_MAX) return false;
	*len = (size_t)n;
	return true;
}

static bool td_buffer_access(UsbOhci *u, uint32_t cbp, uint32_t be,
	                         uint8_t *buf, size_t len, int write)
{
	if (len == 0) return true;
	const size_t first = ((cbp & ~0xfffu) == (be & ~0xfffu)) ? len :
	                     ((size_t)0x1000u - (cbp & 0xfffu));
	if (!dma_access(u, cbp, buf, first, write)) return false;
	if (first != len && !dma_access(u, be & ~0xfffu, buf + first, len - first, write))
		return false;
	return true;
}

static void complete_td(UsbOhci *u, uint32_t ed_addr, uint32_t *ed,
	                    uint32_t td_addr, uint32_t *td, uint32_t next_cbp,
	                    unsigned cc, bool halt)
{
	const uint32_t old_control = td[0];
	const uint32_t old_next = td[2] & ~0xfu;
	td[0] = (old_control & 0x0fffffffu) | ((cc & 15u) << 28);
	td[1] = next_cbp;
	td[2] = u->done_head;
	uint8_t raw[12];
	put_le32(raw, td[0]); put_le32(raw + 4, td[1]); put_le32(raw + 8, td[2]);
	if (!dma_access(u, td_addr, raw, sizeof raw, 1)) return;

	uint32_t head_flags = ed[2] & 3u;
	/* ACKed packets advance the data-toggle carry, including a short packet that
	 * completes as DATAUNDERRUN. Explicit DATA0/DATA1 TDs establish it;
	 * carry-driven TDs toggle it (OHCI 1.0a 4.3.1.3.4-5/6.4.4.5.1). */
	if (cc == OHCI_CC_NO_ERROR || cc == OHCI_CC_DATA_UNDERRUN) {
		const unsigned toggle = (old_control >> 24) & 3u;
		if (toggle == 2) head_flags |= 2u;
		else if (toggle == 3) head_flags &= ~2u;
		else head_flags ^= 2u;
	}
	if (halt) head_flags |= 1u;
	ed[2] = old_next | head_flags;
	if (!dma_write_word(u, ed_addr + 8u, ed[2])) return;
	u->done_head = td_addr;
	/* Any error is immediately interrupt-eligible; only a successful completion
	 * uses the TD's DelayInterrupt value (OHCI 1.0a 6.4.5.1). */
	const uint8_t delay = cc == OHCI_CC_NO_ERROR
	                      ? (uint8_t)((old_control >> 21) & 7u) : 0;
	if (delay < u->done_interrupt_delay)
		u->done_interrupt_delay = delay;
	u->tds_completed++;
	if (cc == OHCI_CC_STALL) u->td_stalls++;
}

enum TdResult { TD_ACK, TD_NAK, TD_STALL, TD_BAD };

/* Return the architected CBP after actual bytes have transferred. Zero means the
 * entire TD buffer was consumed. A short IN packet leaves CBP at the first byte the
 * device did not supply, including across OHCI's permitted single page boundary. */
static uint32_t td_advance_cbp(uint32_t cbp, uint32_t be, size_t requested,
	                          size_t actual)
{
	if (cbp == 0 || actual >= requested)
		return 0;
	const size_t first = ((cbp & ~0xfffu) == (be & ~0xfffu)) ? requested :
	                     ((size_t)0x1000u - (cbp & 0xfffu));
	if (actual < first)
		return cbp + (uint32_t)actual;
	return (be & ~0xfffu) + (uint32_t)(actual - first);
}

static TdResult transact_td(UsbOhci *u, uint32_t ed_control, uint32_t td_control,
	                        uint32_t cbp, uint32_t be, size_t len, uint8_t *buf,
	                        size_t *actual)
{
	*actual = 0;
	UsbHidMouse *m = (UsbHidMouse *)u->hid_mouse;
	UsbHidGamepad *g = (UsbHidGamepad *)u->hid_gamepad;
	UsbMassStorage *s = (UsbMassStorage *)u->mass_storage;
	const unsigned address = ed_control & 0x7fu;
	const unsigned endpoint = (ed_control >> 7) & 15u;
	unsigned dir = (ed_control >> 11) & 3u;
	if (dir == 0) dir = (td_control >> 19) & 3u;
	const bool mouse_live = m != NULL && u->hid_mouse_port < USB_OHCI_NDP &&
	    (u->portstatus[u->hid_mouse_port] & (OHCI_PORT_CCS | OHCI_PORT_PES)) ==
	      (OHCI_PORT_CCS | OHCI_PORT_PES);
	const bool storage_live = s != NULL && u->mass_storage_port < USB_OHCI_NDP &&
	    (u->portstatus[u->mass_storage_port] & (OHCI_PORT_CCS | OHCI_PORT_PES)) ==
	      (OHCI_PORT_CCS | OHCI_PORT_PES);
	const bool gamepad_live = g != NULL && u->hid_gamepad_port < USB_OHCI_NDP &&
	    (u->portstatus[u->hid_gamepad_port] & (OHCI_PORT_CCS | OHCI_PORT_PES)) ==
	      (OHCI_PORT_CCS | OHCI_PORT_PES) &&
	    !(storage_live && u->mass_storage_port == u->hid_gamepad_port);
	if (!mouse_live && !storage_live && !gamepad_live)
		return TD_NAK;
	/* Address zero is shared only during enumeration. Port 2 devices attach after
	 * the mouse has a nonzero address; prefer the still-unaddressed device then.
	 * Mass storage takes precedence over gamepad on Port 2 when live. */
	const bool storage_target = storage_live && address == s->address &&
	    (!mouse_live || address != m->address || (address == 0 && m->address != 0));
	const bool mouse_target = mouse_live && address == m->address && !storage_target;
	const bool gamepad_target = gamepad_live && address == g->address &&
	    !mouse_target && !storage_target;

	/* EP0 SETUP (DP=SETUP). Address zero remains valid through the status phase of
	 * SET_ADDRESS even though the dependency-free device applies it at SETUP time. */
	if (endpoint == 0 && dir == 0) {
		if (!mouse_target && !storage_target && !gamepad_target) return TD_NAK;
		if (len != 8) return TD_STALL;
		if (!td_buffer_access(u, cbp, be, buf, len, 0)) return TD_BAD;
		/* Frame-stamp the real setup requests. #574 showed why reset counts cannot
		 * stand in for enumeration passes: a working volume started its next
		 * GET_DESCRIPTOR(device,8) prefix 243 frames after the first, while q314
		 * reset the port ~3,000 frames later but queued no new setup TD. Keeping the
		 * streams on one clock prevents a recovery reset from being misreported as
		 * repeat enumeration; the cause of the volume-dependent split remains open. */
		if (u->setup_trace_count < 32u) {
			memcpy(u->setup_trace[u->setup_trace_count], buf, 8);
			u->setup_trace_frame[u->setup_trace_count] = UsbOhciFrameNumber(u);
			u->setup_trace_count++;
		}
		u->control_address = (uint8_t)address;
		u->control_in = (buf[0] & 0x80u) != 0;
		int n;
		if (storage_target)
			n = UsbMassStorageControl(s, buf, u->control_reply,
			                          sizeof u->control_reply);
		else {
			const uint16_t value = (uint16_t)(buf[2] | (buf[3] << 8));
			const uint16_t index = (uint16_t)(buf[4] | (buf[5] << 8));
			const uint16_t length = (uint16_t)(buf[6] | (buf[7] << 8));
			if (gamepad_target)
				n = usb_hid_gamepad_control(g, buf[0], buf[1], value, index, length,
				                            u->control_reply, sizeof u->control_reply);
			else
				n = usb_hid_mouse_control(m, buf[0], buf[1], value, index, length,
				                          u->control_reply, sizeof u->control_reply);
		}
		if (n < 0) { u->control_active = 0; return TD_STALL; }
		u->control_reply_len = (uint16_t)n;
		u->control_reply_pos = 0;
		u->control_active = 1;
		*actual = len;
		return TD_ACK;
	}

	if (endpoint == 0) {
		if (!u->control_active || address != u->control_address)
			return TD_NAK;
		/* A zero-length packet in the direction opposite the request is status. */
		if (len == 0) {
			if ((dir == 2) == (u->control_in != 0)) return TD_STALL;
			u->control_active = 0;
			return TD_ACK;
		}
		if (dir != 2 || !u->control_in) return TD_STALL;
		const size_t remain = u->control_reply_len - u->control_reply_pos;
		const size_t n = len < remain ? len : remain;
		memcpy(buf, u->control_reply + u->control_reply_pos, n);
		if (!td_buffer_access(u, cbp, be, buf, n, 1)) return TD_BAD;
		u->control_reply_pos += (uint16_t)n;
		*actual = n;
		return TD_ACK;
	}

	if (!mouse_target && !storage_target && !gamepad_target)
		return TD_NAK;
	if (mouse_target && endpoint == 1 && dir == 2 && m->configured) {
		// Report generation consumes motion and button edges. Failed report-buffer
		// DMA must leave both retryable, including reports_sent, which the frontend
		// uses to retire absolute corrections. Producers share the OHCI region lock.
		UsbHidMouse staged = *m;
		int n = usb_hid_mouse_report(&staged, buf, (int)len);
		if (n == 0) {
			// A quiet report can retire overflow-convergence bookkeeping. No DMA
			// is attempted on NAK, so preserve that normal queue maintenance.
			*m = staged;
			return TD_NAK;
		}
		if (!td_buffer_access(u, cbp, be, buf, (size_t)n, 1)) return TD_BAD;
		staged.last_td_len = (uint32_t)len;
		const int32_t pending_x = m->dx, pending_y = m->dy;
		*m = staged;
		// Capture only the bytes whose complete report-buffer DMA succeeded.
		// No guest reads, allocation or logging are permitted under this lock.
		if (m->pointer_trace)
			ns_pointer_trace_commit(m->pointer_trace, buf, (unsigned)n, m->reports_sent,
				pending_x, pending_y, m->dx, m->dy, (uint16_t)UsbOhciFrameNumber(u));
		*actual = (size_t)n;
		return TD_ACK;
	}
	if (gamepad_target && endpoint == 1 && dir == 2 && g->configured) {
		UsbHidGamepad staged = *g;
		int n = usb_hid_gamepad_poll_report(&staged, buf, (int)len);
		if (n == 0)
			return TD_NAK;
		if (!td_buffer_access(u, cbp, be, buf, (size_t)n, 1)) return TD_BAD;
		*g = staged;
		*actual = (size_t)n;
		return TD_ACK;
	}
	if (storage_target && s->configured &&
	    ((endpoint == 1 && dir == 1) || (endpoint == 2 && dir == 2))) {
		UsbMassStoragePacketResult result;
		if (dir == 1) {
			if (!td_buffer_access(u, cbp, be, buf, len, 0)) return TD_BAD;
			result = UsbMassStorageBulkOut(s, buf, len, actual);
		} else {
			result = UsbMassStorageBulkIn(s, buf, len, actual);
			if (result == USB_MSD_PACKET_ACK &&
			    !td_buffer_access(u, cbp, be, buf, *actual, 1)) return TD_BAD;
		}
		return result == USB_MSD_PACKET_ACK ? TD_ACK :
		       result == USB_MSD_PACKET_NAK ? TD_NAK : TD_STALL;
	}
	return TD_STALL;
}

unsigned UsbOhciEnumerationPrefixes(const UsbOhci *u,
                                    uint32_t *frames, unsigned frame_cap)
{
	unsigned count = 0;
	if (u == NULL) return 0;
	for (unsigned i = 0; i < u->setup_trace_count && i < 32u; i++) {
		const uint8_t *s = u->setup_trace[i];
		/* Standard IN device GET_DESCRIPTOR, descriptor index zero, first 8 bytes. */
		if (s[0] != 0x80u || s[1] != 0x06u || s[2] != 0x00u || s[3] != 0x01u ||
		    s[4] != 0x00u || s[5] != 0x00u || s[6] != 0x08u || s[7] != 0x00u)
			continue;
		if (frames != NULL && count < frame_cap)
			frames[count] = u->setup_trace_frame[i];
		count++;
	}
	return count;
}

static bool process_ed(UsbOhci *u, uint32_t ed_addr, unsigned *td_budget)
{
	if (ed_addr == 0 || (ed_addr & 0xfu) != 0) { u->malformed_lists++; return false; }
	uint32_t ed[4];
	if (!dma_read_words(u, ed_addr, ed, 4)) return false;
	u->eds_visited++;
	if ((ed[0] & (1u << 14)) != 0 || (ed[2] & 1u) != 0) return true; /* skip/halted */
	while (*td_budget != 0) {
		const uint32_t td_addr = ed[2] & ~0xfu;
		const uint32_t tail = ed[1] & ~0xfu;
		if (td_addr == tail) return true;
		if (td_addr == 0 || (td_addr & 0xfu) != 0) { u->malformed_lists++; return false; }
		(*td_budget)--;
		uint32_t td[4]; uint8_t buf[OHCI_XFER_MAX]; size_t len;
		if (!dma_read_words(u, td_addr, td, 4)) return false;
		if (!td_buffer_len(td[1], td[3], &len)) {
			complete_td(u, ed_addr, ed, td_addr, td, td[1],
			            OHCI_CC_DATA_OVERRUN, true);
			return false;
		}
		size_t actual = 0;
		TdResult result = transact_td(u, ed[0], td[0], td[1], td[3], len,
		                              buf, &actual);
		if (result == TD_NAK) { u->td_naks++; return true; }
		if (result == TD_BAD) return false;
		unsigned cc = result == TD_STALL ? OHCI_CC_STALL : OHCI_CC_NO_ERROR;
		bool halt = result == TD_STALL;
		/* OHCI 1.0a section 4.3.1.2: a short IN packet is DATAUNDERRUN unless
		 * BufferRounding (R, bit 18) permits it. In either case CBP identifies
		 * the first byte not transferred; software derives the actual length
		 * from CBP rather than assuming the whole TD buffer was filled. */
		const unsigned ed_dir = (ed[0] >> 11) & 3u;
		const unsigned td_dir = (td[0] >> 19) & 3u;
		const bool in = ed_dir == 2u || (ed_dir == 0u && td_dir == 2u);
		if (result == TD_ACK && in && actual < len && (td[0] & (1u << 18)) == 0) {
			cc = OHCI_CC_DATA_UNDERRUN;
			halt = true;
		}
		const uint32_t next_cbp = result == TD_ACK
		                          ? td_advance_cbp(td[1], td[3], len, actual)
		                          : td[1];
		complete_td(u, ed_addr, ed, td_addr, td,
		            next_cbp, cc, halt);
		if (halt) return true;
	}
	/* A bounded tick may run out of TD service budget on an otherwise valid list.
	 * Preserve ownership for the next frame; budget exhaustion is not corruption. */
	return false;
}

static void process_ed_list(UsbOhci *u, uint32_t head)
{
	uint32_t visited[OHCI_ED_BUDGET]; unsigned count = 0, td_budget = OHCI_TD_BUDGET;
	while (head != 0 && count < OHCI_ED_BUDGET) {
		head &= ~0xfu;
		for (unsigned i = 0; i < count; i++)
			if (visited[i] == head) { u->malformed_lists++; return; }
		visited[count++] = head;
		uint32_t ed[4];
		if (!dma_read_words(u, head, ed, 4)) return;
		if (!process_ed(u, head, &td_budget)) return;
		head = ed[3] & ~0xfu;
	}
	/* Reaching the per-frame ED budget is not malformed; the periodic schedule is
	 * rediscovered from HCCA on its next service frame. */
}

/* OHCI 1.0a 6.4.2.2: control processing resumes at HcControlCurrentED. CLF supplies
 * ControlHeadED when CurrentED is zero and is consumed then. A NAKed TD re-sets CLF
 * while the current pass advances, causing a later pass to restart at the head. */
static void process_control_list(UsbOhci *u)
{
	if (u->ctrl_current_ed == 0) {
		if ((u->cmdstatus & OHCI_CMDSTATUS_CLF) == 0)
			return;
		u->ctrl_current_ed = u->ctrl_head_ed & ~0xfu;
		u->cmdstatus &= ~OHCI_CMDSTATUS_CLF;
	}

	uint32_t visited[OHCI_ED_BUDGET];
	unsigned count = 0, td_budget = OHCI_TD_BUDGET;
	while (u->ctrl_current_ed != 0 && count < OHCI_ED_BUDGET) {
		const uint32_t ed_addr = u->ctrl_current_ed & ~0xfu;
		if (ed_addr == 0) break;
		for (unsigned i = 0; i < count; i++) {
			if (visited[i] == ed_addr) {
				u->malformed_lists++;
				return;
			}
		}
		visited[count++] = ed_addr;
		uint32_t before[4];
		if (!dma_read_words(u, ed_addr, before, 4) ||
		    !process_ed(u, ed_addr, &td_budget))
			return;
		uint32_t after[4];
		if (!dma_read_words(u, ed_addr, after, 4))
			return;
		const bool runnable = (after[0] & (1u << 14)) == 0 &&
		                      (after[2] & 1u) == 0;
		/* A NAK leaves work on this ED, but OHCI advances through the current
		 * pass and re-sets CLF so the next pass restarts at ControlHeadED. */
		if (runnable && (after[2] & ~0xfu) != (after[1] & ~0xfu))
			u->cmdstatus |= OHCI_CMDSTATUS_CLF;
		u->ctrl_current_ed = before[3] & ~0xfu;
	}
	if (u->ctrl_current_ed != 0) {
		/* Preserve CurrentED when this frame's bounded ED budget expires. */
		return;
	}
}

/* OHCI bulk scheduling has the same current-pointer/doorbell ownership as the
 * control list. A NAK keeps the TD guest-owned and re-arms BLF; completing it
 * merely to make progress would forge a successful storage transfer. */
static void process_bulk_list(UsbOhci *u)
{
	if (u->bulk_current_ed == 0) {
		if ((u->cmdstatus & OHCI_CMDSTATUS_BLF) == 0) return;
		u->bulk_current_ed = u->bulk_head_ed & ~0xfu;
		u->cmdstatus &= ~OHCI_CMDSTATUS_BLF;
	}
	uint32_t visited[OHCI_ED_BUDGET];
	unsigned count = 0, td_budget = OHCI_TD_BUDGET;
	while (u->bulk_current_ed && count < OHCI_ED_BUDGET) {
		const uint32_t ed_addr = u->bulk_current_ed & ~0xfu;
		for (unsigned i = 0; i < count; i++) if (visited[i] == ed_addr) {
			u->malformed_lists++; return;
		}
		visited[count++] = ed_addr;
		uint32_t before[4], after[4];
		if (!dma_read_words(u, ed_addr, before, 4) ||
		    !process_ed(u, ed_addr, &td_budget) ||
		    !dma_read_words(u, ed_addr, after, 4)) return;
		if ((after[0] & (1u << 14)) == 0 && (after[2] & 1u) == 0 &&
		    (after[2] & ~0xfu) != (after[1] & ~0xfu))
			u->cmdstatus |= OHCI_CMDSTATUS_BLF;
		u->bulk_current_ed = before[3] & ~0xfu;
	}
}

static void write_done_head(UsbOhci *u)
{
	if (u->done_head == 0 || u->hcca == 0 || u->done_interrupt_delay != 0)
		return;
	/* OHCI 1.0a 4.4.2/6.4.5 interlocks the Done Queue exchange with WDH:
	 * the HC may build a new HcDoneHead immediately after a writeback, but may
	 * not replace HccaDoneHead until the HCD clears WDH. Keep accumulating the
	 * new queue in u->done_head while the prior HCCA queue is guest-owned. */
	if ((u->intstatus & OHCI_INT_WDH) != 0) {
		u->done_write_deferrals++;
		return;
	}
	/* HCCA DoneHead bit 0 tells the HCD that another enabled interrupt condition
	 * accompanied this writeback. Apple's ISR uses that bit to decide whether it
	 * must also read HcInterruptStatus (OHCI 1.0a 4.4.1/4.4.2.3). */
	const uint32_t other_unmasked = u->intstatus & u->intenable &
	                                ~(OHCI_INT_MIE | OHCI_INT_WDH);
	const uint32_t hcca_done = u->done_head | (other_unmasked != 0 ? 1u : 0u);
	if (!dma_write_word(u, u->hcca + 0x84u, hcca_done)) return;
	u->done_writebacks++;
	u->done_head = 0;
	u->intstatus |= OHCI_INT_WDH;
	u->done_interrupt_delay = 7;
}

static void advance_done_queue(UsbOhci *u)
{
	if (u->done_interrupt_delay > 0 && u->done_interrupt_delay < 7)
		u->done_interrupt_delay--;
	write_done_head(u);
}

static void ohci_update_irq(UsbOhci *u)
{
	const bool level = (u->intenable & OHCI_INT_MIE) != 0 &&
	                   (u->intstatus & u->intenable & ~OHCI_INT_MIE) != 0;
	if (level == u->irq_asserted)
		return;
	u->irq_asserted = level;
	if (u->irq_fn)
		u->irq_fn(u->irq_opaque, level);
}

static void ohci_latch_rhsc(UsbOhci *u)
{
	u->intstatus |= OHCI_INT_RHSC;
	ohci_update_irq(u);
}

static void ohci_signal_wake(UsbOhci *u)
{
	if (u->wake_fn)
		u->wake_fn(u->wake_opaque);
}

bool UsbOhciHidMouseWakeup(UsbOhci *u)
{
	const UsbHidMouse *m = (const UsbHidMouse *)u->hid_mouse;
	const unsigned port = u->hid_mouse_port;
	if (m == NULL || !m->configured || !m->remote_wakeup || port >= USB_OHCI_NDP)
		return false;
	uint32_t *p = &u->portstatus[port];
	const uint32_t required = OHCI_PORT_CCS | OHCI_PORT_PES | OHCI_PORT_PPS;
	if ((*p & required) != required || (*p & OHCI_PORT_PRS))
		return false;
	const uint32_t hcfs = u->control & OHCI_HCFS_MASK;
	if (hcfs != OHCI_HCFS_SUSPEND && hcfs != OHCI_HCFS_OPERATIONAL)
		return false;
	if (hcfs == OHCI_HCFS_SUSPEND) {
		/* USB 2.0 7.1.7.7: no device resume before 5 ms of bus idle.
		 * An unavailable or regressed clock cannot establish that interval. */
		if (u->now_ns == NULL) return false;
		const uint64_t now = u->now_ns(u->clock_opaque);
		if (now < u->suspend_started_ns)
			return false;
		const uint64_t suspend_elapsed = u->suspend_offset_ns + (now - u->suspend_started_ns);
		if (suspend_elapsed < 5000000u)
			return false;
	}
	uint32_t interrupt = 0;
	if (*p & OHCI_PORT_PSS) {
		*p = (*p & ~OHCI_PORT_PSS) | OHCI_PORT_PSSC;
		interrupt = OHCI_INT_RHSC;
	}
	if (hcfs == OHCI_HCFS_SUSPEND) {
		/* OHCI 5.1.2.3 (also QEMU ohci_wakeup): suspended controllers signal
		 * ResumeDetected, not RHSC. The guest owns the subsequent OPERATIONAL
		 * transition; forcing it here would restart DMA before driver recovery. */
		u->control = (u->control & ~OHCI_HCFS_MASK) | OHCI_HCFS_RESUME;
		u->last_hcfs = OHCI_HCFS_RESUME;
		interrupt = OHCI_INT_RD;
	}
	if (interrupt) u->remote_wakeups++;
	u->intstatus |= interrupt;
	ohci_update_irq(u);
	if (interrupt != 0)
		ohci_signal_wake(u);
	return interrupt != 0;
}

bool UsbOhciAwakeFor(const UsbOhci *u, uint64_t settle_ns)
{
	const uint32_t hcfs = u->control & OHCI_HCFS_MASK;
	if (hcfs == OHCI_HCFS_SUSPEND || hcfs == OHCI_HCFS_RESUME)
		return false;
	return u->resumed_ns == 0 || u->now_ns == NULL ||
	       u->now_ns(u->clock_opaque) - u->resumed_ns >= settle_ns;
}

static void ohci_write_hcca_frame(UsbOhci *u)
{
	if (u->hcca == 0 || u->memory == NULL)
		return;
	const uint16_t frame = (uint16_t)UsbOhciFrameNumber(u);
	uint8_t le[2] = { (uint8_t)frame, (uint8_t)(frame >> 8) };
	if (u->memory(u->memory_opaque, u->hcca + 0x80u,
	              le, sizeof le, 1) == 0) {
		u->hcca_frame_writes++;
		u->hcca_frame_synced = true;
		u->hcca_frame_last = frame;
	} else {
		u->hcca_frame_failures++;
	}
}

void UsbOhciSyncHccaFrame(UsbOhci *u)
{
	if ((u->control & OHCI_HCFS_MASK) != OHCI_HCFS_OPERATIONAL ||
	    u->hcca == 0 || u->memory == NULL)
		return;
	const uint16_t frame = (uint16_t)UsbOhciFrameNumber(u);
	if (!u->hcca_frame_synced || u->hcca_frame_last != frame)
		ohci_write_hcca_frame(u);
}

/* Ptolemy (dadanobel/ptolemy, pt_ohci_quiet / dadanobel, GPL-2.0, reimplemented to spec)
 * and tracker #36 census #394: on booted Mac OS 9.2.2, HcControl keeps PLE/CLE/BLE all
 * enabled while HcInterruptEnable masks OHCI_INT_SF off after enumeration. When SF is
 * masked, async lists/resets/done queue are idle, and no bound HID/MSD device has queued
 * host events, batching periodic polls to 10/16 ms avoids 1 kHz idle host wakeups. */
bool UsbOhciIsQuiet(const UsbOhci *u)
{
	const uint32_t hcfs = u->control & OHCI_HCFS_MASK;
	if (hcfs == OHCI_HCFS_RESUME)
		return false;
	if ((u->intenable & OHCI_INT_SF) != 0)
		return false;
	if ((u->cmdstatus & (OHCI_CMDSTATUS_CLF | OHCI_CMDSTATUS_BLF)) != 0)
		return false;
	if (u->ctrl_current_ed != 0 || u->bulk_current_ed != 0 || u->control_active != 0)
		return false;
	if (u->done_head != 0 || u->done_interrupt_delay != 7)
		return false;
	for (unsigned port = 0; port < USB_OHCI_NDP; port++) {
		if (u->port_reset_frames[port] != 0)
			return false;
	}
	if (u->hid_mouse != NULL &&
	    usb_hid_mouse_has_pending((const UsbHidMouse *)u->hid_mouse))
		return false;
	if (u->hid_gamepad != NULL &&
	    usb_hid_gamepad_has_pending((const UsbHidGamepad *)u->hid_gamepad))
		return false;
	if (u->mass_storage != NULL) {
		const UsbMassStorage *s = (const UsbMassStorage *)u->mass_storage;
		if (s->phase != 0 || s->cbw_pos != 0 || s->csw_pos != 0)
			return false;
	}
	return true;
}

static void ohci_advance_port_resets(UsbOhci *u)
{
	for (unsigned port = 0; port < USB_OHCI_NDP; port++) {
		if (u->port_reset_frames[port] == 0 || --u->port_reset_frames[port] != 0)
			continue;
		uint32_t *p = &u->portstatus[port];
		*p &= ~OHCI_PORT_PRS;
		if ((*p & (OHCI_PORT_CCS | OHCI_PORT_PPS)) ==
		          (OHCI_PORT_CCS | OHCI_PORT_PPS))
			*p |= OHCI_PORT_PES;
		*p |= OHCI_PORT_PRSC;
		ohci_latch_rhsc(u);
	}
}

void UsbOhciFrameTick(UsbOhci *u)
{
	if ((u->control & OHCI_HCFS_MASK) != OHCI_HCFS_OPERATIONAL)
		return;
	ohci_advance_port_resets(u);
	if (u->memory != NULL) {
		/* Age a queue created by an earlier frame before processing this frame's
		 * completions. A newly completed DI=1 TD must wait one whole frame. */
		advance_done_queue(u);
		/* Control/Bulk/Periodic enable are bits 4/5/2. Each schedule remains
		 * independently gated, as on the controller, so attaching storage cannot
		 * perturb the established HID periodic path. */
		if ((u->control & 0x10u) != 0 &&
		    (u->ctrl_current_ed != 0 || (u->cmdstatus & OHCI_CMDSTATUS_CLF) != 0)) {
			if (u->control_trace_count < 16u) {
				uint32_t *t = u->control_trace[u->control_trace_count++];
				t[0] = u->ctrl_head_ed;
				t[1] = u->ctrl_current_ed;
				if (!dma_read_words(u, u->ctrl_head_ed, t + 2, 4))
					memset(t + 2, 0, 4 * sizeof(uint32_t));
			}
			{
				u->control_chain_trace_count = 0;
				uint32_t ed_addr = u->ctrl_head_ed & ~0xfu;
				while (ed_addr != 0 && u->control_chain_trace_count < 16u) {
					uint32_t *t = u->control_chain_trace[u->control_chain_trace_count++];
					t[0] = ed_addr;
					if (!dma_read_words(u, ed_addr, t + 1, 4)) {
						memset(t + 1, 0, 4 * sizeof(uint32_t));
						break;
					}
					memset(t + 5, 0, 4 * sizeof(uint32_t));
					if ((t[3] & ~0xfu) != (t[2] & ~0xfu))
						dma_read_words(u, t[3] & ~0xfu, t + 5, 4);
					ed_addr = t[4] & ~0xfu;
				}
			}
			process_control_list(u);
		}
		/* Preserve the established HID-only controller exactly: BLF is guest
		 * state, but without a bound bulk device we must not consume or DMA-walk
		 * it merely because the new engine exists. */
		if (u->mass_storage != NULL && (u->control & 0x20u) != 0 &&
		    (u->bulk_current_ed != 0 ||
		     (u->cmdstatus & OHCI_CMDSTATUS_BLF) != 0))
			process_bulk_list(u);
		if ((u->control & 0x04u) != 0 && u->hcca != 0) {
			uint32_t periodic = 0;
			uint8_t raw[4];
			const uint32_t slot = UsbOhciFrameNumber(u) & 31u;
			if (dma_access(u, u->hcca + slot * 4u, raw, sizeof raw, 0)) {
				periodic = get_le32(raw) & ~0xfu;
				process_ed_list(u, periodic);
			}
		}
		/* DI=0 completions are published in this frame. DI=1..6 begin aging on
		 * the next tick; DI=7 remains queued until a later TD requests an IRQ. */
		write_done_head(u);
	}
	/* OHCI 1.0 HCCA offset 0x80 is controller-owned FrameNumber, encoded
	 * little-endian like every DMA structure. Publish it before SF so the
	 * interrupt handler observes the frame that caused this event. */
	ohci_write_hcca_frame(u);
	u->intstatus |= OHCI_INT_SF;
	ohci_update_irq(u);
}

void UsbOhciReset(UsbOhci *u, uint32_t base,
                  uint64_t (*now_ns)(void *), void *clock_opaque)
{
	memset(u, 0, sizeof(*u));
	u->base = base;
	u->now_ns = now_ns;
	u->clock_opaque = clock_opaque;
	u->t0_ns = (now_ns != NULL) ? now_ns(clock_opaque) : 0;

	/* Power-on state: UsbReset functional state, standard frame interval. */
	u->control    = OHCI_HCFS_RESET;
	u->fminterval = OHCI_FMINTERVAL_DEFAULT;
	u->lsthreshold = 0x00000628u;      /* spec power-on default */
	u->done_interrupt_delay = 7;

	/* Every port: powered, nothing connected. This is the whole point of the device --
	 * an honest empty bus, never a phantom device. */
	for (unsigned i = 0; i < USB_OHCI_NDP; i++)
		u->portstatus[i] = OHCI_PORT_PPS;   /* PPS=1, CCS=0 */
}

void UsbOhciBindIRQOutput(UsbOhci *u, UsbOhciIRQFn fn, void *opaque)
{
	u->irq_fn = fn;
	u->irq_opaque = opaque;
	ohci_update_irq(u);
}

void UsbOhciBindWakeOutput(UsbOhci *u, UsbOhciWakeFn fn, void *opaque)
{
	u->wake_fn = fn;
	u->wake_opaque = opaque;
}

void UsbOhciSetProducerTrace(UsbOhci *u, bool enabled)
{
	u->producer_trace_enabled = enabled;
}

void UsbOhciBindMemory(UsbOhci *u, UsbOhciMemoryFn memory, void *opaque)
{
	u->memory = memory;
	u->memory_opaque = opaque;
}

void UsbOhciBindHidMouse(UsbOhci *u, void *hid_mouse, unsigned port)
{
	const unsigned old_port = u->hid_mouse_port;
	if (u->hid_mouse != NULL && old_port < USB_OHCI_NDP &&
	    (hid_mouse == NULL || old_port != port))
		UsbOhciSetPortConnected(u, u->hid_mouse_port, false, false);
	u->hid_mouse = hid_mouse;
	u->hid_mouse_port = port;
	u->control_active = 0;
	if (hid_mouse != NULL && port < USB_OHCI_NDP)
		usb_hid_mouse_reset((UsbHidMouse *)hid_mouse);
}

void UsbOhciBindHidGamepad(UsbOhci *u, void *hid_gamepad, unsigned port)
{
	const unsigned old_port = u->hid_gamepad_port;
	if (u->hid_gamepad != NULL && old_port < USB_OHCI_NDP &&
	    (hid_gamepad == NULL || old_port != port))
		UsbOhciSetPortConnected(u, old_port, false, false);
	u->hid_gamepad = hid_gamepad;
	u->hid_gamepad_port = port;
	u->control_active = 0;
	if (hid_gamepad != NULL && port < USB_OHCI_NDP)
		usb_hid_gamepad_init((UsbHidGamepad *)hid_gamepad);
}

void UsbOhciBindMassStorage(UsbOhci *u, void *mass_storage, unsigned port)
{
	const unsigned old_port = u->mass_storage_port;
	if (u->mass_storage != NULL && old_port < USB_OHCI_NDP &&
	    (mass_storage == NULL || old_port != port))
		UsbOhciSetPortConnected(u, old_port, false, false);
	u->mass_storage = mass_storage;
	u->mass_storage_port = port;
	u->control_active = 0;
}

void UsbOhciAttachPortDevice(UsbOhci *u, unsigned port, bool connected)
{
	UsbOhciSetPortConnected(u, port, connected, false);
}

void UsbOhciSetPortConnected(UsbOhci *u, unsigned port,
                             bool connected, bool low_speed)
{
	if (port >= USB_OHCI_NDP)
		return;
	const uint32_t bit = 1u << port;
	uint32_t *p = &u->portstatus[port];
	const bool was_connected = (*p & OHCI_PORT_CCS) != 0;
	if (!connected && was_connected && u->hid_mouse && port == u->hid_mouse_port &&
	    ((UsbHidMouse *)u->hid_mouse)->pointer_trace)
		ns_pointer_trace_invalidate(((UsbHidMouse *)u->hid_mouse)->pointer_trace,
			NS_PTR_PORT, (uint16_t)UsbOhciFrameNumber(u));
	if (connected) {
		u->connected_mask |= bit;
		*p |= OHCI_PORT_CCS | OHCI_PORT_PPS;
		if (low_speed) *p |= OHCI_PORT_LSDA;
		else           *p &= ~OHCI_PORT_LSDA;
	} else {
		u->connected_mask &= ~bit;
		u->port_reset_frames[port] = 0;
		*p &= ~(OHCI_PORT_CCS | OHCI_PORT_PES | OHCI_PORT_PSS |
		        OHCI_PORT_PRS | OHCI_PORT_LSDA);
	}
	if (was_connected != connected) {
		*p |= OHCI_PORT_CSC;
		ohci_latch_rhsc(u);
		ohci_signal_wake(u);
	}
}

uint32_t UsbOhciFrameNumber(const UsbOhci *u)
{
	if (u->now_ns == NULL)
		return 0;                              /* frozen: deterministic for unit tests */
	uint64_t now = u->now_ns(u->clock_opaque);
	uint64_t elapsed = u->t0_offset_ns + ((now > u->t0_ns) ? (now - u->t0_ns) : 0);
	return (uint32_t)((elapsed / OHCI_FRAME_NS) & 0xFFFFu);   /* 16-bit frame counter */
}

/* Remaining ns within the current 1 ms frame, scaled into FI units (HcFmRemaining). */
static uint32_t ohci_fm_remaining(const UsbOhci *u)
{
	if (u->now_ns == NULL)
		return 0;
	uint64_t now = u->now_ns(u->clock_opaque);
	uint64_t elapsed = u->t0_offset_ns + ((now > u->t0_ns) ? (now - u->t0_ns) : 0);
	uint64_t into = elapsed % OHCI_FRAME_NS;                  /* ns into this frame */
	uint32_t fi = u->fminterval & 0x3FFFu;
	/* Counts DOWN from FI to 0 across the frame. */
	uint64_t left = (uint64_t)fi * (OHCI_FRAME_NS - into) / OHCI_FRAME_NS;
	return (uint32_t)(left & 0x3FFFu);
}

uint64_t UsbOhciRead(void *opaque, uint32_t addr, unsigned size)
{
	UsbOhci *u = (UsbOhci *)opaque;
	u->reads++;

	const uint32_t off = addr - u->base;
	if ((off & 3u) == 0 && off < 0x100u)
		u->reg_reads[off >> 2]++;
	uint32_t v = 0;

	switch (off) {
	case OHCI_REV:             v = OHCI_REVISION_10; break;
	case OHCI_CONTROL:         v = u->control; break;
	case OHCI_CMDSTATUS:
		/* HCR self-clears: our reset completes instantly, so the driver's
		 * "spin until HCR clears" loop always terminates on the first read. */
		v = u->cmdstatus & ~OHCI_CMDSTATUS_HCR;
		break;
	case OHCI_INTSTATUS:       v = u->intstatus; break;
	case OHCI_INTENABLE:
	case OHCI_INTDISABLE:      v = u->intenable; break;
	case OHCI_HCCA:            v = u->hcca; break;
	case OHCI_PERIODCURRENTED: v = 0; break;
	case OHCI_CTRLHEADED:      v = u->ctrl_head_ed; break;
	case OHCI_CTRLCURRENTED:   v = u->ctrl_current_ed; break;
	case OHCI_BULKHEADED:      v = u->bulk_head_ed; break;
	case OHCI_BULKCURRENTED:   v = u->bulk_current_ed; break;
	case OHCI_DONEHEAD:
		v = u->done_head;
		break;
	case OHCI_FMINTERVAL:      v = u->fminterval; break;
	case OHCI_FMREMAINING:
		UsbOhciSyncHccaFrame(u);
		v = ohci_fm_remaining(u);
		break;
	case OHCI_FMNUMBER:
		UsbOhciSyncHccaFrame(u);
		v = UsbOhciFrameNumber(u);
		break;
	case OHCI_PERIODICSTART:   v = u->periodicstart; break;
	case OHCI_LSTHRESHOLD:     v = u->lsthreshold; break;
	case OHCI_RHDESCRIPTORA:   v = OHCI_RHDESCA_VALUE; break;
	case OHCI_RHDESCRIPTORB:   v = OHCI_RHDESCB_VALUE; break;
	case OHCI_RHSTATUS:        v = u->rhstatus; break;
	default:
		if (off >= OHCI_RHPORTSTATUS1 &&
		    off < OHCI_RHPORTSTATUS1 + USB_OHCI_NDP * 4 && (off & 3) == 0) {
			const unsigned port = (off - OHCI_RHPORTSTATUS1) / 4;
			v = u->portstatus[port];
			if ((u->connected_mask & (1u << port)) && u->port_trace_count < 64u) {
				const unsigned n = u->port_trace_count++;
				u->port_trace_frame[n] = UsbOhciFrameNumber(u);
				u->port_trace_value[n] = v;
				u->port_trace_port[n] = (uint8_t)port;
				u->port_trace_write[n] = 0;
			}
		} else {
			v = 0;      /* unimplemented register: reads as zero */
		}
		break;
	}

	/* Sub-word reads: the guest's byte lane within the 32-bit register. */
	if (size == 4 || size == 0) return v;
	if (size == 2) return (v >> (((addr & 2) ^ 2) * 8)) & 0xFFFFu;
	if (size == 1) return (v >> (((addr & 3) ^ 3) * 8)) & 0xFFu;
	return v;
}

void UsbOhciWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	UsbOhci *u = (UsbOhci *)opaque;
	u->writes++;
	(void)size;   /* registers are architecturally 32-bit; partial writes are not used
	               * by any OHCI driver, and silently merging them would invent state */

	const uint32_t off = addr - u->base;
	const uint32_t v = (uint32_t)value;
	if (u->write_trace_count < 64) {
		u->write_trace_off[u->write_trace_count] = off;
		u->write_trace_value[u->write_trace_count] = v;
		u->write_trace_count++;
	}

	switch (off) {
	case OHCI_CONTROL: {
		const uint32_t old_hcfs = u->control & OHCI_HCFS_MASK;
		const uint32_t new_hcfs = v & OHCI_HCFS_MASK;
		if (new_hcfs == OHCI_HCFS_SUSPEND && old_hcfs != OHCI_HCFS_SUSPEND) {
			u->suspend_started_ns = u->now_ns ? u->now_ns(u->clock_opaque) : 0;
			u->suspend_offset_ns = 0;
			u->suspend_timer_active = 1;
		} else if ((v & OHCI_HCFS_MASK) != OHCI_HCFS_SUSPEND) {
			u->suspend_timer_active = 0;
			u->suspend_offset_ns = 0;
		}
		/* Only leaving a suspend counts. The start of a boot goes from RESET to
		 * OPERATIONAL and must not look like a wake. */
		if (new_hcfs == OHCI_HCFS_OPERATIONAL && u->now_ns &&
		    (old_hcfs == OHCI_HCFS_SUSPEND || old_hcfs == OHCI_HCFS_RESUME))
			u->resumed_ns = u->now_ns(u->clock_opaque);
		u->control = v;
		u->last_hcfs = new_hcfs;
		if (new_hcfs != old_hcfs &&
		    (new_hcfs == OHCI_HCFS_OPERATIONAL || new_hcfs == OHCI_HCFS_RESUME))
			ohci_signal_wake(u);
		break;
	}

	case OHCI_CMDSTATUS: {
		if (v & OHCI_CMDSTATUS_HCR) {
			/* Host controller reset. Complete it IMMEDIATELY and return to the
			 * power-on state, preserving the injected clock (so the frame counter
			 * keeps advancing) and the diagnostic counters. A driver that resets
			 * and then polls HCR sees it already clear. */
			const uint64_t rd = u->reads, wr = u->writes;
			const uint32_t rs = u->resets;
			const uint64_t db = u->doorbells;
			const uint64_t wakes = u->remote_wakeups;
			const uint64_t quiet_wakes = u->quiet_wake_events;
			const uint64_t prs = u->port_resets, pes = u->port_enables;
			uint64_t reg_reads[64];
			uint32_t trace_off[64], trace_value[64];
			const uint32_t trace_count = u->write_trace_count;
			memcpy(reg_reads, u->reg_reads, sizeof(reg_reads));
			memcpy(trace_off, u->write_trace_off, sizeof(trace_off));
			memcpy(trace_value, u->write_trace_value, sizeof(trace_value));
			const uint32_t connected = u->connected_mask;
			uint32_t low_speed = 0;
			for (unsigned i = 0; i < USB_OHCI_NDP; i++)
				if (u->portstatus[i] & OHCI_PORT_LSDA) low_speed |= 1u << i;
			UsbOhciIRQFn irq_fn = u->irq_fn;
			void *irq_opaque = u->irq_opaque;
			UsbOhciWakeFn wake_fn = u->wake_fn;
			void *wake_opaque = u->wake_opaque;
			UsbOhciMemoryFn memory = u->memory;
			void *memory_opaque = u->memory_opaque;
			void *hid_mouse = u->hid_mouse;
			const unsigned hid_mouse_port = u->hid_mouse_port;
			if (hid_mouse && ((UsbHidMouse *)hid_mouse)->pointer_trace)
				ns_pointer_trace_invalidate(((UsbHidMouse *)hid_mouse)->pointer_trace,
					NS_PTR_RESET, (uint16_t)UsbOhciFrameNumber(u));
			void *hid_gamepad = u->hid_gamepad;
			const unsigned hid_gamepad_port = u->hid_gamepad_port;
			void *mass_storage = u->mass_storage;
			const unsigned mass_storage_port = u->mass_storage_port;
			const bool producer_trace_enabled = u->producer_trace_enabled;
			const bool irq_was_asserted = u->irq_asserted;
			uint64_t (*clk)(void *) = u->now_ns;
			void *clk_op = u->clock_opaque;
			const uint32_t base = u->base;
			UsbOhciReset(u, base, clk, clk_op);
			u->reads = rd; u->writes = wr; u->doorbells = db;
			u->remote_wakeups = wakes;
			u->quiet_wake_events = quiet_wakes;
			u->resets = rs + 1;
			u->port_resets = prs; u->port_enables = pes;
			memcpy(u->reg_reads, reg_reads, sizeof(reg_reads));
			memcpy(u->write_trace_off, trace_off, sizeof(trace_off));
			memcpy(u->write_trace_value, trace_value, sizeof(trace_value));
			u->write_trace_count = trace_count;
			u->irq_fn = irq_fn; u->irq_opaque = irq_opaque;
			u->wake_fn = wake_fn; u->wake_opaque = wake_opaque;
			u->memory = memory; u->memory_opaque = memory_opaque;
			u->hid_mouse = hid_mouse; u->hid_mouse_port = hid_mouse_port;
			u->hid_gamepad = hid_gamepad; u->hid_gamepad_port = hid_gamepad_port;
			u->mass_storage = mass_storage;
			u->mass_storage_port = mass_storage_port;
			u->producer_trace_enabled = producer_trace_enabled;
			if (irq_was_asserted && irq_fn)
				irq_fn(irq_opaque, false);
			for (unsigned i = 0; i < USB_OHCI_NDP; i++)
				if (connected & (1u << i))
					UsbOhciSetPortConnected(u, i, true, (low_speed & (1u << i)) != 0);
			ohci_signal_wake(u);
			break;
		}
		/* CLF/BLF are doorbells: "I put work on the control/bulk list." On an empty
		 * bus there is no device to address, so no TD can complete -- HcDoneHead
		 * stays 0 and we raise no completion interrupt. Recorded so we can SEE if
		 * the ROM ever tries to transact (which would mean an empty controller is
		 * not enough and we must model more). */
		if (v & (OHCI_CMDSTATUS_CLF | OHCI_CMDSTATUS_BLF))
			u->doorbells++;
		const uint32_t new_status = u->cmdstatus |
		                            (v & (OHCI_CMDSTATUS_CLF | OHCI_CMDSTATUS_BLF));
		if (u->cmd_trace_count < 32u) {
			uint32_t *t = u->cmd_trace[u->cmd_trace_count++];
			t[0] = UsbOhciFrameNumber(u);
			t[1] = v;
			t[2] = u->cmdstatus;
			t[3] = new_status;
			t[4] = u->control;
			t[5] = u->ctrl_head_ed;
			t[6] = u->ctrl_current_ed;
			/* Snapshot architectural PPC registers only at the synchronous
			 * doorbell write: sampling when the TD executes on a later frame would
			 * name whatever code happened to be running, not its producer.  Do not
			 * label r8/r16/r24 as DR D0/A0/PC here: native UIM code owns the CPU at
			 * this boundary, so the DR register convention does not apply. */
			if (u->producer_trace_enabled) {
				t[7] = ns_m18_usb_guest_gpr(24);
				t[8] = ns_m18_usb_guest_gpr(32); /* pseudo-index for PPC PC */
				t[9] = ns_m18_usb_guest_gpr(33); /* pseudo-index for PPC LR */
				t[10] = ns_m18_usb_guest_gpr(8);
				t[11] = ns_m18_usb_guest_gpr(9);
				t[12] = ns_m18_usb_guest_gpr(16);
				t[13] = ns_m18_usb_guest_gpr(17);
				t[14] = ns_m18_usb_guest_gpr(22);
				t[15] = ns_m18_usb_guest_gpr(1);
			}
			if (u->producer_trace_enabled &&
			    (v & (OHCI_CMDSTATUS_CLF | OHCI_CMDSTATUS_BLF))) {
				for (unsigned i = 0; i < 8; i++) {
					uint32_t word = 0;
					if (ns_m18_usb_guest_read_u32(t[15] + i * 4u, &word))
						t[16 + i] = word;
				}
				/* PowerPC ABI frames carry a caller backchain at SP+0 and saved LR at
				 * SP+8.  A full unwind on every repeated CLF write measurably changed
				 * q314's enumeration timing, so retain at most one after 128 OHCI
				 * frames.  The bound catches #574's measured minimum +243 repeat while
				 * making the deliberate blind interval explicit. */
				bool unwind = true;
				for (uint32_t i = u->cmd_trace_count - 1; i > 0; --i) {
					const uint32_t *prior = u->cmd_trace[i - 1];
					if (!prior[24])
						continue;
					/* HcFmNumber wraps at 16 bits; compare elapsed controller frames,
					 * not the host unsigned subtraction across that wrap. */
					unwind = ((t[0] - prior[0]) & 0xffffu) >= 128u;
					break;
				}
				uint32_t frame = unwind ? t[15] : 0;
				for (unsigned i = 0; i < 16 && frame; i++) {
					uint32_t next = 0, saved_lr = 0;
					const unsigned column = 24 + i * 4;
					t[column] = frame;
					if (ns_m18_usb_guest_read_u32(frame + 8u, &saved_lr)) {
						t[column + 1] = saved_lr;
						uint32_t call = 0;
						if (saved_lr >= 4u &&
						    ns_m18_usb_guest_read_u32(saved_lr - 4u, &call)) {
							t[column + 2] = call;
							/* PPC I-form branch: LI is a signed 26-bit byte displacement;
							 * AA selects absolute addressing and LK proves this is a call.
							 * Leave indirect bctrl targets zero rather than guessing CTR. */
							if ((call >> 26) == 18u && (call & 1u)) {
								int32_t displacement = (int32_t)(call & 0x03fffffcu);
								if (displacement & 0x02000000)
									displacement |= (int32_t)0xfc000000u;
								t[column + 3] = (call & 2u)
								    ? (uint32_t)displacement
								    : (saved_lr - 4u) + (uint32_t)displacement;
							}
						}
					}
					if (!ns_m18_usb_guest_read_u32(frame, &next) ||
					    next <= frame || next - frame > 0x10000u || (next & 0x0fu))
						break;
					frame = next;
				}
			}
		}
		/* HcCommandStatus command bits are write-to-set: a zero in this write
		 * cannot clear an earlier CLF/BLF request (OHCI 1.0a 7.1.3). */
		u->cmdstatus = new_status;
		if (v & (OHCI_CMDSTATUS_CLF | OHCI_CMDSTATUS_BLF))
			ohci_signal_wake(u);
		break;
	}

	case OHCI_INTSTATUS:
		u->intstatus &= ~v;                    /* RW1C */
		ohci_update_irq(u);
		break;
	case OHCI_INTENABLE:
		u->intenable |= v;                     /* write-1-to-set, including MIE */
		ohci_update_irq(u);
		if (v & OHCI_INT_SF)
			ohci_signal_wake(u);
		break;
	case OHCI_INTDISABLE:
		u->intenable &= ~v;                    /* write-1-to-clear */
		ohci_update_irq(u);
		break;

	case OHCI_HCCA:
		u->hcca = v & ~0xFFu;
		u->hcca_frame_synced = false;
		break;
	case OHCI_CTRLHEADED:       u->ctrl_head_ed = v; break;
	case OHCI_CTRLCURRENTED:
		/* The HCD may initialize CurrentED only while control-list processing is
		 * disabled (OHCI 1.0a 7.2.4). */
		if ((u->control & 0x10u) == 0)
			u->ctrl_current_ed = v & ~0xfu;
		break;
	case OHCI_BULKHEADED:       u->bulk_head_ed = v; break;
	case OHCI_BULKCURRENTED:    u->bulk_current_ed = v; break;
	case OHCI_FMINTERVAL:       u->fminterval = v; break;
	case OHCI_PERIODICSTART:    u->periodicstart = v; break;
	case OHCI_LSTHRESHOLD:      u->lsthreshold = v; break;

	case OHCI_RHSTATUS:
		/* LPS/OCI/DRWE/LPSC/CRWE -- we have no power switching (NPS=1) and no
		 * over-current, so there is nothing to actuate. Track the writable bits
		 * only; a root-hub status CHANGE never occurs because nothing is ever
		 * plugged or unplugged. */
		u->rhstatus = v & 0x80028000u;
		break;

	default:
		if (off >= OHCI_RHPORTSTATUS1 &&
		    off < OHCI_RHPORTSTATUS1 + USB_OHCI_NDP * 4 && (off & 3) == 0) {
			const unsigned port = (off - OHCI_RHPORTSTATUS1) / 4;
			uint32_t *p = &u->portstatus[port];
			if ((u->connected_mask & (1u << port)) && u->port_trace_count < 64u) {
				const unsigned n = u->port_trace_count++;
				u->port_trace_frame[n] = UsbOhciFrameNumber(u);
				u->port_trace_value[n] = v;
				u->port_trace_port[n] = (uint8_t)port;
				u->port_trace_write[n] = 1;
			}
			/* Low word bits are set/clear-feature commands; high word change bits
			 * are write-one-to-clear. Port reset holds PRS for the USB-required 10 ms;
			 * FrameTick later enables the port and publishes PRSC. */
			if (v & OHCI_PORT_CCS) {              /* ClearPortEnable */
				if (*p & OHCI_PORT_PES) {
					if (u->hid_mouse && port == u->hid_mouse_port && ((UsbHidMouse *)u->hid_mouse)->pointer_trace)
						ns_pointer_trace_invalidate(((UsbHidMouse *)u->hid_mouse)->pointer_trace,
							NS_PTR_PORT, (uint16_t)UsbOhciFrameNumber(u));
					*p &= ~OHCI_PORT_PES;
					*p |= OHCI_PORT_PESC;
					ohci_latch_rhsc(u);
				}
			}
			if ((v & OHCI_PORT_PES) && (*p & OHCI_PORT_CCS)) { /* SetPortEnable */
				if (!(*p & OHCI_PORT_PES)) {
					if (u->hid_mouse && port == u->hid_mouse_port && ((UsbHidMouse *)u->hid_mouse)->pointer_trace)
						ns_pointer_trace_invalidate(((UsbHidMouse *)u->hid_mouse)->pointer_trace,
							NS_PTR_PORT, (uint16_t)UsbOhciFrameNumber(u));
					*p |= OHCI_PORT_PES | OHCI_PORT_PESC;
					u->port_enables++;
					ohci_latch_rhsc(u);
				}
			}
			if ((v & OHCI_PORT_PRS) && (*p & OHCI_PORT_CCS) && (*p & OHCI_PORT_PPS)) {
				if (u->hid_mouse != NULL && u->hid_mouse_port == port) {
					UsbHidMouse *mouse = (UsbHidMouse *)u->hid_mouse;
					NsPointerTrace *trace = mouse->pointer_trace;
					if (trace) ns_pointer_trace_invalidate(trace, NS_PTR_PORT,
						(uint16_t)UsbOhciFrameNumber(u));
					usb_hid_mouse_reset(mouse);
					mouse->pointer_trace = trace;
				}
				if (u->hid_gamepad != NULL && u->hid_gamepad_port == port) {
					usb_hid_gamepad_reset((UsbHidGamepad *)u->hid_gamepad);
				}
				if (u->mass_storage != NULL && u->mass_storage_port == port) {
					UsbMassStorage *s = (UsbMassStorage *)u->mass_storage;
					UsbMassStorageReset(s, &s->backend);
				}
				if (u->port_reset_frames[port] == 0) {
					*p = (*p | OHCI_PORT_PRS) & ~OHCI_PORT_PES;
					u->port_reset_frames[port] = OHCI_PORT_RESET_FRAMES;
					u->port_resets++;
					ohci_signal_wake(u);
				}
			}
			if (v & OHCI_PORT_PPS)  *p |= OHCI_PORT_PPS;   /* SetPortPower */
			if (v & OHCI_PORT_LSDA) {                       /* ClearPortPower */
				if ((*p & (OHCI_PORT_PPS | OHCI_PORT_PES | OHCI_PORT_PSS | OHCI_PORT_PRS)) &&
				    u->hid_mouse && port == u->hid_mouse_port && ((UsbHidMouse *)u->hid_mouse)->pointer_trace)
					ns_pointer_trace_invalidate(((UsbHidMouse *)u->hid_mouse)->pointer_trace,
						NS_PTR_PORT, (uint16_t)UsbOhciFrameNumber(u));
				*p &= ~(OHCI_PORT_PPS | OHCI_PORT_PES | OHCI_PORT_PSS | OHCI_PORT_PRS);
				u->port_reset_frames[port] = 0;
			}
			*p &= ~(v & (OHCI_PORT_CSC | OHCI_PORT_PESC | OHCI_PORT_PSSC |
			             OHCI_PORT_OCIC | OHCI_PORT_PRSC));
			if ((*p & (OHCI_PORT_CSC | OHCI_PORT_PESC | OHCI_PORT_PSSC |
			           OHCI_PORT_OCIC | OHCI_PORT_PRSC)) == 0) {
				u->intstatus &= ~OHCI_INT_RHSC;
				ohci_update_irq(u);
			}
			/* Physical connection state is not writable by the guest. */
			if (u->connected_mask & (1u << port)) *p |= OHCI_PORT_CCS;
			else                                    *p &= ~OHCI_PORT_CCS;
		}
		break;
	}
}

bool UsbOhciHasInFlightDMA(const UsbOhci *u)
{
	if (!u)
		return false;
	return u->control_active != 0 ||
	       u->done_head != 0 ||
	       u->ctrl_current_ed != 0 ||
	       u->bulk_current_ed != 0;
}

static const uint32_t kUsbOhciStateTag = 0x4943484Fu; /* "OHCI" */
static const uint16_t kUsbOhciStateVersion = 1u;

bool UsbOhci::SaveState(DeviceStateWriter &w) const
{
	if (this->control_reply_len > sizeof(this->control_reply) ||
	    this->control_reply_pos > this->control_reply_len ||
	    this->done_interrupt_delay > 7u)
		return false;

	const uint64_t cur_ns = this->now_ns ? this->now_ns(this->clock_opaque) : this->t0_ns;
	const uint64_t elapsed_ns =
	    this->t0_offset_ns + ((cur_ns > this->t0_ns) ? (cur_ns - this->t0_ns) : 0);
	const bool susp_active = this->suspend_timer_active != 0 ||
	                         ((this->control & OHCI_HCFS_MASK) == OHCI_HCFS_SUSPEND &&
	                          this->suspend_started_ns != 0);
	const uint64_t susp_elapsed_ns = susp_active
	    ? (this->suspend_offset_ns +
	       ((cur_ns > this->suspend_started_ns) ? (cur_ns - this->suspend_started_ns) : 0))
	    : 0;

	if (!w.BeginBlock(kUsbOhciStateTag, kUsbOhciStateVersion))
		return false;
	if (!w.WriteU32(this->base) ||
	    !w.WriteU64(elapsed_ns) ||
	    !w.WriteBool(susp_active) ||
	    !w.WriteU64(susp_elapsed_ns) ||
	    !w.WriteU32(this->control) ||
	    !w.WriteU32(this->cmdstatus) ||
	    !w.WriteU32(this->intstatus) ||
	    !w.WriteU32(this->intenable) ||
	    !w.WriteU32(this->hcca) ||
	    !w.WriteU32(this->ctrl_head_ed) ||
	    !w.WriteU32(this->ctrl_current_ed) ||
	    !w.WriteU32(this->bulk_head_ed) ||
	    !w.WriteU32(this->bulk_current_ed) ||
	    !w.WriteU32(this->fminterval) ||
	    !w.WriteU32(this->periodicstart) ||
	    !w.WriteU32(this->lsthreshold) ||
	    !w.WriteU32(this->rhstatus) ||
	    !w.WriteU32(this->connected_mask) ||
	    !w.WriteBool(this->irq_asserted))
		return false;

	for (unsigned i = 0; i < USB_OHCI_NDP; ++i) {
		if (!w.WriteU32(this->portstatus[i]) ||
		    !w.WriteU8(this->port_reset_frames[i]))
			return false;
	}

	if (!w.WriteU32(this->done_head) ||
	    !w.WriteU16(this->control_reply_len) ||
	    !w.WriteU16(this->control_reply_pos) ||
	    !w.WriteBytes(this->control_reply, this->control_reply_len) ||
	    !w.WriteU8(this->control_active) ||
	    !w.WriteU8(this->control_in) ||
	    !w.WriteU8(this->control_address) ||
	    !w.WriteU8(this->done_interrupt_delay) ||
	    !w.WriteU64(this->reads) ||
	    !w.WriteU64(this->writes) ||
	    !w.WriteU32(this->resets) ||
	    !w.WriteU32(this->last_hcfs) ||
	    !w.WriteU64(this->doorbells) ||
	    !w.WriteU64(this->port_resets) ||
	    !w.WriteU64(this->port_enables) ||
	    !w.WriteU64(this->hcca_frame_writes) ||
	    !w.WriteU64(this->hcca_frame_failures) ||
	    !w.WriteU64(this->eds_visited) ||
	    !w.WriteU64(this->tds_completed) ||
	    !w.WriteU64(this->td_naks) ||
	    !w.WriteU64(this->td_stalls) ||
	    !w.WriteU64(this->done_writebacks) ||
	    !w.WriteU64(this->done_write_deferrals) ||
	    !w.WriteU64(this->dma_failures) ||
	    !w.WriteU64(this->malformed_lists) ||
	    !w.WriteU64(this->remote_wakeups))
		return false;
	return w.EndBlock();
}

bool UsbOhci::LoadState(DeviceStateReader &r, uint64_t fresh_now_ns)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kUsbOhciStateTag, kUsbOhciStateVersion, &sub))
		return false;

	uint32_t base_v = 0, control_v = 0, cmdstatus_v = 0, intstatus_v = 0;
	uint32_t intenable_v = 0, hcca_v = 0, ctrl_head_v = 0, ctrl_cur_v = 0;
	uint32_t bulk_head_v = 0, bulk_cur_v = 0, fminterval_v = 0;
	uint32_t periodicstart_v = 0, lsthreshold_v = 0, rhstatus_v = 0;
	uint32_t connected_mask_v = 0, done_head_v = 0, resets_v = 0, last_hcfs_v = 0;
	uint64_t elapsed_ns = 0, susp_elapsed_ns = 0;
	bool susp_active = false, irq_asserted_v = false;
	uint32_t portstatus_v[USB_OHCI_NDP];
	uint8_t port_reset_frames_v[USB_OHCI_NDP];
	uint16_t reply_len_v = 0, reply_pos_v = 0;
	uint8_t reply_buf_v[256];
	memset(reply_buf_v, 0, sizeof(reply_buf_v));
	uint8_t ctrl_active_v = 0, ctrl_in_v = 0, ctrl_addr_v = 0, done_delay_v = 7;
	uint64_t c_reads = 0, c_writes = 0, c_doorbells = 0, c_pres = 0, c_pen = 0;
	uint64_t c_hfw = 0, c_hff = 0, c_eds = 0, c_tds = 0, c_naks = 0, c_stalls = 0;
	uint64_t c_dwb = 0, c_dwd = 0, c_dmaf = 0, c_malf = 0, c_rwake = 0;

	if (!sub.ReadU32(&base_v) ||
	    !sub.ReadU64(&elapsed_ns) ||
	    !sub.ReadBool(&susp_active) ||
	    !sub.ReadU64(&susp_elapsed_ns) ||
	    !sub.ReadU32(&control_v) ||
	    !sub.ReadU32(&cmdstatus_v) ||
	    !sub.ReadU32(&intstatus_v) ||
	    !sub.ReadU32(&intenable_v) ||
	    !sub.ReadU32(&hcca_v) ||
	    !sub.ReadU32(&ctrl_head_v) ||
	    !sub.ReadU32(&ctrl_cur_v) ||
	    !sub.ReadU32(&bulk_head_v) ||
	    !sub.ReadU32(&bulk_cur_v) ||
	    !sub.ReadU32(&fminterval_v) ||
	    !sub.ReadU32(&periodicstart_v) ||
	    !sub.ReadU32(&lsthreshold_v) ||
	    !sub.ReadU32(&rhstatus_v) ||
	    !sub.ReadU32(&connected_mask_v) ||
	    !sub.ReadBool(&irq_asserted_v))
		return false;

	for (unsigned i = 0; i < USB_OHCI_NDP; ++i) {
		if (!sub.ReadU32(&portstatus_v[i]) ||
		    !sub.ReadU8(&port_reset_frames_v[i]))
			return false;
	}

	if (!sub.ReadU32(&done_head_v) ||
	    !sub.ReadU16(&reply_len_v) ||
	    !sub.ReadU16(&reply_pos_v))
		return false;

	if (reply_len_v > sizeof(reply_buf_v) || reply_pos_v > reply_len_v)
		return false;
	if (reply_len_v > 0 && !sub.ReadBytes(reply_buf_v, reply_len_v))
		return false;

	if (!sub.ReadU8(&ctrl_active_v) ||
	    !sub.ReadU8(&ctrl_in_v) ||
	    !sub.ReadU8(&ctrl_addr_v) ||
	    !sub.ReadU8(&done_delay_v) ||
	    !sub.ReadU64(&c_reads) ||
	    !sub.ReadU64(&c_writes) ||
	    !sub.ReadU32(&resets_v) ||
	    !sub.ReadU32(&last_hcfs_v) ||
	    !sub.ReadU64(&c_doorbells) ||
	    !sub.ReadU64(&c_pres) ||
	    !sub.ReadU64(&c_pen) ||
	    !sub.ReadU64(&c_hfw) ||
	    !sub.ReadU64(&c_hff) ||
	    !sub.ReadU64(&c_eds) ||
	    !sub.ReadU64(&c_tds) ||
	    !sub.ReadU64(&c_naks) ||
	    !sub.ReadU64(&c_stalls) ||
	    !sub.ReadU64(&c_dwb) ||
	    !sub.ReadU64(&c_dwd) ||
	    !sub.ReadU64(&c_dmaf) ||
	    !sub.ReadU64(&c_malf) ||
	    !sub.ReadU64(&c_rwake) ||
	    !sub.ExpectEOF())
		return false;

	if (done_delay_v > 7u)
		return false;

	/* Commit restored guest state; preserve host callbacks, clock, memory, and
	 * attached device pointers across restore. */
	this->base = base_v;
	this->t0_ns = fresh_now_ns;
	this->t0_offset_ns = elapsed_ns;
	this->suspend_started_ns = susp_active ? fresh_now_ns : 0;
	this->suspend_offset_ns = susp_active ? susp_elapsed_ns : 0;
	this->resumed_ns = 0; /* belongs to the clock of the saving process */
	this->suspend_timer_active = susp_active ? 1u : 0u;
	this->control = control_v;
	this->cmdstatus = cmdstatus_v;
	this->intstatus = intstatus_v;
	this->intenable = intenable_v;
	this->hcca = hcca_v;
	this->ctrl_head_ed = ctrl_head_v;
	this->ctrl_current_ed = ctrl_cur_v;
	this->bulk_head_ed = bulk_head_v;
	this->bulk_current_ed = bulk_cur_v;
	this->fminterval = fminterval_v;
	this->periodicstart = periodicstart_v;
	this->lsthreshold = lsthreshold_v;
	this->rhstatus = rhstatus_v;
	this->connected_mask = connected_mask_v;
	this->irq_asserted = irq_asserted_v;
	for (unsigned i = 0; i < USB_OHCI_NDP; ++i) {
		this->portstatus[i] = portstatus_v[i];
		this->port_reset_frames[i] = port_reset_frames_v[i];
	}
	this->done_head = done_head_v;
	memcpy(this->control_reply, reply_buf_v, sizeof(this->control_reply));
	this->control_reply_len = reply_len_v;
	this->control_reply_pos = reply_pos_v;
	this->control_active = ctrl_active_v;
	this->control_in = ctrl_in_v;
	this->control_address = ctrl_addr_v;
	this->done_interrupt_delay = done_delay_v;

	/* Clear diagnostic trace rings. */
	memset(this->setup_trace, 0, sizeof(this->setup_trace));
	memset(this->setup_trace_frame, 0, sizeof(this->setup_trace_frame));
	this->setup_trace_count = 0;
	memset(this->port_trace_value, 0, sizeof(this->port_trace_value));
	memset(this->port_trace_port, 0, sizeof(this->port_trace_port));
	memset(this->port_trace_write, 0, sizeof(this->port_trace_write));
	memset(this->port_trace_frame, 0, sizeof(this->port_trace_frame));
	this->port_trace_count = 0;
	memset(this->control_trace, 0, sizeof(this->control_trace));
	this->control_trace_count = 0;
	memset(this->cmd_trace, 0, sizeof(this->cmd_trace));
	this->cmd_trace_count = 0;
	memset(this->control_chain_trace, 0, sizeof(this->control_chain_trace));
	this->control_chain_trace_count = 0;
	memset(this->reg_reads, 0, sizeof(this->reg_reads));
	memset(this->write_trace_off, 0, sizeof(this->write_trace_off));
	memset(this->write_trace_value, 0, sizeof(this->write_trace_value));
	this->write_trace_count = 0;

	this->reads = c_reads;
	this->writes = c_writes;
	this->resets = resets_v;
	this->last_hcfs = last_hcfs_v;
	this->doorbells = c_doorbells;
	this->port_resets = c_pres;
	this->port_enables = c_pen;
	this->hcca_frame_writes = c_hfw;
	this->hcca_frame_failures = c_hff;
	this->eds_visited = c_eds;
	this->tds_completed = c_tds;
	this->td_naks = c_naks;
	this->td_stalls = c_stalls;
	this->done_writebacks = c_dwb;
	this->done_write_deferrals = c_dwd;
	this->dma_failures = c_dmaf;
	this->malformed_lists = c_malf;
	this->remote_wakeups = c_rwake;
	return true;
}

bool UsbOhci::LoadState(DeviceStateReader &r)
{
	const uint64_t fresh = this->now_ns ? this->now_ns(this->clock_opaque) : 0;
	return LoadState(r, fresh);
}
