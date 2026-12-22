/*
 *  adb_stub.cpp - Minimal ADB bus stub behind the Cuda (Machine Layer M3b Task 2).
 *
 *  Register 3 handling and the reset are adapted from QEMU hw/input/adb.c + adb-kbd.c +
 *  adb-mouse.c + adb-internal.h @ de5d8bfd6105d3dd3ae668df9762df244a6d1506 (MIT,
 *  Fabrice Bellard; notice in the top-level COPYRIGHT file).
 *  Full protocol notes + the deferred-work pointer (host input over ADB) live in
 *  adb_stub.h and donor study M3-PIC-CUDA-DONOR-STUDY.md §7.2.
 *
 *  §2g: reachable under a bus region lock from the Mach exception-handler thread —
 *  no malloc, no stdio on any path here.
 */

#include "adb_stub.h"
#include "device_state_codec.h"
#include <string.h>
#include <stdio.h>      // NS_ADB_R3_TRACE diagnostic only
#include <stdlib.h>

// ADB command-byte fields: [addr:4][cmd:2][reg:2] (oracle adb-internal.h:
// ADB_BUSRESET 0x00, ADB_FLUSH 0x01, ADB_WRITEREG 0x08, ADB_READREG 0x0C).
#define ADB_CMD_SENDRESET 0x00
#define ADB_CMD_FLUSH     0x01
#define ADB_CMD_LISTEN    0x08
#define ADB_CMD_TALK      0x0C

// Listen R3 handler-id pseudo-values (oracle adb-internal.h ADB_CMD_*).
#define ADB_HID_SELF_TEST            0xFF
#define ADB_HID_CHANGE_ID            0xFE
#define ADB_HID_CHANGE_ID_AND_ACT    0xFD
#define ADB_HID_CHANGE_ID_AND_ENABLE 0x00

#define DEV_NONE  (-1)
#define DEV_KBD   0
#define DEV_MOUSE 1

static void set_defaults(ADBStub *a)
{
	// Oracle defaults: adb_kbd_reset (devaddr 2, handler 1 = Apple Standard
	// Keyboard); adb_mouse_reset (devaddr 3, handler 2 = Classic 200 cpi).
	a->kbd_addr = 2;   a->kbd_handler = 1;
	a->mouse_addr = 3; a->mouse_handler = 2;

	/* NS_ADB_FORCE_HANDLER=N (default OFF, #416 Route 2) -- ASSERT a mouse handler
	 * instead of waiting to be asked for one.
	 *
	 * Handler 2 caps a report at +/-63 units/axis, which with ~50 delivering polls/s
	 * ceilings the cursor at ~740px/s no matter what host gain is used -- measured,
	 * and the reason every host-side knob only traded hopping against slowness.
	 * Handler 4 (Apple Extended) carries +/-511: 8x the capacity, and authentic, since
	 * real Apple/Kensington extended mice negotiated exactly this.
	 *
	 * Normally the guest would ask for it via Listen R3. It never does -- measured
	 * TALK 0 / LISTEN 0 over a whole boot, so it never queries device identity at all
	 * and its notion of the report format does not come from this stub. That cuts both
	 * ways: we cannot ANSWER "extended", but we may be able to simply BE extended.
	 *
	 * This is a live experiment, not a fix, and it is falsifiable in one boot: if the
	 * guest parses 3-byte reports the pointer gets 8x the headroom; if it expects
	 * 2-byte, the third byte is misread and motion goes visibly wrong immediately.
	 * Default OFF precisely because the failure mode is "the mouse breaks".
	 *
	 * ⚠ RESULT: handler=4 is REFUTED on this path (2026-07-29, hand-verified). The
	 * boot reaches a settled Finder -- so nothing crashes -- but the pointer is
	 * "super jittery, can't move in straight lines". The guest believes it is talking
	 * to a classic 2-byte device and misreads the third byte as motion. Since it never
	 * queries R3 (TALK 0 / LISTEN 0), there is no way to correct that belief from here.
	 *
	 * DO NOT retry this as-is. Extended reports require the guest to actually ENUMERATE
	 * the device -- i.e. the all-guest ADB path -- so that it learns the handler for
	 * itself. That is an architectural change, not a gate. The knob is kept because a
	 * negative result with a known cause is worth more than an unexplored option, and
	 * it becomes the ready-made A/B the day real enumeration lands. */
	{
		const char *e = getenv("NS_ADB_FORCE_HANDLER");
		if (e && e[0]) {
			int h = atoi(e);
			if (h == 1 || h == 2 || h == 4) {
				a->mouse_handler = (uint8_t)h;
				fprintf(stderr, "[ADB] mouse handler FORCED to %d (%s) -- #416 Route 2 "
				        "experiment; the guest never negotiated one\n", h,
				        h == 4 ? "Apple Extended, +/-511/axis, 8x capacity"
				               : "classic, +/-63/axis");
			} else {
				fprintf(stderr, "[ADB] NS_ADB_FORCE_HANDLER=%s ignored "
				        "(valid: 1, 2, 4)\n", e);
			}
		}
	}
}

