/*
 *  scsi.cpp - SCSI Manager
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

/*
 *  SEE ALSO
 *    Inside Macintosh: Devices, chapter 3 "SCSI Manager"
 *    Technote DV 24: "Fear No SCSI"
 */

#include <stdio.h>
#include <string.h>

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "user_strings.h"
#include "scsi.h"
#include "hle_guest_guard.h"

#define DEBUG 1
#include "debug.h"


// Error codes
enum {
	scCommErr = 2,
	scArbNBErr,
	scBadParmsErr,
	scPhaseErr,
	scCompareErr,
	scMgrBusyErr,
	scSequenceErr,
	scBusTOErr,
	scComplPhaseErr
};

// TIB opcodes
enum {
	scInc = 1,
	scNoInc,
	scAdd,
	scMove,
	scLoop,
	scNop,
	scStop,
	scComp
};

// Logical SCSI phases
enum {
	PH_FREE,		// Bus free
	PH_ARBITRATED,	// Bus arbitrated (after SCSIGet())
	PH_SELECTED,	// Target selected (after SCSISelect())
	PH_TRANSFER		// Command sent (after SCSICmd())
};

// Global variables
static int target_id;					// ID of active target
static int phase;						// Logical SCSI phase
static uint16 fake_status;				// Faked 5830 status word
static bool reading;					// Flag: reading from device

const int SG_TABLE_SIZE = 1024;
static int sg_index;					// Index of first unused entry in S/G table
static uint8 *sg_ptr[SG_TABLE_SIZE];	// Scatter/gather table data pointer (host address space)
static uint32 sg_len[SG_TABLE_SIZE];	// Scatter/gather table data length
static uint32 sg_total_length;			// Total data length


/*
 *  Execute TIB, constructing S/G table
 */

