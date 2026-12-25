/*
 *  disk.cpp - Generic disk driver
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
 *    Inside Macintosh: Devices, chapter 1 "Device Manager"
 *    Technote DV 05: "Drive Queue Elements"
 *    Technote DV 23: "Driver Education"
 *    Technote FL 24: "Don't Look at ioPosOffset for Devices"
 */

#include "sysdeps.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <string>
#include <vector>

#ifndef NO_STD_NAMESPACE
using std::vector;
#endif

#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "machine_profile.h"
#include "sys.h"
#include "prefs.h"
#include "disk.h"
#include "disk_mount_state.h"
#include "extfs_unit62_state.h"
#include "hle_guest_guard.h"
#include "hle_prime_buffer.h"	// #1958: Prime ioBuffer resolve-or-refuse

#define DEBUG 1
#include "debug.h"


// .Disk Disk/drive icon
const uint8 DiskIcon[258] = {
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7f, 0xff, 0xff, 0xfe,
	0x80, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x01,
	0x80, 0x00, 0x00, 0x01, 0x8c, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x01, 0x80, 0x00, 0x00, 0x01,
	0x7f, 0xff, 0xff, 0xfe, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,

	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7f, 0xff, 0xff, 0xfe,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0x7f, 0xff, 0xff, 0xfe, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,

	0, 0
};


// Struct for each drive
struct disk_drive_info {
	disk_drive_info() : num(0), fh(NULL), start_byte(0), num_blocks(0),
		to_be_mounted(false), read_only(false), status(0), host_window(false) {}
	disk_drive_info(void *fh_, bool ro) : num(0), fh(fh_), start_byte(0), num_blocks(0),
		to_be_mounted(false), read_only(ro), status(0), host_window(false) {}

	// A detached entry keeps its drive queue element but has no file handle
	// (#1012), so closing must tolerate NULL.
	void close_fh(void) { if (fh) Sys_close(fh); }

	int num;			// Drive number
	void *fh;			// File handle
	loff_t start_byte;	// Start of HFS partition on disk
	uint32 num_blocks;	// Guest-visible size in 512-byte blocks
	uint64 io_bytes = 0;	// Accessible backing from start_byte, independent of 32-bit block count
	bool to_be_mounted;	// Flag: drive must be mounted in accRun
	bool read_only;		// Flag: force write protection
	uint32 status;		// Mac address of drive status record
	// #1012: a host write window is open on this drive, so the guest must not
	// reach its blocks and the 1 Hz mount pass must leave it alone.
	bool host_window;
	// #1012: host path, for the runtime attach/detach RPC.  Empty for the
	// prefs-configured drives DiskInit() opens, which are not runtime-managed.
	std::string path;
};

// List of drives handled by this driver
typedef vector<disk_drive_info> drive_vec;
static drive_vec drives;

// Icon address (Mac address space, set by PatchROM() or DiskRelocateIcon())
uint32 DiskIconAddr;

// RefNum this driver is actually installed at (see disk.h). The classic OldWorld
// install owns DiskRefNum, so this default keeps that path byte-identical.
int16 DiskDrvrRefNum = DiskRefNum;

// Flag: Control(accRun) has been called, interrupt routine is now active
static bool acc_run_called = false;

// Flag: DiskOpen() has run, so the Device Manager holds this driver open and a
// drive attached from now on has to be announced by hand (#1012).
static bool disk_driver_opened = false;

// #1012: every guest block access in DiskPrime() takes this, and so does any
// host-side writer that goes through DiskBlockIoLock().  Tearing between a guest
// write and a host rewrite of the same image was never demonstrated, but
// DiskPrime() called Sys_write with no lock at all and we own both sides of this
// path, so the hazard is closed rather than argued about.  It is necessary and
// NOWHERE NEAR sufficient: every corruption the coherence spike measured
// happened with individually well-formed, correctly serialised block writes.
static pthread_mutex_t disk_block_io_mutex = PTHREAD_MUTEX_INITIALIZER;

// Guest block requests refused because a host write window was open.
static uint64 disk_host_window_refusals = 0;

// #2847 option (ii): completed Prime totals (see DiskPrimeTotals in disk.h).  Only the
// guest thread runs DiskPrime(), so plain counters are enough; nothing reads them for
// behaviour.
static uint64 disk_prime_reads = 0;
static uint64 disk_prime_writes = 0;
static uint64 disk_prime_bytes = 0;

// #2847 option (ii): see the 'boot' DriverGestalt case in disk_status_impl().
static bool disk_boot_gestalt_declined = false;

// #1621 S3 review gap 3 (B-prime, #2847): Prime staging for a guest buffer whose pages the
// guest maps to non-adjacent frames (NS_M18_XLATE, installed at its arming only).  WHY: Prime
// hands Sys_read ONE host pointer for ioReqCount bytes; under XLATE that pointer is the first
// page's frame, so a buffer that crosses a piece boundary would spill onto a frame another
// logical page owns.  Staging through a host buffer moves the bytes with vm_memcpy, which
// splits per page.  NULL on every other lane, so they keep the single pointer.
static bool (*disk_span_staging_hook)(uint32_t, uint32_t) = NULL;
static uint64 disk_prime_span_staged = 0;

void DiskSetSpanStagingHook(bool (*needs_staging)(uint32_t, uint32_t))
{
	disk_span_staging_hook = needs_staging;
}

uint64 DiskPrimeSpanStaged(void)
{
	return disk_prime_span_staged;
}

// #2847 option (ii) follow-up: StartLib's boot-drive identity on the NewWorld .Disk HLE
// lane (NS_II_BOOT_DISK_HLE, see disk_status_impl()).  0 = off (every other lane), else the
// guest address of the lookup block whose first 16 bytes are the boot node's RegEntryID.
static uint32 disk_startlib_regentry = 0;

void DiskSetStartLibIdentity(uint32 regentry_ptr)
{
	disk_startlib_regentry = regentry_ptr;
}

void DiskDeclineBootGestalt(bool decline)
{
	disk_boot_gestalt_declined = decline;
}

void DiskPrimeTotals(uint64 *reads, uint64 *writes, uint64 *bytes)
{
	if (reads) *reads = disk_prime_reads;
	if (writes) *writes = disk_prime_writes;
	if (bytes) *bytes = disk_prime_bytes;
}

/*
 * Default-off attribution for the fast-storage spike. Disk First Aid can make a
 * multi-gigabyte image look like a host-I/O problem even when the guest is issuing
 * tiny requests or spending its time outside the backend. Measure the existing
 * Prime contract directly so a later treatment cannot claim time that file I/O did
 * not own. This observer never changes, combines, or retries a guest request.
 */
struct disk_io_profile {
	uint64 read_calls, write_calls;
	uint64 read_bytes, write_bytes;
	uint64 read_ns, write_ns;
	uint64 sequential_reads, sequential_writes;
	uint64 read_size[10], write_size[10];
	loff_t last_read_end, last_write_end;
	bool have_read_end, have_write_end;
};

static disk_io_profile disk_profile;
static bool disk_profile_dumped = false;
static bool disk_profile_clock_valid = true;
static uint64 disk_profile_generation = 0;
static void disk_profile_dump(void);
static void disk_census_dump(void);

static bool disk_io_profile_enabled(void)
{
	static int enabled = -1;
	if (enabled < 0) {
		const char *e = getenv("NS_STORAGE_IO_PROFILE");
		enabled = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
	}
	return enabled != 0;
}

static uint64 disk_profile_now_ns(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (uint64)ts.tv_sec * 1000000000ULL + (uint64)ts.tv_nsec;
}

static unsigned disk_profile_size_bucket(size_t length)
{
	static const size_t ceilings[] = {
		512, 1024, 2048, 4096, 8192, 16384, 32768, 65536, 131072
	};
	for (unsigned i = 0; i < sizeof(ceilings) / sizeof(ceilings[0]); ++i)
		if (length <= ceilings[i]) return i;
	return 9;
}

static void disk_profile_record(bool write, loff_t position, size_t length, uint64 elapsed_ns)
{
	const unsigned bucket = disk_profile_size_bucket(length);
	if (write) {
		disk_profile.write_calls++;
		disk_profile.write_bytes += length;
		disk_profile.write_ns += elapsed_ns;
		disk_profile.write_size[bucket]++;
		if (disk_profile.have_write_end && position == disk_profile.last_write_end)
			disk_profile.sequential_writes++;
		disk_profile.last_write_end = position + (loff_t)length;
		disk_profile.have_write_end = true;
	} else {
		disk_profile.read_calls++;
		disk_profile.read_bytes += length;
		disk_profile.read_ns += elapsed_ns;
		disk_profile.read_size[bucket]++;
		if (disk_profile.have_read_end && position == disk_profile.last_read_end)
			disk_profile.sequential_reads++;
		disk_profile.last_read_end = position + (loff_t)length;
		disk_profile.have_read_end = true;
	}
}

void DiskCaptureIoProfileSnapshot(DiskIoProfileSnapshot *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	out->observer_armed = disk_io_profile_enabled();
	out->clock_valid = disk_profile_clock_valid;
	out->generation = disk_profile_generation;
	out->open_drives = (uint32)drives.size();
	out->read_calls = disk_profile.read_calls;
	out->write_calls = disk_profile.write_calls;
	out->read_bytes = disk_profile.read_bytes;
	out->write_bytes = disk_profile.write_bytes;
	out->read_ns = disk_profile.read_ns;
	out->write_ns = disk_profile.write_ns;
	out->sequential_reads = disk_profile.sequential_reads;
	out->sequential_writes = disk_profile.sequential_writes;
}

static void disk_profile_dump(void)
{
	if (!disk_io_profile_enabled() || disk_profile_dumped) return;
	disk_profile_dumped = true;
	static const char *labels[] = {
		"512", "1k", "2k", "4k", "8k", "16k", "32k", "64k", "128k", ">128k"
	};
	fprintf(stderr,
	        "[DISK-IO-PROFILE] reads=%llu bytes=%llu host_ns=%llu sequential=%llu "
	        "writes=%llu bytes=%llu host_ns=%llu sequential=%llu\n",
	        (unsigned long long)disk_profile.read_calls,
	        (unsigned long long)disk_profile.read_bytes,
	        (unsigned long long)disk_profile.read_ns,
	        (unsigned long long)disk_profile.sequential_reads,
	        (unsigned long long)disk_profile.write_calls,
	        (unsigned long long)disk_profile.write_bytes,
	        (unsigned long long)disk_profile.write_ns,
	        (unsigned long long)disk_profile.sequential_writes);
	fprintf(stderr, "[DISK-IO-PROFILE] size-buckets");
	for (unsigned i = 0; i < 10; ++i)
		fprintf(stderr, " %s=%llu/%llu", labels[i],
		        (unsigned long long)disk_profile.read_size[i],
		        (unsigned long long)disk_profile.write_size[i]);
	fprintf(stderr, " (read/write calls)\n");
}


/*
 *  Get pointer to drive info or drives.end() if not found
 */

static drive_vec::iterator get_drive_info(int num)
{
	drive_vec::iterator info, end = drives.end();
	for (info = drives.begin(); info != end; ++info) {
		// #1012: a drive attached at runtime carries no DrvSts and no drive
		// number until the idle seam installs it.  Skipping it here keeps a
		// request for drive 0 from resolving to an un-installed entry whose
		// `status` is not a Mac address.
		if (info->status == 0)
			continue;
		if (info->num == num)
			return info;
	}
	return info;
}


/*
 *  Cache both guest geometry and the accessible extent on every mount or bind.
 */