void ADBStubReset(ADBStub *a)
{
	memset(a, 0, sizeof(*a));
	set_defaults(a);
}

static int dev_at(const ADBStub *a, uint8_t addr)
{
	if (addr == a->kbd_addr)   return DEV_KBD;
	if (addr == a->mouse_addr) return DEV_MOUSE;
	return DEV_NONE;
}

// Talk (READREG). reply is filled with DATA bytes only; returns the data length.
static int do_talk(ADBStub *a, int dev, uint8_t reg, uint8_t *reply, int reply_max)
{
	uint8_t data[2];
	int len = 0;
	switch (reg) {
	case 0:
		// THE deferral: no input ever flows over ADB in this stub (Talk R0
		// empty -> 0 = success, zero data; Cuda frames [ADB_PACKET, 0x00, cmd]).
		break;
	case 1:
		break;          // oracle: empty on both devices
	case 2:
		if (dev == DEV_KBD) {
			data[0] = 0x00;     // oracle adb-kbd.c: "XXX: check this"
			data[1] = 0x07;     // LED status
			len = 2;
		}                       // mouse: no case 2 in the oracle -> empty
		break;
	case 3:
		// Identification: [devaddr, handler]. After a Listen-R3 move this
		// echoes the NEW address (it reads live device state).
		if (dev == DEV_KBD) { data[0] = a->kbd_addr;   data[1] = a->kbd_handler; }
		else                { data[0] = a->mouse_addr; data[1] = a->mouse_handler; }
		len = 2;
		/* Does the guest ever ASK what device this is? (#416, NS_ADB_R3_TRACE.)
		 * We measured zero Listen R3 and concluded the guest never negotiates a
		 * handler -- but that only covered WRITES. A read is how the guest LEARNS
		 * the handler, and if it reads, then the value we report here is simply what
		 * it believes, which would make the extended-mouse capability a default
		 * rather than an architectural change. Very different cost, so measure it
		 * instead of assuming: this line is the difference between "the guest never
		 * asks" and "the guest asks and we answer 'classic'". */
		{
			static int r3_trace = -1;
			if (r3_trace < 0) {
				const char *e = getenv("NS_ADB_R3_TRACE");
				r3_trace = (e && e[0] && e[0] != '0') ? 1 : 0;
			}
			if (r3_trace) {
				static int talks_logged = 0;
				if (talks_logged < 12) {
					talks_logged++;
					fprintf(stderr, "[ADB-R3] TALK  dev=%s -> we answer addr=%d handler=%d\n",
					        dev == DEV_KBD ? "kbd" : "mouse", data[0], data[1]);
				}
			}
		}
		break;
	}
	if (len > reply_max)
		len = reply_max;        // defensive clamp; never write past the caller
	for (int i = 0; i < len; i++)
		reply[i] = data[i];
	return len;
}

