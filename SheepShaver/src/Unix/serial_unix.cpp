/*
 *  serial_unix.cpp - Serial device driver, Unix specific stuff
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

#include "sysdeps.h"

#include <sys/ioctl.h>

#ifdef HAVE_SYS_FILIO_H
#include <sys/filio.h>
#endif

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <termios.h>
#include <errno.h>

#ifdef __linux__
#include <linux/lp.h>
#include <linux/major.h>
#include <linux/kdev_t.h>
#endif

#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "prefs.h"
#include "serial.h"
#include "serial_defs.h"
#include "hle_guest_guard.h"

extern "C" {
#include "sshpty.h"
}


#define DEBUG 0
#include "debug.h"

#define MONITOR 0


// IRIX missing or unsupported defines
#ifdef sgi
#ifndef CRTSCTS
#define CRTSCTS CNEW_RTSCTS
#endif
#ifndef B230400
#define B230400 B115200
#endif
#endif


// Missing functions
#ifndef HAVE_CFMAKERAW
static int cfmakeraw(struct termios *termios_p)
{
	termios_p->c_iflag &= ~(IGNBRK|BRKINT|PARMRK|ISTRIP|INLCR|IGNCR|ICRNL|IXON);
	termios_p->c_oflag &= ~OPOST;
	termios_p->c_lflag &= ~(ECHO|ECHONL|ICANON|ISIG|IEXTEN);
	termios_p->c_cflag &= ~(CSIZE|PARENB);
	termios_p->c_cflag |= CS8;
	return 0;
}
#endif


// Driver private variables
class XSERDPort : public SERDPort {
public:
	XSERDPort(const char *dev)
		: read_killed(false), write_killed(false), quitting(false),
		  input_thread_cancel(false), output_thread_cancel(false),
		  read_state(REQ_IDLE), write_state(REQ_IDLE),
		  read_worker_busy(false), write_worker_busy(false),
		  read_worker_exited(false), write_worker_exited(false)
	{
		device_name = dev;
		protocol = serial;
		fd = -1;
		pid = 0;
		input_cancel_pipe[0] = input_cancel_pipe[1] = -1;
		output_cancel_pipe[0] = output_cancel_pipe[1] = -1;
		input_thread_active = output_thread_active = false;
		input_pb = output_pb = 0;
		input_buf = NULL;
		input_len = 0;
		output_buf = NULL;
		output_len = 0;

		Set_pthread_attr(&thread_attr, 2);
	}

	virtual ~XSERDPort()
	{
		/* Set quitting, wake any worker blocked in poll() via cancel pipes,
		 * and wake each active worker cooperatively before joining, matching
		 * open()'s error unwind and close(): without quitting, an aborted
		 * semaphore_wait can fall through to a stale command; without
		 * sem_post, workers hang in join. */
		quitting = true;
		signal_all_cancel_pipes();
		if (input_thread_active) {
			input_thread_cancel = true;
			sem_post(&input_signal);
			pthread_join(input_thread, NULL);
			sem_destroy(&input_signal);
			input_thread_active = false;
		}
		if (output_thread_active) {
			output_thread_cancel = true;
			sem_post(&output_signal);
			pthread_join(output_thread, NULL);
			sem_destroy(&output_signal);
			output_thread_active = false;
		}
		close_cancel_pipes();
	}

	virtual int16 open(uint16 config);
	virtual int16 prime_in(uint32 pb, uint32 dce);
	virtual int16 prime_out(uint32 pb, uint32 dce);
	virtual int16 control(uint32 pb, uint32 dce, uint16 code);
	virtual int16 status(uint32 pb, uint32 dce, uint16 code);
	virtual int16 close(void);
	virtual bool take_completed_read(int16 &result, uint32 &dce);
	virtual bool take_completed_write(int16 &result, uint32 &dce);

private:
	enum ReqState {
		REQ_IDLE = 0,
		REQ_ACTIVE = 1,
		REQ_DONE = 2
	};

	static bool open_pipe_pair(int fds[2]);
	static void close_pipe_pair(int fds[2]);
	static void signal_pipe(int fds[2]);
	static void drain_pipe(int fds[2]);

	bool open_pty(void);
	void reap_pty_child(void);
	bool open_cancel_pipes(void);
	void close_cancel_pipes(void);
	void signal_cancel_pipe(bool is_out);
	void drain_cancel_pipe(bool is_out);
	void signal_all_cancel_pipes(void);
	void configure_fd_nonblock(void);
	int wait_fd_ready(short events, bool is_out);
	bool configure(uint16 config);
	void set_handshake(uint32 s, bool with_dtr);
	static void *input_func(void *arg);
	static void *output_func(void *arg);

	const char *device_name;			// Device name
	enum {serial, parallel, pty, midi}
		protocol;						// Type of device
	int fd;								// FD of device
	pid_t pid;							// PID of child process

	std::atomic<bool> read_killed;		// Flag: KillIO called on input driver (.AIn/.BIn)
	std::atomic<bool> write_killed;		// Flag: KillIO called on output driver (.AOut/.BOut)
	std::atomic<bool> quitting;			// Flag: Quit threads

	pthread_attr_t thread_attr;			// Input/output thread attributes

	bool input_thread_active;			// Flag: Input thread installed
	std::atomic<bool> input_thread_cancel;	// Flag: Cancel input thread
	pthread_t input_thread;				// Data input thread
	sem_t input_signal;					// Signal for input thread: execute command
	uint32 input_pb;					// Command parameter for input thread
	uint8 *input_buf;					// Resolved host pointer frozen on CPU thread
	uint32 input_len;					// Byte length frozen on CPU thread

	bool output_thread_active;			// Flag: Output thread installed
	std::atomic<bool> output_thread_cancel;	// Flag: Cancel output thread
	pthread_t output_thread;			// Data output thread
	sem_t output_signal;				// Signal for output thread: execute command
	uint32 output_pb;					// Command parameter for output thread
	const uint8 *output_buf;			// Resolved host pointer frozen on CPU thread
	uint32 output_len;					// Byte length frozen on CPU thread

	std::mutex io_mutex;				// Protects request state transitions and worker completion/abort
	std::condition_variable io_cv;		// Signalled when a worker finishes or aborts a command
	ReqState read_state;
	ReqState write_state;
	bool read_worker_busy;
	bool write_worker_busy;
	bool read_worker_exited;
	bool write_worker_exited;
	int input_cancel_pipe[2];			// Non-blocking self-pipe waking input_func poll()
	int output_cancel_pipe[2];			// Non-blocking self-pipe waking output_func poll()

	struct termios mode;				// Terminal configuration
};