static void find_hfs_partition(disk_drive_info &info)
{
	const loff_t size = SysGetFileSize(info.fh);
	info.start_byte = 0;
	info.io_bytes = size > 0 ? uint64(size) : 0;
	info.num_blocks = uint32(info.io_bytes / 512);

	// Preserve the legacy first-HFS search. APM records need not be sorted by
	// physical offset, so remember starts on both sides of the selected record.
	uint8 map[512];
	vector<uint32> starts;
	bool complete = true;
	uint32 entries = 0;
	// Do not expand HFS discovery beyond the historical 64 blocks. Once
	// selected, inspect subsequent records too, bounding work on bogus counts.
	const unsigned max_entries = 1024;
	for (unsigned i = 0; i <= max_entries && (info.start_byte ? i <= entries : i < 64); ++i) {
		if (Sys_read(info.fh, map, i * 512, 512) != 512)
			break;
		if (map[0] != 'P' || map[1] != 'M')
			continue;
		auto word = [&](int off) {
			return (uint32(map[off]) << 24) | (uint32(map[off+1]) << 16) |
			       (uint32(map[off+2]) << 8) | uint32(map[off+3]);
		};
		starts.push_back(word(8));
		if (starts.size() == 1)
			entries = word(4);
		if (i != starts.size() || entries != word(4))
			complete = false;
		if (!info.start_byte && !memcmp(map + 48, "Apple_HFS", sizeof("Apple_HFS"))) {
			if (!starts.back())
				return; // Legacy flat-image fallback.
			info.start_byte = loff_t(starts.back()) << 9;
			info.num_blocks = word(12);
		}
	}
	if (!info.start_byte)
		return;

	// An understated volume can legitimately use a gap, never a neighbour or
	// space beyond the image. On incomplete maps do not assume gaps are free.
	uint64 end = info.io_bytes;
	const uint64 start = uint64(info.start_byte);
	if (!complete || entries != starts.size()) {
		const uint64 advertised = start + uint64(info.num_blocks) * 512;
		if (advertised < end)
			end = advertised;
	}
	for (uint32 block : starts) {
		const uint64 next = uint64(block) * 512;
		if (next > start && next < end)
			end = next;
	}
	info.io_bytes = end > start ? end - start : 0;
}


/*
 *  Initialization
 */

void DiskInit(void)
{
	if (disk_io_profile_enabled()) {
		fprintf(stderr, "[DISK-IO-PROFILE] enabled (observation only)\n");
		/* SIGTERM runs the emulator's diagnostic atexit path without returning
		 * through DiskExit. Register at initialization, rather than lazily in the
		 * queried gate, so shutdown cannot register another shutdown callback. */
		atexit(disk_profile_dump);
	}

	// No drives specified in prefs? Then add defaults
	if (PrefsFindString("disk", 0) == NULL)
		SysAddDiskPrefs();

	// Add drives specified in preferences
	int index = 0;
	const char *str;
	while ((str = PrefsFindString("disk", index++)) != NULL) {
		bool read_only = false;
		if (str[0] == '*') {
			read_only = true;
			str++;
		}
		void *fh = Sys_open(str, read_only);
		if (fh)
			drives.push_back(disk_drive_info(fh, SysIsReadOnly(fh)));
	}
	/* A phase spanning a topology change cannot assign I/O to a stable source.
	 * Increment once after construction rather than per drive so a snapshot has
	 * one identity for the complete classic backend set. */
	disk_profile_generation++;
}


/*
 *  Deinitialization
 */

void DiskExit(void)
{
	disk_profile_dump();
	disk_census_dump();
	drive_vec::iterator info, end = drives.end();
	for (info = drives.begin(); info != end; ++info)
		info->close_fh();
	drives.clear();
	disk_driver_opened = false;
	disk_profile_generation++;
}


/*
 *  Disk was inserted, flag for mounting
 */

bool DiskMountVolume(void *fh)
{
	drive_vec::iterator info = drives.begin(), end = drives.end();
	while (info != end && info->fh != fh)
		++info;
	if (info != end) {
		if (info->status == 0 || info->host_window)
			return true;		// not installed yet, or the host owns it (#1012)
		if (SysIsDiskInserted(info->fh)) {
			info->read_only = SysIsReadOnly(info->fh);
			WriteMacInt8(info->status + dsDiskInPlace, 1);	// Inserted removable disk
			WriteMacInt8(info->status + dsWriteProt, info->read_only ? 0xff : 0);
			find_hfs_partition(*info);
			WriteMacInt16(info->status + dsDriveSize, info->num_blocks & 0xffff);
			WriteMacInt16(info->status + dsDriveS1, info->num_blocks >> 16);
			info->to_be_mounted = true;
		}
		return true;
	} else
		return false;
}


/*
 *  Mount volumes for which the to_be_mounted flag is set
 *  (called during interrupt time)
 */

static void mount_mountable_volumes(void)
{
	drive_vec::iterator info, end = drives.end();
	for (info = drives.begin(); info != end; ++info) {

		// #1012: a host write window is open on this drive. Leave it entirely
		// alone -- re-probing it here would re-announce a volume the host is
		// halfway through rewriting.
		if (info->host_window)
			continue;
		// A drive attached at runtime has no DrvSts until the idle seam builds
		// one (DiskInstallPendingDrives); status==0 is not a Mac address.
		// An EMPTY drive left by a detach has no file handle to probe (#1012).
		if (info->status == 0 || info->fh == NULL)
			continue;

		// Disk in drive?
		if (!ReadMacInt8(info->status + dsDiskInPlace)) {

			// No, check if disk was inserted
			if (SysIsDiskInserted(info->fh))
				DiskMountVolume(info->fh);
		}

		// Mount disk if flagged
		if (info->to_be_mounted) {
			D(bug(" mounting drive %d\n", info->num));
			M68kRegisters r = {};
			r.d[0] = info->num;
			r.a[0] = 7;	// diskEvent
			Execute68kTrap(0xa02f, &r);		// PostEvent()
			info->to_be_mounted = false;
		}

	}
}


/*
 *  Driver Open() routine
 */

// Build one drive's DrvSts, publish its geometry and add it to the guest's drive
// queue.  Factored out of DiskOpen() so a volume attached AFTER the driver was
// opened takes the identical path (#1012) rather than a second, parallel one.
// ENTERS 68k TRAPS.  Returns false when the DrvSts could not be allocated.
static bool disk_install_drive(disk_drive_info &info)
{
	// Allocate drive status record
	M68kRegisters r = {};
	r.d[0] = SIZEOF_DrvSts;
	Execute68kTrap(0xa71e, &r);		// NewPtrSysClear()
	if (r.a[0] == 0)
		return false;
	info.status = r.a[0];
	D(bug(" DrvSts at %08lx\n", info.status));

	// Set up drive status
	WriteMacInt16(info.status + dsQType, hard20);
	WriteMacInt8(info.status + dsInstalled, 1);
	bool disk_in_place = false;
	if (SysIsFixedDisk(info.fh)) {
		WriteMacInt8(info.status + dsDiskInPlace, 8);	// Fixed disk
		disk_in_place = true;
	} else if (SysIsDiskInserted(info.fh)) {
		WriteMacInt8(info.status + dsDiskInPlace, 1);	// Inserted removable disk
		disk_in_place = true;
	}
	if (disk_in_place) {
		D(bug(" disk inserted\n"));
		WriteMacInt8(info.status + dsWriteProt, info.read_only ? 0x80 : 0);
		find_hfs_partition(info);
		info.to_be_mounted = true;
	}
	D(bug(" %d blocks\n", info.num_blocks));
	WriteMacInt16(info.status + dsDriveSize, info.num_blocks & 0xffff);
	WriteMacInt16(info.status + dsDriveS1, info.num_blocks >> 16);

	// Add drive to drive queue
	D(bug(" adding drive %d\n", info.num));
	r.d[0] = (info.num << 16) | (DiskDrvrRefNum & 0xffff);
	r.a[0] = info.status + dsQLink;
	Execute68kTrap(0xa04e, &r);	// AddDrive()
	return true;
}

int16 DiskOpen(uint32 pb, uint32 dce)
{
	D(bug("DiskOpen\n"));

	// Set up DCE
	WriteMacInt32(dce + dCtlPosition, 0);
	acc_run_called = false;

	// Install drives
	drive_vec::iterator info, end = drives.end();
	for (info = drives.begin(); info != end; ++info) {

		info->num = FindFreeDriveNumber(1);
		info->to_be_mounted = false;

		if (info->fh)
			disk_install_drive(*info);
	}
	// #1012: from here a newly attached drive gets no _AddDrive from this
	// routine, because the Device Manager opens a driver once.  The runtime
	// attach path (DiskInstallPendingDrives) completes those instead.
	disk_driver_opened = true;
	return noErr;
}


/*
 *  Driver Prime() routine
 */

static int16 disk_prime_impl(uint32 pb, uint32 dce)
{
	WriteMacInt32(pb + ioActCount, 0);

	// Drive valid and disk inserted?
	drive_vec::iterator info = get_drive_info(ReadMacInt16(pb + ioVRefNum));
	if (info == drives.end())
		return nsDrvErr;
	if (!ReadMacInt8(info->status + dsDiskInPlace))
		return offLinErr;
	// #1012: the host is rewriting this image right now.  Serving the request
	// would hand the guest bytes from a layout it has no catalog for -- the
	// coherence spike measured exactly that returning ANOTHER FILE'S CONTENTS
	// with err=0 on a volume that still verified clean.  Refuse and count it;
	// a correct sequence unmounts the volume first, so this should stay at 0.
	if (info->host_window) {
		disk_host_window_refusals++;
		fprintf(stderr, "[DISK-CLASSIC] Prime REFUSED drive=%d: host write window is "
		        "open (refusals=%llu)\n", info->num,
		        (unsigned long long)disk_host_window_refusals);
		return offLinErr;
	}

	// Get parameters
	const uint32 buffer_addr = ReadMacInt32(pb + ioBuffer);
	size_t length = ReadMacInt32(pb + ioReqCount);
	uint64 offset = ReadMacInt32(dce + dCtlPosition);
	if (ReadMacInt16(pb + ioPosMode) & 0x100)	// 64 bit positioning
		offset = ((uint64)ReadMacInt32(pb + ioWPosOffset) << 32) | ReadMacInt32(pb + ioWPosOffset + 4);
	// Admit the whole transfer before either backend path. Check by subtraction
	// so a wrapping 64-bit position cannot reach host offset arithmetic.
	if (offset > info->io_bytes || length > info->io_bytes - offset)
		return paramErr;
	const loff_t position = loff_t(offset);
	if ((length & 0x1ff) || (position & 0x1ff))
		return paramErr;
	if (length > 0 && (uint64)buffer_addr + (uint64)length > UINT64_C(0x100000000))
		return paramErr;
	size_t actual = 0;
	if (disk_span_staging_hook && length && disk_span_staging_hook(buffer_addr, (uint32)length)) {
		const bool is_read = (ReadMacInt16(pb + ioTrap) & 0xff) == aRdCmd;
		if (!is_read && info->read_only)
			return wPrErr;
		const int access = is_read ? VMGB_ACCESS_WRITE : VMGB_ACCESS_READ;
		constexpr size_t kStageChunk = 1u << 20;	// 1 MiB (512 B aligned)
		// Pre-check every chunk's guest span BEFORE allocating or performing any disk I/O
		// so an unmapped/oversized ioReqCount returns paramErr with zero OOM or partial I/O.
		for (size_t off = 0; off < length; ) {
			const size_t chunk = (length - off > kStageChunk) ? kStageChunk : (length - off);
			if (!hle_guest_fields_ok_access(NS_HLE_SITE(DISK_PRIME_BUF),
			                                (uint32)(buffer_addr + off),
			                                (uint32)chunk, access))
				return paramErr;
			off += chunk;
		}
		const size_t buf_cap = (length < kStageChunk) ? length : kStageChunk;
		std::vector<uint8> staged(buf_cap);
		while (actual < length) {
			const size_t chunk = (length - actual > buf_cap) ? buf_cap : (length - actual);
			const uint32 chunk_addr = (uint32)(buffer_addr + actual);
			if (!is_read)
				Mac2Host_memcpy(&staged[0], chunk_addr, chunk);
			pthread_mutex_lock(&disk_block_io_mutex);
			if (info->host_window || info->fh == NULL) {
				pthread_mutex_unlock(&disk_block_io_mutex);
				return offLinErr;
			}
			const size_t xferred = is_read
				? Sys_read(info->fh, &staged[0], position + info->start_byte + (loff_t)actual, chunk)
				: Sys_write(info->fh, &staged[0], position + info->start_byte + (loff_t)actual, chunk);
			pthread_mutex_unlock(&disk_block_io_mutex);
			if (xferred != chunk)
				return is_read ? readErr : writErr;
			if (is_read)
				Host2Mac_memcpy(chunk_addr, &staged[0], chunk);
			actual += xferred;
		}
		disk_prime_span_staged++;
		goto prime_done;
	}
	{
	void *const buffer = hle_prime_buffer(NS_PRIME_SITE(DISK), buffer_addr, (uint32)length);
	if (buffer == NULL)
		return paramErr;	// #1958: an ioBuffer we cannot resolve; nothing was transferred

	if ((ReadMacInt16(pb + ioTrap) & 0xff) == aRdCmd) {

		// Read
		const bool profile = disk_io_profile_enabled();
		const uint64 t0 = profile ? disk_profile_now_ns() : 0;
		pthread_mutex_lock(&disk_block_io_mutex);
		if (info->host_window || info->fh == NULL) {
			pthread_mutex_unlock(&disk_block_io_mutex);
			return offLinErr;
		}
		actual = Sys_read(info->fh, buffer, position + info->start_byte, length);
		pthread_mutex_unlock(&disk_block_io_mutex);
		if (profile) {
			const uint64 t1 = disk_profile_now_ns();
			if (t0 && t1 >= t0)
				disk_profile_record(false, position, length, t1 - t0);
			else
				disk_profile_clock_valid = false;
		}
		if (actual != length)
			return readErr;

	} else {

		// Write
		if (info->read_only)
			return wPrErr;
		const bool profile = disk_io_profile_enabled();
		const uint64 t0 = profile ? disk_profile_now_ns() : 0;
		pthread_mutex_lock(&disk_block_io_mutex);
		if (info->host_window || info->fh == NULL) {
			pthread_mutex_unlock(&disk_block_io_mutex);
			return offLinErr;
		}
		actual = Sys_write(info->fh, buffer, position + info->start_byte, length);
		pthread_mutex_unlock(&disk_block_io_mutex);
		if (profile) {
			const uint64 t1 = disk_profile_now_ns();
			if (t0 && t1 >= t0)
				disk_profile_record(true, position, length, t1 - t0);
			else
				disk_profile_clock_valid = false;
		}
		if (actual != length)
			return writErr;
	}
	}

prime_done:
	// Update ParamBlock and DCE
	WriteMacInt32(pb + ioActCount, actual);
	WriteMacInt32(dce + dCtlPosition, ReadMacInt32(dce + dCtlPosition) + actual);
	if ((ReadMacInt16(pb + ioTrap) & 0xff) == aRdCmd)
		disk_prime_reads++;
	else
		disk_prime_writes++;
	disk_prime_bytes += actual;
	return noErr;
}