// Listen (WRITEREG). Only R3 has state effects; R0/R1/R2 are accepted + ignored.
static int do_listen(ADBStub *a, int dev, uint8_t reg,
                     const uint8_t *data, int len)
{
	if (reg != 3)
		return 0;               // R0/R1/R2 sinks (R2 = kbd LED status)

	// Payload shape: [new_addr_byte, handler_id]. The oracle's mouse rejects any
	// reg-3 write whose length isn't exactly right (Mac OS 9 ADB-driver-bug guard,
	// adb-mouse.c "if (len != 3) return 0" — 3 = cmd byte + 2 data bytes; our len
	// counts data bytes only). The oracle's kbd has no guard; we still require the
	// two bytes we must read (no stale-buffer reads) and ignore extras.
	bool bad_len = (dev == DEV_MOUSE) ? (len != 2) : (len < 2);

	/* NS_ADB_R3_TRACE=1 (default-OFF): log every Listen R3, INCLUDING the ones
	 * rejected above. The question this answers is whether the guest ever probes for
	 * mouse handler 4 (Apple Extended, +/-511 units/axis) at all, or whether it asks
	 * and we refuse -- two very different bugs with the same symptom, and the reason
	 * matters: the guest was measured running handler 2 (+/-63) despite this stub
	 * accepting hid==4, which caps deliverable motion 8x below what #432 assumed.
	 *
	 * Logging the REJECTED path is the point. A length-guard rejection would make the
	 * probe invisible to any trace placed after the guard, and this stub deliberately
	 * enforces `len != 2` on the mouse to model a Mac OS 9 driver bug -- so a probe
	 * arriving with an unexpected length is a live hypothesis, not a hypothetical. */
	{
		static int r3_trace = -1;
		if (r3_trace < 0) {
			const char *e = getenv("NS_ADB_R3_TRACE");
			r3_trace = (e && e[0] && e[0] != '0') ? 1 : 0;
		}
		if (r3_trace) {
			fprintf(stderr, "[ADB-R3] listen dev=%s len=%d data=[%02x %02x] -> %s\n",
			        dev == DEV_KBD ? "kbd" : "mouse", len,
			        (data && len > 0) ? data[0] : 0,
			        (data && len > 1) ? data[1] : 0,
			        (data == NULL || bad_len) ? "REJECTED (length guard)" : "accepted");
		}
	}

	if (data == NULL || bad_len) {
		a->listens_ignored++;
		return 0;
	}

	uint8_t new_addr = data[0] & 0x0F;
	uint8_t hid = data[1];
	uint8_t *addr_p    = (dev == DEV_KBD) ? &a->kbd_addr    : &a->mouse_addr;
	uint8_t *handler_p = (dev == DEV_KBD) ? &a->kbd_handler : &a->mouse_handler;

	switch (hid) {
	case ADB_HID_SELF_TEST:
		break;                  // ignored
	case ADB_HID_CHANGE_ID:
	case ADB_HID_CHANGE_ID_AND_ACT:
	case ADB_HID_CHANGE_ID_AND_ENABLE:
		// Address move, UNCONDITIONAL per the oracle (no collision modeling —
		// see adb_stub.h header notes). Handler unchanged.
		*addr_p = new_addr;
		a->moves++;
		break;
	default:
		// Real handler id: move address AND change handler if supported
		// (oracle: kbd accepts 1/2/3, mouse accepts 1/2).
		*addr_p = new_addr;
		a->moves++;
		{
			// Mouse handler 4 = Apple EXTENDED mouse protocol (10-bit signed
			// deltas, +/-511 per axis, 3 data bytes). Accepting it is both
			// authentic -- real Apple/Kensington extended ADB mice negotiated
			// exactly this, and Mac OS asks for it -- and load-bearing here:
			// the classic handlers cap a report at +/-63 units/axis, which at
			// the ~91Hz autopoll rate ceilings deliverable motion at ~5700
			// units/s. A modern high-cpi mouse exceeds that during ORDINARY
			// pointing, not just flicks, and the surplus then either drifts
			// (if banked) or under-travels (if dropped). MEASURED before this:
			// clamped_talks=761-814 in ordinary sessions, and on the absolute
			// pointer path a chronic peak_retained=2311 units (~400ms of
			// unconverged position error) that pinned the cursor in one corner.
			// See shared/adb.cpp ADBHardwareInputTalk() for the report encoding.
			bool ok = (dev == DEV_KBD) ? (hid == 1 || hid == 2 || hid == 3)
			                           : (hid == 1 || hid == 2 || hid == 4);
			if (ok && *handler_p != hid) {
				*handler_p = hid;
				a->handler_changes++;
			}
		}
		break;
	}
	return 0;
}