/*
 *  Initialization
 */

void SerialInit(void)
{
	// Read serial preferences and create structs for both ports
	the_serd_port[0] = new XSERDPort(PrefsFindString("seriala"));
	the_serd_port[1] = new XSERDPort(PrefsFindString("serialb"));
}


/*
 *  Deinitialization
 */

void SerialExit(void)
{
	delete (XSERDPort *)the_serd_port[0];
	delete (XSERDPort *)the_serd_port[1];
}


/*
 *  Open serial port
 */

int16 XSERDPort::open(uint16 config)
{
	// Don't open NULL name devices
	if (device_name == NULL)
		return openErr;

	// Init variables
	read_killed = false;
	write_killed = false;
	quitting = false;
	read_state = REQ_IDLE;
	write_state = REQ_IDLE;
	read_worker_busy = false;
	write_worker_busy = false;
	read_worker_exited = false;
	write_worker_exited = false;
	// Which semaphores open_error must destroy: only those sem_init created.
	// A failed second sem_init used to leak the first (a Mach port per open).
	bool input_signal_ready = false, output_signal_ready = false;

	// Open port, according to the syntax of the path
	if (device_name[0] == '|') {
		// Open a process via ptys
		if (!open_pty())
			goto open_error;
	}
	else if (!strcmp(device_name, "midi")) {
		// MIDI:  not yet implemented
		return openErr;
	}
	else {
		// Device special file
		fd = ::open(device_name, O_RDWR);
		if (fd < 0)
			goto open_error;

#if defined(__linux__)
		// Parallel port?
		struct stat st;
		if (fstat(fd, &st) == 0)
			if (S_ISCHR(st.st_mode))
				protocol = ((MAJOR(st.st_rdev) == LP_MAJOR) ? parallel : serial);
#elif defined(__FreeBSD__) || defined(__NetBSD__)
		// Parallel port?
		struct stat st;
		if (fstat(fd, &st) == 0)
			if (S_ISCHR(st.st_mode))
				protocol = (((st.st_rdev >> 16) == 16) ? parallel : serial);
#endif
	}

	// Configure port for raw mode
	if (protocol == serial || protocol == pty) {
		if (tcgetattr(fd, &mode) < 0)
			goto open_error;
		cfmakeraw(&mode);
		mode.c_cflag |= HUPCL;
		mode.c_cc[VMIN] = 1;
		mode.c_cc[VTIME] = 0;
		tcsetattr(fd, TCSAFLUSH, &mode);
	}
	configure(config);
	configure_fd_nonblock();

	// Start input/output threads
	input_thread_cancel = false;
	output_thread_cancel = false;
	/* On macOS sem_init is the Mach shim in semaphore.h and returns a positive
	 * kern_return_t on failure, so `< 0` never saw it and the workers started
	 * on a semaphore that was never created. Any nonzero result is failure. */
	if (sem_init(&input_signal, 0, 0) != 0)
		goto open_error;
	input_signal_ready = true;
	if (sem_init(&output_signal, 0, 0) != 0)
		goto open_error;
	output_signal_ready = true;
	if (!open_cancel_pipes())
		goto open_error;
	input_thread_active = (pthread_create(&input_thread, &thread_attr, input_func, this) == 0);
	output_thread_active = (pthread_create(&output_thread, &thread_attr, output_func, this) == 0);
	if (!input_thread_active || !output_thread_active)
		goto open_error;
	return noErr;

open_error:
	/* Stop any started worker cooperatively the way close() does: set quitting
	 * and wake both cancel pipes and semaphores before joining. */
	quitting = true;
	signal_all_cancel_pipes();
	if (input_thread_active) {
		input_thread_cancel = true;
		sem_post(&input_signal);
		pthread_join(input_thread, NULL);
		input_thread_active = false;
	}
	if (output_thread_active) {
		output_thread_cancel = true;
		sem_post(&output_signal);
		pthread_join(output_thread, NULL);
		output_thread_active = false;
	}
	close_cancel_pipes();
	if (input_signal_ready)
		sem_destroy(&input_signal);
	if (output_signal_ready)
		sem_destroy(&output_signal);
	if (fd >= 0) {
		::close(fd);
		fd = -1;
	}
	/* Close the master first so a pty child sees HUP/EOF, then reap it
	 * without hanging indefinitely if it ignores HUP (SerialOpen will not
	 * set is_open on failure, so close() will never run for this open). */
	reap_pty_child();
	return openErr;
}


