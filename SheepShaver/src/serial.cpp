/*
 *  serial.cpp - Serial device driver
 *
 *  SheepShaver (C) 1997-2008 Marc Hellwig and Christian Bauer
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

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "serial.h"
#include "serial_defs.h"
#include "hle_guest_guard.h"

#define DEBUG 0
#include "debug.h"


// Global variables
SERDPort *the_serd_port[2];

// Function pointers from imported functions
typedef int16 (*iocic_ptr)(uint32, int16);
static uint32 iocic_tvect = 0;
static inline int16 IOCommandIsComplete(uint32 arg1, int16 arg2)
{
	return (int16)CallMacOS2(iocic_ptr, iocic_tvect, arg1, arg2);
}


// Deferred Task queue helpers (DTQueue low-memory QHdr is at 0xd92).
// A Deferred Task block stays owned by the guest until its 68k stub has read
// serdtResult/serdtDCE into registers and cleared serdtActive immediately
// before tail-jumping to JIODone. Checking queue membership alone is not
// sufficient because the Deferred Task Manager dequeues the element before
// calling dtAddr; checking serdtActive covers both queued and mid-stub states
// while still allowing reentrant Prime/Close from JIODone's ioCompletion.
static bool is_dt_active(uint32 dt)
{
	return dt != 0 && ReadMacInt16(dt + serdtActive) != 0;
}

static bool dequeue_dt(uint32 elem, uint32 list)
{
	if (elem == 0)
		return false;
	uint32 prev = 0;
	uint32 cur = ReadMacInt32(list + qHead);
	while (cur != 0) {
		uint32 next = ReadMacInt32(cur + qLink);
		if (cur == elem) {
			if (prev == 0)
				WriteMacInt32(list + qHead, next);
			else
				WriteMacInt32(prev + qLink, next);
			if (ReadMacInt32(list + qTail) == elem)
				WriteMacInt32(list + qTail, prev);
			WriteMacInt32(elem + qLink, 0);
			return true;
		}
		prev = cur;
		cur = next;
	}
	return false;
}

static void cancel_queued_dt(uint32 dt)
{
	if (dt != 0 && dequeue_dt(dt, 0xd92))
		WriteMacInt16(dt + serdtActive, 0);
}

static void enqueue_dt(uint32 dt, int16 result, uint32 dce)
{
	WriteMacInt32(dt + serdtResult, uint32(uint16(result)));
	WriteMacInt32(dt + serdtDCE, dce);
	WriteMacInt16(dt + serdtActive, 1);
	Enqueue(dt, 0xd92);
}


// Resolve a serial driver's SERDPort from its guest DCtlEntry without
// trusting dce or dCtlRefNum (slots 0..3 map to .AIn/.AOut/.BIn/.BOut).
static SERDPort *serd_port_for_dce(uint32 dce, int *slot_out = NULL)
{
	if (dce == 0 ||
	    !hle_guest_fields_ok_access(NS_HLE_SITE(SERIAL_DCE), dce,
	                                dCtlRefNum + 2, VMGB_ACCESS_READ))
		return NULL;
	const int slot = -(int)(int16)ReadMacInt16(dce + dCtlRefNum) - 6;
	if (slot < 0 || slot >= 4)
		return NULL;
	SERDPort *port = the_serd_port[slot >> 1];
	if (port == NULL)
		return NULL;
	if (slot_out != NULL)
		*slot_out = slot;
	return port;
}


/*
 *  Empty function (AIn/BIn Open/Close)
 */

int16 SerialNothing(uint32 pb, uint32 dce)
{
	return noErr;
}


/*
 *  Driver Open() routine (output side only)
 */

