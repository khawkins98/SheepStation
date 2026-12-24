/*
 *  serial.h - Serial device driver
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

#ifndef SERIAL_H
#define SERIAL_H

#include <atomic>

/*
 *  port:
 *    0 - .AIn
 *    1 - .AOut
 *    2 - .BIn
 *    3 - .BOut
 */

#ifdef POWERPC_ROM
extern int16 SerialOpen(uint32 pb, uint32 dce);
extern int16 SerialPrimeIn(uint32 pb, uint32 dce);
extern int16 SerialPrimeOut(uint32 pb, uint32 dce);
extern int16 SerialControl(uint32 pb, uint32 dce);
extern int16 SerialStatus(uint32 pb, uint32 dce);
extern int16 SerialClose(uint32 pb, uint32 dce);
extern int16 SerialNothing(uint32 pb, uint32 dce);
#else
extern int16 SerialOpen(uint32 pb, uint32 dce, int port);
extern int16 SerialPrime(uint32 pb, uint32 dce, int port);
extern int16 SerialControl(uint32 pb, uint32 dce, int port);
extern int16 SerialStatus(uint32 pb, uint32 dce, int port);
extern int16 SerialClose(uint32 pb, uint32 dce, int port);
#endif

extern void SerialInterrupt(void);

// System specific and internal functions/data
extern void SerialInit(void);
extern void SerialExit(void);

// Serial driver Deferred Task structure (20-byte Mac OS DeferredTask header
// followed by a 14-byte 68k completion stub and 4-byte aligned parameter fields).
enum {
	serdtCode = 20,		// DT code is stored here (14 bytes: 20..33)
	serdtResult = 36,	// Completion OSErr (4 bytes)
	serdtDCE = 40,		// DCE pointer (4 bytes)
	serdtActive = 44,	// 1 while queued or before stub reads result/DCE, 0 once loaded (2 bytes)
	SIZEOF_serdt = 48
};

// Variables for one (In/Out combined) serial port
// To implement a serial driver, you create a subclass of SERDPort
class SERDPort {
public:
	SERDPort()
		: is_open(false), cum_errors(0),
		  read_pending(false), read_done(false), input_dt(0), read_dce(0), read_result(0),
		  write_pending(false), write_done(false), output_dt(0), write_dce(0), write_result(0)
#ifdef POWERPC_ROM
		  , dt_store(0)
#endif
	{
	}

	virtual ~SERDPort() {}

	virtual int16 open(uint16 config) = 0;
	virtual int16 prime_in(uint32 pb, uint32 dce) = 0;
	virtual int16 prime_out(uint32 pb, uint32 dce) = 0;
	virtual int16 control(uint32 pb, uint32 dce, uint16 code) = 0;
	virtual int16 status(uint32 pb, uint32 dce, uint16 code) = 0;
	virtual int16 close(void) = 0;

	// Atomically claim a completed host I/O result for SerialInterrupt().
	// Subclasses with background workers override these under their completion lock.
	virtual bool take_completed_read(int16 &result, uint32 &dce)
	{
		if (read_pending && read_done) {
			result = read_result;
			dce = read_dce;
			read_pending = false;
			read_done = false;
			return true;
		}
		return false;
	}

	virtual bool take_completed_write(int16 &result, uint32 &dce)
	{
		if (write_pending && write_done) {
			result = write_result;
			dce = write_dce;
			write_pending = false;
			write_done = false;
			return true;
		}
		return false;
	}

	std::atomic<bool> is_open;			// Port has been opened
	uint8 cum_errors;					// Cumulative errors

	std::atomic<bool> read_pending;		// Read operation pending
	std::atomic<bool> read_done;		// Read operation complete
	uint32 input_dt;					// Mac address of Deferred Task for reading
	uint32 read_dce;					// DCE for pending/completed read
	int16 read_result;					// OSErr for completed read

	std::atomic<bool> write_pending;	// Write operation pending
	std::atomic<bool> write_done;		// Write operation complete
	uint32 output_dt;					// Mac address of Deferred Task for writing
	uint32 write_dce;					// DCE for pending/completed write
	int16 write_result;					// OSErr for completed write

#ifdef POWERPC_ROM
	uint32 dt_store;
#endif
};

extern SERDPort *the_serd_port[2];

#endif
