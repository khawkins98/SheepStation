/*
 *  adb.h - ADB emulation (mouse/keyboard)
 *
 *  Basilisk II (C) 1997-2008 Christian Bauer
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef ADB_H
#define ADB_H

extern void ADBInit(void);
extern void ADBExit(void);
extern void ADBResetForRestart(void);

extern void ADBOp(uint8 op, uint8 *data);

extern void ADBMouseMoved(int x, int y);
extern void ADBMouseDown(int button);
extern void ADBMouseUp(int button);

extern void ADBKeyDown(int code);
extern void ADBKeyUp(int code);

extern void ADBInterrupt(void);

extern void ADBSetRelMouseMode(bool relative);

/* Host-facing mouse transport. Video/input backends use this neutral seam instead
 * of selecting ADB themselves. With no bound backend it is exactly the historical
 * ADB path. A machine profile may bind one backend once, before VideoInit(). */
typedef void (*HostMouseMotionProc)(void *opaque, int x, int y, bool relative);
typedef void (*HostMouseButtonProc)(void *opaque, int button, bool down);
typedef void (*HostMouseModeProc)(void *opaque, bool relative);
extern void HostMouseBind(HostMouseMotionProc motion, HostMouseButtonProc button,
                          HostMouseModeProc mode, void *opaque);
extern void HostMouseMoved(int x, int y);
extern void HostMouseDown(int button);
extern void HostMouseUp(int button);
extern void HostMouseSetRelMode(bool relative);

/* Host-facing gamepad transport (wired to NewWorld OHCI HID gamepad on port 2). */
typedef void (*HostGamepadConnectProc)(void *opaque, bool connected, const char *name);
typedef void (*HostGamepadStateProc)(void *opaque, const int8_t axes[4],
                                     const uint8_t triggers[2], uint8_t hat,
                                     uint16_t buttons);
extern void HostGamepadBind(HostGamepadConnectProc connect, HostGamepadStateProc state,
                            void *opaque);
extern void HostGamepadConnect(bool connected, const char *name);
extern void HostGamepadState(const int8_t axes[4], const uint8_t triggers[2],
                             uint8_t hat, uint16_t buttons);

/*
 * Machine-layer ADB input bridge. Disabled by default so the historical HLE
 * ADBInterrupt path remains unchanged. When enabled, host events are queued
 * for real Talk-R0 polling and no longer raise the HLE INTFLAG_ADB shortcut.
 */
extern void ADBSetHardwareInputMode(bool enabled);
/* Says at bring-up that Mac OS polls this machine for input (the bridge above will come).
 * Keys and buttons then wait for it from power-on, also through a Restart, and never raise
 * INTFLAG_ADB, which stops such a Mac while its ROM sets up ADB. */
extern void ADBSetInputPolled(bool polled);
extern void ADBSetHardwareInputModeAtPosition(bool enabled, int cursor_x, int cursor_y);
extern void ADBSetHardwareInputGuestPosition(int cursor_x, int cursor_y);
/* mouse_handler is the guest-negotiated ADB handler ID (Listen R3). 4 selects the
 * EXTENDED mouse protocol: 10-bit signed deltas (+/-511/axis) in 3 data bytes,
 * versus the classic 7-bit (+/-63) 2-byte report. The extra headroom matters --
 * +/-63 at the ~91Hz autopoll rate ceilings motion at ~5700 units/s, which a modern
 * high-cpi mouse exceeds during ordinary pointing. */
extern int ADBHardwareInputTalk(bool is_mouse, uint8 *reply, int reply_max,
                                int mouse_handler = 1);

/*
 * Saturation accounting for the end-of-session [SATURATION] report: how often a
 * Talk R0 report hit the +/-63-units-per-axis wire limit (motion carried to the
 * next poll instead of delivered), and the peak accumulated backlog. Always
 * counted -- independent of the NS_ADB_LAT instrument.
 */
extern void ADBGetSaturation(uint64 *out_clamped_talks, int *out_peak_backlog_units,
                             int *out_peak_retained_units);

/*
 * The classic ADB HLE replaces the ROM ADB manager dispatcher, including the
 * code which would normally tell Cuda which enumerated addresses to autopoll.
 * This read-only seam reports when that HLE enumeration has crossed into normal
 * device use, together with the live addresses it assigned. The NewWorld
 * machine layer uses it to synchronize device-internal state; it does not
 * fabricate guest commands or packets.
 */
extern void ADBRestoreHardwareInputBridge(uint8 keyboard_addr, uint8 mouse_addr);
extern bool ADBGetHardwareInputBridge(uint8 *keyboard_addr, uint8 *mouse_addr);

/* #2565: the most recent hardware-ring keyboard delivery (Talk-R0 dequeue):
 * its 1-based delivered ordinal, the raw code (bit 7 = key-up) and the
 * [ADB-KEY] phase=deliver seq it printed (0 if NS_ADB_KEY_TRACE was off or the
 * per-class line cap was spent). Lets the bridge's tail witness name the exact
 * edge it posted. Observation only; returns false before any delivery. */
extern bool ADBHardwareKeyLastDelivery(uint64 *ordinal, uint8 *code, unsigned *trace_seq);

/* #2565: number of edges waiting in the hardware key ring (0 before the ring
 * exists). Observation for the retire gate's deferred_pending= counter. */
extern unsigned ADBHardwareKeyPending(void);

/* #430: the guest cursor as last OBSERVED (RawMouse), valid in any mouse mode.
 * Returns false until it has been observed at least once, so "no reading yet" is
 * distinguishable from "reading of (0,0)". *seq increments on every OBSERVATION,
 * so it reports that the reading is current -- deliberately NOT "the cursor
 * moved". Keying it on movement made a stationary cursor look like a dead feed,
 * which is wrong exactly when the cursor is meant to be still. Read-only
 * observation: it fabricates no guest command or packet and does not touch the
 * ADB delivery path. */
extern bool ADBGetGuestCursor(int *cursor_x, int *cursor_y, uint32 *seq);

/* #430: record an observation of the guest cursor WITHOUT touching the absolute
 * feedback loop. Use this from any transport that owns the pointer itself --
 * ADBSetHardwareInputGuestPosition's absolute block keys off a mode flag that a
 * bound host-mouse backend never updates, so calling it from such a route
 * fabricates ADB deltas from a stale origin. */
extern void ADBObserveGuestCursor(int cursor_x, int cursor_y);

/* #2851: optional hook run inside ADBInterrupt's absolute (HLE) branch after a
 * CursorDeviceDispatch MoveTo and before queued button transitions are reported.
 * Mac OS stamps a mouseDown with Mouse ($0830), which only the cursor task
 * (JCrsrTask) updates; a lane whose cursor task runs only on its own VBL tick
 * (New Classic) registers it here so a move and a press drained together land
 * the press at the new point. NULL (the default) keeps every other lane as is. */
typedef void (*ADBPointerSettleProc)(void);
extern void ADBSetPointerSettleHook(ADBPointerSettleProc proc);

#endif