/*
 *  Resolve and validate a guest serial I/O buffer on the CPU thread before
 *  handing a host pointer to the background worker thread.
 */

static bool serial_guest_ram_span_ok(uint32 addr, uint32 len)
{
	if (len == 0)
		return true;
	if ((uint64_t)addr + (uint64_t)len > UINT64_C(0x100000000))
		return false;
#ifdef SHEEPSHAVER
	return (uint64_t)addr >= (uint64_t)RAMBase &&
	       (uint64_t)addr + (uint64_t)len <= (uint64_t)RAMBase + (uint64_t)RAMSize;
#else
	return (uint64_t)addr + (uint64_t)len <= (uint64_t)RAMSize;
#endif
}

static uint8 *serial_resolve_guest_buf(uint32 addr, uint32 len, int access)
{
	if (len == 0)
		return NULL;
	if ((uint64_t)addr + (uint64_t)len > UINT64_C(0x100000000))
		return NULL;
#ifdef SHEEPSHAVER
	if (ns_m18_hle_guest_buffer_xlate_on())
		return hle_guest_span_access(NS_HLE_SITE(SERIAL_BUF), addr, len, access);
#else
	(void)access;
#endif
	if (!serial_guest_ram_span_ok(addr, len))
		return NULL;
	return (uint8 *)Mac2HostAddr(addr);
}


/*
 *  Read data from port
 */

int16 XSERDPort::prime_in(uint32 pb, uint32 dce)
{
	// Resolve and freeze ioBuffer/ioReqCount on the CPU thread so input_func
	// never dereferences a guest address or raw Mac2HostAddr off-thread.
	const uint32 buf_addr = ReadMacInt32(pb + ioBuffer);
	const uint32 length = ReadMacInt32(pb + ioReqCount);
	uint8 *buf = NULL;
	if (length > 0) {
		buf = serial_resolve_guest_buf(buf_addr, length, VMGB_ACCESS_WRITE);
		if (buf == NULL) {
			WriteMacInt32(pb + ioActCount, 0);
			return readErr;
		}
	}

	// Send input command to input_thread. Do not write input_dt here;
	// SerialInterrupt populates and enqueues input_dt on the guest CPU thread.
	{
		std::lock_guard<std::mutex> lock(io_mutex);
		read_done = false;
		read_pending = true;
		read_state = REQ_ACTIVE;
		input_pb = pb;
		input_buf = buf;
		input_len = length;
		read_dce = dce;
		read_result = noErr;
	}
	sem_post(&input_signal);
	return 1;	// Command in progress
}


/*
 *  Write data to port
 */

int16 XSERDPort::prime_out(uint32 pb, uint32 dce)
{
	// Resolve and freeze ioBuffer/ioReqCount on the CPU thread so output_func
	// never dereferences a guest address or raw Mac2HostAddr off-thread.
	const uint32 buf_addr = ReadMacInt32(pb + ioBuffer);
	const uint32 length = ReadMacInt32(pb + ioReqCount);
	const uint8 *buf = NULL;
	if (length > 0) {
		buf = serial_resolve_guest_buf(buf_addr, length, VMGB_ACCESS_READ);
		if (buf == NULL) {
			WriteMacInt32(pb + ioActCount, 0);
			return writErr;
		}
	}

	// Send output command to output_thread. Do not write output_dt here;
	// SerialInterrupt populates and enqueues output_dt on the guest CPU thread.
	{
		std::lock_guard<std::mutex> lock(io_mutex);
		write_done = false;
		write_pending = true;
		write_state = REQ_ACTIVE;
		output_pb = pb;
		output_buf = buf;
		output_len = length;
		write_dce = dce;
		write_result = noErr;
	}
	sem_post(&output_signal);
	return 1;	// Command in progress
}


/*
 *  Claim completed host I/O results for SerialInterrupt()
 */

bool XSERDPort::take_completed_read(int16 &result, uint32 &dce)
{
	std::lock_guard<std::mutex> lock(io_mutex);
	if (read_state != REQ_DONE)
		return false;
	result = read_result;
	dce = read_dce;
	read_state = REQ_IDLE;
	read_pending = false;
	read_done = false;
	return true;
}

bool XSERDPort::take_completed_write(int16 &result, uint32 &dce)
{
	std::lock_guard<std::mutex> lock(io_mutex);
	if (write_state != REQ_DONE)
		return false;
	result = write_result;
	dce = write_dce;
	write_state = REQ_IDLE;
	write_pending = false;
	write_done = false;
	return true;
}


/*
 *	Control calls
 */