int16 SerialOpen(uint32 pb, uint32 dce)
{
	D(bug("SerialOpen pb %08lx, dce %08lx\n", pb, dce));
	if (pb != 0 &&
	    !hle_guest_fields_ok_access(NS_HLE_SITE(SERIAL_PB), pb,
	                                ioResult + 2, VMGB_ACCESS_READWRITE))
		return paramErr;

	// Validate DCE and capture slot once so dCtlRefNum cannot change mid-open.
	int slot = 0;
	SERDPort *the_port = serd_port_for_dce(dce, &slot);
	if (the_port == NULL)
		return openErr;

	// Get IOCommandIsComplete function
	iocic_tvect = FindLibSymbol("\021DriverServicesLib", "\023IOCommandIsComplete");
	D(bug("IOCommandIsComplete TVECT at %08lx\n", iocic_tvect));
	if (iocic_tvect == 0) {
		printf("FATAL: SerialOpen(): Can't find IOCommandIsComplete()\n");
		return openErr;
	}

	// Do nothing if port is already open
	if (the_port->is_open)
		return noErr;

	// Init variables
	the_port->read_pending = the_port->write_pending = false;
	the_port->read_done = the_port->write_done = false;
	the_port->read_dce = the_port->write_dce = 0;
	the_port->read_result = the_port->write_result = noErr;
	the_port->cum_errors = 0;

	// Allocate before opening the backend. If allocation fails, there are no
	// worker threads or subprocess to close; closing a just-opened pty backend
	// could itself wait for the subprocess. Release the block on open failure.
	if ((the_port->dt_store = Mac_sysalloc(SIZEOF_serdt * 2)) == 0)
		return openErr;
	int16 res = the_port->open(ReadMacInt16(0x1fc + (slot & 2)));
	if (res) {
		Mac_sysfree(the_port->dt_store);
		the_port->dt_store = 0;
		return res;
	}

	// Initialize Deferred Task structures
	uint32 input_dt = the_port->input_dt = the_port->dt_store;
	uint32 output_dt = the_port->output_dt = the_port->dt_store + SIZEOF_serdt;
	D(bug(" input_dt %08lx, output_dt %08lx\n", input_dt, output_dt));

	WriteMacInt32(input_dt + qLink, 0);
	WriteMacInt16(input_dt + qType, dtQType);
	WriteMacInt32(input_dt + dtAddr, input_dt + serdtCode);
	WriteMacInt32(input_dt + dtParam, input_dt + serdtResult);
	WriteMacInt16(input_dt + serdtActive, 0);
															// Deferred function for signalling that Prime is complete (pointer to serdtResult in a1)
	WriteMacInt16(input_dt + serdtCode, 0x2019);			// move.l	(a1)+,d0	(result)
	WriteMacInt16(input_dt + serdtCode + 2, 0x2059);		// movea.l	(a1)+,a0	(dce)
	WriteMacInt16(input_dt + serdtCode + 4, 0x4251);		// clr.w	(a1)		(serdtActive = 0 before JIODone)
	WriteMacInt16(input_dt + serdtCode + 6, 0x2248);		// movea.l	a0,a1		(dce)
	WriteMacInt32(input_dt + serdtCode + 8, 0x207808fc);	// movea.l	JIODone,a0
	WriteMacInt16(input_dt + serdtCode + 12, 0x4ed0);		// jmp		(a0)

	WriteMacInt32(output_dt + qLink, 0);
	WriteMacInt16(output_dt + qType, dtQType);
	WriteMacInt32(output_dt + dtAddr, output_dt + serdtCode);
	WriteMacInt32(output_dt + dtParam, output_dt + serdtResult);
	WriteMacInt16(output_dt + serdtActive, 0);
															// Deferred function for signalling that Prime is complete (pointer to serdtResult in a1)
	WriteMacInt16(output_dt + serdtCode, 0x2019);			// move.l	(a1)+,d0	(result)
	WriteMacInt16(output_dt + serdtCode + 2, 0x2059);		// movea.l	(a1)+,a0	(dce)
	WriteMacInt16(output_dt + serdtCode + 4, 0x4251);		// clr.w	(a1)		(serdtActive = 0 before JIODone)
	WriteMacInt16(output_dt + serdtCode + 6, 0x2248);		// movea.l	a0,a1		(dce)
	WriteMacInt32(output_dt + serdtCode + 8, 0x207808fc);	// movea.l	JIODone,a0
	WriteMacInt16(output_dt + serdtCode + 12, 0x4ed0);		// jmp		(a0)

	the_port->is_open = true;
	return noErr;
}