/*
 *  Driver Control() routine
 */

static int16 disk_control_impl(uint32 pb, uint32 dce)
{
	uint16 code = ReadMacInt16(pb + csCode);
	D(bug("DiskControl %d\n", code));

	// General codes
	switch (code) {
		case 1:		// KillIO
			return noErr;

		case 65: {	// Periodic action (accRun, "insert" disks on startup)
			mount_mountable_volumes();
			WriteMacInt16(dce + dCtlFlags, ReadMacInt16(dce + dCtlFlags) & ~0x2000);	// Disable periodic action
			acc_run_called = true;
			return noErr;
		}
	}

	// Drive valid?
	drive_vec::iterator info = get_drive_info(ReadMacInt16(pb + ioVRefNum));
	if (info == drives.end())
		return nsDrvErr;

	// Drive-specific codes
	switch (code) {
		case 5:		// Verify disk
			if (ReadMacInt8(info->status + dsDiskInPlace) > 0)
				return noErr;
			else
				return offLinErr;

		case 6:		// Format disk
			if (info->read_only)
				return wPrErr;
			else if (ReadMacInt8(info->status + dsDiskInPlace) > 0)
				return noErr;
			else
				return offLinErr;

		case 7:		// Eject disk
			if (info->host_window || info->fh == NULL)
				return offLinErr;
			if (ReadMacInt8(info->status + dsDiskInPlace) == 8) {
				// Fixed disk, re-insert
				M68kRegisters r = {};
				r.d[0] = info->num;
				r.a[0] = 7;	// diskEvent
				Execute68kTrap(0xa02f, &r);		// PostEvent()
			} else if (ReadMacInt8(info->status + dsDiskInPlace) > 0) {
				SysEject(info->fh);
				WriteMacInt8(info->status + dsDiskInPlace, 0);
			}
			return noErr;

		case 21:	// Get drive icon
		case 22:	// Get disk icon
			WriteMacInt32(pb + csParam, DiskIconAddr);
			return noErr;

		case 23:	// Get drive info
			if (ReadMacInt8(info->status + dsDiskInPlace) == 8)
				WriteMacInt32(pb + csParam, 0x0601);	// Unspecified fixed SCSI disk
			else
				WriteMacInt32(pb + csParam, 0x0201);	// Unspecified SCSI disk
			return noErr;

		case 24:	// Get partition size
			if (ReadMacInt8(info->status + dsDiskInPlace) > 0) {
				WriteMacInt32(pb + csParam, info->num_blocks);
				return noErr;
			} else
				return offLinErr;

		default:
			printf("WARNING: Unknown DiskControl(%d)\n", code);
			return controlErr;
	}
}


/*
 *  Driver Status() routine
 */

static int16 disk_status_impl(uint32 pb, uint32 dce)
{
	drive_vec::iterator info = get_drive_info(ReadMacInt16(pb + ioVRefNum));
	uint16 code = ReadMacInt16(pb + csCode);
	if (code != 43) D(bug("DiskStatus %d\n", code));

	// General codes (we can get these even if the drive was invalid)
	switch (code) {
		case 43: {	// Driver gestalt
			uint32 sel = ReadMacInt32(pb + csParam);
			D(bug("csDriverGestaltCode 43: '%c%c%c%c'\n", sel >> 24, (sel >> 16) & 0xff, (sel >> 8) & 0xff, sel & 0xff));
			switch (sel) {
				case FOURCC('v','e','r','s'):	// Version
					WriteMacInt32(pb + csParam + 4, 0x01008000);
					break;
				case FOURCC('d','e','v','t'):	// Device type
					if (info != drives.end()) {
						if (ReadMacInt8(info->status + dsDiskInPlace) == 8)
							WriteMacInt32(pb + csParam + 4, FOURCC('d','i','s','k'));
						else
							WriteMacInt32(pb + csParam + 4, FOURCC('r','d','s','k'));
					} else
						WriteMacInt32(pb + csParam + 4, FOURCC('d','i','s','k'));
					break;
				case FOURCC('i','n','t','f'):	// Interface type
					// #2847 (ii) follow-up: StartLib's DQE materializer (+0x5664) accepts only
					// ata /scsi/usb /fire and derives the DQE device address from it; 'ata '
					// gives {0,0}, matching the bootpath's @0 (GETSTARTUPDEVICE-BOOTPATH.md
					// gate 2).  This is an identity claim for StartLib only, NOT an ATA device:
					// .Disk answers no ATA Manager request.  Every other lane keeps the
					// upstream EMULATOR_ID_4.
					WriteMacInt32(pb + csParam + 4,
					              disk_startlib_regentry ? FOURCC('a','t','a',' ') : EMULATOR_ID_4);
					break;
				case FOURCC('n','m','r','g'):	// Name Registry entry (RegEntryIDPtr)
					// StartLib compares this with the entry /chosen bootpath resolves to
					// (/pci/mac-io/disk@0, openfirmware_ci.cpp).  The seam stub filled it in
					// the 68k stream; a failed lookup is answered statusErr, not a zero ID.
					if (!disk_startlib_regentry)
						return statusErr;
					{	// One receipt of the stub's in-stream lookup result.
						static bool shown = false;
						if (!shown) {
							shown = true;
							const uint32 b = disk_startlib_regentry;
							fprintf(stderr, "[II-DISK] .Disk first 'nmrg': lookup OSErr=%d "
							        "id=%08x %08x %08x %08x\n", (int)(int16)ReadMacInt16(b + 16),
							        ReadMacInt32(b), ReadMacInt32(b + 4), ReadMacInt32(b + 8),
							        ReadMacInt32(b + 12));
						}
					}
					if (ReadMacInt16(disk_startlib_regentry + 16) != 0)
						return statusErr;
					WriteMacInt32(pb + csParam + 4, disk_startlib_regentry);
					break;
				case FOURCC('d','v','r','f'):	// Device reference (ATA: bus/device 0)
					if (!disk_startlib_regentry)
						return statusErr;
					WriteMacInt32(pb + csParam + 4, 0);
					break;
				case FOURCC('o','f','p','t'):	// Open Firmware boot partition support
					// Qualifier 4 = not partitioned: .Disk serves the HFS volume itself (the
					// partition offset is applied host-side), so StartLib records partition -1
					// and takes its lenient branch.  Not a one-based partition number, which
					// StartLib increments again (GETSTARTUPDEVICE-BOOTPATH.md S21).
					if (!disk_startlib_regentry)
						return statusErr;
					WriteMacInt32(pb + csParam + 4, 4);
					WriteMacInt32(pb + csParam + 8, 0);
					break;
				case FOURCC('s','y','n','c'):	// Only synchronous operation?
					WriteMacInt32(pb + csParam + 4, 0x01000000);
					break;
				case FOURCC('b','o','o','t'):	// Boot ID
					// #2847 option (ii): on the NewWorld boot-disk HLE lane, decline.  WHY
					// (technical): the v02.28 ROM's StartLib treats this response as a 32-bit
					// boot key and classifies it by (key & 0xf800); upstream's {drive,refnum}
					// answer (0x0001ffc0 here) lands in neither its 0x2000 direct-driver nor its
					// 0x2800 class, so StartLib looks the drive up as a SCSI device and issues
					// SCSIAction with a DeviceIdent no bus owns, which faulted the boot in the
					// 68k arena (#2847 D0 runs 2/4/5).  With statusErr StartLib keeps its own
					// 0x6666 "no boot key" value and skips the lookup.  (Plain terms: we stop
					// claiming a PRAM boot ID we do not have.)  NOT changed anywhere else: the
					// OldWorld/paravirtual path and the NewWorld idle-seam volumes still answer.
					if (disk_boot_gestalt_declined)
						return statusErr;
					if (info != drives.end())
						WriteMacInt16(pb + csParam + 4, info->num);
					else
						WriteMacInt16(pb + csParam + 4, 0);
					WriteMacInt16(pb + csParam + 6, (uint16)DiskDrvrRefNum);
					break;
				case FOURCC('w','i','d','e'):	// 64-bit access supported?
					WriteMacInt16(pb + csParam + 4, 0x0100);
					break;
				case FOURCC('p','u','r','g'):	// Purge flags
					WriteMacInt32(pb + csParam + 4, 0);
					break;
				case FOURCC('e','j','e','c'):	// Eject flags
					WriteMacInt32(pb + csParam + 4, 0x00030003);	// Don't eject on shutdown/restart
					break;
				case FOURCC('f','l','u','s'):	// Flush flags
					WriteMacInt16(pb + csParam + 4, 0);
					break;
				case FOURCC('v','m','o','p'):	// Virtual memory attributes
					WriteMacInt32(pb + csParam + 4, 0);	// Drive not available for VM
					break;
				default:
					return statusErr;
			}
			return noErr;
		}
	}

	// Drive valid?
	if (info == drives.end())
		return nsDrvErr;

	// Drive-specific codes
	switch (code) {
		case 8:		// Get drive status
			Mac2Mac_memcpy(pb + csParam, info->status, 22);
			return noErr;

		case 44: // get startup partition status: http://developer.apple.com/documentation/Hardware/DeviceManagers/ata/ata_ref/ATA.21.html
			printf("WARNING: DiskStatus(44:'get startup partition status') Not Implemented\n");
			return statusErr;

		case 45: // get partition write protect status: http://developer.apple.com/documentation/Hardware/DeviceManagers/ata/ata_ref/ATA.23.html
			printf("WARNING: DiskStatus(45:'get partition write protect status') Not Implemented\n");
			return statusErr;

		case 46: // get partition mount status: http://developer.apple.com/documentation/Hardware/DeviceManagers/ata/ata_ref/ATA.22.html
			printf("WARNING: DiskStatus(46:'get partition mount status') Not Implemented\n");
			return statusErr;

		case 70: // get power mode status: http://developer.apple.com/documentation/Hardware/DeviceManagers/ata/ata_ref/ATA.24.html
			printf("WARNING: DiskStatus(70:'get power mode status') Not Implemented\n");
			return statusErr;

		default:
			printf("WARNING: Unknown DiskStatus(%d)\n", code);
			return statusErr;
	}
}