int16 XSERDPort::control(uint32 pb, uint32 dce, uint16 code)
{
	switch (code) {
		case 1: {		// KillIO
			bool is_out = ((-(int16)ReadMacInt16(dce + dCtlRefNum) - 6) & 1) != 0;
			std::unique_lock<std::mutex> lock(io_mutex);
			if (is_out) {
				write_killed = true;
				signal_cancel_pipe(true);

				// Wait only until the output worker has finished or aborted its
				// current host I/O; leave any concurrent input request intact.
				io_cv.wait(lock, [this]() {
					return !write_worker_busy
						&& (write_state != REQ_ACTIVE || !output_thread_active || write_worker_exited);
				});

				// Claim any already-completed (REQ_DONE) or workerless output
				// request so KillIO never deadlocks or leaves a stale completion.
				if (write_state != REQ_IDLE) {
					WriteMacInt16(output_pb + ioResult, uint16(abortErr));
					WriteMacInt32(output_pb + ioActCount, 0);
					write_state = REQ_IDLE;
					write_pending = false;
					write_done = false;
				}

				// Flush output buffers only after the output worker is quiescent.
				if (protocol == serial && fd >= 0)
					tcflush(fd, TCOFLUSH);

				drain_cancel_pipe(true);
				write_killed = false;
			} else {
				read_killed = true;
				signal_cancel_pipe(false);

				// Wait only until the input worker has finished or aborted its
				// current host I/O; leave any concurrent output request intact.
				io_cv.wait(lock, [this]() {
					return !read_worker_busy
						&& (read_state != REQ_ACTIVE || !input_thread_active || read_worker_exited);
				});

				// Claim any already-completed (REQ_DONE) or workerless input
				// request so KillIO never deadlocks or leaves a stale completion.
				if (read_state != REQ_IDLE) {
					WriteMacInt16(input_pb + ioResult, uint16(abortErr));
					WriteMacInt32(input_pb + ioActCount, 0);
					read_state = REQ_IDLE;
					read_pending = false;
					read_done = false;
				}

				// Flush input buffers only after the input worker is quiescent.
				if (protocol == serial && fd >= 0)
					tcflush(fd, TCIFLUSH);

				drain_cancel_pipe(false);
				read_killed = false;
			}
			return noErr;
		}

		case kSERDConfiguration:
			if (configure(ReadMacInt16(pb + csParam)))
				return noErr;
			else
				return paramErr;

		case kSERDInputBuffer:
			return noErr;	// Not supported under Unix

		case kSERDSerHShake:
			set_handshake(pb + csParam, false);
			return noErr;

		case kSERDSetBreak:
			if (protocol == serial)
				tcsendbreak(fd, 0);
			return noErr;

		case kSERDClearBreak:
			return noErr;

		case kSERDBaudRate: {
			if (protocol != serial)
				return noErr;
			uint16 rate = ReadMacInt16(pb + csParam);
			speed_t baud_rate;
			if (rate <= 50) {
				rate = 50; baud_rate = B50;
			} else if (rate <= 75) {
				rate = 75; baud_rate = B75;
			} else if (rate <= 110) {
				rate = 110; baud_rate = B110;
			} else if (rate <= 134) {
				rate = 134; baud_rate = B134;
			} else if (rate <= 150) {
				rate = 150; baud_rate = B150;
			} else if (rate <= 200) {
				rate = 200; baud_rate = B200;
			} else if (rate <= 300) {
				rate = 300; baud_rate = B300;
			} else if (rate <= 600) {
				rate = 600; baud_rate = B600;
			} else if (rate <= 1200) {
				rate = 1200; baud_rate = B1200;
			} else if (rate <= 1800) {
				rate = 1800; baud_rate = B1800;
			} else if (rate <= 2400) {
				rate = 2400; baud_rate = B2400;
			} else if (rate <= 4800) {
				rate = 4800; baud_rate = B4800;
			} else if (rate <= 9600) {
				rate = 9600; baud_rate = B9600;
			} else if (rate <= 19200) {
				rate = 19200; baud_rate = B19200;
			} else if (rate <= 38400) {
				rate = 38400; baud_rate = B38400;
			} else if (rate <= 57600) {
				rate = 57600; baud_rate = B57600;
			} else {
				// Just for safety in case someone wants a rate between 57600 and 65535
				rate = 57600; baud_rate = B57600;
			}
			WriteMacInt16(pb + csParam, rate);
			cfsetispeed(&mode, baud_rate);
			cfsetospeed(&mode, baud_rate);
			tcsetattr(fd, TCSANOW, &mode);
			return noErr;
		}

		case kSERDHandshake:
		case kSERDHandshakeRS232:
			set_handshake(pb + csParam, true);
			return noErr;

		case kSERDMiscOptions:
			if (protocol != serial)
				return noErr;
			if (ReadMacInt8(pb + csParam) & kOptionPreserveDTR)
				mode.c_cflag &= ~HUPCL;
			else
				mode.c_cflag |= HUPCL;
			tcsetattr(fd, TCSANOW, &mode);
			return noErr;

		case kSERDAssertDTR: {
			if (protocol != serial)
				return noErr;
			unsigned int status = TIOCM_DTR;
			ioctl(fd, TIOCMBIS, &status);
			return noErr;
		}

		case kSERDNegateDTR: {
			if (protocol != serial)
				return noErr;
			unsigned int status = TIOCM_DTR;
			ioctl(fd, TIOCMBIC, &status);
			return noErr;
		}

		case kSERDSetPEChar:
		case kSERDSetPEAltChar:
			return noErr;	// Not supported under Unix

		case kSERDResetChannel:
			if (protocol == serial)
				tcflush(fd, TCIOFLUSH);
			return noErr;

		case kSERDAssertRTS: {
			if (protocol != serial)
				return noErr;
			unsigned int status = TIOCM_RTS;
			ioctl(fd, TIOCMBIS, &status);
			return noErr;
		}

		case kSERDNegateRTS: {
			if (protocol != serial)
				return noErr;
			unsigned int status = TIOCM_RTS;
			ioctl(fd, TIOCMBIC, &status);
			return noErr;
		}

		case kSERD115KBaud:
			if (protocol != serial)
				return noErr;
			cfsetispeed(&mode, B115200);
			cfsetospeed(&mode, B115200);
			tcsetattr(fd, TCSANOW, &mode);
			return noErr;

		case kSERD230KBaud:
		case kSERDSetHighSpeed:
			if (protocol != serial)
				return noErr;
			cfsetispeed(&mode, B230400);
			cfsetospeed(&mode, B230400);
			tcsetattr(fd, TCSANOW, &mode);
			return noErr;

		default:
			printf("WARNING: SerialControl(): unimplemented control code %d\n", code);
			return controlErr;
	}
}