/*
 *  Driver Prime() routines
 */

int16 SerialPrimeIn(uint32 pb, uint32 dce)
{
	D(bug("SerialPrimeIn pb %08lx, dce %08lx\n", pb, dce));
	if (pb == 0 ||
	    !hle_guest_fields_ok_access(NS_HLE_SITE(SERIAL_PB), pb,
	                                ioActCount + 4, VMGB_ACCESS_READWRITE))
		return paramErr;
	int16 res;

	SERDPort *the_port = serd_port_for_dce(dce);
	if (the_port == NULL || !the_port->is_open)
		res = notOpenErr;
	else {
		if (the_port->read_pending || is_dt_active(the_port->input_dt)) {
			printf("FATAL: SerialPrimeIn() called while request is pending\n");
			res = readErr;
		} else
			res = the_port->prime_in(pb, dce);
	}

	if (ReadMacInt16(pb + ioTrap) & 0x0200)
		if (res > 0) {
			WriteMacInt16(pb + ioResult, 0);
			return 0;	// Command in progress
		} else {
			WriteMacInt16(pb + ioResult, res);
			return res;
		}
	else
		if (res > 0)
			return 0;					// Command in progress
		else {
			IOCommandIsComplete(pb, res);
			return res;
		}
}

int16 SerialPrimeOut(uint32 pb, uint32 dce)
{
	D(bug("SerialPrimeOut pb %08lx, dce %08lx\n", pb, dce));
	if (pb == 0 ||
	    !hle_guest_fields_ok_access(NS_HLE_SITE(SERIAL_PB), pb,
	                                ioActCount + 4, VMGB_ACCESS_READWRITE))
		return paramErr;
	int16 res;

	SERDPort *the_port = serd_port_for_dce(dce);
	if (the_port == NULL || !the_port->is_open)
		res = notOpenErr;
	else {
		if (the_port->write_pending || is_dt_active(the_port->output_dt)) {
			printf("FATAL: SerialPrimeOut() called while request is pending\n");
			res = writErr;
		} else
			res = the_port->prime_out(pb, dce);
	}

	if (ReadMacInt16(pb + ioTrap) & 0x0200)
		if (res > 0) {
			WriteMacInt16(pb + ioResult, 0);
			return 0;	// Command in progress
		} else {
			WriteMacInt16(pb + ioResult, res);
			return res;
		}
	else
		if (res > 0)
			return 0;					// Command in progress
		else {
			IOCommandIsComplete(pb, res);
			return res;
		}
}


/*
 *  Driver Control() routine
 */

int16 SerialControl(uint32 pb, uint32 dce)
{
	if (pb == 0 ||
	    !hle_guest_fields_ok_access(NS_HLE_SITE(SERIAL_PB), pb,
	                                csParam + 8, VMGB_ACCESS_READWRITE))
		return paramErr;
	uint16 code = ReadMacInt16(pb + csCode);
	D(bug("SerialControl %d, pb %08lx, dce %08lx\n", code, pb, dce));
	int16 res;

	int slot = 0;
	SERDPort *the_port = serd_port_for_dce(dce, &slot);
	bool is_out = (slot & 1) != 0;
	if (the_port == NULL || !the_port->is_open)
		res = notOpenErr;
	else {
		switch (code) {
			case 1:			// KillIO
				res = the_port->control(pb, dce, code);
				// Remove any already-queued Deferred Task for the targeted
				// driver (.AIn/.BIn vs .AOut/.BOut) from DTQueue (0xd92) so
				// killed requests cannot fire JIODone later while leaving the
				// sibling direction's queued completion intact.
				if (the_port->dt_store)
					cancel_queued_dt(is_out ? the_port->output_dt : the_port->input_dt);
				break;
			case kSERDSetPollWrite:
				res = noErr;
				break;
			default:
				res = the_port->control(pb, dce, code);
				break;
		}
	}

	if (code == 1)
		return res;
	else if (ReadMacInt16(pb + ioTrap) & 0x0200) {
		WriteMacInt16(pb + ioResult, res);
		return res;
	} else {
		IOCommandIsComplete(pb, res);
		return res;
	}
}