/*
 *  #1650 .Disk call census (armed by NS_EXTFS_DISK_UNIT62 via DiskCallCensusArm()).
 *
 *  WHY: the unit-62 install makes ExtFS's drive-queue label (-63) dispatch into these three
 *  entry points for the first time on NewWorld.  The safety argument is that a backend with
 *  no drives answers every drive-specific request with nsDrvErr, so the census records what
 *  the guest ACTUALLY sent and got back - (kind, ioVRefNum, csCode, result) - and the exit
 *  summary names the #1650 bad-path counts directly (any Prime to the ExtFS drive).
 *  Observation only: it never changes a result.  Disarmed, each wrapper costs one bool test.
 *  Blind to: requests the Device Manager rejects before reaching the driver (for example
 *  while the unit is still empty), and any exit that skips DiskExit()/atexit (a SIGSEGV).
 */
static bool disk_census_armed = false;
static bool disk_census_dumped = false;
static int16 disk_census_watch_drive = 0;
static NsDiskCensus disk_census;
static pthread_mutex_t disk_census_mutex = PTHREAD_MUTEX_INITIALIZER;

static void disk_census_dump(void)
{
	if (!disk_census_armed || disk_census_dumped)
		return;
	disk_census_dumped = true;
	pthread_mutex_lock(&disk_census_mutex);
	fprintf(stderr, "[EXTFS-UNIT62] census: total=%llu rows=%u overflow=%llu "
	        "watch_drive=%d prime_to_watch_drive=%llu control_to_watch_drive=%llu "
	        "status_to_watch_drive=%llu\n",
	        (unsigned long long)disk_census.total, disk_census.used,
	        (unsigned long long)disk_census.overflow, (int)disk_census_watch_drive,
	        (unsigned long long)ns_disk_census_count(&disk_census, 'P', disk_census_watch_drive),
	        (unsigned long long)ns_disk_census_count(&disk_census, 'C', disk_census_watch_drive),
	        (unsigned long long)ns_disk_census_count(&disk_census, 'S', disk_census_watch_drive));
	for (unsigned i = 0; i < disk_census.used; i++) {
		const NsDiskCensusRow &r = disk_census.rows[i];
		fprintf(stderr, "[EXTFS-UNIT62] census row kind=%c vrefnum=%d cscode=%u result=%d count=%llu\n",
		        r.kind, (int)r.vrefnum, (unsigned)r.cscode, (int)r.result,
		        (unsigned long long)r.count);
	}
	pthread_mutex_unlock(&disk_census_mutex);
	fflush(stderr);
}

void DiskCallCensusArm(int16 watch_drive)
{
	pthread_mutex_lock(&disk_census_mutex);
	disk_census_watch_drive = watch_drive;
	const bool first = !disk_census_armed;
	disk_census_armed = true;
	pthread_mutex_unlock(&disk_census_mutex);
	if (first)
		atexit(disk_census_dump);	// POWERDOWN exits through exit(); DiskExit also dumps
}

static inline int16 disk_census_note(char kind, uint32 pb, uint16 cscode, int16 result)
{
	if (disk_census_armed) {
		pthread_mutex_lock(&disk_census_mutex);
		ns_disk_census_record(&disk_census, kind, (int16)ReadMacInt16(pb + ioVRefNum), cscode, result);
		pthread_mutex_unlock(&disk_census_mutex);
	}
	return result;
}

// #2847 option (ii): bounded per-call trace of what the guest asks this driver, armed only by
// DiskIoTraceArm() (the NS_II_BOOT_DISK_HLE boot seam).  WHY: a boot-time .Disk fault needs
// the guest's own request sequence to localise, and the census above aggregates it away.
// Observation only; at most `disk_io_trace_left` lines, then silent.
static int disk_io_trace_left = 0;
static unsigned disk_io_trace_seq = 0;

void DiskIoTraceArm(int max_lines)
{
	disk_io_trace_left = max_lines > 0 ? max_lines : 0;
}

static void disk_io_trace(char kind, uint32 pb, uint32 dce, uint16 code, int16 result)
{
	if (disk_io_trace_left <= 0)
		return;
	disk_io_trace_left--;
	const uint32 sel = (kind == 'S' || kind == 'C') ? ReadMacInt32(pb + csParam) : 0;
	if (kind == 'P') {
		loff_t pos = ReadMacInt32(dce + dCtlPosition);
		fprintf(stderr, "[II-DISK-IO] #%u Prime %s drv=%d posmode=%04x dctlpos_after=%08x req=%u "
		        "act=%u buf=%08x res=%d\n", ++disk_io_trace_seq, code ? "WR" : "RD",
		        (int)(int16)ReadMacInt16(pb + ioVRefNum), (unsigned)ReadMacInt16(pb + ioPosMode),
		        (unsigned)pos, (unsigned)ReadMacInt32(pb + ioReqCount),
		        (unsigned)ReadMacInt32(pb + ioActCount), (unsigned)ReadMacInt32(pb + ioBuffer),
		        (int)result);
	} else {
		fprintf(stderr, "[II-DISK-IO] #%u %s drv=%d cs=%u param=%08x ('%c%c%c%c') res=%d\n",
		        ++disk_io_trace_seq, kind == 'C' ? "Control" : "Status",
		        (int)(int16)ReadMacInt16(pb + ioVRefNum), (unsigned)code, (unsigned)sel,
		        (char)((sel >> 24) & 0x7f), (char)((sel >> 16) & 0x7f), (char)((sel >> 8) & 0x7f),
		        (char)(sel & 0x7f), (int)result);
	}
}

int16 DiskPrime(uint32 pb, uint32 dce)
{
	// Read the trap BEFORE the call; the result does not depend on it being rewritten.
	const uint16 write = ((ReadMacInt16(pb + ioTrap) & 0xff) == aRdCmd) ? 0 : 1;
	const int16 result = disk_census_note('P', pb, write, disk_prime_impl(pb, dce));
	disk_io_trace('P', pb, dce, write, result);
	return result;
}

int16 DiskControl(uint32 pb, uint32 dce)
{
	const uint16 code = ReadMacInt16(pb + csCode);
	const int16 result = disk_census_note('C', pb, code, disk_control_impl(pb, dce));
	disk_io_trace('C', pb, dce, code, result);
	return result;
}

int16 DiskStatus(uint32 pb, uint32 dce)
{
	const uint16 code = ReadMacInt16(pb + csCode);
	const int16 result = disk_census_note('S', pb, code, disk_status_impl(pb, dce));
	disk_io_trace('S', pb, dce, code, result);
	return result;
}


/*
 *  Driver interrupt routine (1Hz) - check for volumes to be mounted
 */

/*
 * NewWorld's resident ATA driver creates one Drive Queue Element per APM
 * partition.  The boot loader mounts only the selected boot partition, while
 * the later System mount-all producer is absent on our current boot path
 * (#332).  Complete the device model's existing media-notification role by
 * posting a normal diskEvt for sibling DQEs which have no VCB yet.
 *
 * Derive both the driver and drive number from guest queues: no ATA refnum,
 * drive number, volume name, or VCB is synthesized here.  The Event/File
 * Managers remain the sole consumers and create the VCB in the normal way.
 */
extern "C" uint64 ns_m18_natmem_emu_base;

static uint32 ns_m18_read_68k_lowmem32(uint32 addr)
{
	if (ns_m18_natmem_emu_base && addr < 0x3000) {
		uint32 host_value;
		memcpy(&host_value, (const void *)(uintptr)(ns_m18_natmem_emu_base + addr),
			sizeof(host_value));
		return __builtin_bswap32(host_value);
	}
	return ReadMacInt32(addr);
}

static uint8 ns_m18_read_68k_lowmem8(uint32 addr)
{
	if (ns_m18_natmem_emu_base && addr < 0x3000)
		return *(const volatile uint8 *)(uintptr)(ns_m18_natmem_emu_base + addr);
	return ReadMacInt8(addr);
}

static uint16 ns_m18_read_68k_lowmem16(uint32 addr)
{
	if (ns_m18_natmem_emu_base && addr < 0x3000) {
		uint16 host_value;
		memcpy(&host_value,
			(const void *)(uintptr)(ns_m18_natmem_emu_base + addr),
			sizeof(host_value));
		return __builtin_bswap16(host_value);
	}
	return ReadMacInt16(addr);
}

static bool ns_m18_queue_pointer_valid(uint32 p, uint32 bytes)
{
	const uint64 start = p;
	const uint64 end = start + bytes;
	const uint64 ram_start = RAMBase;
	const uint64 ram_end = ram_start + RAMSize;
	return p != 0 && p != 0xffffffff
		&& start >= ram_start && end >= start && end <= ram_end;
}

// A mounted volume's VCB signature word (VCB + 0x08).  Mac OS stamps 'BD' for an
// HFS Standard volume and 'H+' for HFS Plus; both are ordinary mounted volumes as
// far as every question this file asks of the VCB queue.  MEASURED: our HLE .Disk
// driver mounts an HFS Plus volume unaided (it is a pure block shim and never
// reads the volume header), and Mac OS 9.2.2 stamped that volume's VCB 0x482b --
// so a check that accepted only 0x4244 reported a live volume as not mounted.
//
// HFSX ('HX', 0x4858) is deliberately NOT here: the Mac OS 9 File Manager does not
// mount it, so a VCB can never carry that signature and accepting it would be a
// claim we have not measured.
static const uint16 kVcbSigHfsStandard = 0x4244;	// 'BD'
static const uint16 kVcbSigHfsPlus     = 0x482b;	// 'H+'

static inline bool ns_disk_vcb_is_mounted_volume(uint16 sigword)
{
	return sigword == kVcbSigHfsStandard || sigword == kVcbSigHfsPlus;
}

static int ns_m18_volume_list_find(const NsM18DiskMountKey *volumes, int count,
	int16 drive, int16 refnum)
{
	for (int i = 0; i < count; ++i)
		if (volumes[i].drive == drive && volumes[i].refnum == refnum)
			return i;
	return -1;
}

static NsM18DiskMountRetryState ns_m18_newworld_mount_retry;
static uint32 ns_m18_newworld_mount_last_second = 0xffffffff;

static bool ns_m18_newworld_mount_enabled(void)
{
	static int enabled = -1;
	if (enabled < 0)
		enabled = MachineFrontierGate("NS_M18_NW_DISK_AUTOMOUNT") ? 1 : 0;
	// Verified feature: default on after flip-last acceptance; "=0" retains
	// the byte-identical NewWorld A/B path required by the #52 protocol.
	return enabled != 0;
}

static bool ns_m18_disk_host_owns_drive(const NsM18DiskMountKey &key)
{
	// Only this classic backend has a host-write window. Match both members of
	// the guest DQE identity so an unrelated driver reusing a drive number can
	// never be suppressed by our host state.
	if (key.refnum != DiskDrvrRefNum)
		return false;
	for (drive_vec::const_iterator info = drives.begin(); info != drives.end(); ++info)
		if (info->status != 0 && info->num == key.drive)
			return info->host_window;
	return false;
}