/*
 *	Status calls
 */

int16 XSERDPort::status(uint32 pb, uint32 dce, uint16 code)
{
	switch (code) {
		case kSERDInputCount: {
			int num = 0;
			if (ioctl(fd, FIONREAD, &num) < 0)
				num = 0;
			WriteMacInt32(pb + csParam, num);
			return noErr;
		}

		case kSERDStatus: {
			uint32 p = pb + csParam;
			WriteMacInt8(p + staCumErrs, cum_errors);
			cum_errors = 0;
			WriteMacInt8(p + staXOffSent, 0);
			WriteMacInt8(p + staXOffHold, 0);
			WriteMacInt8(p + staRdPend, read_pending);
			WriteMacInt8(p + staWrPend, write_pending);
			if (protocol != serial) {
				WriteMacInt8(p + staCtsHold, 0);
				WriteMacInt8(p + staDsrHold, 0);
				WriteMacInt8(p + staModemStatus, dsrEvent | dcdEvent | ctsEvent);
			} else {
				unsigned int status = 0;
				if (ioctl(fd, TIOCMGET, &status) < 0)
					status = 0;
				WriteMacInt8(p + staCtsHold, status & TIOCM_CTS ? 0 : 1);
				WriteMacInt8(p + staDsrHold, status & TIOCM_DTR ? 0 : 1);
				WriteMacInt8(p + staModemStatus,
					(status & TIOCM_DSR ? dsrEvent : 0)
					| (status & TIOCM_RI ? riEvent : 0)
					| (status & TIOCM_CD ? dcdEvent : 0)
					| (status & TIOCM_CTS ? ctsEvent : 0));
			}
			return noErr;
		}

		default:
			printf("WARNING: SerialStatus(): unimplemented status code %d\n", code);
			return statusErr;
	}
}


/*
 *	Close serial port
 */

int16 XSERDPort::close()
{
	// Kill threads cooperatively (wake any worker blocked in poll() via cancel
	// pipes as well as waking command semaphores before joining).
	quitting = true;
	signal_all_cancel_pipes();
	if (input_thread_active) {
		input_thread_cancel = true;
		sem_post(&input_signal);
		pthread_join(input_thread, NULL);
		input_thread_active = false;
		sem_destroy(&input_signal);
	}
	if (output_thread_active) {
		output_thread_cancel = true;
		sem_post(&output_signal);
		pthread_join(output_thread, NULL);
		output_thread_active = false;
		sem_destroy(&output_signal);
	}

	close_cancel_pipes();

	{
		std::lock_guard<std::mutex> lock(io_mutex);
		read_state = REQ_IDLE;
		write_state = REQ_IDLE;
		read_worker_busy = false;
		write_worker_busy = false;
		read_worker_exited = false;
		write_worker_exited = false;
		read_pending = read_done = false;
		write_pending = write_done = false;
		read_killed = false;
		write_killed = false;
		input_buf = NULL;
		input_len = 0;
		output_buf = NULL;
		output_len = 0;
	}

	// Close port (fd 0 is a valid descriptor; reset to -1 so repeated
	// close cannot close a reused descriptor).
	if (fd >= 0) {
		::close(fd);
		fd = -1;
	}

	// Wait for the subprocess to exit (retry if interrupted by a signal)
	if (pid > 0) {
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
			;
	}
	pid = 0;

	return noErr;
}


/*
 *  Self-pipe helpers to wake workers blocked in poll() on KillIO / close / destroy
 */

bool XSERDPort::open_pipe_pair(int fds[2])
{
	if (pipe(fds) != 0) {
		fds[0] = fds[1] = -1;
		return false;
	}
	for (int i = 0; i < 2; i++) {
		int flags = fcntl(fds[i], F_GETFL, 0);
		if (flags >= 0)
			fcntl(fds[i], F_SETFL, flags | O_NONBLOCK);
		int fd_flags = fcntl(fds[i], F_GETFD, 0);
		if (fd_flags >= 0)
			fcntl(fds[i], F_SETFD, fd_flags | FD_CLOEXEC);
	}
	return true;
}

void XSERDPort::close_pipe_pair(int fds[2])
{
	for (int i = 0; i < 2; i++) {
		if (fds[i] >= 0) {
			::close(fds[i]);
			fds[i] = -1;
		}
	}
}

void XSERDPort::signal_pipe(int fds[2])
{
	if (fds[1] >= 0) {
		uint8 b = 1;
		ssize_t r;
		do {
			r = ::write(fds[1], &b, 1);
		} while (r < 0 && errno == EINTR);
	}
}

void XSERDPort::drain_pipe(int fds[2])
{
	if (fds[0] >= 0) {
		uint8 buf[64];
		for (;;) {
			ssize_t r = ::read(fds[0], buf, sizeof(buf));
			if (r > 0)
				continue;
			if (r < 0 && errno == EINTR)
				continue;
			break;
		}
	}
}

bool XSERDPort::open_cancel_pipes(void)
{
	if (!open_pipe_pair(input_cancel_pipe))
		return false;
	if (!open_pipe_pair(output_cancel_pipe)) {
		close_pipe_pair(input_cancel_pipe);
		return false;
	}
	return true;
}