/*
 *  Driver Status() routine
 */

int16 SerialStatus(uint32 pb, uint32 dce)
{
	if (pb == 0 ||
	    !hle_guest_fields_ok_access(NS_HLE_SITE(SERIAL_PB), pb,
	                                csParam + 8, VMGB_ACCESS_READWRITE))
		return paramErr;
	uint16 code = ReadMacInt16(pb + csCode);
	D(bug("SerialStatus %d, pb %08lx, dce %08lx\n", code, pb, dce));
	int16 res;

	SERDPort *the_port = serd_port_for_dce(dce);
	if (the_port == NULL || !the_port->is_open)
		res = notOpenErr;
	else {
		switch (code) {
			case kSERDVersion:
				WriteMacInt8(pb + csParam, 9);		// Second-generation SerialDMA driver
				res = noErr;
				break;

			case 0x8000:
				WriteMacInt8(pb + csParam, 9);		// Second-generation SerialDMA driver
				WriteMacInt16(pb + csParam + 4, 0x1997);	// Date of serial driver
				WriteMacInt16(pb + csParam + 6, 0x0616);
				res = noErr;
				break;
	
			default:
				res = the_port->status(pb, dce, code);
				break;
		}
	}

	if (ReadMacInt16(pb + ioTrap) & 0x0200) {
		WriteMacInt16(pb + ioResult, res);
		return res;
	} else {
		IOCommandIsComplete(pb, res);
		return res;
	}
}


/*
 *  Driver Close() routine
 */

int16 SerialClose(uint32 pb, uint32 dce)
{
	D(bug("SerialClose pb %08lx, dce %08lx\n", pb, dce));
	if (pb != 0 &&
	    !hle_guest_fields_ok_access(NS_HLE_SITE(SERIAL_PB), pb,
	                                ioResult + 2, VMGB_ACCESS_READWRITE))
		return paramErr;

	// Close port if open
	SERDPort *the_port = serd_port_for_dce(dce);
	if (the_port == NULL)
		return notOpenErr;
	if (the_port->is_open) {
		/* Stop and join the backend's worker threads before retiring DT state.
		 * Clear is_open and pending flags before unlinking queued Deferred Tasks
		 * so SerialInterrupt cannot enqueue them again, then unlink from DTQueue
		 * (0xd92) so freeing dt_store never leaves dangling queue pointers.
		 * Only free dt_store once neither DT stub is still active outside 0xd92
		 * (between dequeue and stub parameter load). */
		int16 res = the_port->close();
		the_port->is_open = false;
		the_port->read_pending = the_port->read_done = false;
		the_port->write_pending = the_port->write_done = false;
		if (the_port->dt_store) {
			cancel_queued_dt(the_port->input_dt);
			cancel_queued_dt(the_port->output_dt);
			if (!is_dt_active(the_port->input_dt) && !is_dt_active(the_port->output_dt))
				Mac_sysfree(the_port->dt_store);
			the_port->dt_store = 0;
		}
		the_port->input_dt = the_port->output_dt = 0;
		return res;
	} else
		return noErr;
}


/*
 *  Serial interrupt - Prime command completed, activate deferred tasks to call IODone
 */

void SerialInterrupt(void)
{
	D(bug("SerialIRQ\n"));

	for (int i = 0; i < 2; i++) {
		SERDPort *port = the_serd_port[i];
		if (!port || !port->is_open)
			continue;

		int16 result = 0;
		uint32 dce = 0;
		if (port->input_dt && !is_dt_active(port->input_dt)
		    && port->take_completed_read(result, dce)) {
			enqueue_dt(port->input_dt, result, dce);
		}
		if (port->output_dt && !is_dt_active(port->output_dt)
		    && port->take_completed_write(result, dce)) {
			enqueue_dt(port->output_dt, result, dce);
		}
	}
}