static void ns_m18_mount_newworld_sibling_volumes(uint32 ticks)
{

	// VCBQHdr.qHead = LM 0x358. VCB offsets follow the classic packed VCB layout.
	const uint32 vcb_qhead = 0x0358;
	const uint32 vcb_sigword = 0x08;
	const uint32 vcb_drvnum = 0x48;
	const uint32 vcb_drefnum = 0x4a;
	const int max_queue_entries = 128;

	// DrvQHdr.qHead = LM 0x30a. Walk the complete bounded queues once per
	// guest second; head/tail equality cannot detect changes in the middle.
	const uint32 drv_qhead = 0x030a;
	const uint32 vcb_head = ns_m18_read_68k_lowmem32(vcb_qhead);
	const uint32 dqe_head = ns_m18_read_68k_lowmem32(drv_qhead);

	NsM18DiskMountKey mounted[max_queue_entries];
	int mounted_count = 0;
	uint32 vcb = vcb_head;
	for (int n = 0; n < max_queue_entries
	     && ns_m18_queue_pointer_valid(vcb, vcb_drefnum + 2); ++n) {
		if (ns_disk_vcb_is_mounted_volume(ReadMacInt16(vcb + vcb_sigword))) {
			mounted[mounted_count].drive = (int16)ReadMacInt16(vcb + vcb_drvnum);
			mounted[mounted_count].refnum = (int16)ReadMacInt16(vcb + vcb_drefnum);
			++mounted_count;
		}
		vcb = ReadMacInt32(vcb + qLink);
	}
	if (mounted_count == 0)
		return;

	NsM18DiskMountKey discovered[max_queue_entries];
	bool discovered_in_place[max_queue_entries];
	int discovered_count = 0;
	uint32 dqe = dqe_head;
	for (int n = 0; n < max_queue_entries
	     && ns_m18_queue_pointer_valid(dqe, dsQRefNum - dsQLink + 2); ++n) {
		discovered[discovered_count].drive =
			(int16)ReadMacInt16(dqe + dsQDrive - dsQLink);
		discovered[discovered_count].refnum =
			(int16)ReadMacInt16(dqe + dsQRefNum - dsQLink);
		discovered_in_place[discovered_count] =
			ReadMacInt8(dqe + dsDiskInPlace - dsQLink) != 0;
		++discovered_count;
		dqe = ReadMacInt32(dqe + qLink);
	}

	// Retire state both when the guest creates a VCB and when the corresponding
	// DQE disappears. This also makes a later DQE reappearance a fresh candidate.
	ns_m18_newworld_mount_retry.prune(mounted, mounted_count, discovered, discovered_count);

	for (int n = 0; n < discovered_count; ++n) {
		const NsM18DiskMountKey candidate = discovered[n];
		bool driver_is_mounted = false;
		for (int i = 0; i < mounted_count; ++i)
			if (mounted[i].refnum == candidate.refnum) {
				driver_is_mounted = true;
				break;
			}

		if (driver_is_mounted
		 && ns_m18_volume_list_find(mounted, mounted_count,
			candidate.drive, candidate.refnum) < 0
		 && ns_m18_newworld_mount_retry.should_attempt(
			candidate, ticks, discovered_in_place[n],
			ns_m18_disk_host_owns_drive(candidate))) {
			// Record before entering the 68k trap so initial failures and any
			// re-entrant idle path receive the same bounded five-second backoff.
			ns_m18_newworld_mount_retry.record_attempt(candidate, ticks);
			const unsigned attempt = ns_m18_newworld_mount_retry.attempts(candidate);
			M68kRegisters r = {};
			r.d[0] = (uint16)candidate.drive;
			r.a[0] = 7; // diskEvt
			Execute68kTrap(0xa02f, &r); // PostEvent()
			fprintf(stderr,
				"[DISK] NewWorld diskEvt drive=%d refnum=%d result=%d attempt=%u/%u (#332)\n",
				candidate.drive, candidate.refnum, (int16)r.d[0], attempt,
				(unsigned)NsM18DiskMountRetryState::kMaxAttempts);
		}
	}
}

void ns_m18_disk_newworld_mount_reset(void)
{
	ns_m18_newworld_mount_retry.reset();
	ns_m18_newworld_mount_last_second = 0xffffffff;
}

void ns_m18_disk_dump_boot_vcb_acceptance(void)
{
	const char *e = getenv("NS_M18_ATA_ACCEPT");
	const char *queue_dump = getenv("NS_M18_ATA_QUEUE_DUMP");
	const bool accept_enabled = e && *e && strcmp(e, "0") != 0;
	const bool queue_dump_enabled = queue_dump && *queue_dump &&
		strcmp(queue_dump, "0") != 0;
	if (!accept_enabled && !queue_dump_enabled)
		return;

	const int16 boot_drive = (int16)ns_m18_read_68k_lowmem16(0x0210);
	const uint32 dqe = ns_m18_read_68k_lowmem32(0x030a);
	const uint32 unit_table = ns_m18_read_68k_lowmem32(0x011c);
	const uint32 vcb = ns_m18_read_68k_lowmem32(0x0358);
	fprintf(stderr,
	        "[ATA-ACCEPT] lowmem boot-drive=%d drvq-head=%08x unit-table=%08x vcb-head=%08x\n",
	        (int)boot_drive, dqe, unit_table, vcb);
	uint32 walk = dqe;
	for (unsigned n = 0; n < 16 &&
	     ns_m18_queue_pointer_valid(walk, dsQRefNum - dsQLink + 2); ++n) {
		fprintf(stderr,
		        "[ATA-ACCEPT-DQE] #%u qlink=%08x next=%08x qtype=%d drive=%d refnum=%d\n",
		        n + 1, walk, ReadMacInt32(walk + qLink),
		        (int)(int16)ReadMacInt16(walk + dsQType - dsQLink),
		        (int)(int16)ReadMacInt16(walk + dsQDrive - dsQLink),
		        (int)(int16)ReadMacInt16(walk + dsQRefNum - dsQLink));
		walk = ReadMacInt32(walk + qLink);
	}
	if (unit_table && ns_m18_queue_pointer_valid(unit_table, 220)) {
		const uint32 ata_handle = ReadMacInt32(unit_table + 212);
		fprintf(stderr,
		        "[ATA-ACCEPT-UNIT] refnum=-54 handle=%08x refnum=-55 handle=%08x\n",
		        ata_handle, ReadMacInt32(unit_table + 216));
		/* A refnum alone names only a Unit Table slot.  Follow the guest-owned
		 * handle while this read-only acceptance dump is armed so a sampled PB
		 * can be tied to its actual DCE/driver without mistaking whichever ATA
		 * command happens to be pending at teardown for the owner. */
		if (ns_m18_queue_pointer_valid(ata_handle, 4)) {
			const uint32 dce = ReadMacInt32(ata_handle);
			if (ns_m18_queue_pointer_valid(dce, 26)) {
				const uint32 driver = ReadMacInt32(dce);
				const uint16 flags = ReadMacInt16(dce + 4);
				const uint32 image = (flags & (1u << dRAMBased)) &&
					ns_m18_queue_pointer_valid(driver, 4)
					? ReadMacInt32(driver) : driver;
				fprintf(stderr,
				        "[ATA-ACCEPT-DCE] refnum=%d dce=%08x driver=%08x image=%08x "
				        "flags=%04x position=%08x storage=%08x\n",
				        (int)(int16)ReadMacInt16(dce + 24), dce,
				        driver, image, (unsigned)flags,
				        ReadMacInt32(dce + 16), ReadMacInt32(dce + 20));
			} else
				fprintf(stderr,
				        "[ATA-ACCEPT-DCE] refnum=-54 UNAVAILABLE invalid-dce=%08x\n",
				        dce);
		} else
			fprintf(stderr,
			        "[ATA-ACCEPT-DCE] refnum=-54 UNAVAILABLE invalid-handle=%08x\n",
			        ata_handle);
	}
	walk = vcb;
	uint32 ata_boot_vcb = 0;
	uint32 atapi_boot_vcb = 0;
	for (unsigned n = 0; n < 16 && ns_m18_queue_pointer_valid(walk, 0x4c); ++n) {
		const uint16 walk_sig = ReadMacInt16(walk + 0x08);
		const int16 walk_drive = (int16)ReadMacInt16(walk + 0x48);
		const int16 walk_refnum = (int16)ReadMacInt16(walk + 0x4a);
		fprintf(stderr,
		        "[ATA-ACCEPT-VCB] #%u ptr=%08x next=%08x sig=%04x drive=%d refnum=%d\n",
		        n + 1, walk, ReadMacInt32(walk + qLink),
		        (unsigned)walk_sig, (int)walk_drive, (int)walk_refnum);
		// DELIBERATELY still 0x4244 only, unlike the mount checks elsewhere in
		// this file.  These two do not ask "is a volume mounted here?" -- they
		// identify the BOOT volume by drive number (8 = ATA, 4/-53 = ATAPI), and
		// the volume Mac OS 9 boots from is HFS Standard by construction on every
		// image we build.  Widening a boot-volume identification to accept HFS
		// Plus is a separate change with its own risk, and it has not been
		// measured; the ATAPI arm in particular would then also match a mounted
		// HFS Plus CD.  Leave it exact until a boot from HFS Plus is a real case.
		if (!ata_boot_vcb && walk_sig == kVcbSigHfsStandard && walk_drive == 8)
			ata_boot_vcb = walk;
		if (!atapi_boot_vcb && walk_sig == kVcbSigHfsStandard && walk_drive == 4 &&
		    walk_refnum == -53)
			atapi_boot_vcb = walk;
		walk = ReadMacInt32(walk + qLink);
	}
	if (!ns_m18_queue_pointer_valid(vcb, 0x4c)) {
		fprintf(stderr, "[ATA-ACCEPT] boot-vcb=FAIL ptr=%08x\n", vcb);
		return;
	}
	const uint32 boot_vcb = ata_boot_vcb ? ata_boot_vcb : vcb;
	const uint16 sig = ReadMacInt16(boot_vcb + 0x08);
	const int16 drive = (int16)ReadMacInt16(boot_vcb + 0x48);
	const int16 refnum = (int16)ReadMacInt16(boot_vcb + 0x4a);
	fprintf(stderr,
	        "[ATA-ACCEPT] boot-vcb=%s ptr=%08x sig=%04x drive=%d refnum=%d\n",
	        ata_boot_vcb ? "PASS" : "FAIL",
	        boot_vcb, (unsigned)sig, (int)drive, (int)refnum);
	if (atapi_boot_vcb)
		fprintf(stderr,
		        "[ATAPI-ACCEPT] boot-vcb=PASS ptr=%08x sig=%04x drive=%d refnum=%d\n",
		        atapi_boot_vcb,
		        (unsigned)ReadMacInt16(atapi_boot_vcb + 0x08),
		        (int)(int16)ReadMacInt16(atapi_boot_vcb + 0x48),
		        (int)(int16)ReadMacInt16(atapi_boot_vcb + 0x4a));
}

void ns_m18_disk_newworld_mount_tick(void)
{
	if (!ns_m18_newworld_mount_enabled())
		return;

	// Called only from Process Manager idle. Use the guest's real 60 Hz clock to
	// retain the disk model's established 1 Hz notification cadence.
	const uint32 ticks = ns_m18_read_68k_lowmem32(0x016a);
	const uint32 second = ticks / 60;
	if (second == ns_m18_newworld_mount_last_second)
		return;
	ns_m18_newworld_mount_last_second = second;
	ns_m18_mount_newworld_sibling_volumes(ticks);
}

void DiskInterrupt(void)
{
	if (!acc_run_called)
		return;

	mount_mountable_volumes();
}


// ============================================================================
// #1010 supplementary-volume support for the NewWorld native-display profile
// ============================================================================
//
// The NewWorld native-display profile runs Apple's real ATA stack, so nothing
// here owns the boot volume.  These three entry points let a caller present ONE
// extra host HFS image through this driver alongside it.  The mechanism they
// serve (InstallDiskClassicNW(), rom_patches.cpp) is unchanged; what was missing
// was a way to name the volume, an icon, and a refnum that is genuinely free.
//
// Measured under #1009/#1010: the guest issues Control(65 accRun) to this driver
// of its own accord, mount_mountable_volumes() posts the diskEvt, the volume
// mounts, and the guest's Desktop Manager builds real Desktop DB/DF files on it.

// A drive already attached under this host path, or drives.end().  The path is
// how the RPC layer names a volume, so a repeated attach cannot double-open one
// image and hand the guest two drive-queue entries for the same bytes.
static drive_vec::iterator find_drive_by_path(const char *path)
{
	drive_vec::iterator info, end = drives.end();
	for (info = drives.begin(); info != end; ++info)
		if (!info->path.empty() && info->path == path)
			return info;
	return end;
}