void XSERDPort::close_cancel_pipes(void)
{
	close_pipe_pair(input_cancel_pipe);
	close_pipe_pair(output_cancel_pipe);
}

void XSERDPort::signal_cancel_pipe(bool is_out)
{
	signal_pipe(is_out ? output_cancel_pipe : input_cancel_pipe);
}

void XSERDPort::drain_cancel_pipe(bool is_out)
{
	drain_pipe(is_out ? output_cancel_pipe : input_cancel_pipe);
}

void XSERDPort::signal_all_cancel_pipes(void)
{
	signal_pipe(input_cancel_pipe);
	signal_pipe(output_cancel_pipe);
}

void XSERDPort::configure_fd_nonblock(void)
{
	if (fd >= 0) {
		int flags = fcntl(fd, F_GETFL, 0);
		if (flags >= 0)
			fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	}
}

int XSERDPort::wait_fd_ready(short events, bool is_out)
{
	int cancel_fd = is_out ? output_cancel_pipe[0] : input_cancel_pipe[0];
	const std::atomic<bool> &killed = is_out ? write_killed : read_killed;
	if (cancel_fd < 0)
		return (killed || quitting) ? 0 : 1;

	struct pollfd pfds[2];
	pfds[0].fd = fd;
	pfds[0].events = events;
	pfds[1].fd = cancel_fd;
	pfds[1].events = POLLIN;

	for (;;) {
		if (killed || quitting)
			return 0;
		pfds[0].revents = 0;
		pfds[1].revents = 0;
		int r = poll(pfds, 2, -1);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (killed || quitting || (pfds[1].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)))
			return 0;
		if (pfds[0].revents & (events | POLLERR | POLLHUP | POLLNVAL))
			return 1;
	}
}


/*
 * Reap a forked pty child after a failed open without hanging indefinitely.
 * Closing the master delivers HUP/EOF first; if the child ignores HUP (or
 * SIGTERM), poll briefly and escalate to SIGTERM then SIGKILL before the
 * final blocking waitpid so no zombie or stale pid remains.
 */

void XSERDPort::reap_pty_child(void)
{
	if (pid <= 0)
		return;

	bool reaped = false;
	for (int attempt = 0; attempt < 20; attempt++) {
		pid_t r = waitpid(pid, NULL, WNOHANG);
		if (r == pid || (r < 0 && errno != EINTR)) {
			reaped = true;
			break;
		}
		usleep(5000);
	}
	if (!reaped) {
		kill(pid, SIGTERM);
		for (int attempt = 0; attempt < 10; attempt++) {
			pid_t r = waitpid(pid, NULL, WNOHANG);
			if (r == pid || (r < 0 && errno != EINTR)) {
				reaped = true;
				break;
			}
			usleep(5000);
		}
	}
	if (!reaped) {
		kill(pid, SIGKILL);
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
			;
	}
	pid = 0;
}


/*
 * Open a process via ptys
 */

bool XSERDPort::open_pty(void)
{
	// Talk to a process via a pty
	char slave[128];
	int slavefd;

	protocol = pty;
	if (!pty_allocate(&fd, &slavefd, slave, sizeof(slave)))
		return false;
		
	fflush(stdout);
	fflush(stderr);
	switch (pid = fork()) {
	case -1:				// error
		/* open_error owns the master; release the slave here because it is
		 * otherwise lost, and don't leave -1 looking like a child PID. */
		::close(slavefd);
		pid = 0;
		return false;
	case 0:					// child
		::close(fd);

		/* Make the pseudo tty our controlling tty. */
		pty_make_controlling_tty(&slavefd, slave);

		::close(0); dup(slavefd); // Use the slave fd for stdin,
		::close(1); dup(slavefd); // stdout,
		::close(2); dup(slavefd); // and stderr.

		// <should we be more paranoid about closing unused fds?>
		// <should we drop privileges if running setuid?>

		// Let the shell do the dirty work
		execlp("/bin/sh", "/bin/sh", "-c", ++device_name, (char *)NULL);

		// exec failed!
		printf("serial_open:  could not exec %s: %s\n",
			   "/bin/sh", strerror(errno));
		exit(1);
		break;
	default:				// parent
		/* Only the child needs the slave. Keeping the parent's copy leaks a
		 * descriptor and can keep the PTY slave alive after the child exits. */
		::close(slavefd);
		break;
	}

	return true;
}


/*
 *  Configure serial port with MacOS config word
 */