static int16 exec_tib(uint32 tib)
{
	// Bound TIB execution so crafted scLoop chains cannot spin or wrap indefinitely.
	static constexpr uint32 kMaxTibSteps = 65536u;
	uint32 steps = 0;
	for (;;) {
		if (++steps > kMaxTibSteps)
			return scBadParmsErr;
		if (!hle_guest_fields_ok_access(NS_HLE_SITE(SCSI_TIB), tib, 10, VMGB_ACCESS_READ))
			return scBadParmsErr;

		// Read next opcode and parameters
		const uint32 cmd_tib = tib;
		uint16 cmd = ReadMacInt16(tib); tib += 2;
		uint32 ptr = ReadMacInt32(tib); tib += 4;
		uint32 len = ReadMacInt32(tib); tib += 4;

#if DEBUG
		const char *cmd_str;
		switch (cmd) {
			case scInc:   cmd_str = "INC  "; break;
			case scNoInc: cmd_str = "NOINC"; break;
			case scAdd:   cmd_str = "ADD  "; break;
			case scMove:  cmd_str = "MOVE "; break;
			case scLoop:  cmd_str = "LOOP "; break;
			case scNop:   cmd_str = "NOP  "; break;
			case scStop:  cmd_str = "STOP "; break;
			case scComp:  cmd_str = "COMP "; break;
			default:      cmd_str = "???  "; break;
		}
		D(bug(" %s(%d) %08x %d\n", cmd_str, cmd, ptr, len));
#endif

		switch (cmd) {
			case scInc:
			case scNoInc: {
				if (cmd == scInc &&
				    !hle_guest_fields_ok_access(NS_HLE_SITE(SCSI_TIB), cmd_tib + 2, 4, VMGB_ACCESS_WRITE)) {
					return scBadParmsErr;
				}
				if (len > 0) {
					const int access = reading ? VMGB_ACCESS_WRITE : VMGB_ACCESS_READ;
					uint8 *host_ptr = hle_guest_span_access(NS_HLE_SITE(SCSI_BUF), ptr, len, access);
					if (host_ptr == NULL)
						return scBadParmsErr;
					if (len > UINT32_MAX - sg_total_length)
						return scBadParmsErr;
					if ((sg_index > 0) && (host_ptr == sg_ptr[sg_index-1] + sg_len[sg_index-1])) {
						if (len > UINT32_MAX - sg_len[sg_index-1])
							return scBadParmsErr;
						sg_len[sg_index-1] += len;				// Merge to previous entry
					} else {
						if (sg_index == SG_TABLE_SIZE) {
							ErrorAlert(GetString(STR_SCSI_SG_FULL_ERR));
							return -108;
						}
						sg_ptr[sg_index] = host_ptr;			// Create new entry
						sg_len[sg_index] = len;
						sg_index++;
					}
					sg_total_length += len;
				}
				if (cmd == scInc)
					WriteMacInt32(cmd_tib + 2, ptr + len);
				break;
			}

			case scAdd:
				if (!hle_guest_fields_ok_access(NS_HLE_SITE(SCSI_TIB), ptr, 4, VMGB_ACCESS_READWRITE))
					return scBadParmsErr;
				WriteMacInt32(ptr, ReadMacInt32(ptr) + len);
				break;

			case scMove:
				if (!hle_guest_fields_ok_access(NS_HLE_SITE(SCSI_TIB), ptr, 4, VMGB_ACCESS_READ) ||
				    !hle_guest_fields_ok_access(NS_HLE_SITE(SCSI_TIB), len, 4, VMGB_ACCESS_WRITE))
					return scBadParmsErr;
				WriteMacInt32(len, ReadMacInt32(ptr));
				break;

			case scLoop:
				if (!hle_guest_fields_ok_access(NS_HLE_SITE(SCSI_TIB), cmd_tib + 6, 4, VMGB_ACCESS_WRITE))
					return scBadParmsErr;
				WriteMacInt32(cmd_tib + 6, len - 1);
				if (len - 1 > 0)
					tib = (uint32)(cmd_tib + ptr);
				break;

			case scNop:
				break;

			case scStop:
				return 0;

			case scComp:
				printf("WARNING: Unimplemented scComp opcode\n");
				return scCompareErr;

			default:
				printf("FATAL: Unrecognized TIB opcode %d\n", cmd);
				return scBadParmsErr;
		}
	}
}


/*
 *  Reset SCSI bus
 */

int16 SCSIReset(void)
{
	D(bug("SCSIReset\n"));

	phase = PH_FREE;
	fake_status = 0x0000;	// Bus free
	sg_index = 0;
	target_id = 8;
	return 0;
}


/*
 *  Arbitrate bus
 */

int16 SCSIGet(void)
{
	D(bug("SCSIGet\n"));
	if (phase != PH_FREE)
		return scMgrBusyErr;

	phase = PH_ARBITRATED;
	fake_status = 0x0040;	// Bus busy
	reading = false;
	sg_index = 0;			// Flush S/G table
	sg_total_length = 0;
	return 0;
}


/*
 *  Select SCSI device
 */

int16 SCSISelect(int id)
{
	D(bug("SCSISelect %d\n", id));
	if (phase != PH_ARBITRATED)
		return scSequenceErr;

	// ID valid?
	if (id < 0 || id > 7)
		return scBadParmsErr;

	// Target present?
	target_id = id;
	if (!scsi_is_target_present(target_id)) {
		phase = PH_FREE;
		fake_status = 0x0000;	// Bus free
		return scCommErr;
	}

	phase = PH_SELECTED;
	fake_status = 0x006a;		// Target selected, command phase
	return 0;
}


/*
 *  Send SCSI command
 */