bool DiskAttachHostVolume(const char *path, bool read_only)
{
	if (path == NULL || path[0] == 0) {
		fprintf(stderr, "[DISK-CLASSIC] attach REFUSED: empty path\n");
		return false;
	}
	if (find_drive_by_path(path) != drives.end()) {
		fprintf(stderr, "[DISK-CLASSIC] attach REFUSED: '%s' is already attached\n", path);
		return false;
	}

	void *fh = Sys_open(path, read_only);
	if (fh == NULL) {
		fprintf(stderr, "[DISK-CLASSIC] attach FAILED: Sys_open('%s', %s) returned NULL\n",
		        path, read_only ? "read-only" : "read-write");
		return false;
	}
	const bool effective_ro = SysIsReadOnly(fh);

	// Reuse an EMPTY DRIVE left behind by a detach rather than adding another
	// one.  Detach keeps the drive queue element (see DiskDetachHostVolume), so
	// without this every attach/detach cycle would strand one more drive in the
	// guest's queue and burn a drive number.
	drive_vec::iterator empty, end = drives.end();
	for (empty = drives.begin(); empty != end; ++empty)
		if (empty->fh == NULL && empty->status != 0 && empty->path.empty())
			break;
	if (empty != end) {
		empty->fh = fh;
		empty->read_only = effective_ro;
		empty->path = path;
		empty->host_window = false;
		disk_profile_generation++;
		fprintf(stderr, "[DISK-CLASSIC] attached '%s' (%s) into the empty drive %d left by "
		        "an earlier detach; awaiting re-present\n", path,
		        effective_ro ? "read-only" : "read-write", empty->num);
		return true;
	}

	disk_drive_info attached(fh, effective_ro);
	// -1, never 0: 0 is a real drive number, and until the idle seam runs
	// disk_install_drive() this entry has no DrvSts to answer a request with.
	attached.num = -1;
	attached.path = path;
	drives.push_back(attached);
	// A phase spanning a topology change cannot attribute I/O to a stable source.
	disk_profile_generation++;
	fprintf(stderr, "[DISK-CLASSIC] attached '%s' (requested %s, effective %s); "
	        "drives=%u driver_open=%d\n", path, read_only ? "read-only" : "read-write",
	        effective_ro ? "read-only" : "read-write", (unsigned)drives.size(),
	        (int)disk_driver_opened);
	return true;
}

bool DiskDriverIsOpen(void)
{
	return disk_driver_opened;
}

bool DiskRestoreEmptyDriver(int16 refnum)
{
	// An open DCE proves nothing about the identity or registration of
	// individual media. Never synthesize drive numbers or DrvSts pointers.
	if (disk_driver_opened || !drives.empty() || refnum >= 0 || refnum == DiskRefNum)
		return false;
	DiskDrvrRefNum = refnum;
	disk_driver_opened = true;
	return true;
}

// #169: guest reads made while completing a snapshot restore.
//
// WHY NOT ReadMacInt*: with Coherent Memory and guest VM on, a host access is
// translated through the guest's map only on the CPU thread inside an
// EmulOp/native-op handler (ns_xlate_hle_scope, vm.hpp).  Outside one, what
// ReadMacInt* does with a Mac OS logical address depends on the address
// (vm.hpp, the low-memory alias branch): below ns_xlate_static_low_end it
// reads the low-memory alias; from there to 0x00c00000 it resolves through
// ns_xlate_host_tail() and FAIL-STOPS the run if the page list cannot answer;
// at or above 0x00c00000 XLATE does not translate it and it reads the frame
// of that number.  None of the three is acceptable for a system-heap
// pointer read at restore completion (CPU thread, before any guest
// instruction, no scope) or from another thread: the first is not where the
// heap lives, the second turns a refusable condition into a stop, the third
// is the wrong page.  ns_xlate_host_thread_pa() resolves a Mac OS logical
// address through the NanoKernel page list on any thread, with no scope and
// no trapping MSR; disk_repair.cpp's rp_u8() is the precedent.  Its answers:
//   > 0  resolved, read the physical frame;
//   = 0  nothing to translate (unarmed, or low memory below 0x3000);
//   < 0  not resident / not resolvable: FAIL, never fall back to a flat read.
// Inside a scope ON THE CPU THREAD (the idle tick) the ordinary accessor is
// already translated and stays in use.  The thread test matters: the scope
// flag is one global, so another thread (RPC volume list, a save) can see it
// set while the CPU is in a handler, and the translated accessor is CPU-thread
// only (ns_xlate_hle_host answers NULL elsewhere and the access goes flat).
// With XLATE unarmed (guest VM off, Routed Memory) the resolver answers 0 and
// every caller reads exactly as it did before this function existed.  Low
// memory goes through the one alias-aware reader the queue walkers above use,
// so every caller sees the same UTableBase/DrvQHdr.
#if EMULATED_PPC
extern "C" int ns_xlate_host_thread_pa(uint32_t ea, uint32_t *pa) __attribute__((weak));
extern "C" volatile uint32_t ns_xlate_hle_scope __attribute__((weak));
extern "C" bool ns_cpu_execution_tls_active(void) __attribute__((weak));
#endif
bool DiskRestoreReadGuest(uint32 addr, uint8 *out, uint32 len)
{
	for (uint32 i = 0; i < len; ++i) {
		const uint32 a = addr + i;
		if (a < addr)
			return false;		// wrapped
		if (a < 0x3000) {
			out[i] = ns_m18_read_68k_lowmem8(a);
			continue;
		}
#if EMULATED_PPC
		const bool in_scope = &ns_xlate_hle_scope != NULL && ns_xlate_hle_scope != 0 &&
			ns_cpu_execution_tls_active != NULL && ns_cpu_execution_tls_active();
		if (!in_scope && ns_xlate_host_thread_pa != NULL) {
			uint32_t pa = 0;
			const int r = ns_xlate_host_thread_pa(a, &pa);
			if (r < 0)
				return false;
			if (r > 0) {
				out[i] = (uint8)vm_phys_read_memory_1(pa);
				continue;
			}
		}
#endif
		out[i] = (uint8)ReadMacInt8(a);
	}
	return true;
}

bool DiskRestoreBindDriver(int16 refnum, uint32 dce, char *err, unsigned err_size)
{
	if (err != NULL && err_size > 0)
		err[0] = 0;
	// Same refnum bound as DiskRestoreEmptyDriver(): the NewWorld install never
	// takes unit 62, so -63 here would name somebody else's driver.
	if (disk_driver_opened || refnum >= 0 || refnum == DiskRefNum) {
		snprintf(err, err_size, "driver already open or refnum %d not restorable", (int)refnum);
		return false;
	}
	if (drives.size() != 1 || drives[0].fh == NULL || drives[0].status != 0 ||
	    drives[0].num > 0 || drives[0].host_window) {
		snprintf(err, err_size, "expected exactly one unregistered host volume, have %u",
		         (unsigned)drives.size());
		return false;
	}
	disk_drive_info &info = drives[0];

	// Every guest read goes through DiskRestoreReadGuest(); one unresolvable
	// byte refuses the whole bind rather than letting a zero stand in for it.
	bool readable = true;
	uint32 unreadable_at = 0;
	const auto rd = [&](uint32 addr, uint32 bytes) -> uint32 {
		uint8 b[4] = { 0, 0, 0, 0 };
		if (readable && !DiskRestoreReadGuest(addr, b, bytes)) {
			readable = false;
			unreadable_at = addr;
		}
		uint32 v = 0;
		for (uint32 i = 0; i < bytes; ++i)
			v = (v << 8) | b[i];
		return readable ? v : 0;
	};

	// Our drive queue elements carry the owner's refnum.  So can ExtFS's Unix
	// element (single-owner labelling, #38), which its FSID tells apart, and so
	// does the EMPTY element a detach leaves behind (DiskDetachHostVolume keeps
	// the element and clears dsDiskInPlace).  Neither is this volume.
	const uint32 span = dsQFSID - dsQLink + 2;
	const uint32 head = rd(0x030a, 4);
	if (!readable || !ns_m18_queue_pointer_valid(head, span)) {
		snprintf(err, err_size, "drive queue unreadable (head=0x%08x)", (unsigned)head);
		return false;
	}
	uint32 status = 0;
	unsigned found = 0;
	uint32 dqe = head;
	// The flag bytes read below sit BEFORE the queue link, so each element is
	// validated from its record base for the whole DrvSts before any read.  A
	// walk that does not end on a nil link (bad pointer, or the 128 cap) is
	// refused outright: a truncated walk could hide a second candidate.
	int walked = 0;
	for (; walked < 128 && readable && dqe != 0; ++walked) {
		const uint32 base = dqe - dsQLink;
		if (dqe < dsQLink || !ns_m18_queue_pointer_valid(base, SIZEOF_DrvSts))
			break;
		if ((int16)rd(base + dsQRefNum, 2) == refnum &&
		    rd(base + dsQFSID, 2) != EMULATOR_ID_2 &&
		    rd(base + dsDiskInPlace, 1) != 0) {
			status = base;
			found++;
		}
		dqe = rd(dqe + qLink, 4);
	}
	if (readable && dqe != 0) {
		snprintf(err, err_size, "drive queue not walkable (element 0x%08x after %d)",
		         (unsigned)dqe, walked);
		return false;
	}
	if (readable && found != 1) {
		snprintf(err, err_size, "%u occupied drive queue element(s) carry refnum %d, "
		         "need exactly 1", found, (int)refnum);
		return false;
	}

	const int16 drive = (int16)rd(status + dsQDrive, 2);
	const uint32 installed = rd(status + dsInstalled, 1);
	const uint32 in_place = rd(status + dsDiskInPlace, 1);
	// Nonzero, not a bit: disk_install_drive() writes 0x80, DiskMountVolume() 0xff.
	const bool guest_protected = rd(status + dsWriteProt, 1) != 0;
	const uint32 guest_blocks = (rd(status + dsDriveS1, 2) << 16) | rd(status + dsDriveSize, 2);
	const bool need_time = (rd(dce + dCtlFlags, 2) & 0x2000) != 0;

	// Does a VCB already name this drive?  A session saved after the install
	// but before the guest mounted the volume has none, and the diskEvt the
	// driver still owed it lived only in the host flag restored below.
	// BOUND: "never mounted yet" and "unmounted in the guest before the save"
	// look the same from here.  A fixed disk keeps dsDiskInPlace == 8 in both,
	// and whether an already-posted diskEvt was consumed is not recorded.  So
	// a volume that was unmounted (but not detached) before the save mounts
	// again after restore.  That matches this driver while running: Control(7)
	// on a fixed disk re-posts the diskEvt. A volume detached by the host
	// is unaffected because its empty element was excluded above.
	bool has_vcb = false;
	uint32 vcb = rd(0x0358, 4);
	for (int n = 0; n < 128 && readable && ns_m18_queue_pointer_valid(vcb, 0x4c); ++n) {
		if ((int16)rd(vcb + 0x48, 2) == drive) {
			has_vcb = true;
			break;
		}
		vcb = rd(vcb + qLink, 4);
	}
	if (!readable) {
		snprintf(err, err_size, "guest memory at 0x%08x is not resolvable", (unsigned)unreadable_at);
		return false;
	}

	// The restore inventory check already told the snapshot "medium present"
	// from the host file alone (it ran before any of this could be read), so
	// the guest's own dsDiskInPlace is checked hard here, not assumed.
	const bool fixed = SysIsFixedDisk(info.fh);
	if (drive <= 0 || installed != 1 || in_place == 0 ||
	    (in_place == 8) != fixed || !(fixed || SysIsDiskInserted(info.fh))) {
		snprintf(err, err_size, "drive %d not installed with a medium matching the host "
		         "(installed=%u inPlace=%u host_fixed=%d)", (int)drive,
		         (unsigned)installed, (unsigned)in_place, (int)fixed);
		return false;
	}
	if (guest_protected != info.read_only) {
		snprintf(err, err_size, "drive %d write protection differs (host %s)", (int)drive,
		         info.read_only ? "read-only" : "read-write");
		return false;
	}
	// Geometry is recomputed on a copy so a refusal leaves the backend untouched.
	disk_drive_info probe = info;
	find_hfs_partition(probe);
	if (guest_blocks != probe.num_blocks) {
		snprintf(err, err_size, "drive %d size differs: guest=%u host=%u blocks", (int)drive,
		         (unsigned)guest_blocks, (unsigned)probe.num_blocks);
		return false;
	}

	// Fields of the existing element only: the drives vector is never resized
	// here (the RPC volume list reads it from another thread).
	info.start_byte = probe.start_byte;
	info.num_blocks = probe.num_blocks;
	info.io_bytes = probe.io_bytes;
	info.status = status;
	info.num = drive;
	info.to_be_mounted = !has_vcb;
	DiskDrvrRefNum = refnum;
	disk_driver_opened = true;
	// Control(accRun) clears dNeedTime in the DCE when it runs (disk_control_impl),
	// so the saved DCE says whether the guest had already issued it.
	acc_run_called = !need_time;
	fprintf(stderr, "[DISK-CLASSIC] restore BOUND '%s' drive=%d refnum=%d blocks=%u %s "
	        "DrvSts=0x%08x vcb=%d accRun=%d\n", info.path.c_str(), (int)drive, (int)refnum,
	        (unsigned)info.num_blocks, info.read_only ? "read-only" : "read-write",
	        (unsigned)status, (int)has_vcb, (int)acc_run_called);
	return true;
}