bool XSERDPort::configure(uint16 config)
{
	D(bug(" configure %04x\n", config));
	if (protocol != serial)
		return true;

	// Set number of stop bits
	switch (config & 0xc000) {
		case stop10:
			mode.c_cflag &= ~CSTOPB;
			break;
		case stop20:
			mode.c_cflag |= CSTOPB;
			break;
		default:
			return false;
	}

	// Set parity mode. PARENB and PARODD are termios *control* flags
	// (c_cflag). They used to be written into c_oflag, so the host port never
	// changed parity; on Darwin the same bits in c_oflag are CRDLY, inert only
	// because open() applies cfmakeraw, which clears OPOST. Credit:
	// nerdistmonk, basilisk68k f33c6a9b99 (same field fix); reimplemented here.
	switch (config & 0x3000) {
		case noParity:
			mode.c_iflag &= ~INPCK;
			mode.c_cflag &= ~PARENB;
			break;
		case oddParity:
			mode.c_iflag |= INPCK;
			mode.c_cflag |= PARENB;
			mode.c_cflag |= PARODD;
			break;
		case evenParity:
			mode.c_iflag |= INPCK;
			mode.c_cflag |= PARENB;
			mode.c_cflag &= ~PARODD;
			break;
		default:
			return false;
	}

	// Set number of data bits
	switch (config & 0x0c00) {
		case data5:
			mode.c_cflag = (mode.c_cflag & ~CSIZE) | CS5;
			break;
		case data6:
			mode.c_cflag = (mode.c_cflag & ~CSIZE) | CS6;
			break;
		case data7:
			mode.c_cflag = (mode.c_cflag & ~CSIZE) | CS7;
			break;
		case data8:
			mode.c_cflag = (mode.c_cflag & ~CSIZE) | CS8;
			break;
	}

	// Set baud rate
	speed_t baud_rate;
	switch (config & 0x03ff) {
		case baud150: baud_rate = B150; break;
		case baud300: baud_rate = B300; break;
		case baud600: baud_rate = B600; break;
		case baud1200: baud_rate = B1200; break;
		case baud1800: baud_rate = B1800; break;
		case baud2400: baud_rate = B2400; break;
		case baud4800: baud_rate = B4800; break;
		case baud9600: baud_rate = B9600; break;
		case baud19200: baud_rate = B19200; break;
		case baud38400: baud_rate = B38400; break;
		case baud57600: baud_rate = B57600; break;
		default:
			return false;
	}
	cfsetispeed(&mode, baud_rate);
	cfsetospeed(&mode, baud_rate);
	tcsetattr(fd, TCSANOW, &mode);
	return true;
}


/*
 *  Set serial handshaking
 */

void XSERDPort::set_handshake(uint32 s, bool with_dtr)
{
	D(bug(" set_handshake %02x %02x %02x %02x %02x %02x %02x %02x\n",
		ReadMacInt8(s + 0), ReadMacInt8(s + 1), ReadMacInt8(s + 2), ReadMacInt8(s + 3),
		ReadMacInt8(s + 4), ReadMacInt8(s + 5), ReadMacInt8(s + 6), ReadMacInt8(s + 7)));
	if (protocol != serial)
		return;

	if (with_dtr) {
		if (ReadMacInt8(s + shkFCTS) || ReadMacInt8(s + shkFDTR))
			mode.c_cflag |= CRTSCTS;
		else
			mode.c_cflag &= ~CRTSCTS;
	} else {
		if (ReadMacInt8(s + shkFCTS))
			mode.c_cflag |= CRTSCTS;
		else
			mode.c_cflag &= ~CRTSCTS;
	}

	D(bug(" %sware flow control\n", mode.c_cflag & CRTSCTS ? "hard" : "soft"));
	tcsetattr(fd, TCSANOW, &mode);
}


/*
 *  Data input thread
 */

void *XSERDPort::input_func(void *arg)
{
	XSERDPort *s = (XSERDPort *)arg;
	while (!s->input_thread_cancel) {

		// Wait for commands. A failed or aborted wait does not deliver a
		// command: retry only on a transient interrupt (the loop header
		// re-checks input_thread_cancel), and exit on any other failure so
		// we neither spin nor execute a stale parameter block.
		int wait_res = sem_wait(&s->input_signal);
		if (wait_res != 0) {
			if (s->quitting)
				break;
#if defined(__MACH__) && defined(__APPLE__)
			if (wait_res == KERN_ABORTED)
				continue;
#else
			if (wait_res == -1 && errno == EINTR)
				continue;
#endif
			break;
		}
		if (s->quitting)
			break;

		uint32 pb = 0;
		uint8 *buf = NULL;
		uint32 length = 0;
		{
			std::lock_guard<std::mutex> lock(s->io_mutex);
			if (s->quitting)
				break;
			if (s->read_state != REQ_ACTIVE) {
				s->io_cv.notify_all();
				continue;
			}
			if (s->read_killed) {
				WriteMacInt16(s->input_pb + ioResult, uint16(abortErr));
				WriteMacInt32(s->input_pb + ioActCount, 0);
				s->read_state = REQ_IDLE;
				s->read_pending = s->read_done = false;
				s->io_cv.notify_all();
				continue;
			}
			pb = s->input_pb;
			buf = s->input_buf;
			length = s->input_len;
			s->read_worker_busy = true;
		}

		// Execute command against the CPU-thread-validated buffer.
		D(bug("input_func waiting for %ld bytes of data...\n", length));
		int32 actual = 0;
		bool cancelled = false;
		if (length > 0 && buf == NULL) {
			actual = -1;
		} else if (length > 0) {
			for (;;) {
				int ready = s->wait_fd_ready(POLLIN, false);
				if (ready == 0) {
					cancelled = true;
					break;
				}
				if (ready < 0) {
					actual = -1;
					break;
				}
				actual = read(s->fd, buf, length);
				if (actual < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
					if (s->read_killed || s->quitting) {
						cancelled = true;
						break;
					}
					continue;
				}
				break;
			}
		} else if (s->read_killed || s->quitting) {
			cancelled = true;
		}
		D(bug(" %ld bytes received\n", actual));

#if MONITOR
		if (!cancelled && actual > 0) {
			bug("Receiving serial data:\n");
			uint8 *adr = (uint8 *)buf;
			for (int i=0; i<actual; i++) {
				bug("%02x ", adr[i]);
			}
			bug("\n");
		}
#endif

		bool trigger_irq = false;
		{
			std::lock_guard<std::mutex> lock(s->io_mutex);
			s->read_worker_busy = false;
			if (s->quitting) {
				s->read_state = REQ_IDLE;
				s->read_pending = s->read_done = false;
				s->io_cv.notify_all();
				break;
			}
			if (cancelled || s->read_killed) {
				WriteMacInt16(pb + ioResult, uint16(abortErr));
				WriteMacInt32(pb + ioActCount, 0);
				s->read_state = REQ_IDLE;
				s->read_pending = s->read_done = false;
				s->io_cv.notify_all();
			} else {
				if (actual >= 0) {
					WriteMacInt32(pb + ioActCount, actual);
					s->read_result = noErr;
				} else {
					WriteMacInt32(pb + ioActCount, 0);
					s->read_result = readErr;
				}
				s->read_state = REQ_DONE;
				s->read_done = true;
				trigger_irq = true;
				s->io_cv.notify_all();
			}
		}
		if (trigger_irq) {
			// Trigger serial interrupt
			D(bug(" triggering serial interrupt\n"));
			SetInterruptFlag(INTFLAG_SERIAL);
			TriggerInterrupt();
		}
	}
	{
		std::lock_guard<std::mutex> lock(s->io_mutex);
		s->read_worker_busy = false;
		s->read_worker_exited = true;
		s->io_cv.notify_all();
	}
	return NULL;
}