int16 SCSICmd(int cmd_length, uint8 *cmd)
{
#if DEBUG
	switch (cmd_length) {
		case 6:
			D(bug("SCSICmd len 6, cmd %02x %02x %02x %02x %02x %02x\n", cmd[0], cmd[1], cmd[2], cmd[3], cmd[4], cmd[5]));
			break;
		case 10:
			D(bug("SCSICmd len 10, cmd %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n", cmd[0], cmd[1], cmd[2], cmd[3], cmd[4], cmd[5], cmd[6], cmd[7], cmd[8], cmd[9]));
			break;
		case 12:
			D(bug("SCSICmd len 12, cmd %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n", cmd[0], cmd[1], cmd[2], cmd[3], cmd[4], cmd[5], cmd[6], cmd[7], cmd[8], cmd[9], cmd[10], cmd[11]));
			break;
		default:
			D(bug("SCSICmd bogus length %d\n", cmd_length));
			break;
	}
#endif

	if (phase != PH_SELECTED)
		return scPhaseErr;

	// Commdn length valid?
	if (cmd_length != 6 && cmd_length != 10 && cmd_length != 12)
		return scBadParmsErr;

	// Set command, extract LUN
	scsi_set_cmd(cmd_length, cmd);

	// Extract LUN, set target
	if (!scsi_set_target(target_id, (cmd[1] >> 5) & 7)) {
		phase = PH_FREE;
		fake_status = 0x0000;	// Bus free
		return scCommErr;
	}

	phase = PH_TRANSFER;
	fake_status = 0x006e;		// Target selected, data phase
	return 0;
}


// A failed TIB leaves PH_TRANSFER active. A retry or SCSIComplete must
// never submit a partially validated list, even after merging adjacent spans.
static int16 prepare_transfer(uint32 tib, bool read_from_device)
{
	// scsi_send_cmd takes one direction for the whole list. Never reverse
	// permissions on spans already checked for the opposite access.
	int16 result = scBadParmsErr;
	if (sg_index == 0 || reading == read_from_device) {
		reading = read_from_device;
		result = exec_tib(tib);
	}
	if (result != 0) {
		sg_index = 0;
		sg_total_length = 0;
	}
	return result;
}


/*
 *  Read data
 */

int16 SCSIRead(uint32 tib)
{
	D(bug("SCSIRead TIB %08lx\n", tib));
	if (phase != PH_TRANSFER)
		return scPhaseErr;

	// Execute TIB, fill S/G table
	return prepare_transfer(tib, true);
}


/*
 *  Write data
 */

int16 SCSIWrite(uint32 tib)
{
	D(bug("SCSIWrite TIB %08lx\n", tib));
	if (phase != PH_TRANSFER)
		return scPhaseErr;

	// Execute TIB, fill S/G table
	return prepare_transfer(tib, false);
}


/*
 *  Wait for command completion (we're actually doing everything in here...)
 */

int16 SCSIComplete(uint32 timeout, uint32 message, uint32 stat)
{
	D(bug("SCSIComplete wait %d, msg %08lx, stat %08lx\n", timeout, message, stat));
	if (!hle_guest_fields_ok_access(NS_HLE_SITE(SCSI_TIB), message, 2, VMGB_ACCESS_WRITE) ||
	    !hle_guest_fields_ok_access(NS_HLE_SITE(SCSI_TIB), stat, 2, VMGB_ACCESS_WRITE))
		return scBadParmsErr;
	WriteMacInt16(message, 0);
	if (phase != PH_TRANSFER)
		return scPhaseErr;

	// Send command, process S/G table
	uint16 scsi_stat = 0;
	bool success = scsi_send_cmd(sg_total_length, reading, sg_index, sg_ptr, sg_len, &scsi_stat, timeout);
	WriteMacInt16(stat, scsi_stat);

	// Complete command
	phase = PH_FREE;
	fake_status = 0x0000;	// Bus free
	return success ? 0 : scCommErr;
}


/*
 *  Get bus status
 */

uint16 SCSIStat(void)
{
	D(bug("SCSIStat returns %04x\n", fake_status));
	return fake_status;
}


/*
 *  SCSI Manager busy?
 */

int16 SCSIMgrBusy(void)
{
//	D(bug("SCSIMgrBusy\n"));
	return phase != PH_FREE;
}