void DiskResetGuestDriverState(bool clear_relocated_icon)
{
	// #3360: same-PID Restart wipes guest RAM, invalidating every Gen-1
	// DrvSts/DQE pointer (info->status), drive number, driver refnum, and
	// StartLib/Gestalt latch. Clearing drives[] here prevents
	// DiskVolumeStateAt() from reading wiped Gen-2 RAM and prevents
	// DiskInstallPendingDrives() from calling DiskRepresentDrive() on a stale
	// Gen-1 status pointer after a pre-Restart detach + Gen-2 runtime re-attach.
	disk_driver_opened = false;
	acc_run_called = false;
	DiskDrvrRefNum = DiskRefNum;
	if (clear_relocated_icon)
		DiskIconAddr = 0;
	disk_startlib_regentry = 0;
	disk_boot_gestalt_declined = false;
	for (drive_vec::iterator info = drives.begin(); info != drives.end(); ++info) {
		info->status = 0;
		info->num = -1;
		info->to_be_mounted = false;
	}
}

int DiskVolumeCount(void)
{
	return (int)drives.size();
}

static void disk_fill_volume_state(const disk_drive_info &info, DiskVolumeState *out)
{
	memset(out, 0, sizeof(*out));
	snprintf(out->path, sizeof(out->path), "%s", info.path.c_str());
	out->drive = info.status ? (int16)info.num : (int16)0;
	out->num_blocks = info.num_blocks;
	out->read_only = info.read_only;
	out->installed = info.status != 0;
	out->host_window = info.host_window;
	// The DrvSts is a system-heap block, so this is a Mac OS logical address,
	// and this function is reached from three contexts that need three
	// different accessors: the idle seam (CPU thread, inside an HLE scope), a
	// save or park-and-resave (CPU thread at restore completion with no scope,
	// or the saving thread), and the RPC volume list (another thread while the
	// guest runs).  DiskRestoreReadGuest() picks the right one for each, and
	// with XLATE unarmed it is the same ReadMacInt8 as before.  #169 made this
	// matter: after a restore bind `status` is set before any scope has been
	// opened, and a misread here would save the disk as not mounted.  A byte
	// the guest map cannot resolve reports "not in place"; it never falls back
	// to a flat read.
	uint8 in_place = 0;
	out->disk_in_place = info.status != 0 &&
		DiskRestoreReadGuest(info.status + dsDiskInPlace, &in_place, 1) && in_place != 0;
	out->host_media_present = info.fh != NULL &&
		(SysIsFixedDisk(info.fh) || SysIsDiskInserted(info.fh));
}

bool DiskVolumeStateAt(int index, DiskVolumeState *out)
{
	if (out == NULL || index < 0 || (size_t)index >= drives.size())
		return false;
	disk_fill_volume_state(drives[index], out);
	return true;
}

bool DiskVolumeStateForPath(const char *path, DiskVolumeState *out)
{
	if (out == NULL || path == NULL || path[0] == 0)
		return false;
	drive_vec::iterator info = find_drive_by_path(path);
	if (info == drives.end())
		return false;
	disk_fill_volume_state(*info, out);
	return true;
}

int DiskInstallPendingDrives(void)
{
	if (!disk_driver_opened)
		return 0;			// DiskOpen() will pick them up itself
	int installed = 0;
	drive_vec::iterator info, end = drives.end();
	for (info = drives.begin(); info != end; ++info) {
		if (info->fh == NULL)
			continue;
		if (info->status != 0) {
			// An empty drive that has just been re-filled by an attach: the
			// drive queue element is already there, so this is a re-present,
			// not an install.
			if (!info->host_window && !ReadMacInt8(info->status + dsDiskInPlace)) {
				fprintf(stderr, "[DISK-CLASSIC] runtime attach '%s': re-presenting the "
				        "existing drive %d\n", info->path.c_str(), info->num);
				if (DiskRepresentDrive((int16)info->num))
					installed++;
			}
			continue;
		}

		info->num = FindFreeDriveNumber(1);
		info->to_be_mounted = false;
		if (!disk_install_drive(*info)) {
			// Nothing was published: without a DrvSts there is no drive queue
			// element and no geometry, so the entry stays exactly as pending as
			// it was.  Say so rather than leave a silent half-attach.
			fprintf(stderr, "[DISK-CLASSIC] runtime attach '%s': NewPtrSysClear(DrvSts) "
			        "FAILED - drive NOT added, still pending\n", info->path.c_str());
			info->num = -1;
			continue;
		}
		fprintf(stderr, "[DISK-CLASSIC] runtime attach '%s': drive=%d refnum=%d blocks=%u "
		        "%s\n", info->path.c_str(), info->num, (int)DiskDrvrRefNum,
		        (unsigned)info->num_blocks, info->read_only ? "read-only" : "read-write");

		// The runtime RPC owner synchronously asks the guest File Manager to mount
		// after this function returns. Clear the legacy interrupt flag here so it
		// cannot leave a second diskEvt queued after that mount; #332 remains the
		// bounded fallback if the VCB is absent on a later idle pass.
		if (info->to_be_mounted) {
			info->to_be_mounted = false;
			fprintf(stderr, "[DISK-CLASSIC] runtime attach '%s': drive=%d ready for "
			        "guest PBMountVol\n", info->path.c_str(), info->num);
		} else {
			fprintf(stderr, "[DISK-CLASSIC] runtime attach '%s': drive=%d has NO medium "
			        "in place - no diskEvt posted\n", info->path.c_str(), info->num);
		}
		installed++;
	}
	return installed;
}

bool DiskDetachHostVolume(const char *path, bool *live_vcb_out)
{
	if (live_vcb_out != NULL)
		*live_vcb_out = false;
	if (path == NULL || path[0] == 0)
		return false;
	drive_vec::iterator info = find_drive_by_path(path);
	if (info == drives.end())
		return false;

	if (info->status != 0) {
		// REFUSE while a VCB names this drive.  Taking the medium away from under
		// a mounted volume leaves the File Manager holding a VCB for storage it
		// can no longer reach; the caller unmounts first.
		char name[32];
		if (DiskFindVolumeForDrive((int16)info->num, name, sizeof(name))) {
			if (live_vcb_out != NULL)
				*live_vcb_out = true;
			fprintf(stderr, "[DISK-CLASSIC] detach REFUSED '%s': drive=%d still carries "
			        "the mounted volume '%s'\n", path, info->num, name);
			return false;
		}

		// THE DRIVE QUEUE ELEMENT STAYS.  Detach takes the MEDIUM away and leaves
		// an empty drive behind, which is what a removable drive does anyway.
		//
		// WHY NOT _Dequeue, the inverse of the _AddDrive that put it there: the
		// historical #1013 experiment accidentally called 0xA96F (_Enqueue), not
		// 0xA96E (_Dequeue).  Re-enqueueing the linked DQE made a one-element cycle;
		// the zero-initialized D0 was not a result because _Enqueue returns void.
		// Retaining and reusing the DQE is nevertheless the removable-drive
		// contract: detach removes the medium, not the drive that can accept it.
		WriteMacInt8(info->status + dsDiskInPlace, 0);
		fprintf(stderr, "[DISK-CLASSIC] detached '%s' drive=%d - medium removed, the "
		        "drive queue element stays (empty drive, DrvSts 0x%08x reusable)\n",
		        path, info->num, (unsigned)info->status);
	} else {
		fprintf(stderr, "[DISK-CLASSIC] detached '%s' (never installed - no drive queue "
		        "element existed)\n", path);
	}

	info->close_fh();
	info->fh = NULL;
	info->host_window = false;
	info->to_be_mounted = false;
	info->num_blocks = 0;
	info->io_bytes = 0;
	info->start_byte = 0;
	info->path.clear();
	if (info->status == 0)
		drives.erase(info);		// nothing was ever published for it
	disk_profile_generation++;
	return true;
}

bool DiskRepresentDrive(int16 drive)
{
	drive_vec::iterator info, end = drives.end();
	for (info = drives.begin(); info != end; ++info) {
		if (info->status == 0 || info->num != (int)drive)
			continue;
		if (info->fh == NULL) {
			// An empty drive left by a detach. There is no medium to announce,
			// and posting a diskEvt for one would make Mac OS try to mount
			// storage that is not there.
			fprintf(stderr, "[DISK-CLASSIC] re-present REFUSED: drive %d is empty "
			        "(detached); attach an image to it first\n", (int)drive);
			return false;
		}

		// Re-read geometry: the host may have rewritten the image, and a stale
		// dsDriveSize would let the File Manager address blocks that moved.
		find_hfs_partition(*info);
		WriteMacInt16(info->status + dsDriveSize, info->num_blocks & 0xffff);
		WriteMacInt16(info->status + dsDriveS1, info->num_blocks >> 16);
		WriteMacInt8(info->status + dsWriteProt, info->read_only ? 0x80 : 0);

		// B5: re-assert dsDiskInPlace; this function does not post diskEvt or mount.
		// The writable-volume RPC window-close owner calls ns_vol_mount_drive() after
		// this returns, so the guest File Manager receives PBMountVol. Standalone
		// callers get only this re-presentation. NOT an eject: on this driver
		// DiskControl(7) clears dsDiskInPlace with nothing to put it back, after
		// which every PBMountVol returns -65 for the rest of the boot.
		WriteMacInt8(info->status + dsDiskInPlace,
		             SysIsFixedDisk(info->fh) ? 8 : 1);
		// A detached medium leaves its DQE in place, so #332's retry identity is
		// unchanged across re-attach.  Retire only this host-authorized presentation's
		// old budget; otherwise retries spent while the prior VCB was absent can make
		// a genuinely new medium episode look permanently exhausted (#1014).
		NsM18DiskMountKey mount_key = {
			(int16)info->num,
			(int16)DiskDrvrRefNum
		};
		// Retire any prior episode. The RPC owner issues PBMountVol immediately
		// after this returns; if that produces no VCB, #332 begins a fresh bounded
		// fallback episode on its next queue walk.
		ns_m18_newworld_mount_retry.forget(mount_key);
		fprintf(stderr, "[DISK-CLASSIC] re-presented drive=%d blocks=%u; awaiting "
		        "guest PBMountVol\n", info->num, (unsigned)info->num_blocks);
		return true;
	}
	fprintf(stderr, "[DISK-CLASSIC] re-present REFUSED: drive %d is not one of ours\n",
	        (int)drive);
	return false;
}

bool DiskSetHostWriteWindow(int16 drive, bool open)
{
	drive_vec::iterator info, end = drives.end();
	for (info = drives.begin(); info != end; ++info) {
		if (info->status == 0 || info->num != (int)drive)
			continue;
		if (open) {
			// Taken under the block lock so host_window cannot flip between a
			// DiskPrime() check and its Sys_read/Sys_write. Release the host
			// file handle (and its macOS O_EXLOCK) on runtime-managed drives so
			// hdiutil-based host tools (native-hfsplus.py) can attach the image
			// read-write during the coherence window instead of failing EAGAIN.
			void *to_close = NULL;
			pthread_mutex_lock(&disk_block_io_mutex);
			info->host_window = true;
			if (!info->path.empty()) {
				to_close = info->fh;
				info->fh = NULL;
			}
			pthread_mutex_unlock(&disk_block_io_mutex);
			if (to_close != NULL)
				Sys_close(to_close);
			fprintf(stderr, "[DISK-CLASSIC] host write window OPEN on drive=%d\n",
			        info->num);
			return true;
		}
		void *reopened = info->fh;
		if (reopened == NULL && !info->path.empty()) {
			reopened = Sys_open(info->path.c_str(), info->read_only);
			if (reopened == NULL) {
				fprintf(stderr, "[DISK-CLASSIC] host write window CLOSE FAILED on "
				        "drive=%d: cannot reopen '%s'\n", info->num, info->path.c_str());
				return false;
			}
			if (!info->read_only && SysIsReadOnly(reopened)) {
				fprintf(stderr, "[DISK-CLASSIC] host write window CLOSE FAILED on "
				        "drive=%d: '%s' reopened read-only\n", info->num, info->path.c_str());
				Sys_close(reopened);
				return false;
			}
		}
		pthread_mutex_lock(&disk_block_io_mutex);
		info->fh = reopened;
		info->host_window = false;
		pthread_mutex_unlock(&disk_block_io_mutex);
		fprintf(stderr, "[DISK-CLASSIC] host write window CLOSED on drive=%d\n",
		        info->num);
		return true;
	}
	return false;
}