/*
 *  Data output thread
 */

void *XSERDPort::output_func(void *arg)
{
	XSERDPort *s = (XSERDPort *)arg;
	while (!s->output_thread_cancel) {

		// Wait for commands. A failed or aborted wait does not deliver a
		// command: retry only on a transient interrupt (the loop header
		// re-checks output_thread_cancel), and exit on any other failure so
		// we neither spin nor execute a stale parameter block.
		int wait_res = sem_wait(&s->output_signal);
		if (wait_res != 0) {
			if (s->quitting)
				break;
#if defined(__MACH__) && defined(__APPLE__)
			if (wait_res == KERN_ABORTED)
				continue;
#else
			if (wait_res == -1 && errno == EINTR)
				continue;
#endif
			break;
		}
		if (s->quitting)
			break;

		uint32 pb = 0;
		const uint8 *buf = NULL;
		uint32 length = 0;
		{
			std::lock_guard<std::mutex> lock(s->io_mutex);
			if (s->quitting)
				break;
			if (s->write_state != REQ_ACTIVE) {
				s->io_cv.notify_all();
				continue;
			}
			if (s->write_killed) {
				WriteMacInt16(s->output_pb + ioResult, uint16(abortErr));
				WriteMacInt32(s->output_pb + ioActCount, 0);
				s->write_state = REQ_IDLE;
				s->write_pending = s->write_done = false;
				s->io_cv.notify_all();
				continue;
			}
			pb = s->output_pb;
			buf = s->output_buf;
			length = s->output_len;
			s->write_worker_busy = true;
		}

		// Execute command against the CPU-thread-validated buffer: under O_NONBLOCK,
		// a single write() can accept only a partial chunk when length exceeds
		// available kernel buffer space. Loop until all requested bytes are
		// transmitted, cancelled, or error.
		D(bug("output_func transmitting %ld bytes of data...\n", length));

#if MONITOR
		bug("Sending serial data:\n");
		const uint8 *adr = buf;
		for (uint32 i=0; i<length && adr != NULL; i++) {
			bug("%02x ", adr[i]);
		}
		bug("\n");
#endif

		uint32 total = 0;
		bool cancelled = false;
		bool failed = false;
		if (length > 0 && buf == NULL) {
			failed = true;
		} else if (length > 0) {
			while (total < length) {
				int ready = s->wait_fd_ready(POLLOUT, true);
				if (ready == 0) {
					cancelled = true;
					break;
				}
				if (ready < 0) {
					failed = true;
					break;
				}
				ssize_t n = write(s->fd, buf + total, length - total);
				if (n > 0) {
					total += uint32(n);
					continue;
				}
				if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
					if (s->write_killed || s->quitting) {
						cancelled = true;
						break;
					}
					continue;
				}
				failed = true;
				break;
			}
		} else if (s->write_killed || s->quitting) {
			cancelled = true;
		}
		D(bug(" %ld bytes transmitted\n", total));

		bool trigger_irq = false;
		{
			std::lock_guard<std::mutex> lock(s->io_mutex);
			s->write_worker_busy = false;
			if (s->quitting) {
				s->write_state = REQ_IDLE;
				s->write_pending = s->write_done = false;
				s->io_cv.notify_all();
				break;
			}
			if (cancelled || s->write_killed) {
				WriteMacInt16(pb + ioResult, uint16(abortErr));
				WriteMacInt32(pb + ioActCount, 0);
				s->write_state = REQ_IDLE;
				s->write_pending = s->write_done = false;
				s->io_cv.notify_all();
			} else {
				if (!failed) {
					WriteMacInt32(pb + ioActCount, total);
					s->write_result = noErr;
				} else {
					WriteMacInt32(pb + ioActCount, total);
					s->write_result = writErr;
				}
				s->write_state = REQ_DONE;
				s->write_done = true;
				trigger_irq = true;
				s->io_cv.notify_all();
			}
		}
		if (trigger_irq) {
			// Trigger serial interrupt
			D(bug(" triggering serial interrupt\n"));
			SetInterruptFlag(INTFLAG_SERIAL);
			TriggerInterrupt();
		}
	}
	{
		std::lock_guard<std::mutex> lock(s->io_mutex);
		s->write_worker_busy = false;
		s->write_worker_exited = true;
		s->io_cv.notify_all();
	}
	return NULL;
}