int ADBStubCommand(ADBStub *a, uint8_t cmd,
                   const uint8_t *listen_data, int listen_len,
                   uint8_t *reply, int reply_max)
{
	uint8_t low = cmd & 0x0F;

	if (reply_max < 0)
		reply_max = 0;          // a negative budget must not alias the -1 sentinel

	// SendReset is bus-wide (oracle do_adb_request: cmd == ADB_BUSRESET resets
	// every device regardless of the address nibble). Restores default
	// addresses/handlers; telemetry and autopoll plumbing are untouched.
	if (low == ADB_CMD_SENDRESET) {
		set_defaults(a);
		a->resets++;
		return 0;
	}

	uint8_t addr = cmd >> 4;
	int dev = dev_at(a, addr);
	uint8_t grp = cmd & 0x0C;   // command group bits

	if (grp == ADB_CMD_TALK) {
		if (dev == DEV_NONE) {
			a->absent_talks++;
			return -1;          // Cuda frames as timeout status 0x02
		}
		a->talks++;
		return do_talk(a, dev, cmd & 3, reply, reply_max);
	}

	if (dev == DEV_NONE) {      // Listen/Flush/reserved to an empty address
		a->absent_other++;
		return -1;
	}

	if (grp == ADB_CMD_LISTEN) {
		a->listens++;
		return do_listen(a, dev, cmd & 3, listen_data, listen_len);
	}

	if (low == ADB_CMD_FLUSH) {
		a->flushes++;           // nothing buffered to flush in the stub
		return 0;
	}

	// Everything else (reserved low nibbles 0x2/0x3 and the unassigned 0x4-0x7
	// group): oracle devreq matches neither WRITEREG nor READREG -> zero-length
	// success.
	return 0;
}

static const uint32_t kAdbStubStateTag = 0x53424441u; /* "ADBS" */
static const uint16_t kAdbStubStateVersion = 1u;

bool ADBStub::SaveState(DeviceStateWriter &w) const
{
	if (!w.BeginBlock(kAdbStubStateTag, kAdbStubStateVersion))
		return false;
	if (!w.WriteU8(this->kbd_addr) ||
	    !w.WriteU8(this->kbd_handler) ||
	    !w.WriteU8(this->mouse_addr) ||
	    !w.WriteU8(this->mouse_handler) ||
	    !w.WriteBool(this->autopoll_on) ||
	    !w.WriteU8(this->autopoll_rate) ||
	    !w.WriteU64(this->talks) ||
	    !w.WriteU64(this->listens) ||
	    !w.WriteU64(this->absent_talks) ||
	    !w.WriteU64(this->resets) ||
	    !w.WriteU64(this->flushes) ||
	    !w.WriteU64(this->moves) ||
	    !w.WriteU64(this->handler_changes) ||
	    !w.WriteU64(this->listens_ignored) ||
	    !w.WriteU64(this->absent_other))
		return false;
	return w.EndBlock();
}

bool ADBStub::LoadState(DeviceStateReader &r)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kAdbStubStateTag, kAdbStubStateVersion, &sub))
		return false;

	ADBStub tmp;
	memset(&tmp, 0, sizeof(tmp));
	if (!sub.ReadU8(&tmp.kbd_addr) ||
	    !sub.ReadU8(&tmp.kbd_handler) ||
	    !sub.ReadU8(&tmp.mouse_addr) ||
	    !sub.ReadU8(&tmp.mouse_handler) ||
	    !sub.ReadBool(&tmp.autopoll_on) ||
	    !sub.ReadU8(&tmp.autopoll_rate) ||
	    !sub.ReadU64(&tmp.talks) ||
	    !sub.ReadU64(&tmp.listens) ||
	    !sub.ReadU64(&tmp.absent_talks) ||
	    !sub.ReadU64(&tmp.resets) ||
	    !sub.ReadU64(&tmp.flushes) ||
	    !sub.ReadU64(&tmp.moves) ||
	    !sub.ReadU64(&tmp.handler_changes) ||
	    !sub.ReadU64(&tmp.listens_ignored) ||
	    !sub.ReadU64(&tmp.absent_other) ||
	    !sub.ExpectEOF())
		return false;

	if (tmp.kbd_addr > 0x0Fu || tmp.mouse_addr > 0x0Fu)
		return false;

	*this = tmp;
	return true;
}