uint64 DiskHostWindowRefusals(void)
{
	return disk_host_window_refusals;
}

void DiskBlockIoLock(void)
{
	pthread_mutex_lock(&disk_block_io_mutex);
}

void DiskBlockIoUnlock(void)
{
	pthread_mutex_unlock(&disk_block_io_mutex);
}

uint32 DiskRelocateIcon(void)
{
	if (DiskIconAddr) {
		// Already published — by PatchROM() on a profile with a ROM stub slot, or
		// by an earlier call here.  Never allocate a second copy.
		fprintf(stderr, "[DISK-CLASSIC] DiskIconAddr already set to 0x%08x - reused\n",
		        (unsigned)DiskIconAddr);
		return DiskIconAddr;
	}

	M68kRegisters r = {};
	r.d[0] = sizeof(DiskIcon);
	Execute68kTrap(0xa71e, &r);		// NewPtrSysClear()
	if (r.a[0] == 0) {
		fprintf(stderr, "[DISK-CLASSIC] icon NewPtrSysClear(%u) FAILED - "
		        "DiskIconAddr stays 0, the volume will mount with an empty icon box\n",
		        (unsigned)sizeof(DiskIcon));
		return 0;
	}
	Host2Mac_memcpy(r.a[0], DiskIcon, sizeof(DiskIcon));
	DiskIconAddr = (uint32)r.a[0];
	fprintf(stderr, "[DISK-CLASSIC] DiskIconAddr relocated to guest RAM 0x%08x (%u bytes)\n",
	        (unsigned)DiskIconAddr, (unsigned)sizeof(DiskIcon));
	return DiskIconAddr;
}

int DiskGuestHfsVolumeCount(void)
{
	// VCBQHdr.qHead = LM 0x358, same cell and same reader the #332 producer uses.
	const uint32 head = ns_m18_read_68k_lowmem32(0x0358);
	if (!ns_m18_queue_pointer_valid(head, 0x4c))
		return -1;		// cannot measure — deliberately NOT 0

	int count = 0;
	uint32 vcb = head;
	for (int n = 0; n < 128 && ns_m18_queue_pointer_valid(vcb, 0x4c); ++n) {
		if (ns_disk_vcb_is_mounted_volume(ReadMacInt16(vcb + 0x08)))
			++count;
		vcb = ReadMacInt32(vcb + qLink);
	}
	return count;
}

// Copy a VCB's Pascal volume name (offset 0x2c) out as a C string.
static void ns_disk_read_vcb_name(uint32 vcb, char *out, unsigned out_size)
{
	if (out_size == 0)
		return;
	unsigned len = ReadMacInt8(vcb + 0x2c);
	if (len > 27)
		len = 27;
	if (len > out_size - 1)
		len = out_size - 1;
	unsigned i;
	for (i = 0; i < len; i++)
		out[i] = (char)ReadMacInt8(vcb + 0x2d + i);
	out[i] = 0;
}

// #1650: find the drive-queue element carrying `refnum`.  Same bounded, alias-aware walk as
// DiskDumpVolumeQueues() below; read-only, no traps.  Returns false when the queue cannot be
// read OR no element carries the refnum - the caller treats both as "do not install".
bool DiskFindDriveQueueRefNum(int16 refnum, int16 *drive_out)
{
	const uint32 dqe_head = ns_m18_read_68k_lowmem32(0x030a);
	uint32 dqe = dqe_head;
	for (int n = 0; n < 32 && ns_m18_queue_pointer_valid(dqe, dsQRefNum - dsQLink + 2); ++n) {
		const uint32 base = dqe - dsQLink;
		if ((int16)ReadMacInt16(base + dsQRefNum) == refnum) {
			if (drive_out)
				*drive_out = (int16)ReadMacInt16(base + dsQDrive);
			return true;
		}
		dqe = ReadMacInt32(dqe + qLink);
	}
	return false;
}

void DiskDumpVolumeQueues(const char *tag)
{
	// DrvQHdr.qHead = LM 0x30a, VCBQHdr.qHead = LM 0x358 - the same cells and the
	// same alias-aware reader the shipped #332 producer uses.
	const uint32 dqe_head = ns_m18_read_68k_lowmem32(0x030a);
	if (!ns_m18_queue_pointer_valid(dqe_head, dsQRefNum - dsQLink + 2)) {
		fprintf(stderr, "[DISK-CLASSIC] %s DrvQ CANNOT MEASURE (head=0x%08x)\n",
		        tag, (unsigned)dqe_head);
	} else {
		uint32 dqe = dqe_head;
		for (int n = 0; n < 32 && ns_m18_queue_pointer_valid(dqe, dsQRefNum - dsQLink + 2); ++n) {
			const uint32 base = dqe - dsQLink;
			const uint32 blocks = ((uint32)ReadMacInt16(base + dsDriveS1) << 16)
			                    | ReadMacInt16(base + dsDriveSize);
			fprintf(stderr, "[DISK-CLASSIC] %s dqe#%d drive=%d refnum=%d inPlace=%d blocks=%u\n",
			        tag, n, (int)(int16)ReadMacInt16(base + dsQDrive),
			        (int)(int16)ReadMacInt16(base + dsQRefNum),
			        (int)ReadMacInt8(base + dsDiskInPlace), (unsigned)blocks);
			dqe = ReadMacInt32(dqe + qLink);
		}
	}

	const uint32 vcb_head = ns_m18_read_68k_lowmem32(0x0358);
	if (!ns_m18_queue_pointer_valid(vcb_head, 0x4c)) {
		fprintf(stderr, "[DISK-CLASSIC] %s VCBQ CANNOT MEASURE (head=0x%08x)\n",
		        tag, (unsigned)vcb_head);
		return;
	}
	uint32 vcb = vcb_head;
	for (int n = 0; n < 32 && ns_m18_queue_pointer_valid(vcb, 0x4c); ++n) {
		char name[32];
		ns_disk_read_vcb_name(vcb, name, sizeof(name));
		fprintf(stderr, "[DISK-CLASSIC] %s vcb#%d drive=%d refnum=%d sig=0x%04x name='%s'\n",
		        tag, n, (int)(int16)ReadMacInt16(vcb + 0x48),
		        (int)(int16)ReadMacInt16(vcb + 0x4a),
		        (unsigned)ReadMacInt16(vcb + 0x08), name);
		vcb = ReadMacInt32(vcb + qLink);
	}
}

bool DiskFindVolumeForDrive(int16 drive, char *name, unsigned name_size)
{
	if (name != NULL && name_size > 0)
		name[0] = 0;
	const uint32 head = ns_m18_read_68k_lowmem32(0x0358);
	if (!ns_m18_queue_pointer_valid(head, 0x4c))
		return false;		// cannot measure - NOT a measured absence

	uint32 vcb = head;
	for (int n = 0; n < 128 && ns_m18_queue_pointer_valid(vcb, 0x4c); ++n) {
		if ((int16)ReadMacInt16(vcb + 0x48) == drive
		 && ns_disk_vcb_is_mounted_volume(ReadMacInt16(vcb + 0x08))) {
			if (name != NULL)
				ns_disk_read_vcb_name(vcb, name, name_size);
			return true;
		}
		vcb = ReadMacInt32(vcb + qLink);
	}
	return false;
}

bool DiskFindVolumeForRefNum(int16 refnum, int16 *drive_out, char *name, unsigned name_size)
{
	if (name != NULL && name_size > 0)
		name[0] = 0;
	const uint32 head = ns_m18_read_68k_lowmem32(0x0358);
	if (!ns_m18_queue_pointer_valid(head, 0x4c))
		return false;

	uint32 vcb = head;
	for (int n = 0; n < 128 && ns_m18_queue_pointer_valid(vcb, 0x4c); ++n) {
		if ((int16)ReadMacInt16(vcb + 0x4a) == refnum) {
			if (drive_out != NULL)
				*drive_out = (int16)ReadMacInt16(vcb + 0x48);
			if (name != NULL)
				ns_disk_read_vcb_name(vcb, name, name_size);
			return true;
		}
		vcb = ReadMacInt32(vcb + qLink);
	}
	return false;
}

// These observers validate the complete fields they consume, including vcbFSID
// at +76. The older refnum observer cannot distinguish Unix from Work, which share
// the single owner's refnum.
static bool disk_find_shared_volume(int16 wanted_drive, int16 refnum, bool unix_volume,
                                   int16 *drive_out, char *name, unsigned name_size)
{
	if (name && name_size) name[0] = 0;
	uint32 vcb = ns_m18_read_68k_lowmem32(0x0358);
	for (int n = 0; n < 128 && ns_m18_queue_pointer_valid(vcb, 78); ++n) {
		const int16 drive = (int16)ReadMacInt16(vcb + 0x48);
		if (ns_shared_volume_matches(drive, (int16)ReadMacInt16(vcb + 0x4a),
			ReadMacInt16(vcb + 8), ReadMacInt16(vcb + 76),
				unix_volume ? drive : wanted_drive, refnum, unix_volume, EMULATOR_ID_2)) {
			if (drive_out) *drive_out = drive;
			if (name) ns_disk_read_vcb_name(vcb, name, name_size);
			return true;
		}
		vcb = ReadMacInt32(vcb + qLink);
	}
	return false;
}

bool DiskBackendsAwaitFreshRegistration(void)
{
	if (disk_driver_opened) return false;
	for (drive_vec::const_iterator info = drives.begin(); info != drives.end(); ++info)
		if (info->fh && (info->status != 0 || info->num > 0 || info->host_window)) return false;
	return true;
}

bool DiskRegisteredVolumesMatchRefNum(int16 refnum)
{
	for (drive_vec::const_iterator info = drives.begin(); info != drives.end(); ++info) {
		if (!info->fh) continue;
		if (info->host_window || info->num <= 0 ||
			!ns_m18_queue_pointer_valid(info->status, SIZEOF_DrvSts)) return false;
		uint32 dqe = ns_m18_read_68k_lowmem32(0x030a);
		bool found = false;
		for (int n = 0; n < 128 && ns_m18_queue_pointer_valid(dqe, dsQRefNum - dsQLink + 2); ++n) {
			if (dqe == info->status + dsQLink &&
				(int16)ReadMacInt16(dqe + dsQDrive - dsQLink) == info->num &&
				(int16)ReadMacInt16(dqe + dsQRefNum - dsQLink) == refnum) {
				found = true; break;
			}
			dqe = ReadMacInt32(dqe + qLink);
		}
		if (!found) return false;
	}
	return true;
}

bool DiskFindMountedVolumeForPath(const char *path, int16 refnum,
                                 int16 *drive_out, char *name, unsigned name_size)
{
	DiskVolumeState state;
	return DiskVolumeStateForPath(path, &state) && state.installed &&
		disk_find_shared_volume(state.drive, refnum, false, drive_out, name, name_size);
}

// #38: `refnum` is the label Unix must carry: the verified owner's actual unit.  A Unix
// VCB/DQE still labelled -63 while the owner is elsewhere is NOT accepted.
bool DiskFindExtfsVolume(int16 refnum, int16 *drive_out, char *name, unsigned name_size)
{
	int16 drive = 0;
	if (!disk_find_shared_volume(0, refnum, true, &drive, name, name_size)) return false;
	uint32 dqe = ns_m18_read_68k_lowmem32(0x030a);
	for (int n = 0; n < 128 && ns_m18_queue_pointer_valid(dqe, dsQFSID - dsQLink + 2); ++n) {
		if ((int16)ReadMacInt16(dqe + dsQDrive - dsQLink) == drive &&
			(int16)ReadMacInt16(dqe + dsQRefNum - dsQLink) == refnum &&
				ReadMacInt16(dqe + dsQFSID - dsQLink) == EMULATOR_ID_2) {
			if (drive_out) *drive_out = drive;
			return true;
		}
		dqe = ReadMacInt32(dqe + qLink);
	}
	return false;
}
