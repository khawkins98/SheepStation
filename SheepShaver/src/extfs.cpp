/*
 *  extfs.cpp - MacOS file system for native file system access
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
 *    Guide to the File System Manager (from FSM 1.2 SDK)
 *
 *  TODO
 *    LockRng
 *    UnlockRng
 *    (CatSearch)
 *    (MakeFSSpec)
 *    (GetVolMountInfoSize)
 *    (GetVolMountInfo)
 *    (GetForeignPrivs)
 *    (SetForeignPrivs)
 */

#include "sysdeps.h"

#include <sys/types.h>
#include <sys/stat.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifndef WIN32
#include <unistd.h>
#include <dirent.h>
#endif

#if defined __APPLE__ && defined __MACH__
#include <sys/attr.h>
#endif

#include "cpu_emulation.h"
#include "emul_op.h"
#include "main.h"
#include "disk.h"
#include "prefs.h"
#include "user_strings.h"
#include "extfs.h"
#include "extfs_defs.h"
#ifdef SHEEPSHAVER
#include "vm_guest_buffer.h"	// #1691/#1695: guest-supplied buffer pointers
#include "hle_guest_span.h"	// #1958: the rest of this file's guest pointers
#include "ns_kdp_inforec_alias.h"	// #2871: ns_coherent_vmon_active gate
#include "xlowmem.h"	// #3386: XLM_68K_R25 (68k SR/IPL saved at EmulOp entry)
#endif

/*
 *  #1958 -- resolve-or-refuse for the guest pointers ExtFSComm (fe74) and
 *  ExtFSHFS (fe75) read out of guest memory: the param block itself (read off
 *  the 68k stack by the EmulOp), ioNamePtr / ppNamePtr, ioBuffer, and the FCB,
 *  WDCB and VCB pointers the File Manager utility routines hand back.
 *
 *  WHY (technical): every one of them is dereferenced through a flat accessor,
 *  which resolves an EA via pml_live_consult_ea() and uses it unchanged when the
 *  consult cannot see a translation.  Under guest VM-on such a pointer can be a
 *  legal logical address above RAMSize (#1691: 0x102d5e00 in this file's icon
 *  path; #1758: 0x102d64e8 one page along), and the flat access then walks off
 *  the NATMEM mapping.  fe75 arrives 149-273 times per VM-on desktop run (32
 *  retained logs, #1883 depth-1 HIST) through these sites; no fault has been
 *  recorded in them yet, so the exposure is SUSPECTED, not measured.
 *  WHY (plain): the Finder browses our 'Unix' volume a few hundred times per
 *  boot and hands us addresses we look up the wrong way; the first one we cannot
 *  find would kill the emulator.  With this, it gets an error for that one call.
 *
 *  Two shapes (hle_guest_span.h): extfs_fields_ok() admits a record whose fields
 *  the code below keeps reading with its ORIGINAL per-field accessors (it only
 *  proves every page resolves); extfs_span() returns one host pointer for bytes
 *  that host code walks as a block (strings, memcpy, read()/write()).
 *
 *  REFUSAL = an error the same call already returns on another path: paramErr
 *  for a param block or buffer we cannot serve, rfNumErr for an FCB, the call's
 *  own result for a WDCB, and the icon site's afpItemNotFound is unchanged.  It
 *  is not a finding that the pointer is bogus.
 *
 *  OPT-OUT (NS_M18_HLE_GUEST_BUFFER_XLATE=0, retained temporarily): fields_ok
 *  admits everything and extfs_span returns Mac2HostAddr(addr), i.e. the flat
 *  pointer the original lines computed.  SEMANTICALLY unchanged, not
 *  byte-identical: a block copy that used vm_memcpy now uses memcpy on the
 *  width-0 pointer, which differs only for a copy straddling the default-off
 *  #1620 EDP forge page.
 *
 *  NOT COVERED HERE: fs_data (our own NewPtrSysClear block) and anything guest
 *  code touches inside Execute68k.  The 68k stack words the EmulOp reads are
 *  checked in emul_op.cpp (#1967, sites extfs-comm-stack / extfs-hfs-stack).  A check made before a nested Execute68k (the param block at
 *  ExtFSHFS entry) does not establish the mapping after it.
 */
/* Record extents for the page-wise checks, as the LAST BYTE THIS FILE TOUCHES,
 * not the size of the Mac OS structure: a larger bound could refuse a record
 * whose unused tail sits on an unresolvable page.  FCB: fcbCName is a Str31 at
 * 62, so 94 (= FSFCBLen).  VCB: the last field fs_volume_mount writes is
 * vcbDirCnt (118 + 4). */
#define EXTFS_FCB_EXTENT (fcbCName + 32)
#define EXTFS_VCB_EXTENT (vcbDirCnt + 4)

#ifdef SHEEPSHAVER
#define EXTFS_SITE(s) NS_HLE_SITE_EXTFS_##s
static inline bool extfs_fields_ok(int site, uint32 addr, uint32 len, int access)
{
	if (!ns_m18_hle_guest_buffer_xlate_on())
		return true;
	return ns_hle_guest_fields_ok_access(site, addr, len, access) != 0;
}
static inline uint8 *extfs_span(int site, uint32 addr, uint32 len,
    int access)
{
	/* #2017 (c): a zero-length span touches no byte, so it keeps the flat pointer
	 * the pre-#1958 line computed instead of asking the helper, which refuses
	 * len 0 by contract.  Mirrors extfs_fields_ok (ns_hle_guest_fields_ok admits
	 * len 0) and the zero-count read/write/Prime fallbacks.
	 * WHY (plain): an empty name component, buffer or string is a legal thing to
	 * be asked to copy, and "copy nothing" must not become an error that the flat
	 * path never returned (bdNamErr in get_item_and_path, paramErr elsewhere).
	 * REACH, from source (#2017 c): the helper does refuse len 0, but no CURRENT
	 * caller passes 0.  Both get_item_and_path NAME_IN spans sit in the else-arms
	 * of `ppComponentLength == 0` tests ("::" -> parent; trailing ':' -> the
	 * directory itself), with no Execute68k between test and span, and every other
	 * caller asks for 1 + a length, a constant or a checked non-zero count.  This
	 * line makes the wrapper's contract match fields_ok so a future caller cannot
	 * reintroduce the difference; it is not a fix for a measured refusal.
	 * The pointer must not be dereferenced; nothing is copied for len 0. */
	if (len == 0) return (uint8 *)(VMBaseDiff + (uintptr)addr); // no-touch token, never a borrow
	if (!ns_m18_hle_guest_buffer_xlate_on())
		return Mac2HostAddr(addr);
	return ns_hle_guest_span_access(site, addr, len, access);
}
#else
#define EXTFS_SITE(s) 0
static inline bool extfs_fields_ok(int, uint32, uint32, int) { return true; }
static inline uint8 *extfs_span(int, uint32 addr, uint32, int) { return Mac2HostAddr(addr); }
#endif

#ifdef WIN32
# include "posix_emu.h"
#endif

#include "extfs_save_trace.h"
static ns_extfs_save_trace::Recorder save_trace;
// CPU-only dynamic context, restored even when nested Execute68k enters ExtFS.
static thread_local uint32 save_trace_current = 0;
static bool save_trace_enabled()
{
    ns_extfs_save_trace::ErrnoGuard saved;
    static const bool enabled = [] { const char *s = getenv("NS_EXTFS_SAVE_TRACE"); return s && strcmp(s, "1") == 0; }();
    return enabled;
}
// Production's compatibility wrapper may deliberately return true with XLATE
// off or no MMU. A new diagnostic read must instead prove actual host backing.
static bool save_trace_admission_available()
{
#ifdef SHEEPSHAVER
    return ns_m18_hle_guest_buffer_xlate_on();
#else
    return false;
#endif
}
static bool save_trace_fields_ok(int site, uint32 addr, uint32 len, int access)
{
    ns_extfs_save_trace::ErrnoGuard saved;
#ifdef SHEEPSHAVER
    (void)site;
    if (!save_trace_admission_available()) return false;
    if (!len) return true;
    int reason = -1;
    uint32 pa = 0;
    int arch = -1;
    return vm_guest_buffer_host_access_ex(addr, len, access, &reason, &pa, &arch) &&
        (reason == VMGB_SERVED_HOST_REGION || reason == VMGB_SERVED_TRANSLATED);
#else
    (void)site; (void)addr; (void)len; (void)access;
    return false;
#endif
}
static void save_trace_field(const char *kind, int64_t a, int64_t b = 0, int64_t c = 0, int64_t d = 0)
{
    if (save_trace_current) save_trace.field(save_trace_current, kind, a, b, c, d);
}
void ExtFSSaveTraceControl(int action, uint32 token, const char *leaf, char *reply, size_t size)
{
    save_trace.control(save_trace_enabled(), action, token, leaf, reply, size);
}

#define DEBUG 0
#include "debug.h"


// File system global data and 68k routines
enum {
	fsCommProcStub = 0,
	fsHFSProcStub = 6,
	fsDrvStatus = 12,				// Drive Status record
	fsFSD = 42,						// File system descriptor
	fsPB = 238,						// IOParam (for mounting and renaming), also used for temporary storage
	fsVMI = 288,					// VoumeMountInfoHeader (for mounting)
	fsParseRec = 296,				// ParsePathRec struct
	fsReturn = 306,					// Area for return data of 68k routines
	fsAllocateVCB = 562,			// UTAllocateVCB(uint16 *sysVCBLength{a0}, uint32 *vcb{a1})
	fsAddNewVCB = 578,				// UTAddNewVCB(int drive_number{d0}, int16 *vRefNum{a1}, uint32 vcb{a1})
	fsDetermineVol = 594,			// UTDetermineVol(uint32 pb{a0}, int16 *status{a1}, int16 *more_matches{a2}, int16 *vRefNum{a3}, uint32 *vcb{a4})
	fsResolveWDCB = 614,			// UTResolveWDCB(uint32 procID{d0}, int16 index{d1}, int16 vRefNum{d0}, uint32 *wdcb{a0})
	fsGetDefaultVol = 632,			// UTGetDefaultVol(uint32 wdpb{a0})
	fsGetPathComponentName = 644,	// UTGetPathComponentName(uint32 rec{a0})
	fsParsePathname = 656,			// UTParsePathname(uint32 *start{a0}, uint32 name{a1})
	fsDisposeVCB = 670,				// UTDisposeVCB(uint32 vcb{a0})
	fsCheckWDRefNum = 682,			// UTCheckWDRefNum(int16 refNum{d0})
	fsSetDefaultVol = 694,			// UTSetDefaultVol(uint32 dummy{d0}, int32 dirID{d1}, int16 refNum{d2})
	fsAllocateFCB = 710,			// UTAllocateFCB(int16 *refNum{a0}, uint32 *fcb{a1})
	fsReleaseFCB = 724,				// UTReleaseFCB(int16 refNum{d0})
	fsIndexFCB = 736,				// UTIndexFCB(uint32 vcb{a0}, int16 *refNum{a1}, uint32 *fcb{a2})
	fsResolveFCB = 752,				// UTResolveFCB(int16 refNum{d0}, uint32 *fcb{a0})
	fsAdjustEOF = 766,				// UTAdjustEOF(int16 refNum{d0})
	fsAllocateWDCB = 778,			// UTAllocateWDCB(uint32 pb{a0})
	fsReleaseWDCB = 790,			// UTReleaseWDCB(int16 vRefNum{d0})
	fsLocateFCB = 802,			// UTLocateFCB: stack-local outputs returned in d1/a0
	SIZEOF_fsLocateFCB = 40,
	SIZEOF_fsdat = fsLocateFCB + SIZEOF_fsLocateFCB
};

static uint32 fs_data = 0;		// Mac address of global data

// Delete lookup identity: only this mounted Unix VCB may prove "not open".
// A pointer alone is insufficient: Restart/remount may reuse its guest address.
struct ExtFSDeleteMount {
	uint64 epoch;
	uint32 vcb;
	int16 vref;
	int drive;
	// Session restore (#170): 0 = no adoption pending; otherwise 1 + the number
	// of failed adoption attempts so far. Nonzero ONLY between a successful
	// ss_extfs_load_cnids() and the first proven delete, because a restored guest
	// never runs fs_volume_mount() again and nothing else would publish the
	// identity. Always 0 on a normal boot, which never walks the VCB queue.
	uint32 restore_pending;
};
// 68k low-memory view used by the existing VCB queue walkers (disk.cpp).
extern "C" uint64 ns_m18_natmem_emu_base;
static ExtFSDeleteMount extfs_delete_mount = {};
static void extfs_delete_mount_clear()
{
	if (extfs_delete_mount.epoch != UINT64_MAX) ++extfs_delete_mount.epoch;
	extfs_delete_mount.vcb = 0;
	extfs_delete_mount.vref = 0;
	extfs_delete_mount.drive = 0;
	extfs_delete_mount.restore_pending = 0;
}

// UTLocateFCB is Pascal (VCB, fileNum, name, refNum*, FCB**), selector 2.
// Own initialized stack locals survive nested FSM calls without fsReturn
// aliasing. Pop the word result, word refNum and long FCB, restoring SP.
// d2 is completed ONLY after the trap returns and both outputs are loaded.
// File scope because restore adoption compares the installed bytes with it.
static const uint16 extfs_locate_fcb_stub_words[] = {
	0x42a7,                         // clr.l -(sp): FCB output
	0x4267,                         // clr.w -(sp): refNum output
	0x244f,                         // movea.l sp,a2
	0x47ef, 0x0002,                 // lea 2(sp),a3
	0x4267,                         // clr.w -(sp): Pascal result
	0x2f08, 0x2f00, 0x2f09, 0x2f0a, 0x2f0b,
	0x7002, 0xa824,                 // UTLocateFCB
	0x301f, 0x321f, 0x205f,         // result d0, refNum d1, FCB a0
	0x243c, 0x5546, 0x4c43,         // move.l #'UFLC',d2
	M68K_RTS
};
static_assert(sizeof(extfs_locate_fcb_stub_words) == SIZEOF_fsLocateFCB, "UTLocateFCB stub extent");

static void extfs_init_locate_fcb_stub(uint32 p)
{
	for (unsigned i = 0; i < SIZEOF_fsLocateFCB / 2; ++i)
		WriteMacInt16(p + 2 * i, extfs_locate_fcb_stub_words[i]);
}


// File system and volume name
static char FS_NAME[32], VOLUME_NAME[32];

// This directory is our root (read from prefs)
static char RootPath[MAX_PATH_LENGTH];
static bool ready = false;
static bool g_extfs_volume_mounted = false;
static struct stat root_stat;
static bool g_virtual_root_mode = false;
static time_t g_extfs_root_virtual_mtime = 0;

// File system ID/media type
const int16 MY_FSID = EMULATOR_ID_2;
const uint32 MY_MEDIA_TYPE = EMULATOR_ID_4;

// CNID of root and root's parent
const uint32 ROOT_ID = 2;
const uint32 ROOT_PARENT_ID = 1;

// File system stack size
const int STACK_SIZE = 0x10000;

// Allocation block and clump size as reported to MacOS (these are of course
// not the real values and have no meaning on the host OS)
const int AL_BLK_SIZE = 0x4000;
const int CLUMP_SIZE = 0x4000;

/*
 *  Host files larger than the classic File Manager can describe.
 *
 *  HFS lengths and marks are 32-bit and the File Manager treats an EOF as a
 *  signed SInt32, so a (uint32) cast of st_size wrapped a 5 GiB host file to
 *  1 GiB and made a 3 GiB one a negative EOF.  extfs_size_to_mac() clamps to
 *  0x7fffffff - AL_BLK_SIZE, so the physical length rounded up to the next
 *  allocation block ((size | (AL_BLK_SIZE - 1)) + 1) is still a positive
 *  SInt32; a negative size reports as 0.  Tier 3 port of the helper in
 *  Photosounder's kanjitalk755/macemu 6ee810156b ("Clamp oversized file sizes
 *  for MacOS") with asvitkine's follow-up e6d6dd5187 (int64 argument,
 *  size <= 0 -> 0), BasiliskII/src/extfs.cpp, GPL-2.0-or-later; renamed here.
 *
 *  A clamp alone is unsafe: the guest would see a short file while seeks,
 *  writes and SetEOF still acted on the real host size, so a guest SetEOF
 *  could truncate the host file.  So an oversized fork (extfs_size_oversized)
 *  is also read-only to the guest: reported locked, opened read-only, SetEOF
 *  and Write refused with wrPermErr, and positions/reads bounded by the
 *  clamped EOF (extfs_size_seek).  That part is local, not from upstream.
 *  Bound: only forks over the limit take these paths; every other file keeps
 *  its existing seek/read/write behaviour byte for byte.
 */
static uint32 extfs_size_to_mac(int64 size)
{
	const int64 max_size = 0x7fffffff - AL_BLK_SIZE;
	if (size <= 0)
		return 0;
	return size > max_size ? (uint32)max_size : (uint32)size;
}

static bool extfs_size_oversized(int64 size)
{
	return size > (int64)extfs_size_to_mac(size);
}

/* Position an oversized fork's mark as the File Manager would against the
 * clamped EOF `eof`: before the start is posErr; past the EOF moves the mark to
 * the EOF and returns eofErr (Inside Macintosh: Files, PBSetFPos / PBRead).
 * fsFromStart offsets are unsigned, as in the ordinary path. */
static int16 extfs_size_seek(int fd, uint16 pos_mode, uint32 pos_offset, uint32 eof)
{
	int64 target;
	switch (pos_mode & 3) {
		case fsFromStart:
			target = pos_offset;
			break;
		case fsFromLEOF:
			target = (int64)eof + (int32)pos_offset;
			break;
		case fsFromMark: {
			const off_t mark = lseek(fd, 0, SEEK_CUR);
			if (mark < 0)
				return posErr;
			target = (int64)mark + (int32)pos_offset;
			break;
		}
		default:	// fsAtMark
			return noErr;
	}
	if (target < 0)
		return posErr;
	const bool past_eof = target > (int64)eof;
	if (lseek(fd, past_eof ? (off_t)eof : (off_t)target, SEEK_SET) < 0)
		return posErr;
	return past_eof ? eofErr : noErr;
}

// Drive number of our pseudo-drive
static int drive_number;


// Disk/drive icon
const uint8 ExtFSIcon[256] = {
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7f, 0xff, 0xff, 0xfe,
	0x80, 0x00, 0x00, 0x91, 0x80, 0x00, 0x00, 0x91, 0x80, 0x00, 0x01, 0x21, 0x80, 0x00, 0x01, 0x21,
	0x80, 0x00, 0x02, 0x41, 0x8c, 0x00, 0x02, 0x41, 0x80, 0x00, 0x04, 0x81, 0x80, 0x00, 0x04, 0x81,
	0x7f, 0xff, 0xff, 0xfe, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,

	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7f, 0xff, 0xff, 0xfe,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0x7f, 0xff, 0xff, 0xfe, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};


// These objects are used to map CNIDs to path names
struct FSItem {
	FSItem *next;			// Pointer to next FSItem in list
	uint32 id;				// CNID of this file/dir
	uint32 parent_id;		// CNID of parent file/dir
	FSItem *parent;			// Pointer to parent
	char *name;				// Object name (C string) - Host OS
	char guest_name[32];	// Object name (C string) - Guest OS
	char *mount_root_path;	// Non-NULL only for multi-root live mounts (children of ROOT_ID)
	bool mount_read_only;	// Read-only enforcement for multi-root mounts
	time_t mtime;			// Modification time for get_cat_info caching
	int cache_dircount;		// Cached number of files in directory
};

static FSItem *first_fs_item, *last_fs_item;

static uint32 next_cnid = fsUsrCNID;	// Next available CNID
static std::recursive_mutex g_extfs_mutex;
static std::vector<FSItem *> g_mount_roots;
static std::unordered_map<uint32, int32> g_mount_open_handles;
static std::unordered_map<uint32, uint32> g_open_fcb_mount;

// Host-owned generation-tagged 32-bit ExtFS handle table. Guest FCBs store an
// opaque (generation << 10) | index token in fcbCatPos rather than a raw POSIX FD,
// so forged/stale/cross-CNID guest values cannot reach POSIX file descriptors.
static constexpr uint32 EXTFS_MAX_OPEN_HANDLES = 1024u;
struct ExtFSHandleSlot {
	int fd;
	uint32 cnid;
	uint32 generation;
	bool in_use;
	bool is_pseudo_rfork;
};
static ExtFSHandleSlot g_extfs_handles[EXTFS_MAX_OPEN_HANDLES] = {};

static inline void extfs_handle_bump_gen(uint32 &gen)
{
	uint32 next = (gen + 1u) & 0x3fffffu;
	if (next == 0u || next == 0x3fffffu)
		next = 1u;
	gen = next;
}

static uint32 extfs_handle_alloc(int fd, uint32 cnid, bool is_pseudo_rfork)
{
	if (cnid == 0u)
		return 0u;
	if (!is_pseudo_rfork && fd < 0)
		return 0u;
	if (is_pseudo_rfork && fd >= 0)
		return 0u;
	for (uint32 i = 1u; i < EXTFS_MAX_OPEN_HANDLES; ++i) {
		ExtFSHandleSlot &slot = g_extfs_handles[i];
		if (!slot.in_use) {
			if (slot.generation == 0u || slot.generation >= 0x3fffffu)
				slot.generation = 1u;
			slot.fd = is_pseudo_rfork ? -1 : fd;
			slot.cnid = cnid;
			slot.in_use = true;
			slot.is_pseudo_rfork = is_pseudo_rfork;
			return (slot.generation << 10) | i;
		}
	}
	return 0u;
}

static int extfs_handle_lookup(uint32 handle, uint32 expected_cnid, bool *is_pseudo_out = nullptr)
{
	if (is_pseudo_out)
		*is_pseudo_out = false;
	if (handle == 0u || handle == 0xffffffffu || handle == 0xfffffffeu || expected_cnid == 0u)
		return -1;
	const uint32 index = handle & 0x3ffu;
	const uint32 gen = handle >> 10;
	if (index == 0u || index >= EXTFS_MAX_OPEN_HANDLES || gen == 0u || gen >= 0x3fffffu)
		return -1;
	const ExtFSHandleSlot &slot = g_extfs_handles[index];
	if (!slot.in_use || slot.generation != gen || slot.cnid != expected_cnid)
		return -1;
	if (slot.is_pseudo_rfork) {
		if (slot.fd >= 0)
			return -1;
		if (is_pseudo_out)
			*is_pseudo_out = true;
		return -1;
	}
	return slot.fd >= 0 ? slot.fd : -1;
}

static bool extfs_handle_close(uint32 handle, uint32 expected_cnid, bool *was_real_fd_out = nullptr)
{
	if (was_real_fd_out)
		*was_real_fd_out = false;
	if (handle == 0u || handle == 0xffffffffu || handle == 0xfffffffeu || expected_cnid == 0u)
		return false;
	const uint32 index = handle & 0x3ffu;
	const uint32 gen = handle >> 10;
	if (index == 0u || index >= EXTFS_MAX_OPEN_HANDLES || gen == 0u || gen >= 0x3fffffu)
		return false;
	ExtFSHandleSlot &slot = g_extfs_handles[index];
	if (!slot.in_use || slot.generation != gen || slot.cnid != expected_cnid)
		return false;
	const bool real_fd = !slot.is_pseudo_rfork && slot.fd >= 0;
	if (real_fd)
		close(slot.fd);
	slot.fd = -1;
	slot.cnid = 0u;
	slot.in_use = false;
	slot.is_pseudo_rfork = false;
	extfs_handle_bump_gen(slot.generation);
	if (was_real_fd_out)
		*was_real_fd_out = real_fd;
	return true;
}

static void extfs_handle_table_reset(void)
{
	for (uint32 i = 1u; i < EXTFS_MAX_OPEN_HANDLES; ++i) {
		ExtFSHandleSlot &slot = g_extfs_handles[i];
		if (slot.in_use) {
			if (!slot.is_pseudo_rfork && slot.fd >= 0) {
				close(slot.fd);
				ss_extfs_note_handle_close();
			}
			slot.fd = -1;
			slot.cnid = 0u;
			slot.in_use = false;
			slot.is_pseudo_rfork = false;
		}
		extfs_handle_bump_gen(slot.generation);
	}
	ss_extfs_reset_open_handles();
	g_mount_open_handles.clear();
	g_open_fcb_mount.clear();
}

// Before strn2cstr, ':' is the HFS separator and '/' is filename data.
// After it, cached Mac names use ':' for that data. Keep rejecting '/' in
// the cache and again after host encoding so no host path can slip through.
static bool extfs_raw_mac_component_ok(const char *comp, size_t len)
{
	if (!comp || len == 0u)
		return false;
	if (memchr(comp, '\0', len) != NULL ||
	    memchr(comp, ':', len) != NULL)
		return false;
	if (comp[0] == '.')
		return false;
	return true;
}

static bool extfs_guest_component_ok(const char *guest_name)
{
	if (!guest_name || guest_name[0] == '\0')
		return false;
	if (strchr(guest_name, '/') != NULL)
		return false;
	if (guest_name[0] == '.')
		return false;
	return true;
}

static bool extfs_host_component_ok(const char *comp)
{
	if (!comp || comp[0] == '\0')
		return false;
	if (strchr(comp, '/') != NULL)
		return false;
	if (comp[0] == '.')
		return false;
	return true;
}

/*
 *  O(1) catalog indexes and unique 31-byte Mac name deduplication.
 *
 *  Per-directory child maps and a CNID map eliminate O(N) list walks on
 *  10,000-entry folders, and extfs_dir_entry_at() caches readdir() scans so
 *  indexed GetCatInfo enumeration is O(N) instead of O(N^2).
 *
 *  Unique 31-byte Mac name deduplication technique credited to Benjamin
 *  Herrenschmidt (twvd/snow a405e4ab05, d34329c67d, 2879c86653; technique only,
 *  implemented fresh for SheepStation): names <= 31 MacRoman bytes with no
 *  case-insensitive sibling clash keep their exact name; longer or colliding
 *  names get a deterministic #<5-hex> tag hashed from the raw host bytes
 *  (retaining a short extension when room permits), probed for uniqueness.
 */
struct ExtFSDirCache {
	time_t mtime_sec = 0;
	long mtime_nsec = -1;
	bool valid = false;
	std::vector<std::string> entries;
};

static std::unordered_map<uint32, FSItem *> g_cnid_index;
static std::unordered_map<FSItem *, std::unordered_map<std::string, FSItem *> > g_host_child_index;
static std::unordered_map<FSItem *, std::unordered_map<std::string, FSItem *> > g_guest_child_index;
static std::unordered_map<FSItem *, ExtFSDirCache> g_dir_cache;

// Japanese filename handling inspired by Nikolai Vavilov (seishun,
// mihaip/macemu#1 and mihaip/infinite-mac#179) and Mihai Parparita
// (mihaip/macemu b7b5cb4a10). Here the macOS backend already converts
// names. Only protect character boundaries in its explicitly selected
// MacJapanese byte strings, without inferring the guest's script.
static bool extfs_mac_japanese(const char *s)
{
#if defined(__APPLE__) && defined(__MACH__)
	// Avoid a preference lookup on the common ASCII-only index path.
	for (; *s; ++s)
		if ((unsigned char)*s >= 0x80)
			return PrefsFindInt32("name_encoding") == 1; // kCFStringEncodingMacJapanese
#endif
	return false;
}

static bool extfs_japanese_lead(unsigned char c)
{
	return (c >= 0x81 && c <= 0x9f) || (c >= 0xe0 && c <= 0xfc);
}

static std::string extfs_fold_mac_name(const char *s)
{
	std::string out;
	if (!s)
		return out;
	out.reserve(strlen(s));
	const bool japanese = extfs_mac_japanese(s);
	for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
		unsigned char c = *p;
		// A trail byte can look like an ASCII letter. Folding it would
		// send a lookup to a different sibling before we even stat it.
		if (japanese && extfs_japanese_lead(c) && p[1]) {
			out.append((const char *)p, 2);
			++p;
			continue;
		}
		if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c - 'A' + 'a');
		out.push_back((char)c);
	}
	return out;
}

static uint32 extfs_fnv1a_32(const void *data, size_t len, uint32 seed = 2166136261u)
{
	uint32 h = seed;
	const uint8 *bytes = (const uint8 *)data;
	for (size_t i = 0; i < len; ++i) {
		h ^= bytes[i];
		h *= 16777619u;
	}
	return h;
}

static void extfs_index_attach_parent(FSItem *p)
{
	if (!p || !p->parent)
		return;
	// Mount roots resolve via their own canonical mount_root_path and guest_name,
	// never as relative children inside RootPath's g_host_child_index.
	if (p->name && !p->mount_root_path)
		g_host_child_index[p->parent][p->name] = p;
	if (p->guest_name[0])
		g_guest_child_index[p->parent][extfs_fold_mac_name(p->guest_name)] = p;
}

static void extfs_index_detach_parent(FSItem *p)
{
	if (!p || !p->parent)
		return;
	auto hit = g_host_child_index.find(p->parent);
	if (hit != g_host_child_index.end() && p->name) {
		auto it = hit->second.find(p->name);
		if (it != hit->second.end() && it->second == p)
			hit->second.erase(it);
	}
	auto git = g_guest_child_index.find(p->parent);
	if (git != g_guest_child_index.end() && p->guest_name[0]) {
		auto it = git->second.find(extfs_fold_mac_name(p->guest_name));
		if (it != git->second.end() && it->second == p)
			git->second.erase(it);
	}
}

static void extfs_index_insert(FSItem *p)
{
	if (!p)
		return;
	g_cnid_index[p->id] = p;
	extfs_index_attach_parent(p);
}

static void extfs_index_erase(FSItem *p)
{
	if (!p)
		return;
	auto cit = g_cnid_index.find(p->id);
	if (cit != g_cnid_index.end() && cit->second == p)
		g_cnid_index.erase(cit);
	extfs_index_detach_parent(p);
	g_host_child_index.erase(p);
	g_guest_child_index.erase(p);
	g_dir_cache.erase(p);
}

static void extfs_index_clear(bool keep_roots)
{
	g_cnid_index.clear();
	g_host_child_index.clear();
	g_guest_child_index.clear();
	g_dir_cache.clear();
	if (keep_roots && first_fs_item) {
		extfs_index_insert(first_fs_item);
		if (first_fs_item->next)
			extfs_index_insert(first_fs_item->next);
	}
}

static bool extfs_realpath_alloc(const char *path, std::string &out)
{
#ifndef WIN32
	if (!path || !*path)
		return false;
	char *rp = realpath(path, NULL);
	if (!rp)
		return false;
	out = rp;
	free(rp);
	return true;
#else
	out = path ? path : "";
	return !out.empty();
#endif
}

static void extfs_dir_invalidate(FSItem *parent)
{
	if (parent) {
		parent->mtime = 0;
		g_dir_cache.erase(parent);
	}
}

static FSItem *extfs_item_mount_root(FSItem *p)
{
	while (p && p->id > ROOT_ID) {
		if (p->mount_root_path != NULL)
			return p;
		p = p->parent;
	}
	return NULL;
}

static const char *extfs_item_host_root(FSItem *p)
{
	if (!p || p->id < ROOT_ID)
		return NULL;
	if (p->id == ROOT_ID)
		return (!g_virtual_root_mode && RootPath[0] != 0) ? RootPath : NULL;
	for (FSItem *cur = p; cur && cur->id > ROOT_ID; cur = cur->parent) {
		if (cur->mount_root_path != NULL)
			return cur->mount_root_path;
		if (cur->parent == NULL)
			return NULL;
	}
	return (!g_virtual_root_mode && RootPath[0] != 0) ? RootPath : NULL;
}

// Anchor directory traversal at the configured root (RootPath or #114 mount_root_path).
// Omit O_NOFOLLOW on the root itself because macOS aliases like /tmp -> /private/tmp,
// while enforcing O_DIRECTORY | O_NOFOLLOW on every descendant component below it.
static int extfs_open_dir_anchored(FSItem *dir)
{
	if (!dir || dir->id < ROOT_ID) {
		errno = ENOENT;
		return -1;
	}
	const char *root_dir = extfs_item_host_root(dir);
	if (!root_dir || root_dir[0] == '\0') {
		errno = ENOENT;
		return -1;
	}
	int cur_fd = open(root_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (cur_fd < 0)
		return -1;
	if (dir->id == ROOT_ID || dir->mount_root_path != NULL)
		return cur_fd;

	std::vector<const char *> comps;
	for (FSItem *cur = dir; cur && cur->id > ROOT_ID && cur->mount_root_path == NULL; cur = cur->parent) {
		if (!extfs_host_component_ok(cur->name) || cur->parent == NULL) {
			close(cur_fd);
			errno = EINVAL;
			return -1;
		}
		comps.push_back(cur->name);
	}
	for (size_t i = comps.size(); i-- > 0; ) {
		int next_fd = openat(cur_fd, comps[i], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		int saved = errno;
		if (next_fd < 0) {
			struct stat cst;
			if (fstatat(cur_fd, comps[i], &cst, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(cst.st_mode))
				saved = ELOOP;
		}
		close(cur_fd);
		if (next_fd < 0) {
			errno = saved;
			return -1;
		}
		cur_fd = next_fd;
	}
	return cur_fd;
}

static int extfs_open_parent_anchored(FSItem *item, char *leaf_buf, size_t leaf_cap)
{
	if (!item || item->id < ROOT_ID || !leaf_buf || leaf_cap < 2) {
		errno = EINVAL;
		return -1;
	}
	if (item->id == ROOT_ID || item->mount_root_path != NULL) {
		int fd = extfs_open_dir_anchored(item);
		if (fd < 0)
			return -1;
		leaf_buf[0] = '.';
		leaf_buf[1] = '\0';
		return fd;
	}
	if (!extfs_host_component_ok(item->name) || item->parent == NULL) {
		errno = EINVAL;
		return -1;
	}
	const size_t len = strlen(item->name);
	if (len >= leaf_cap) {
		errno = ENAMETOOLONG;
		return -1;
	}
	int pfd = extfs_open_dir_anchored(item->parent);
	if (pfd < 0)
		return -1;
	memcpy(leaf_buf, item->name, len + 1);
	return pfd;
}

static int extfs_open_strict_parent_anchored(FSItem *item, char *leaf_buf, size_t leaf_cap)
{
	if (!item || item->id <= ROOT_ID || item->mount_root_path != NULL) {
		errno = EINVAL;
		return -1;
	}
	return extfs_open_parent_anchored(item, leaf_buf, leaf_cap);
}

static bool extfs_item_is_read_only(FSItem *p)
{
	if (g_virtual_root_mode && p && p->id == ROOT_ID)
		return true;
	FSItem *root = extfs_item_mount_root(p);
	return root != NULL && root->mount_read_only;
}

static const char *extfs_vol_stat_path(void)
{
	if (RootPath[0] != 0)
		return RootPath;
	if (!g_mount_roots.empty() && g_mount_roots[0]->mount_root_path)
		return g_mount_roots[0]->mount_root_path;
	return "/";
}

static void extfs_bump_root_virtual_mtime(void)
{
	const time_t now = time(NULL);
	g_extfs_root_virtual_mtime = (now > g_extfs_root_virtual_mtime) ? now : (g_extfs_root_virtual_mtime + 1);
	if (first_fs_item && first_fs_item->next)
		extfs_dir_invalidate(first_fs_item->next);
}

static void extfs_unique_guest_name(const char *host_name, const char *cand_mac, FSItem *parent, char out[32])
{
	const size_t cand_len = cand_mac ? strlen(cand_mac) : 0;
	const auto git = g_guest_child_index.find(parent);
	auto sibling_taken = [&](const std::string &folded) -> bool {
		return git != g_guest_child_index.end() && git->second.find(folded) != git->second.end();
	};

	if (cand_len > 0 && cand_len <= 31 && !sibling_taken(extfs_fold_mac_name(cand_mac))) {
		memcpy(out, cand_mac, cand_len + 1);
		return;
	}

	const char *base_mac = (cand_mac && cand_mac[0]) ? cand_mac : (host_name ? host_name : "");
	const size_t base_len = strlen(base_mac);
	// Preserve a short extension (e.g. ".txt") when space allows.
	const char *dot = strrchr(base_mac, '.');
	size_t ext_len = 0;
	size_t stem_len = base_len;
	if (dot && dot > base_mac) {
		const size_t candidate_ext = strlen(dot);
		if (candidate_ext >= 2 && candidate_ext <= 6 && !strchr(dot, ':') && !strchr(dot, '/')) {
			ext_len = candidate_ext;
			stem_len = (size_t)(dot - base_mac);
		}
	}

	const char *raw = host_name ? host_name : base_mac;
	const size_t raw_len = strlen(raw);
	const uint32 base_hash = extfs_fnv1a_32(raw, raw_len);

	// Walk from the start because a trail byte can also be a lead byte.
	const size_t tag_len = 6;
	const size_t max_stem = 31 - tag_len - ext_len; // ext_len is at most six
	size_t prefix_len = std::min(stem_len, max_stem);
	if (extfs_mac_japanese(base_mac)) {
		size_t pos = 0;
		while (pos < prefix_len)
			pos += extfs_japanese_lead(base_mac[pos]) ? 2 : 1;
		if (pos > prefix_len)
			--prefix_len;
	}

	for (uint32 attempt = 0; ; ++attempt) {
		uint32 h = base_hash;
		if (attempt > 0)
			h = extfs_fnv1a_32(&attempt, sizeof(attempt), base_hash ^ 0x9e3779b9u);
		char tag[8];
		snprintf(tag, sizeof(tag), "#%05x", (unsigned)(h & 0xfffffu)); // 6 chars
		size_t pos = 0;
		if (prefix_len > 0) {
			memcpy(out, base_mac, prefix_len);
			pos += prefix_len;
		}
		memcpy(out + pos, tag, tag_len);
		pos += tag_len;
		if (ext_len > 0 && pos + ext_len <= 31) {
			memcpy(out + pos, base_mac + stem_len, ext_len);
			pos += ext_len;
		}
		out[pos] = 0;
		if (!sibling_taken(extfs_fold_mac_name(out)))
			return;
	}
}


/*
 *  Get object creation time
 */

#if defined __APPLE__ && defined __MACH__
struct crtimebuf {
    u_int32_t length;
    struct timespec crtime;
} __attribute__((aligned(4), packed));

static uint32 do_get_creation_time(const char *path)
{
	struct attrlist attr;
	memset(&attr, 0, sizeof(attr));
	attr.bitmapcount = ATTR_BIT_MAP_COUNT;
	attr.commonattr = ATTR_CMN_CRTIME;

	crtimebuf buf;
	if (getattrlist(path, &attr, &buf, sizeof(buf), FSOPT_NOFOLLOW) < 0)
		return 0;
	return TimeToMacTime(buf.crtime.tv_sec);
}

static uint32 get_creation_time(const char *path)
{
	if (path == NULL || path[0] == 0)
		return 0;
	if (RootPath[0] != 0 && !strcmp(path, RootPath)) {
		static uint32 root_crtime = UINT_MAX;
		if (root_crtime == UINT_MAX)
			root_crtime = do_get_creation_time(path);
		return root_crtime;
	}
	return do_get_creation_time(path);
}

static uint32 get_creation_time_at(int parent_fd, const char *leaf)
{
	if (parent_fd < 0 || !leaf || leaf[0] == '\0')
		return 0;
	struct attrlist attr;
	memset(&attr, 0, sizeof(attr));
	attr.bitmapcount = ATTR_BIT_MAP_COUNT;
	attr.commonattr = ATTR_CMN_CRTIME;

	crtimebuf buf;
	const int r = (strcmp(leaf, ".") == 0)
		? fgetattrlist(parent_fd, &attr, &buf, sizeof(buf), 0)
		: getattrlistat(parent_fd, leaf, &attr, &buf, sizeof(buf), FSOPT_NOFOLLOW);
	if (r < 0)
		return 0;
	return TimeToMacTime(buf.crtime.tv_sec);
}
#endif


/*
 *  Find FSItem for given CNID
 */

static FSItem *find_fsitem_by_id(uint32 cnid)
{
	auto it = g_cnid_index.find(cnid);
	if (it != g_cnid_index.end())
		return it->second;
	return NULL;
}

/*
 *  Create FSItem with the given parameters
 */

static FSItem *create_fsitem(const char *name, const char *guest_name, FSItem *parent, bool deduplicate_guest = false)
{
	FSItem *p = new FSItem;
	last_fs_item->next = p;
	p->next = NULL;
	last_fs_item = p;
	p->id = next_cnid++;
	p->parent_id = parent->id;
	p->parent = parent;
	p->name = new char[strlen(name) + 1];
	strcpy(p->name, name);
	p->mount_root_path = NULL;
	p->mount_read_only = false;
	if (deduplicate_guest) {
		extfs_unique_guest_name(name, guest_name, parent, p->guest_name);
	} else {
		strncpy(p->guest_name, guest_name, 31);
		p->guest_name[31] = 0;
	}
	p->mtime = 0;
	p->cache_dircount = 0;
	extfs_index_insert(p);
	return p;
}

/*
 *  Find FSItem for given name and parent, construct new FSItem if not found
 */

static FSItem *find_fsitem(const char *name, FSItem *parent)
{
	auto pit = g_host_child_index.find(parent);
	if (pit != g_host_child_index.end()) {
		auto it = pit->second.find(name);
		if (it != pit->second.end())
			return it->second;
	}

	// Not found, construct new FSItem with a unique <=31-byte Mac name
	char mac_buf[MAX_PATH_LENGTH];
	const char *converted = host_encoding_to_macroman(name);
	strncpy(mac_buf, converted, sizeof(mac_buf) - 1);
	mac_buf[sizeof(mac_buf) - 1] = 0;
	return create_fsitem(name, mac_buf, parent, true);
}

/*
 *  Get full path (->full_path) for given FSItem
 */

static char full_path[MAX_PATH_LENGTH];

static void add_path_comp(const char *s)
{
	add_path_component(full_path, s);
}

static void get_path_for_fsitem(FSItem *p)
{
	if (p->id == ROOT_PARENT_ID) {
		full_path[0] = 0;
	} else if (p->mount_root_path != NULL) {
		strncpy(full_path, p->mount_root_path, MAX_PATH_LENGTH - 1);
		full_path[MAX_PATH_LENGTH - 1] = 0;
	} else if (p->id == ROOT_ID) {
		strncpy(full_path, RootPath, MAX_PATH_LENGTH-1);
		full_path[MAX_PATH_LENGTH-1] = 0;
	} else {
		get_path_for_fsitem(p->parent);
		add_path_comp(p->name);
	}
}

/*
 *  Find FSItem for given guest_name and parent, construct new FSItem if not found
 */

static FSItem *find_fsitem_guest(const char *guest_name, FSItem *parent, bool create_if_missing = true)
{
	if (!extfs_guest_component_ok(guest_name))
		return NULL;
	const char *host_cand_raw = macroman_to_host_encoding(guest_name);
	if (!extfs_host_component_ok(host_cand_raw))
		return NULL;
	// Copy out of macroman_to_host_encoding's thread_local scratch buffer before
	// readdir()/find_fsitem() calls below can overwrite it.
	const std::string host_cand_str(host_cand_raw);
	const char *host_cand = host_cand_str.c_str();

	const std::string folded = extfs_fold_mac_name(guest_name);
	auto pit = g_guest_child_index.find(parent);
	if (pit != g_guest_child_index.end()) {
		auto it = pit->second.find(folded);
		if (it != pit->second.end())
			return it->second;
	}

	// Cold lookup fast path: if the direct host-encoded name exists under parent,
	// resolve its canonical on-disk casing (O(1) on macOS) and index just that entry
	// without scanning the directory.
	const bool virtual_container = (parent && parent->id == ROOT_ID && g_virtual_root_mode);
	if (parent && parent->id >= ROOT_ID && !virtual_container) {
		int pfd = extfs_open_dir_anchored(parent);
		if (pfd >= 0) {
			struct stat st;
			if (fstatat(pfd, host_cand, &st, AT_SYMLINK_NOFOLLOW) == 0) {
				std::string canon = host_cand;
#if defined(__APPLE__) && defined(__MACH__)
				struct {
					uint32_t length;
					attrreference_t name_ref;
					char name_buf[NAME_MAX * 3 + 1];
				} __attribute__((aligned(4), packed)) name_attr = {};
				struct attrlist al = {};
				al.bitmapcount = ATTR_BIT_MAP_COUNT;
				al.commonattr = ATTR_CMN_NAME;
				if (getattrlistat(pfd, host_cand, &al, &name_attr, sizeof(name_attr), FSOPT_NOFOLLOW) == 0 &&
				    name_attr.name_ref.attr_length > 0 &&
				    name_attr.name_ref.attr_dataoffset >= (int32_t)sizeof(attrreference_t) &&
				    name_attr.name_ref.attr_dataoffset + name_attr.name_ref.attr_length <= sizeof(name_attr) - sizeof(uint32_t)) {
					const char *raw_name = (const char *)&name_attr.name_ref + name_attr.name_ref.attr_dataoffset;
					if (raw_name[0] != 0)
						canon = raw_name;
				}
#endif
				close(pfd);
				if (!extfs_host_component_ok(canon.c_str()))
					return NULL;
				return find_fsitem(canon.c_str(), parent);
			}
			// Direct stat missed (e.g. >31-byte mangled #XXXXX name or case-differing
			// host name on case-sensitive FS): populate parent's directory entries and retry.
			DIR *d = fdopendir(pfd);
			if (d) {
				struct dirent *de;
				while ((de = readdir(d)) != NULL) {
					if (de->d_name[0] == '.')
						continue;
					find_fsitem(de->d_name, parent);
				}
				closedir(d);
			} else {
				close(pfd);
			}
		}

		pit = g_guest_child_index.find(parent);
		if (pit != g_guest_child_index.end()) {
			auto it = pit->second.find(folded);
			if (it != pit->second.end())
				return it->second;
		}
	}

	if (!create_if_missing)
		return NULL;

	// Not found, construct new FSItem (e.g. file creation or missing-file FSMakeFSSpec)
	return create_fsitem(host_cand, guest_name, parent);
}

/*
 *  Retire an FSItem and any descendants so deleted or missing host paths do
 *  not retain stale CNIDs. Tier 3 port of Alexei Svitkine (asvitkine),
 *  kanjitalk755/macemu#330 (9107beb254) / cebix/macemu#298, GPL-2.0-or-later.
 */
static void retire_fsitem(FSItem *p)
{
	if (p == NULL || p->id <= ROOT_ID)
		return;
	int saved_errno = errno;
	for (FSItem *c = first_fs_item; c != NULL; ) {
		if (c->parent == p) {
			retire_fsitem(c);
			c = first_fs_item;
		} else {
			c = c->next;
		}
	}
	if (p->parent)
		p->parent->mtime = 0;
	if (p->mount_root_path != NULL) {
		g_mount_open_handles.erase(p->id);
		auto mit = std::find(g_mount_roots.begin(), g_mount_roots.end(), p);
		if (mit != g_mount_roots.end())
			g_mount_roots.erase(mit);
		extfs_bump_root_virtual_mtime();
	}
	for (FSItem *prev = first_fs_item; prev->next != NULL; prev = prev->next) {
		if (prev->next == p) {
			prev->next = p->next;
			if (last_fs_item == p)
				last_fs_item = prev;
			extfs_index_erase(p);
			extfs_dir_invalidate(p->parent);
			delete[] p->mount_root_path;
			delete[] p->name;
			delete p;
			break;
		}
	}
	errno = saved_errno;
}

/*
 *  Return the 1-based non-dot directory entry name via per-FSItem readdir cache.
 *  Refreshes on index 1 or when the directory mtime changes so sequential
 *  enumeration over 10,000 files takes O(N) instead of O(N^2) readdir() calls.
 */
static bool extfs_dir_entry_at(FSItem *p, const char * /*dir_path*/, int dir_index, char *out_name, size_t out_cap)
{
	if (!p || dir_index <= 0)
		return false;
	int dir_fd = extfs_open_dir_anchored(p);
	if (dir_fd < 0)
		return false;
	struct stat dir_st;
	if (fstat(dir_fd, &dir_st) < 0 || !S_ISDIR(dir_st.st_mode)) {
		close(dir_fd);
		return false;
	}
#if defined(__APPLE__) && defined(__MACH__)
	const time_t mtime_sec = dir_st.st_mtimespec.tv_sec;
	const long mtime_nsec = dir_st.st_mtimespec.tv_nsec;
#elif defined(_POSIX_C_SOURCE) && _POSIX_C_SOURCE >= 200809L
	const time_t mtime_sec = dir_st.st_mtim.tv_sec;
	const long mtime_nsec = dir_st.st_mtim.tv_nsec;
#else
	const time_t mtime_sec = dir_st.st_mtime;
	const long mtime_nsec = 0;
#endif
	ExtFSDirCache &cache = g_dir_cache[p];
	if (!cache.valid || dir_index == 1 || cache.mtime_sec != mtime_sec || cache.mtime_nsec != mtime_nsec) {
		DIR *d = fdopendir(dir_fd);
		if (d == NULL) {
			close(dir_fd);
			return false;
		}
		cache.entries.clear();
		struct dirent *de;
		while ((de = readdir(d)) != NULL) {
			if (de->d_name[0] == '.')
				continue;	// Suppress names beginning with '.' (MacOS could interpret these as driver names)
			cache.entries.emplace_back(de->d_name);
		}
		closedir(d);
		cache.mtime_sec = mtime_sec;
		cache.mtime_nsec = mtime_nsec;
		cache.valid = true;
	} else {
		close(dir_fd);
	}
	const size_t idx = (size_t)(dir_index - 1);
	if (idx >= cache.entries.size())
		return false;
	strncpy(out_name, cache.entries[idx].c_str(), out_cap - 1);
	out_name[out_cap - 1] = 0;
	return true;
}

/*
 *  Exchange parent CNIDs in all FSItems
 */

static void swap_parent_ids(uint32 parent1, uint32 parent2)
{
	FSItem *p = first_fs_item;
	while (p) {
		if (p->parent_id == parent1)
			p->parent_id = parent2;
		else if (p->parent_id == parent2)
			p->parent_id = parent1;
		p = p->next;
	}
}


/*
 *  String handling functions
 */

// Copy pascal string
static inline void pstrcpy(char *dst, const char *src)
{
	int size = *dst++ = *src++;
	while (size--)
		*dst++ = *src++;
}

// Convert C string to pascal string
static void cstr2pstr(char *dst, const char *src)
{
	*dst++ = char(strlen(src));
	char c;
	while ((c = *src++) != 0) {
		// Note: we are converting host ':' characters to Mac '/' characters here
		// '/' is not a path separator as this function is only used on object names
		if (c == ':')
			c = '/';
		*dst++ = c;
	}
}

// Convert string (no length byte) to C string, length given separately
static void strn2cstr(char *dst, const char *src, int size)
{
	while (size--) {
		char c = *src++;
		// Note: we are converting Mac '/' characters to host ':' characters here
		// '/' is not a path separator as this function is only used on object names
		if (c == '/')
			c = ':';
		*dst++ = c;
	}
	*dst = 0;
}


/*
 *  Convert errno to MacOS error code
 */

static int16 errno2oserr(void)
{
	D(bug(" errno %08x\n", errno));
	// Do not map errno == 0 to noErr: callers invoke errno2oserr() on error
	// paths where a stale zero errno must surface as ioErr, not success.
	// Tier 3 port of Alexei Svitkine (asvitkine), kanjitalk755/macemu#330
	// (9107beb254) / cebix/macemu#298, GPL-2.0-or-later.
	switch (errno) {
		case ENOTDIR:
			return dirNFErr;
		case ENOENT:
		case EISDIR:
			return fnfErr;
		case ENAMETOOLONG:
			return bdNamErr;
		case EINVAL:
			return paramErr;
		case EACCES:
		case EPERM:
		case ELOOP:
			return permErr;
		case EEXIST:
			return dupFNErr;
		case EBUSY:
		case ENOTEMPTY:
			return fBsyErr;
		case ENOSPC:
			return dskFulErr;
		case EROFS:
			return wPrErr;
		case EMFILE:
		case ENFILE:
			return tmfoErr;
		case ENOMEM:
			return memFullErr;
		case EIO:
		default:
			return ioErr;
	}
}

/* #2871: page-safe byte helpers for guest strings and small structs.  Each
 * validates every 4 KiB page via extfs_fields_ok before transferring bytes via
 * typed ReadMacInt8/WriteMacInt8, so discontiguous VM-on page boundaries never
 * fail with single-span discontiguity. */
static bool extfs_read_bytes(int site, uint32 src, void *dst, uint32 len)
{
	if (len == 0)
		return true;
	if (!extfs_fields_ok(site, src, len, VMGB_ACCESS_READ))
		return false;
	uint8 *out = (uint8 *)dst;
	for (uint32 i = 0; i < len; ++i)
		out[i] = ReadMacInt8(src + i);
	return true;
}

static bool extfs_write_bytes(int site, uint32 dst, const void *src, uint32 len)
{
	if (len == 0)
		return true;
	if (!extfs_fields_ok(site, dst, len, VMGB_ACCESS_WRITE))
		return false;
	const uint8 *in = (const uint8 *)src;
	for (uint32 i = 0; i < len; ++i)
		WriteMacInt8(dst + i, in[i]);
	return true;
}

static bool extfs_copy_guest_bytes(int dst_site, uint32 dst, int src_site, uint32 src, uint32 len)
{
	if (len == 0)
		return true;
	if (!extfs_fields_ok(src_site, src, len, VMGB_ACCESS_READ) ||
	    !extfs_fields_ok(dst_site, dst, len, VMGB_ACCESS_WRITE))
		return false;
	for (uint32 i = 0; i < len; ++i)
		WriteMacInt8(dst + i, ReadMacInt8(src + i));
	return true;
}

/* #1958/#2871: write a guest-visible Pascal copy of `name` (a C string of at
 * most 31 characters) into the caller's output string at `dst` using page-safe
 * typed scalar writes; false means nothing was written (caller: paramErr). */
static bool extfs_put_guest_name(uint32 dst, const char *name)
{
	const size_t slen = strlen(name);
	if (slen > 255)
		return false;
	char pbuf[256];
	cstr2pstr(pbuf, name);
	return extfs_write_bytes(EXTFS_SITE(NAME_OUT), dst, pbuf, 1 + (uint32)slen);
}

/* #1958 / #2871: both macOS and Unix Finder-info backends now access guest
 * bytes through typed scalar ReadMacInt8/WriteMacInt8 calls, so a 16-byte
 * FInfo/FXInfo record that straddles a 4 KiB page boundary onto discontiguous
 * VM frames only needs page-wise resolution (extfs_fields_ok), not a single
 * physically contiguous host pointer.  fxinfo == 0 means "not passed". */
static bool extfs_finfo_blocks_ok(uint32 finfo, uint32 fxinfo, int access)
{
	return extfs_fields_ok(EXTFS_SITE(HFS_PB), finfo, SIZEOF_FInfo, access) &&
	       (fxinfo == 0 || extfs_fields_ok(EXTFS_SITE(HFS_PB), fxinfo, SIZEOF_FXInfo, access));
}

/* #2871: zero a guest byte range through typed scalar writes after page-wise
 * admission, so discontiguous VM pages (e.g. ioVFndrInfo straddling a 4 KiB
 * boundary) succeed without requiring a single contiguous host pointer. */
static bool extfs_zero_fields(int site, uint32 addr, uint32 len)
{
	if (!extfs_fields_ok(site, addr, len, VMGB_ACCESS_WRITE))
		return false;
	for (uint32 i = 0; i < len; ++i)
		WriteMacInt8(addr + i, 0);
	return true;
}

/* #1958/#2871: fs_rename/fs_cat_move copy the caller's IOParam into our
 * fs_data scratch block via page-wise validation + typed scalar byte I/O so
 * param blocks crossing discontiguous VM pages succeed. */
static bool extfs_copy_pb_to_scratch(uint32 pb)
{
	if (!extfs_fields_ok(EXTFS_SITE(HFS_PB), pb, SIZEOF_IOParam, VMGB_ACCESS_READ))
		return false;
	for (uint32 i = 0; i < SIZEOF_IOParam; ++i)
		WriteMacInt8(fs_data + fsPB + i, ReadMacInt8(pb + i));
	return true;
}


/*
 *  Initialization
 */

void ExtFSInit(void)
{
	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	extfs_handle_table_reset();
#ifdef SHEEPSHAVER
	/* #1691: force the NS_M18_HLE_GUEST_BUFFER_XLATE latch here, purely so the
	 * gate prints its ARMED|off banner at startup.  ffsGetIconMessage is the only
	 * consumer and the Finder does not ask for a volume icon until the desktop is
	 * drawing, so a run that dies earlier would otherwise emit nothing at all and
	 * "the gate was off" in a control would rest on the launch-time env list
	 * instead of an in-band witness (#1604/#1605, "unprinted is not zero").
	 * The return value is deliberately unused: this changes no behaviour. */
	(void)ns_m18_hle_guest_buffer_xlate_on();
#endif

	// System specific initialization
	extfs_init();

	// Get file system and volume name
	cstr2pstr(FS_NAME, GetString(STR_EXTFS_NAME));
	cstr2pstr(VOLUME_NAME, GetString(STR_EXTFS_VOLUME_NAME));

	// Create root's parent FSItem
	FSItem *p = new FSItem;
	first_fs_item = last_fs_item = p;
	p->next = NULL;
	p->id = ROOT_PARENT_ID;
	p->parent_id = 0;
	p->parent = NULL;
	p->name = new char[1];
	p->name[0] = 0;
	p->guest_name[0] = 0;
	p->mount_root_path = NULL;
	p->mount_read_only = false;
	p->mtime = 0;
	p->cache_dircount = 0;

	// Create root FSItem
	p = new FSItem;
	last_fs_item->next = p;
	p->next = NULL;
	last_fs_item = p;
	p->id = ROOT_ID;
	p->parent_id = ROOT_PARENT_ID;
	p->parent = first_fs_item;
	const char *volume_name = GetString(STR_EXTFS_VOLUME_NAME);
	p->name = new char[strlen(volume_name) + 1];
	strcpy(p->name, volume_name);
	strncpy(p->guest_name, host_encoding_to_macroman(p->name), 32);
	p->guest_name[31] = 0;
	p->mount_root_path = NULL;
	p->mount_read_only = false;
	p->mtime = 0;
	p->cache_dircount = 0;
	g_mount_roots.clear();
	g_mount_open_handles.clear();
	g_open_fcb_mount.clear();
	g_virtual_root_mode = false;
	g_extfs_root_virtual_mtime = 0;
	g_extfs_volume_mounted = false;
	ready = false;
	memset(&root_stat, 0, sizeof(root_stat));
	extfs_index_clear(true);

	// Find path for primary root ("false" disables the primary root cleanly).
	*RootPath = 0;
	// A Shared Folder presents as another writable volume even for a
	// read-only root. The CD installer must see one unambiguous target.
	// Keep the stored roots intact for the next normal launch.
	const char *setup = getenv("NS_OS93_STARTUP");
	if (setup && strcmp(setup, "installer") == 0)
		return;
	const char *path = PrefsFindString("extfs");
	if (path != NULL && *path && strcmp(path, "false") != 0) {
		std::string canon;
		const char *use_path = path;
		if (extfs_realpath_alloc(path, canon))
			use_path = canon.c_str();
		struct stat primary_st;
		if (stat(use_path, &primary_st) == 0 && S_ISDIR(primary_st.st_mode)) {
			strncpy(RootPath, use_path, MAX_PATH_LENGTH - 1);
			RootPath[MAX_PATH_LENGTH - 1] = 0;
			root_stat = primary_st;
			ready = true;
		}
	}

	// Mount repeatable multi-root entries (`extfs_root [ro:][label=]/abs/path`).
	int root_idx = 0;
	const char *spec = NULL;
	while ((spec = PrefsFindString("extfs_root", root_idx++)) != NULL) {
		bool ro = false;
		const char *s = spec;
		if (strncmp(s, "ro:", 3) == 0) {
			ro = true;
			s += 3;
		}
		std::string label;
		const char *rpath = NULL;
		if (s[0] == '/') {
			rpath = s;
		} else {
			const char *eq = strchr(s, '=');
			if (eq && eq[1] == '/') {
				label.assign(s, (size_t)(eq - s));
				rpath = eq + 1;
			}
		}
		if (rpath && *rpath) {
			char err_buf[256] = {};
			if (!ss_extfs_add_root(rpath, label.empty() ? NULL : label.c_str(), ro, NULL, err_buf, sizeof(err_buf)))
				fprintf(stderr, "[EXTFS] skipping configured extfs_root '%s': %s\n", spec, err_buf);
		}
	}
}


/*
 *  Deinitialization
 */

#ifdef SHEEPSHAVER
static void extfs_vm_hold_emit_summary(void);
#endif

void ExtFSExit(void)
{
	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	extfs_handle_table_reset();
	extfs_delete_mount_clear();
	if (save_trace_enabled()) save_trace.stop("exit");
#ifdef SHEEPSHAVER
	extfs_vm_hold_emit_summary();
#endif
	g_mount_roots.clear();
	g_mount_open_handles.clear();
	g_open_fcb_mount.clear();
	g_virtual_root_mode = false;
	g_extfs_root_virtual_mtime = 0;
	g_extfs_volume_mounted = false;
	ready = false;
	// Delete all FSItems
	FSItem *p = first_fs_item, *next;
	while (p) {
		next = p->next;
		delete[] p->mount_root_path;
		delete[] p->name;
		delete p;
		p = next;
	}
	first_fs_item = last_fs_item = NULL;
	extfs_index_clear(false);

	// System specific deinitialization
	extfs_exit();
}


/*
 *  Reset guest-facing ExtFS state across a same-PID NewWorld Restart (#3360).
 *
 *  Technical: same-PID Restart wipes guest RAM, invalidating fs_data (the
 *  NewPtrSysClear block), drive_number, and every Gen-1 CNID above ROOT_ID.
 *  Preserve the two root sentinel FSItems (ROOT_PARENT_ID and ROOT_ID) created
 *  by ExtFSInit() as well as host config (RootPath, ready, root_stat, FS_NAME,
 *  VOLUME_NAME) so Gen-2 InstallExtFS() and CNID lookups start cleanly without
 *  re-initializing host ExtFS or dereferencing a null list head.
 *
 *  Host FDs: ExtFS stores open host file descriptors in the host-owned
 *  generation-tagged handle table (g_extfs_handles), while guest FCBs hold
 *  only the opaque (generation << 10) | index token in fcb + fcbCatPos.
 *  ExtFSResetForRestart() invokes extfs_handle_table_reset() to close all open
 *  host FDs and bump slot generations so pre-reset tokens cannot be reused.
 */

static std::atomic<int64_t> g_ss_extfs_open_handles{0};

void ss_extfs_note_handle_open(void)
{
	g_ss_extfs_open_handles.fetch_add(1, std::memory_order_acq_rel);
}

void ss_extfs_note_handle_close(void)
{
	int64_t prev = g_ss_extfs_open_handles.fetch_sub(1, std::memory_order_acq_rel);
	if (prev <= 0)
		g_ss_extfs_open_handles.store(0, std::memory_order_release);
}

void ss_extfs_reset_open_handles(void)
{
	g_ss_extfs_open_handles.store(0, std::memory_order_release);
}

bool ss_extfs_has_open_handles(void)
{
	return g_ss_extfs_open_handles.load(std::memory_order_acquire) > 0;
}

static inline void extfs_put_u32(uint8 *p, size_t *pos, uint32 v)
{
	p[(*pos)++] = (uint8)(v & 0xffu);
	p[(*pos)++] = (uint8)((v >> 8) & 0xffu);
	p[(*pos)++] = (uint8)((v >> 16) & 0xffu);
	p[(*pos)++] = (uint8)((v >> 24) & 0xffu);
}

static inline void extfs_put_u64(uint8 *p, size_t *pos, uint64 v)
{
	extfs_put_u32(p, pos, (uint32)(v & 0xffffffffu));
	extfs_put_u32(p, pos, (uint32)(v >> 32));
}

static inline bool extfs_get_u32(const uint8 *p, size_t len, size_t *pos, uint32 *out)
{
	if (*pos + 4u > len)
		return false;
	*out = (uint32)p[*pos] | ((uint32)p[*pos + 1u] << 8) |
	       ((uint32)p[*pos + 2u] << 16) | ((uint32)p[*pos + 3u] << 24);
	*pos += 4u;
	return true;
}

static inline bool extfs_get_u64(const uint8 *p, size_t len, size_t *pos, uint64 *out)
{
	uint32 lo = 0, hi = 0;
	if (!extfs_get_u32(p, len, pos, &lo) || !extfs_get_u32(p, len, pos, &hi))
		return false;
	*out = (uint64)lo | ((uint64)hi << 32);
	return true;
}

bool ss_extfs_save_cnids(uint8 *buf, size_t cap, size_t *out_len)
{
	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	uint32 count = 0;
	FSItem *start = (first_fs_item && first_fs_item->next) ? first_fs_item->next->next : NULL;
	for (FSItem *p = start; p != NULL; p = p->next)
		++count;

	const bool use_v2 = !g_mount_roots.empty() || g_virtual_root_mode;
	size_t need = use_v2 ? 24u : 20u; // v1 header + optional v2 root_flags(4)
	for (FSItem *p = start; p != NULL; p = p->next) {
		const uint32 name_len = p->name ? (uint32)strlen(p->name) : 0u;
		need += 4u + 4u + 8u + 4u + 4u + name_len + 32u;
		if (use_v2) {
			const uint32 mlen = p->mount_root_path ? (uint32)strlen(p->mount_root_path) : 0u;
			need += 4u + 4u + mlen;
		}
	}
	if (out_len)
		*out_len = need;
	if (!buf || need > cap)
		return false;

	size_t pos = 0;
	extfs_put_u32(buf, &pos, use_v2 ? 2u : 1u);
	extfs_put_u32(buf, &pos, fs_data);
	extfs_put_u32(buf, &pos, (uint32)drive_number);
	extfs_put_u32(buf, &pos, next_cnid);
	extfs_put_u32(buf, &pos, count);
	if (use_v2)
		extfs_put_u32(buf, &pos, g_virtual_root_mode ? 1u : 0u);
	for (FSItem *p = start; p != NULL; p = p->next) {
		const uint32 name_len = p->name ? (uint32)strlen(p->name) : 0u;
		extfs_put_u32(buf, &pos, p->id);
		extfs_put_u32(buf, &pos, p->parent_id);
		extfs_put_u64(buf, &pos, (uint64)(int64)p->mtime);
		extfs_put_u32(buf, &pos, (uint32)p->cache_dircount);
		extfs_put_u32(buf, &pos, name_len);
		if (name_len > 0) {
			memcpy(buf + pos, p->name, name_len);
			pos += name_len;
		}
		memcpy(buf + pos, p->guest_name, 32u);
		pos += 32u;
		if (use_v2) {
			const uint32 mflags = p->mount_read_only ? 1u : 0u;
			const uint32 mlen = p->mount_root_path ? (uint32)strlen(p->mount_root_path) : 0u;
			extfs_put_u32(buf, &pos, mflags);
			extfs_put_u32(buf, &pos, mlen);
			if (mlen > 0) {
				memcpy(buf + pos, p->mount_root_path, mlen);
				pos += mlen;
			}
		}
	}
	return pos == need;
}

static bool extfs_canonical_dir(const char *path, std::string &canon)
{
	if (!extfs_realpath_alloc(path, canon) || canon.size() >= (size_t)MAX_PATH_LENGTH)
		return false;
#ifndef WIN32
	struct stat st;
	if (lstat(canon.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
		return false;
#endif
	return true;
}

bool ss_extfs_load_cnids(const uint8 *buf, size_t len)
{
	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	if (!buf || len < 20u)
		return false;
	size_t pos = 0;
	uint32 ver = 0, fs_data_v = 0, drv_v = 0, next_v = 0, count = 0;
	if (!extfs_get_u32(buf, len, &pos, &ver) || (ver != 1u && ver != 2u) ||
	    !extfs_get_u32(buf, len, &pos, &fs_data_v) ||
	    !extfs_get_u32(buf, len, &pos, &drv_v) ||
	    !extfs_get_u32(buf, len, &pos, &next_v) ||
	    !extfs_get_u32(buf, len, &pos, &count) ||
	    count > 65536u) {
		return false;
	}
	uint32 root_flags = 0;
	if (ver == 2u && !extfs_get_u32(buf, len, &pos, &root_flags))
		return false;

	// Snapshot the host's currently authorized mount roots (canonicalized non-symlink
	// directories + read-only flag) before Phase 2 clears g_mount_roots.
	struct AuthorizedMountRoot {
		bool read_only;
	};
	std::unordered_map<std::string, AuthorizedMountRoot> authorized_mounts;
	for (FSItem *m : g_mount_roots) {
		if (!m || !m->mount_root_path || m->mount_root_path[0] != '/')
			continue;
		std::string canon;
		if (extfs_canonical_dir(m->mount_root_path, canon)) {
			auto it = authorized_mounts.find(canon);
			if (it == authorized_mounts.end()) {
				authorized_mounts[canon] = AuthorizedMountRoot{m->mount_read_only};
			} else {
				it->second.read_only = it->second.read_only || m->mount_read_only;
			}
		}
	}

	// Phase 1: parse and validate every record before mutating any live catalog state.
	struct ParsedCnidNode {
		uint32 id;
		uint32 pid;
		uint64 mt;
		uint32 dc;
		uint32 mflags;
		bool host_read_only;
		std::string name;
		char guest_name[32];
		std::string mount_root_path;
	};
	std::vector<ParsedCnidNode> parsed;
	parsed.reserve(count);
	std::unordered_set<uint32> seen_ids;
	std::unordered_set<std::string> seen_mount_paths;
	seen_ids.insert(ROOT_ID);
	uint32 max_id = (uint32)fsUsrCNID - 1u;

	for (uint32 i = 0; i < count; ++i) {
		uint32 id_v = 0, pid_v = 0, dc_v = 0, nlen = 0;
		uint64 mt_v = 0;
		if (!extfs_get_u32(buf, len, &pos, &id_v) ||
		    !extfs_get_u32(buf, len, &pos, &pid_v) ||
		    !extfs_get_u64(buf, len, &pos, &mt_v) ||
		    !extfs_get_u32(buf, len, &pos, &dc_v) ||
		    !extfs_get_u32(buf, len, &pos, &nlen) ||
		    nlen > 4096u ||
		    pos + nlen + 32u > len) {
			return false;
		}
		if (id_v <= ROOT_ID || id_v == pid_v || !seen_ids.insert(id_v).second)
			return false;
		if (id_v > max_id)
			max_id = id_v;
		const char *name_ptr = reinterpret_cast<const char *>(buf + pos);
		pos += nlen;
		// Reject empty or path-traversal components inside ExtFS CNID entries.
		if (nlen == 0u ||
		    memchr(name_ptr, '/', nlen) != NULL ||
		    memchr(name_ptr, '\0', nlen) != NULL ||
		    (nlen == 2u && name_ptr[0] == '.' && name_ptr[1] == '.') ||
		    (nlen == 1u && name_ptr[0] == '.'))
			return false;

		const uint8 *guest_ptr = buf + pos;
		pos += 32u;

		uint32 mflags = 0, mlen = 0;
		const char *mpath_ptr = NULL;
		std::string canon_mount_path;
		bool host_mount_read_only = false;
		if (ver == 2u) {
			if (!extfs_get_u32(buf, len, &pos, &mflags) ||
			    !extfs_get_u32(buf, len, &pos, &mlen) ||
			    mlen >= (uint32)MAX_PATH_LENGTH ||
			    pos + mlen > len) {
				return false;
			}
			mpath_ptr = reinterpret_cast<const char *>(buf + pos);
			pos += mlen;
			if (mlen > 0u) {
				if (pid_v != ROOT_ID || mpath_ptr[0] != '/' ||
				    memchr(mpath_ptr, '\0', mlen) != NULL ||
				    memchr(mpath_ptr, '\n', mlen) != NULL)
					return false;
				std::string mp(mpath_ptr, mlen);
				std::string canon_mp;
				if (!extfs_canonical_dir(mp.c_str(), canon_mp))
					return false;
				auto auth_it = authorized_mounts.find(canon_mp);
				if (auth_it == authorized_mounts.end())
					return false;
				if (!seen_mount_paths.insert(canon_mp).second)
					return false;
				canon_mount_path = std::move(canon_mp);
				host_mount_read_only = auth_it->second.read_only;
			}
		}

		ParsedCnidNode item = {};
		item.id = id_v;
		item.pid = pid_v;
		item.mt = mt_v;
		item.dc = dc_v;
		item.mflags = mflags;
		item.host_read_only = host_mount_read_only;
		item.name.assign(name_ptr, nlen);
		memcpy(item.guest_name, guest_ptr, 32u);
		item.guest_name[31] = 0;
		if (!canon_mount_path.empty())
			item.mount_root_path = std::move(canon_mount_path);
		parsed.push_back(std::move(item));
	}
	if (pos != len)
		return false;
	if (next_v < (uint32)fsUsrCNID || next_v <= max_id)
		return false;

	// O(N) 3-color acyclicity and rootedness verification: every node must reach ROOT_ID.
	std::unordered_map<uint32, size_t> id_to_idx;
	id_to_idx.reserve(parsed.size());
	for (size_t i = 0; i < parsed.size(); ++i) {
		if (parsed[i].id == ROOT_ID || parsed[i].id == parsed[i].pid)
			return false;
		id_to_idx[parsed[i].id] = i;
	}
	// 0 = unvisited, 1 = visiting, 2 = rooted at ROOT_ID
	std::vector<uint8> visit_state(parsed.size(), 0u);
	std::vector<size_t> path_stack;
	for (size_t start = 0; start < parsed.size(); ++start) {
		if (visit_state[start] == 2u)
			continue;
		path_stack.clear();
		size_t cur = start;
		while (true) {
			if (visit_state[cur] == 1u)
				return false;
			if (visit_state[cur] == 2u)
				break;
			visit_state[cur] = 1u;
			path_stack.push_back(cur);
			const uint32 pid = parsed[cur].pid;
			if (pid == ROOT_ID)
				break;
			auto pit = id_to_idx.find(pid);
			if (pit == id_to_idx.end())
				return false;
			cur = pit->second;
		}
		for (size_t idx : path_stack)
			visit_state[idx] = 2u;
	}

	if (!first_fs_item || !first_fs_item->next) {
		// ExtFS disabled at runtime; only validate stream cleanly.
		return count == 0u;
	}

	// Phase 2: stream is fully valid; replace dynamic nodes atomically.
	extfs_handle_table_reset();
	FSItem *root_item = first_fs_item->next;
	FSItem *old = root_item->next;
	while (old != NULL) {
		FSItem *next = old->next;
		delete[] old->mount_root_path;
		delete[] old->name;
		delete old;
		old = next;
	}
	root_item->next = NULL;
	last_fs_item = root_item;
	g_mount_roots.clear();
	g_mount_open_handles.clear();
	g_open_fcb_mount.clear();
	extfs_index_clear(true);

	for (const ParsedCnidNode &entry : parsed) {
		FSItem *node = new FSItem;
		node->next = NULL;
		node->id = entry.id;
		node->parent_id = entry.pid;
		node->parent = (entry.pid == ROOT_ID) ? root_item : find_fsitem_by_id(entry.pid);
		node->name = new char[entry.name.size() + 1u];
		memcpy(node->name, entry.name.data(), entry.name.size());
		node->name[entry.name.size()] = 0;
		memcpy(node->guest_name, entry.guest_name, 32u);
		node->guest_name[31] = 0;
		if (!entry.mount_root_path.empty()) {
			node->mount_root_path = new char[entry.mount_root_path.size() + 1u];
			memcpy(node->mount_root_path, entry.mount_root_path.data(), entry.mount_root_path.size());
			node->mount_root_path[entry.mount_root_path.size()] = 0;
			// Monotonic read-only: a snapshot cannot clear a host read-only share's lock.
			node->mount_read_only = ((entry.mflags & 1u) != 0u) || entry.host_read_only;
			g_mount_roots.push_back(node);
		} else {
			node->mount_root_path = NULL;
			node->mount_read_only = false;
		}
		node->mtime = (time_t)(int64)entry.mt;
		node->cache_dircount = (int)entry.dc;
		last_fs_item->next = node;
		last_fs_item = node;
		extfs_index_insert(node);
	}
	for (const ParsedCnidNode &entry : parsed) {
		FSItem *node = find_fsitem_by_id(entry.id);
		if (node && !node->parent) {
			node->parent = find_fsitem_by_id(entry.pid);
			extfs_index_attach_parent(node);
		}
	}

	g_virtual_root_mode = (ver == 2u) && ((root_flags & 1u) != 0u);
	ready = RootPath[0] != 0 || (g_virtual_root_mode && !g_mount_roots.empty());
	fs_data = fs_data_v;
	drive_number = (int)drv_v;
	next_cnid = next_v;
	g_extfs_volume_mounted = (fs_data != 0u && ready);
	// The saved record carries no delete identity and its format must not change
	// (the loader requires an exact length, and older builds must still load it).
	// This runs in restore step 5 (HLE drivers); the low-memory alias (step 7)
	// and CPU/MMU state (step 8) are not restored yet, so nothing can be
	// proven here: drop any identity of the replaced machine and leave the proof
	// to the first delete, which runs on the CPU thread (#170).
	extfs_delete_mount_clear();
	if (g_extfs_volume_mounted)
		extfs_delete_mount.restore_pending = 1;
	return true;
}

static void extfs_set_err(char *err_buf, size_t err_cap, const char *msg)
{
	if (err_buf && err_cap > 0) {
		strncpy(err_buf, msg ? msg : "", err_cap - 1);
		err_buf[err_cap - 1] = 0;
	}
}

static std::string extfs_sanitize_mount_label(const char *canon_path, const char *label)
{
	std::string raw;
	if (label && *label) {
		raw = label;
	} else if (canon_path && *canon_path) {
		const char *slash = strrchr(canon_path, '/');
		raw = (slash && slash[1]) ? (slash + 1) : "Shared";
	} else {
		raw = "Shared";
	}
	for (char &ch : raw) {
		if (ch == ':' || ch == '/' || (unsigned char)ch < 0x20)
			ch = '-';
	}
	if (!raw.empty() && raw[0] == '.')
		raw[0] = '_';
	if (raw.empty())
		raw = "Shared";
	return raw;
}

static void extfs_fill_root_info(FSItem *m, ExtFSMountRootInfo *out)
{
	if (!m || !out)
		return;
	memset(out, 0, sizeof(*out));
	out->cnid = m->id;
	const char *utf8_name = m->guest_name[0] ? macroman_to_host_encoding(m->guest_name) : NULL;
	const char *src_name = (utf8_name && *utf8_name) ? utf8_name : (m->name ? m->name : m->guest_name);
	size_t n = src_name ? strlen(src_name) : 0;
	if (n >= sizeof(out->name)) {
		n = sizeof(out->name) - 1;
		while (n > 0 && ((unsigned char)src_name[n] & 0xc0u) == 0x80u)
			--n;
	}
	if (n > 0 && src_name)
		memcpy(out->name, src_name, n);
	out->name[n] = 0;
	if (m->mount_root_path) {
		strncpy(out->path, m->mount_root_path, sizeof(out->path) - 1);
		out->path[sizeof(out->path) - 1] = 0;
	}
	out->read_only = m->mount_read_only;
	auto it = g_mount_open_handles.find(m->id);
	out->open_handles = (it != g_mount_open_handles.end()) ? it->second : 0;
}

bool ss_extfs_has_roots(void)
{
	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	return (RootPath[0] != 0) || !g_mount_roots.empty();
}

bool ss_extfs_has_writable_root(void)
{
	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	if (RootPath[0] != 0)
		return true;
	for (FSItem *m : g_mount_roots) {
		if (m && !m->mount_read_only)
			return true;
	}
	return false;
}

bool ss_extfs_is_mounted(void)
{
	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	return ready && g_extfs_volume_mounted && fs_data != 0;
}

bool ss_extfs_is_virtual_root(void)
{
	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	return g_virtual_root_mode;
}

const char *ss_extfs_primary_path(void)
{
	return RootPath;
}

size_t ss_extfs_list_roots(ExtFSMountRootInfo *out, size_t max_entries)
{
	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	const size_t n = g_mount_roots.size();
	if (out && max_entries > 0) {
		const size_t copy_n = n < max_entries ? n : max_entries;
		for (size_t i = 0; i < copy_n; ++i)
			extfs_fill_root_info(g_mount_roots[i], &out[i]);
	}
	return n;
}

size_t ss_extfs_get_snapshot(bool *out_mounted, bool *out_virtual_root,
                             char *primary_buf, size_t primary_cap,
                             ExtFSMountRootInfo *out, size_t max_entries)
{
	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	if (out_mounted)
		*out_mounted = ready && g_extfs_volume_mounted && fs_data != 0;
	if (out_virtual_root)
		*out_virtual_root = g_virtual_root_mode;
	if (primary_buf && primary_cap > 0) {
		strncpy(primary_buf, RootPath, primary_cap - 1);
		primary_buf[primary_cap - 1] = 0;
	}
	const size_t n = g_mount_roots.size();
	if (out && max_entries > 0) {
		const size_t copy_n = n < max_entries ? n : max_entries;
		for (size_t i = 0; i < copy_n; ++i)
			extfs_fill_root_info(g_mount_roots[i], &out[i]);
	}
	return n;
}

bool ss_extfs_add_root(const char *host_path, const char *label, bool read_only,
                       ExtFSMountRootInfo *out_info, char *err_buf, size_t err_cap)
{
	if (!host_path || host_path[0] != '/' ||
	    strchr(host_path, '\n') != NULL || strchr(host_path, '\r') != NULL ||
	    strlen(host_path) >= (size_t)MAX_PATH_LENGTH - 64) {
		extfs_set_err(err_buf, err_cap, "Invalid shared folder path.");
		return false;
	}
	std::string canon_str;
	if (!extfs_realpath_alloc(host_path, canon_str) ||
	    canon_str.size() >= (size_t)MAX_PATH_LENGTH - 64) {
		extfs_set_err(err_buf, err_cap, "Shared folder does not exist or cannot be resolved.");
		return false;
	}
	const char *canon = canon_str.c_str();
	struct stat st;
	if (stat(canon, &st) != 0 || !S_ISDIR(st.st_mode)) {
		extfs_set_err(err_buf, err_cap, "Shared folder path is not a directory.");
		return false;
	}
	if (access(canon, R_OK) != 0) {
		extfs_set_err(err_buf, err_cap, "Shared folder cannot be read.");
		return false;
	}
	if (!read_only && access(canon, W_OK) != 0) {
		extfs_set_err(err_buf, err_cap, "Shared folder is not writable.");
		return false;
	}

	// Perform host disk resolution/stat/access strictly before taking any lock.
	// When adding a writable root, the bridge guard acquires g_bridge.mu before
	// invoking commit() which takes g_extfs_mutex, keeping total lock order
	// g_bridge.mu -> g_extfs_mutex without TOCTOU races against run_script.
	struct AddRootCommit {
		const char *host_path;
		const char *label;
		bool read_only;
		const char *canon;
		struct stat st;
		ExtFSMountRootInfo *out_info;
		char *err_buf;
		size_t err_cap;

		static bool run(void *opaque) {
			AddRootCommit *c = static_cast<AddRootCommit *>(opaque);
			std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
			if (!first_fs_item || !first_fs_item->next) {
				extfs_set_err(c->err_buf, c->err_cap, "ExtFS root catalog is not initialized.");
				return false;
			}
			if (RootPath[0] != 0) {
				std::string prim_canon;
				const char *prim_target = extfs_realpath_alloc(RootPath, prim_canon) ? prim_canon.c_str() : RootPath;
				if (strcmp(RootPath, c->canon) == 0 || strcmp(prim_target, c->canon) == 0 || strcmp(RootPath, c->host_path) == 0) {
					extfs_set_err(c->err_buf, c->err_cap, "Folder is already the primary shared folder.");
					return false;
				}
			}
			for (FSItem *existing : g_mount_roots) {
				if (existing->mount_root_path && strcmp(existing->mount_root_path, c->canon) == 0) {
					extfs_set_err(c->err_buf, c->err_cap, "Folder is already mounted.");
					return false;
				}
			}

			FSItem *root_item = first_fs_item->next;
			const std::string sanitized = extfs_sanitize_mount_label(c->canon, c->label);
			// If the primary RootPath has an unindexed entry with the same Mac name,
			// index it before deduplicating the new mount root's guest name.
			if (!g_virtual_root_mode && RootPath[0] != 0)
				(void)find_fsitem_guest(sanitized.c_str(), root_item, false);

			FSItem *m = new FSItem;
			last_fs_item->next = m;
			m->next = NULL;
			last_fs_item = m;
			m->id = next_cnid++;
			m->parent_id = ROOT_ID;
			m->parent = root_item;
			m->name = new char[sanitized.size() + 1];
			memcpy(m->name, sanitized.c_str(), sanitized.size() + 1);
			m->mount_root_path = new char[strlen(c->canon) + 1];
			strcpy(m->mount_root_path, c->canon);
			m->mount_read_only = c->read_only;
			const char *converted = host_encoding_to_macroman(m->name);
			char mac_buf[MAX_PATH_LENGTH];
			strncpy(mac_buf, converted ? converted : m->name, sizeof(mac_buf) - 1);
			mac_buf[sizeof(mac_buf) - 1] = 0;
			extfs_unique_guest_name(c->canon, mac_buf, root_item, m->guest_name);
			m->mtime = 0;
			m->cache_dircount = 0;
			extfs_index_insert(m);
			g_mount_roots.push_back(m);

			if (RootPath[0] == 0) {
				g_virtual_root_mode = true;
				ready = true;
				if (root_stat.st_mode == 0)
					root_stat = c->st;
			}
			extfs_bump_root_virtual_mtime();
			extfs_fill_root_info(m, c->out_info);
			return true;
		}
	};

	AddRootCommit commit{host_path, label, read_only, canon, st, out_info, err_buf, err_cap};
	if (!read_only) {
		ExtFSWritableAddGuardFn guard = ss_extfs_writable_add_guard_slot();
		if (guard)
			return guard(AddRootCommit::run, &commit, err_buf, err_cap);
	}
	return AddRootCommit::run(&commit);
}

bool ss_extfs_remove_root(const char *host_path, uint32 *out_cnid,
                          char *err_buf, size_t err_cap)
{
	if (!host_path || host_path[0] == 0) {
		extfs_set_err(err_buf, err_cap, "Missing shared folder path.");
		return false;
	}
	std::string trimmed(host_path);
	while (trimmed.size() > 1 && trimmed.back() == '/')
		trimmed.pop_back();
	std::string canon_str;
	const char *target = extfs_realpath_alloc(host_path, canon_str) ? canon_str.c_str() : trimmed.c_str();

	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	FSItem *match = NULL;
	for (FSItem *m : g_mount_roots) {
		if (!m->mount_root_path)
			continue;
		if (strcmp(m->mount_root_path, target) == 0 ||
		    strcmp(m->mount_root_path, host_path) == 0 ||
		    strcmp(m->mount_root_path, trimmed.c_str()) == 0) {
			match = m;
			break;
		}
	}
	if (!match) {
		extfs_set_err(err_buf, err_cap, "Shared folder is not mounted.");
		return false;
	}
	auto hit = g_mount_open_handles.find(match->id);
	if (hit != g_mount_open_handles.end() && hit->second > 0) {
		extfs_set_err(err_buf, err_cap, "Close open files in this shared folder before removing it.");
		return false;
	}
	if (out_cnid)
		*out_cnid = match->id;
	retire_fsitem(match);
	return true;
}

/*
 *  Live shared-folder CNID-preservation invariant (NewSheep#3735 req;
 *  UX reference: Guilherme Rambo (insidegui), VirtualBuddy ff855c2808).
 *
 *  1. Adding or removing a live shared-folder root MUST NEVER reset next_cnid,
 *     re-run ExtFSResetForRestart(), or renumber existing FSItems. Finder holds
 *     CNIDs (>= fsUsrCNID) in open windows, FCBs (fcbFlNm), WDs (wdDirID), and
 *     aliases across all surviving roots.
 *  2. Removing a live root retires only that root's subtree (retire_fsitem
 *     semantics): surviving roots keep identical FSItem::id, parent_id, and
 *     g_cnid_index mappings, and retired CNIDs are tombstoned (never reused).
 *  3. Adding a new live root allocates from monotonic next_cnid so CNIDs across
 *     all mounted shared-folder roots remain globally collision-free.
 *  4. ss_extfs_save_cnids() / ss_extfs_load_cnids() preserve surviving CNIDs
 *     and next_cnid across snapshot save/restore.
 */

void ExtFSResetForRestart(void)
{
	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	extfs_handle_table_reset();
	extfs_delete_mount_clear();
	if (save_trace_enabled()) save_trace.stop("restart");
	fs_data = 0;
	drive_number = 0;
	next_cnid = fsUsrCNID;
	g_extfs_volume_mounted = false;

	struct SavedMountRoot {
		std::string name;
		std::string guest_name;
		std::string path;
		bool read_only;
	};
	std::vector<SavedMountRoot> saved_roots;
	saved_roots.reserve(g_mount_roots.size());
	for (FSItem *m : g_mount_roots) {
		if (m && m->mount_root_path) {
			SavedMountRoot sr;
			sr.name = m->name ? m->name : "";
			sr.guest_name = m->guest_name;
			sr.path = m->mount_root_path;
			sr.read_only = m->mount_read_only;
			saved_roots.push_back(sr);
		}
	}
	g_mount_roots.clear();

	FSItem *root_item = NULL;
	if (first_fs_item != NULL && first_fs_item->next != NULL) {
		root_item = first_fs_item->next;
		FSItem *p = root_item->next;
		while (p != NULL) {
			FSItem *next = p->next;
			delete[] p->mount_root_path;
			delete[] p->name;
			delete p;
			p = next;
		}
		root_item->next = NULL;
		root_item->mtime = 0;
		root_item->cache_dircount = 0;
		last_fs_item = root_item;
	}
	extfs_index_clear(true);

	if (root_item != NULL) {
		for (const SavedMountRoot &sr : saved_roots) {
			FSItem *m = new FSItem;
			last_fs_item->next = m;
			m->next = NULL;
			last_fs_item = m;
			m->id = next_cnid++;
			m->parent_id = ROOT_ID;
			m->parent = root_item;
			m->name = new char[sr.name.size() + 1];
			memcpy(m->name, sr.name.c_str(), sr.name.size() + 1);
			strncpy(m->guest_name, sr.guest_name.c_str(), 31);
			m->guest_name[31] = 0;
			m->mount_root_path = new char[sr.path.size() + 1];
			memcpy(m->mount_root_path, sr.path.c_str(), sr.path.size() + 1);
			m->mount_read_only = sr.read_only;
			m->mtime = 0;
			m->cache_dircount = 0;
			extfs_index_insert(m);
			g_mount_roots.push_back(m);
		}
	}
	if (RootPath[0] == 0 && g_mount_roots.empty()) {
		g_virtual_root_mode = false;
		ready = false;
	}
}


/*
 *  Install file system
 */

bool InstallExtFS(void)
{
	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	int num_blocks = 0xffff;	// Fake number of blocks of our drive
	M68kRegisters r = {};

	D(bug("InstallExtFS\n"));
	if (!ready)
		return false;

	// FSM present?
	r.d[0] = gestaltFSAttr;
	Execute68kTrap(0xa1ad, &r);	// Gestalt()
	D(bug("FSAttr %d, %08x\n", r.d[0], r.a[0]));
	if ((r.d[0] & 0xffff) || !(r.a[0] & (1 << gestaltHasFileSystemManager))) {
		printf("WARNING: No FSM present, disabling ExtFS\n");
		return false;
	}

	// Yes, version >=1.2?
	r.d[0] = gestaltFSMVersion;
	Execute68kTrap(0xa1ad, &r);	// Gestalt()
	D(bug("FSMVersion %d, %08x\n", r.d[0], r.a[0]));
	if ((r.d[0] & 0xffff) || (r.a[0] < 0x0120)) {
		printf("WARNING: FSM <1.2 found, disabling ExtFS\n");
		return false;
	}

	D(bug("FSM present\n"));

	// Yes, allocate file system stack
	r.d[0] = STACK_SIZE;
	Execute68kTrap(0xa71e, &r);		// NewPtrSysClear()
	if (r.a[0] == 0) {
		fprintf(stderr, "[EXTFS] install failed stage=NewPtrSysClear(stack) err=memFullErr\n");
		return false;
	}
	uint32 fs_stack = r.a[0];

	// Allocate memory for our data structures and 68k code
	r.d[0] = SIZEOF_fsdat;
	Execute68kTrap(0xa71e, &r);		// NewPtrSysClear()
	if (r.a[0] == 0) {
		fprintf(stderr, "[EXTFS] install failed stage=NewPtrSysClear(data) err=memFullErr\n");
		return false;
	}
	fs_data = r.a[0];

	// Set up 68k code fragments
	int p = fs_data + fsCommProcStub;
	WriteMacInt16(p, M68K_EMUL_OP_EXTFS_COMM); p += 2;
	WriteMacInt16(p, M68K_RTD); p += 2;
	WriteMacInt16(p, 10); p += 2;
	if (p - fs_data != fsHFSProcStub)
		goto fsdat_error;
	WriteMacInt16(p, M68K_EMUL_OP_EXTFS_HFS); p += 2;
	WriteMacInt16(p, M68K_RTD); p += 2;
	WriteMacInt16(p, 16);
	p = fs_data + fsAllocateVCB;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x2f08); p+= 2;	// move.l a0,-(sp)
	WriteMacInt16(p, 0x2f09); p+= 2;	// move.l a1,-(sp)
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x7006); p+= 2;	// UTAllocateVCB
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsAddNewVCB)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x3f00); p+= 2;	// move.w d0,-(sp)
	WriteMacInt16(p, 0x2f08); p+= 2;	// move.l a0,-(a7)
	WriteMacInt16(p, 0x2f09); p+= 2;	// move.l a1,-(a7)
	WriteMacInt16(p, 0x7007); p+= 2;	// UTAddNewVCB
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsDetermineVol)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x2f08); p+= 2;	// move.l a0,-(sp)
	WriteMacInt16(p, 0x2f09); p+= 2;	// move.l a1,-(sp)
	WriteMacInt16(p, 0x2f0a); p+= 2;	// move.l a2,-(sp)
	WriteMacInt16(p, 0x2f0b); p+= 2;	// move.l a3,-(sp)
	WriteMacInt16(p, 0x2f0c); p+= 2;	// move.l a4,-(sp)
	WriteMacInt16(p, 0x701d); p+= 2;	// UTDetermineVol
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsResolveWDCB)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x2f00); p+= 2;	// move.l d0,-(sp)
	WriteMacInt16(p, 0x3f01); p+= 2;	// move.w d1,-(sp)
	WriteMacInt16(p, 0x3f02); p+= 2;	// move.w d2,-(sp)
	WriteMacInt16(p, 0x2f08); p+= 2;	// move.l a0,-(sp)
	WriteMacInt16(p, 0x700e); p+= 2;	// UTResolveWDCB
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsGetDefaultVol)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x2f08); p+= 2;	// move.l a0,-(sp)
	WriteMacInt16(p, 0x7012); p+= 2;	// UTGetDefaultVol
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsGetPathComponentName)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x2f08); p+= 2;	// move.l a0,-(sp)
	WriteMacInt16(p, 0x701c); p+= 2;	// UTGetPathComponentName
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsParsePathname)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x2f08); p+= 2;	// move.l a0,-(sp)
	WriteMacInt16(p, 0x2f09); p+= 2;	// move.l a1,-(sp)
	WriteMacInt16(p, 0x701b); p+= 2;	// UTParsePathname
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsDisposeVCB)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x2f08); p+= 2;	// move.l a0,-(sp)
	WriteMacInt16(p, 0x7008); p+= 2;	// UTDisposeVCB
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsCheckWDRefNum)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x3f00); p+= 2;	// move.w d0,-(sp)
	WriteMacInt16(p, 0x7013); p+= 2;	// UTCheckWDRefNum
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsSetDefaultVol)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x2f00); p+= 2;	// move.l d0,-(sp)
	WriteMacInt16(p, 0x2f01); p+= 2;	// move.l d1,-(sp)
	WriteMacInt16(p, 0x3f02); p+= 2;	// move.w d2,-(sp)
	WriteMacInt16(p, 0x7011); p+= 2;	// UTSetDefaultVol
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsAllocateFCB)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x2f08); p+= 2;	// move.l a0,-(sp)
	WriteMacInt16(p, 0x2f09); p+= 2;	// move.l a1,-(sp)
	WriteMacInt16(p, 0x7000); p+= 2;	// UTAllocateFCB
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsReleaseFCB)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x3f00); p+= 2;	// move.w d0,-(sp)
	WriteMacInt16(p, 0x7001); p+= 2;	// UTReleaseFCB
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsIndexFCB)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x2f08); p+= 2;	// move.l a0,-(sp)
	WriteMacInt16(p, 0x2f09); p+= 2;	// move.l a1,-(sp)
	WriteMacInt16(p, 0x2f0a); p+= 2;	// move.l a2,-(sp)
	WriteMacInt16(p, 0x7004); p+= 2;	// UTIndexFCB
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsResolveFCB)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x3f00); p+= 2;	// move.w d0,-(sp)
	WriteMacInt16(p, 0x2f08); p+= 2;	// move.l a0,-(sp)
	WriteMacInt16(p, 0x7005); p+= 2;	// UTResolveFCB
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsAdjustEOF)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x3f00); p+= 2;	// move.w d0,-(sp)
	WriteMacInt16(p, 0x7010); p+= 2;	// UTAdjustEOF
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsAllocateWDCB)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x2f08); p+= 2;	// move.l a0,-(sp)
	WriteMacInt16(p, 0x700c); p+= 2;	// UTAllocateWDCB
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsReleaseWDCB)
		goto fsdat_error;
	WriteMacInt16(p, 0x4267); p+= 2;	// clr.w -(sp)
	WriteMacInt16(p, 0x3f00); p+= 2;	// move.w d0,-(sp)
	WriteMacInt16(p, 0x700d); p+= 2;	// UTReleaseWDCB
	WriteMacInt16(p, 0xa824); p+= 2;	// FSMgr
	WriteMacInt16(p, 0x301f); p+= 2;	// move.w (sp)+,d0
	WriteMacInt16(p, M68K_RTS); p+= 2;
	if (p - fs_data != fsLocateFCB)
		goto fsdat_error;
	extfs_init_locate_fcb_stub(p);
	p += SIZEOF_fsLocateFCB;
	if (p - fs_data != SIZEOF_fsdat)
		goto fsdat_error;

	// Set up drive status
	WriteMacInt8(fs_data + fsDrvStatus + dsDiskInPlace, 8);	// Fixed disk
	WriteMacInt8(fs_data + fsDrvStatus + dsInstalled, 1);
	WriteMacInt16(fs_data + fsDrvStatus + dsQType, hard20);
	WriteMacInt16(fs_data + fsDrvStatus + dsDriveSize, num_blocks & 0xffff);
	WriteMacInt16(fs_data + fsDrvStatus + dsDriveS1, num_blocks >> 16);
	WriteMacInt16(fs_data + fsDrvStatus + dsQFSID, MY_FSID);

	// Add drive to drive queue
	drive_number = FindFreeDriveNumber(1);
	D(bug(" adding drive %d\n", drive_number));
	// #38: the drive-queue label.  Historically always DiskRefNum (-63), whatever owns
	// unit 62.  ExtFSUnixDriveRefNum() returns -63 everywhere except a VERIFIED
	// NS_EXTFS_SINGLE_DISK_OWNER .Disk, whose actual (free, never-62) unit it names, so
	// the label and a real driver agree.  OldWorld, New Classic and the classic NewWorld
	// path are unchanged.
	// (Assigned, not initialised: the fsdat_error gotos above may not cross an initialiser.)
	int16 unix_refnum;
	unix_refnum = ExtFSUnixDriveRefNum();
	if (unix_refnum != DiskRefNum)
		fprintf(stderr, "[EXTFS] Unix drive-queue label refnum=%d (single-owner unit)\n", (int)unix_refnum);
	r.d[0] = (drive_number << 16) | (unix_refnum & 0xffff);
	r.a[0] = fs_data + fsDrvStatus + dsQLink;
	Execute68kTrap(0xa04e, &r);	// AddDrive()

	// Init FSDRec and install file system
	D(bug(" installing file system\n"));
	WriteMacInt16(fs_data + fsFSD + fsdLength, SIZEOF_FSDRec);
	WriteMacInt16(fs_data + fsFSD + fsdVersion, fsdVersion1);
	WriteMacInt16(fs_data + fsFSD + fileSystemFSID, MY_FSID);
	Host2Mac_memcpy(fs_data + fsFSD + fileSystemName, FS_NAME, 32);
	WriteMacInt32(fs_data + fsFSD + fileSystemCommProc, fs_data + fsCommProcStub);
	WriteMacInt32(fs_data + fsFSD + fsdHFSCI + compInterfProc, fs_data + fsHFSProcStub);
	WriteMacInt32(fs_data + fsFSD + fsdHFSCI + stackTop, fs_stack + STACK_SIZE);
	WriteMacInt32(fs_data + fsFSD + fsdHFSCI + stackSize, STACK_SIZE);
	WriteMacInt32(fs_data + fsFSD + fsdHFSCI + idSector, (uint32)-1);
	r.a[0] = fs_data + fsFSD;
	r.d[0] = 0;					// InstallFS
	Execute68kTrap(0xa0ac, &r);	// FSMDispatch()
	D(bug(" InstallFS() returned %d\n", r.d[0]));
	if ((int16)r.d[0] != noErr) {
		fprintf(stderr, "[EXTFS] install failed stage=InstallFS osErr=%d\n", (int16)r.d[0]);
		fs_data = 0;
		g_extfs_volume_mounted = false;
		return false;
	}

	// Enable HFS component
	D(bug(" enabling HFS component\n"));
	WriteMacInt32(fs_data + fsFSD + fsdHFSCI + compInterfMask, ReadMacInt32(fs_data + fsFSD + fsdHFSCI + compInterfMask) | (fsmComponentEnableMask | hfsCIResourceLoadedMask | hfsCIDoesHFSMask));
	r.a[0] = fs_data + fsFSD;
	r.d[3] = SIZEOF_FSDRec;
	r.d[4] = MY_FSID;
	r.d[0] = 5;					// SetFSInfo
	Execute68kTrap(0xa0ac, &r);	// FSMDispatch()
	D(bug(" SetFSInfo() returned %d\n", r.d[0]));
	if ((int16)r.d[0] != noErr) {
		fprintf(stderr, "[EXTFS] install failed stage=SetFSInfo osErr=%d\n", (int16)r.d[0]);
		fs_data = 0;
		g_extfs_volume_mounted = false;
		return false;
	}

	// Mount volume
	D(bug(" mounting volume\n"));
	WriteMacInt32(fs_data + fsPB + ioBuffer, fs_data + fsVMI);
	WriteMacInt16(fs_data + fsVMI + vmiLength, SIZEOF_VolumeMountInfoHeader);
	WriteMacInt32(fs_data + fsVMI + vmiMedia, MY_MEDIA_TYPE);
	r.a[0] = fs_data + fsPB;
	r.d[0] = 0x41;				// PBVolumeMount
	Execute68kTrap(0xa260, &r);	// HFSDispatch()
	D(bug(" PBVolumeMount() returned %d\n", r.d[0]));
	if ((int16)r.d[0] != noErr) {
		fprintf(stderr, "[EXTFS] install failed stage=PBVolumeMount osErr=%d\n", (int16)r.d[0]);
		fs_data = 0;
		g_extfs_volume_mounted = false;
		return false;
	}
	g_extfs_volume_mounted = true;
	fprintf(stderr, "[EXTFS] mounted drive=%d fsid=%d volume='Unix'\n", drive_number, MY_FSID);
	return true;

fsdat_error:
	fs_data = 0;
	g_extfs_volume_mounted = false;
	printf("FATAL: ExtFS data block initialization error\n");
	QuitEmulator();
	return false;
}


/*
 *  FS communications function
 */

int16 ExtFSComm(uint16 message, uint32 paramBlock, uint32 globalsPtr)
{
	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	D(bug("ExtFSComm(%d, %08lx, %08lx)\n", message, paramBlock, globalsPtr));

	/* #1958: the param block the three field-reading messages below take.  The
	 * extent is the last byte this function touches for that message, and the
	 * refusal is the answer each message already gives on its other failure
	 * path: afpItemNotFound for the icon (as the #1691 branch below), extFSErr
	 * ("not our volume") for the two identification messages, which makes the
	 * File Manager ask the next file system rather than fail the mount. */
	{
		uint32 pb_extent = 0;
		int16 refusal = noErr;
		switch (message) {
			case ffsGetIconMessage:    pb_extent = iconType + 1;  refusal = -5012;    break;
			case ffsIDDiskMessage:     pb_extent = ioVRefNum + 2; refusal = extFSErr; break;
			case ffsIDVolMountMessage: pb_extent = ioBuffer + 4;  refusal = extFSErr; break;
			default: break;
		}
		if (!extfs_fields_ok(EXTFS_SITE(COMM_PB), paramBlock, pb_extent, VMGB_ACCESS_READWRITE))
			return refusal;
	}

	switch (message) {
		case ffsNopMessage:
		case ffsLoadMessage:
		case ffsUnloadMessage:
			return noErr;

		case ffsGetIconMessage: {		// Get disk/drive icon
			if (ReadMacInt8(paramBlock + iconType) == kLargeIcon && ReadMacInt32(paramBlock + requestSize) >= sizeof(ExtFSIcon)) {
				const uint32 icon_buffer = ReadMacInt32(paramBlock + iconBufferPtr);
#ifdef SHEEPSHAVER
				/* #1691 (NS_M18_HLE_GUEST_BUFFER_XLATE, DEFAULT ON since #1883; =0 opts out).
				 *
				 * WHY (technical): iconBufferPtr is an output buffer the FINDER chose,
				 * read out of an FSMGetIconRec that is itself inside RAM. Under guest
				 * VM-on that pointer may legally be a logical address above RAMSize --
				 * measured 5/5 byte-identical at 0x102d5e00, 2.96 MiB past the end of the
				 * NATMEM mapping, with a valid PTE behind it (RPN 0x089a2000, R=1, C=1).
				 * Host2Mac_memcpy is flat and untranslated, so the 256-byte store walked
				 * off the mapping: SIGSEGV ea 0x4000102d5ec0 in ExtFSComm, ~70-100 s after
				 * [READY]. The translating path is the default since #1883; with the =0
				 * opt-out the else branch below is the original line.
				 *
				 * WHY (plain): the Finder asked for our volume's desktop icon and told us
				 * where to put it; we resolved that address the wrong way and killed the
				 * emulator instead of drawing an icon.
				 *
				 * WHAT A REFUSAL DOES NOT MEAN: NULL says only that we could not PROVE we
				 * can serve all 256 bytes -- it is not a finding that the guest pointer is
				 * invalid, and a miss is indistinguishable from an identity mapping there.
				 * Scope is this one site; #1695 lists the other 10, and anything reached
				 * through Execute68k is untouched either way. afpItemNotFound is the same
				 * error the else branch two lines below already returns and the Finder
				 * already handles, so a refusal costs a generic icon, not a crash. */
				if (ns_m18_hle_guest_buffer_xlate_on()) {
					int icon_reason = 0;
					uint32 icon_pa = 0;
					int icon_arch = -1;
					uint8 *const icon_host =
						vm_guest_buffer_host_access_ex(icon_buffer, (uint32)sizeof(ExtFSIcon), VMGB_ACCESS_WRITE,
						                        &icon_reason, &icon_pa, &icon_arch);
					/* Bounded in-band witness: an armed gate that prints nothing is
					 * indistinguishable from one that never ran (HOW-WE-WORK).
					 *
					 * reason= is load-bearing, not decoration.  SERVED and REFUSED
					 * alone cannot separate the three live hypotheses on #1703 --
					 * MSR[DR]=0 inside an EmulOp (reason=dr-off, which would mean the
					 * translate path is dead code at this layer), a consult miss
					 * (reason=no-translation), and our own span checks rejecting a
					 * mapping we hold (reason=discontiguous|phys-unbacked).  arch= is
					 * the diagnostic cross-check described in vm_guest_buffer.h and
					 * did not influence the verdict; arch=1 on a refusal means the
					 * architectural walk finds a mapping our consult did not.  pa=0
					 * means "not resolved", not physical address zero. */
					static int icon_witness_left = 8;
					if (icon_witness_left > 0) {
						icon_witness_left--;
						fprintf(stderr, "[EXTFS-ICON] buf=%08x len=%u verdict=%s "
						        "reason=%s pa=%08x arch=%d\n",
						        icon_buffer, (unsigned)sizeof(ExtFSIcon),
						        icon_host != NULL ? "SERVED" : "REFUSED",
						        vm_guest_buffer_reason_name(icon_reason),
						        (unsigned)icon_pa, icon_arch);
					}
					/* #2017: count every answer, without a budget, in the
					 * [HLE-GUEST-SPAN] REPORT (site=extfs-icon); the 8-line witness
					 * above is spent by the first few icon requests. */
					ns_hle_guest_span_count(NS_HLE_SITE_EXTFS_ICON, icon_buffer,
					                        icon_host != NULL, icon_reason);
					if (icon_host == NULL)
						return -5012;	// afpItemNotFound; see #1691
					memcpy(icon_host, ExtFSIcon, sizeof(ExtFSIcon));
				} else
#endif
				Host2Mac_memcpy(icon_buffer, ExtFSIcon, sizeof(ExtFSIcon));
				WriteMacInt32(paramBlock + actualSize, sizeof(ExtFSIcon));
				return noErr;
			} else
				return -5012;	// afpItemNotFound
		}

		case ffsIDDiskMessage: {		// Check if volume is handled by our FS
			if ((int16)ReadMacInt16(paramBlock + ioVRefNum) == drive_number)
				return noErr;
			else
				return extFSErr;
		}

		case ffsIDVolMountMessage: {	// Check if volume can be mounted by our FS
			/* #1958: ioBuffer is a VolumeMountInfo the caller supplied; read its
			 * vmiMedia word only if that page resolves.  Refusing answers "not
			 * ours", the same as a foreign media type. */
			const uint32 vmi = ReadMacInt32(paramBlock + ioBuffer);
			if (!extfs_fields_ok(EXTFS_SITE(VOLMOUNT_INFO), vmi + vmiMedia, 4, VMGB_ACCESS_READ))
				return extFSErr;
			if (ReadMacInt32(vmi + vmiMedia) == MY_MEDIA_TYPE)
				return noErr;
			else
				return extFSErr;
		}

		default:
			return fsmUnknownFSMMessageErr;
	}
}


/*
 *  Get current directory specified by given ParamBlock/dirID
 */

static int16 get_current_dir(uint32 pb, uint32 dirID, uint32 &current_dir, bool no_vol_name = false)
{
	M68kRegisters r = {};
	int16 result;

	// Determine volume
	D(bug("  determining volume, dirID %d\n", dirID));
	r.a[0] = pb;
	r.a[1] = fs_data + fsReturn;
	r.a[2] = fs_data + fsReturn + 2;
	r.a[3] = fs_data + fsReturn + 4;
	r.a[4] = fs_data + fsReturn + 6;
	uint32 name_ptr = 0;
	if (no_vol_name) {
		name_ptr = ReadMacInt32(pb + ioNamePtr);
		WriteMacInt32(pb + ioNamePtr, 0);
	}
	Execute68k(fs_data + fsDetermineVol, &r);
	if (no_vol_name)
		WriteMacInt32(pb + ioNamePtr, name_ptr);
	int16 status = ReadMacInt16(fs_data + fsReturn);
	D(bug("  UTDetermineVol() returned %d, status %d\n", r.d[0], status));
	result = (int16)(r.d[0] & 0xffff);
	save_trace_field("determine-volume", result, status, dirID);

	if (result == noErr) {
		switch (status) {
			case dtmvFullPathname:	// Determined by full pathname
				current_dir = ROOT_ID;
				break;

			case dtmvVRefNum:		// Determined by refNum or by drive number
			case dtmvDriveNum:
				current_dir = dirID ? dirID : ROOT_ID;
				break;

			case dtmvWDRefNum:		// Determined by working directory refNum
				if (dirID) {
					current_dir = dirID;
				} else {
					D(bug("  resolving WDCB\n"));
					r.d[0] = 0;
					r.d[1] = 0;
					r.d[2] = ReadMacInt16(pb + ioVRefNum);
					r.a[0] = fs_data + fsReturn;
					Execute68k(fs_data + fsResolveWDCB, &r);
					uint32 wdcb = ReadMacInt32(fs_data + fsReturn);
					D(bug("  UTResolveWDCB() returned %d, dirID %d\n", r.d[0], ReadMacInt32(wdcb + wdDirID)));
					result = (int16)(r.d[0] & 0xffff);
					/* #1958: the WDCB pointer came back from guest code; read its
					 * dirID only if the record resolves (paramErr otherwise). */
					if (result == noErr && !extfs_fields_ok(EXTFS_SITE(WDCB), wdcb, SIZEOF_WDCBRec, VMGB_ACCESS_READ))
						result = paramErr;
					if (result == noErr)
						current_dir = ReadMacInt32(wdcb + wdDirID);
				}
				break;

			case dtmvDefault:		// Determined by default volume
				if (dirID) {
					current_dir = dirID;
				} else {
					uint32 wdpb = fs_data + fsReturn;
					WriteMacInt32(wdpb + ioNamePtr, 0);
					D(bug("  getting default volume\n"));
					r.a[0] = wdpb;
					Execute68k(fs_data + fsGetDefaultVol, &r);
					D(bug("  UTGetDefaultVol() returned %d, dirID %d\n", r.d[0], ReadMacInt32(wdpb + ioWDDirID)));
					result = (int16)(r.d[0] & 0xffff);
					if (result == noErr)
						current_dir = ReadMacInt32(wdpb + ioWDDirID);
				}
				break;

			default:
				result = paramErr;
				break;
		}
	}
	save_trace_field("directory", result, result == noErr, result == noErr ? current_dir : 0);
	return result;
}


/*
 *  Get path component name
 */

static int16 get_path_component_name(uint32 rec)
{
//	D(bug("  getting path component\n"));
	M68kRegisters r = {};
	r.a[0] = rec;
	Execute68k(fs_data + fsGetPathComponentName, &r);
//	D(bug("  UTGetPathComponentName returned %d\n", r.d[0]));
	return (int16)(r.d[0] & 0xffff);
}


/*
 *  Get FSItem and full path (->full_path) for file/dir specified in ParamBlock
 */

static int16 get_item_and_path(uint32 pb, uint32 dirID, FSItem *&item, bool no_vol_name = false, bool allow_missing_leaf = true)
{
	M68kRegisters r = {};

	// Find FSItem for parent directory
	int16 result;
	uint32 current_dir;
	if ((result = get_current_dir(pb, dirID, current_dir, no_vol_name)) != noErr)
		return result;
	D(bug("  current dir %08x\n", current_dir));
	FSItem *p = find_fsitem_by_id(current_dir);
	if (p == NULL)
		return dirNFErr;

	// Start parsing
	uint32 parseRec = fs_data + fsParseRec;
	WriteMacInt32(parseRec + ppNamePtr, ReadMacInt32(pb + ioNamePtr));
	WriteMacInt16(parseRec + ppStartOffset, 0);
	WriteMacInt16(parseRec + ppComponentLength, 0);
	WriteMacInt8(parseRec + ppMoreName, false);
	WriteMacInt8(parseRec + ppFoundDelimiter, false);

	// Get length of volume name
	D(bug("  parsing pathname\n"));
	r.a[0] = parseRec + ppStartOffset;
	r.a[1] = ReadMacInt32(parseRec + ppNamePtr);
	Execute68k(fs_data + fsParsePathname, &r);
	D(bug("  UTParsePathname() returned %d, startOffset %d\n", r.d[0], ReadMacInt16(parseRec + ppStartOffset)));
	result = (int16)(r.d[0] & 0xffff);
	if (result == noErr) {

		// Check for leading delimiter of the partial pathname
		result = get_path_component_name(parseRec);
		if (result == noErr) {
			if (ReadMacInt16(parseRec + ppComponentLength) == 0 && ReadMacInt8(parseRec + ppFoundDelimiter)) {
				// Get past initial delimiter
				WriteMacInt16(parseRec + ppStartOffset, ReadMacInt16(parseRec + ppStartOffset) + 1);
			}

			// Parse until there is no more pathname to parse
			while ((result == noErr) && ReadMacInt8(parseRec + ppMoreName)) {

				// Search for the next delimiter from startOffset
				result = get_path_component_name(parseRec);
				if (result == noErr) {
					if (ReadMacInt16(parseRec + ppComponentLength) == 0) {

						// Delimiter immediately following another delimiter, get parent
						if (current_dir != ROOT_ID && p->parent != NULL) {
							p = p->parent;
							current_dir = p->id;
						} else
							result = bdNamErr;

						// startOffset = start of next component
						WriteMacInt16(parseRec + ppStartOffset, ReadMacInt16(parseRec + ppStartOffset) + 1);

					} else if (ReadMacInt8(parseRec + ppMoreName)) {

						// Component found and isn't the last, so it must be a directory, enter it
						char name[32], comp[32];
						/* #1958/#2871: component bytes live in the caller's name string
						 * (ppNamePtr is a copy of ioNamePtr); read via page-safe bytes so
						 * components straddling discontiguous VM pages succeed. */
						const uint16 comp_len = ReadMacInt16(parseRec + ppComponentLength);
						if (comp_len >= sizeof(name) ||
						    !extfs_read_bytes(EXTFS_SITE(NAME_IN),
						        ReadMacInt32(parseRec + ppNamePtr) + ReadMacInt16(parseRec + ppStartOffset) + 1,
						        comp, comp_len) ||
						    !extfs_raw_mac_component_ok(comp, comp_len)) {
							result = bdNamErr;
							break;
						}
						strn2cstr(name, comp, comp_len);
						if (!extfs_guest_component_ok(name) ||
						    !extfs_host_component_ok(macroman_to_host_encoding(name))) {
							result = bdNamErr;
							break;
						}
						D(bug("  entering %s\n", name));
						p = find_fsitem_guest(name, p, false);
						if (p == NULL) {
							result = dirNFErr;
							break;
						}
						current_dir = p->id;

						// startOffset = start of next component
						WriteMacInt16(parseRec + ppStartOffset, ReadMacInt16(parseRec + ppStartOffset) + comp_len + 1);
					}
				}
			}

			if (result == noErr) {

				// There is no more pathname to parse
				if (ReadMacInt16(parseRec + ppComponentLength) == 0) {

					// Pathname ended with '::' or was simply a volume name, so current directory is the object
					item = p;

				} else {

					// Pathname ended with 'name:' or 'name', so name is the object
					char name[32], comp[32];
					/* #1958/#2871: same page-safe read as the directory-component case above. */
					const uint16 comp_len = ReadMacInt16(parseRec + ppComponentLength);
					if (comp_len >= sizeof(name) ||
					    !extfs_read_bytes(EXTFS_SITE(NAME_IN),
					        ReadMacInt32(parseRec + ppNamePtr) + ReadMacInt16(parseRec + ppStartOffset) + 1,
					        comp, comp_len) ||
					    !extfs_raw_mac_component_ok(comp, comp_len))
						return bdNamErr;
					strn2cstr(name, comp, comp_len);
					if (!extfs_guest_component_ok(name) ||
					    !extfs_host_component_ok(macroman_to_host_encoding(name)))
						return bdNamErr;
					D(bug("  object is %s\n", name));
					item = find_fsitem_guest(name, p, allow_missing_leaf);
					if (item == NULL)
						result = fnfErr;
				}
			}
		}

	} else {

		// Default to bad name
		result = bdNamErr;

		/* #1958: the length byte of the caller's name string is read only if its
		 * page resolves; otherwise the bdNamErr above stands. */
		const uint32 name_ptr = ReadMacInt32(pb + ioNamePtr);
		if (name_ptr == 0 ||
		    (extfs_fields_ok(EXTFS_SITE(NAME_IN), name_ptr, 1, VMGB_ACCESS_READ) && ReadMacInt8(name_ptr) == 0)) {

			// Pathname was NULL or a zero length string, so we found a directory at the end of the string
			item = p;
			result = noErr;
		}
	}

	// Eat the path
	if (result == noErr) {
		get_path_for_fsitem(item);
		// This is the just-produced successful path, before any nested guest
        // call can replace the shared scratch buffer. No host lookup or path log.
        if (save_trace_current) save_trace_field("path-resolved",
            save_trace.host_path_class(RootPath, full_path), item->id);
		D(bug("  path %s\n", full_path));
	}
	return result;
}


/*
 *  Find FCB for given file RefNum
 */

static uint32 find_fcb(int16 refNum)
{
	D(bug("  finding FCB\n"));
	M68kRegisters r = {};
	r.d[0] = refNum;
	r.a[0] = fs_data + fsReturn;
	Execute68k(fs_data + fsResolveFCB, &r);
	uint32 fcb = ReadMacInt32(fs_data + fsReturn);
	D(bug("  UTResolveFCB() returned %d, fcb %08lx\n", r.d[0], fcb));
	if (r.d[0] & 0xffff)
		return 0;
	/* #1958: the FCB pointer came back from guest code and every caller reads
	 * and writes its fields flat.  An FCB we cannot resolve is reported the way
	 * an unknown refNum already is (0 -> rfNumErr at every caller). */
	if (!extfs_fields_ok(EXTFS_SITE(FCB), fcb, EXTFS_FCB_EXTENT, VMGB_ACCESS_READWRITE))
		return 0;
	return fcb;
}


/*
 *  HFS interface functions
 */

// Check if volume belongs to our FS
static int16 fs_mount_vol(uint32 pb)
{
	D(bug(" fs_mount_vol(%08lx), vRefNum %d\n", pb, ReadMacInt16(pb + ioVRefNum)));
	if ((int16)ReadMacInt16(pb + ioVRefNum) == drive_number)
		return noErr;
	else
		return extFSErr;
}

// Mount volume
static int16 fs_volume_mount(uint32 pb)
{
	const uint64 delete_epoch = extfs_delete_mount.epoch;
	const uint32 installed_data = fs_data;
	D(bug(" fs_volume_mount(%08lx)\n", pb));
	M68kRegisters r = {};

	// Create new VCB
	D(bug("  creating VCB\n"));
	r.a[0] = fs_data + fsReturn;
	r.a[1] = fs_data + fsReturn + 2;
	Execute68k(fs_data + fsAllocateVCB, &r);
	if (delete_epoch != extfs_delete_mount.epoch || installed_data != fs_data)
		return paramErr;
	if ((int16)r.d[0] != noErr) return (int16)r.d[0];
	if (!extfs_fields_ok(EXTFS_SITE(HFS_PB), fs_data + fsReturn, 6, VMGB_ACCESS_READ)) return paramErr;
#if DEBUG
	uint16 sysVCBLength = ReadMacInt16(fs_data + fsReturn);
#endif
	uint32 vcb = ReadMacInt32(fs_data + fsReturn + 2);
	D(bug("  UTAllocateVCB() returned %d, vcb %08lx, size %d\n", r.d[0], vcb, sysVCBLength));

	/* #1958/#2871: the VCB came back from guest code.  Prove all VCB fields
	 * (including the 28-byte name at vcbVN) resolve BEFORE writing any of them;
	 * otherwise dispose the VCB and fail with paramErr. */
	if (!extfs_fields_ok(EXTFS_SITE(VCB), vcb, EXTFS_VCB_EXTENT, VMGB_ACCESS_WRITE)) {
		r.a[0] = vcb;
		Execute68k(fs_data + fsDisposeVCB, &r);
		return paramErr;
	}

	// Init VCB
	WriteMacInt16(vcb + vcbSigWord, 0x4244);
#if defined(__BEOS__) || defined(WIN32)
	WriteMacInt32(vcb + vcbCrDate, TimeToMacTime(root_stat.st_crtime));
#elif defined __APPLE__ && defined __MACH__
	WriteMacInt32(vcb + vcbCrDate, get_creation_time(extfs_vol_stat_path()));
#else
	WriteMacInt32(vcb + vcbCrDate, 0);
#endif
	const time_t vol_lsmod = (root_stat.st_mtime > g_extfs_root_virtual_mtime) ? root_stat.st_mtime : g_extfs_root_virtual_mtime;
	WriteMacInt32(vcb + vcbLsMod, TimeToMacTime(vol_lsmod));
	WriteMacInt32(vcb + vcbVolBkUp, 0);
	WriteMacInt16(vcb + vcbNmFls, 1);			//!!
	WriteMacInt16(vcb + vcbNmRtDirs, 1);		//!!
	WriteMacInt16(vcb + vcbNmAlBlks, 0xffff);	//!!
	WriteMacInt32(vcb + vcbAlBlkSiz, AL_BLK_SIZE);
	WriteMacInt32(vcb + vcbClpSiz, CLUMP_SIZE);
	WriteMacInt32(vcb + vcbNxtCNID, next_cnid);
	WriteMacInt16(vcb + vcbFreeBks, 0xffff);	//!!
	for (uint32 i = 0; i < 28; ++i)
		WriteMacInt8(vcb + vcbVN + i, (uint8)VOLUME_NAME[i]);
	WriteMacInt16(vcb + vcbFSID, MY_FSID);
	WriteMacInt32(vcb + vcbFilCnt, 1);			//!!
	WriteMacInt32(vcb + vcbDirCnt, 1);			//!!

	// Add VCB to VCB queue
	D(bug("  adding VCB to queue\n"));
	r.d[0] = drive_number;
	r.a[0] = fs_data + fsReturn;
	r.a[1] = vcb;
	Execute68k(fs_data + fsAddNewVCB, &r);
	if (delete_epoch != extfs_delete_mount.epoch || installed_data != fs_data)
		return paramErr;
	if ((int16)r.d[0] != noErr) return (int16)r.d[0];
	if (!extfs_fields_ok(EXTFS_SITE(HFS_PB), fs_data + fsReturn, 2, VMGB_ACCESS_READ)) return paramErr;
	// UTAddNewVCB writes a short*, not a long. On big-endian guests a truncated
	// long would read the adjacent old VCB-pointer word instead of the vRefNum.
	const int16 vRefNum = (int16)ReadMacInt16(fs_data + fsReturn);
	D(bug("  UTAddNewVCB() returned %d, vRefNum %d\n", r.d[0], vRefNum));

	// Publish deletion identity only for this successful mount invocation. Later
	// reset or remount invalidates it even if the VCB allocation reuses an address.
	if (delete_epoch == extfs_delete_mount.epoch && installed_data == fs_data &&
	    installed_data && delete_epoch != UINT64_MAX) {
		extfs_delete_mount_clear();
		extfs_delete_mount.vcb = vcb;
		extfs_delete_mount.vref = vRefNum;
		extfs_delete_mount.drive = drive_number;
	}

	const uint64 mounted_epoch = extfs_delete_mount.epoch;

	// Post diskInsertEvent
	D(bug("  posting diskInsertEvent\n"));
	r.d[0] = drive_number;
	r.a[0] = 7;	// diskEvent
	Execute68kTrap(0xa02f, &r);		// PostEvent()

	// PostEvent can also enter guest code; never publish into a pre-reset PB.
	if (installed_data != fs_data || mounted_epoch != extfs_delete_mount.epoch ||
	    !extfs_fields_ok(EXTFS_SITE(HFS_PB), pb + ioVRefNum, 2, VMGB_ACCESS_WRITE)) return paramErr;
	// Return volume RefNum
	WriteMacInt16(pb + ioVRefNum, vRefNum);
	return noErr;
}

// Unmount volume
static int16 fs_unmount_vol(uint32 vcb)
{
	const uint64 delete_epoch = extfs_delete_mount.epoch;
	D(bug(" fs_unmount_vol(%08lx), vRefNum %d\n", vcb, ReadMacInt16(vcb + vcbVRefNum)));
	M68kRegisters r = {};

	// Remove and free VCB
	D(bug("  freeing VCB\n"));
	r.a[0] = vcb;
	Execute68k(fs_data + fsDisposeVCB, &r);
	D(bug("  UTDisposeVCB() returned %d\n", r.d[0]));
	if ((int16)r.d[0] == noErr) {
		g_extfs_volume_mounted = false;
		// A restored volume unmounted before its first delete has no adopted VCB
		// to compare; its pending adoption must die with the volume all the same.
		if (delete_epoch == extfs_delete_mount.epoch &&
		    (extfs_delete_mount.vcb == vcb || extfs_delete_mount.restore_pending))
			extfs_delete_mount_clear();
	}
	return (int16)r.d[0];
}

// Get information about a volume (HVolumeParam)
static int16 fs_get_vol_info(uint32 pb, bool hfs, uint32 vcb)
{
//	D(bug(" fs_get_vol_info(%08lx)\n", pb));
	if (vcb) {
		if (!extfs_fields_ok(EXTFS_SITE(VCB), vcb + vcbVRefNum, 2, VMGB_ACCESS_READ))
			return paramErr;
		WriteMacInt16(pb + ioVRefNum, ReadMacInt16(vcb + vcbVRefNum));
	}

	// Fill in struct
	if (ReadMacInt32(pb + ioNamePtr)) {
		/* #1958/#2871: ioNamePtr is the caller's output string; write the exact
		 * 1 + length bytes via page-safe byte I/O (paramErr if refused). */
		if (!extfs_write_bytes(EXTFS_SITE(NAME_OUT), ReadMacInt32(pb + ioNamePtr),
		        VOLUME_NAME, 1 + (uint8)VOLUME_NAME[0]))
			return paramErr;
	}
#if defined(__BEOS__) || defined(WIN32)
	WriteMacInt32(pb + ioVCrDate, TimeToMacTime(root_stat.st_crtime));
#elif defined __APPLE__ && defined __MACH__
	WriteMacInt32(pb + ioVCrDate, get_creation_time(extfs_vol_stat_path()));
#else
	WriteMacInt32(pb + ioVCrDate, 0);
#endif
	const time_t vol_lsmod = (root_stat.st_mtime > g_extfs_root_virtual_mtime) ? root_stat.st_mtime : g_extfs_root_virtual_mtime;
	WriteMacInt32(pb + ioVLsMod, TimeToMacTime(vol_lsmod));
	WriteMacInt16(pb + ioVAtrb, 0);
	WriteMacInt16(pb + ioVNmFls, 1);			//!!
	WriteMacInt16(pb + ioVBitMap, 0);
	WriteMacInt16(pb + ioAllocPtr, 0);
	WriteMacInt16(pb + ioVNmAlBlks, 0xffff);	//!!
	WriteMacInt32(pb + ioVAlBlkSiz, AL_BLK_SIZE);
	WriteMacInt32(pb + ioVClpSiz, CLUMP_SIZE);
	WriteMacInt16(pb + ioAlBlSt, 0);
	WriteMacInt32(pb + ioVNxtCNID, next_cnid);
	WriteMacInt16(pb + ioVFrBlk, 0xffff);		//!!
	if (hfs) {
		WriteMacInt16(pb + ioVSigWord, 0x4244);
		WriteMacInt16(pb + ioVDrvInfo, drive_number);
		WriteMacInt16(pb + ioVDRefNum, ReadMacInt16(fs_data + fsDrvStatus + dsQRefNum));
		WriteMacInt16(pb + ioVFSID, MY_FSID);
		WriteMacInt32(pb + ioVBkUp, 0);
		WriteMacInt16(pb + ioVSeqNum, 0);
		WriteMacInt32(pb + ioVWrCnt, 0);
		WriteMacInt32(pb + ioVFilCnt, 1);			//!!
		WriteMacInt32(pb + ioVDirCnt, 1);			//!!
		/* #1958 / #2871: clear ioVFndrInfo through typed scalar writes after
		 * page-wise admission so a param block straddling discontiguous VM pages
		 * succeeds instead of returning paramErr. */
		if (!extfs_zero_fields(EXTFS_SITE(HFS_PB), pb + ioVFndrInfo, 32))
			return paramErr;
	}
	return noErr;
}

// Get extended volume information (XVolumeParam; Tier 3 port of asvitkine, cebix/macemu#297)
static int16 fs_x_get_vol_info(uint32 pb, uint32 vcb)
{
	int16 err = fs_get_vol_info(pb, true, vcb);
	if (err != noErr)
		return err;
	WriteMacInt32(pb + ioXVersion, 0);
	const uint32 vol_bytes = (uint32)0xffff * (uint32)AL_BLK_SIZE;
	WriteMacInt32(pb + ioVTotalBytes, 0);
	WriteMacInt32(pb + ioVTotalBytesLo, vol_bytes);
	WriteMacInt32(pb + ioVFreeBytes, 0);
	WriteMacInt32(pb + ioVFreeBytesLo, vol_bytes);
	return noErr;
}

// Change volume information (HVolumeParam)
static int16 fs_set_vol_info(uint32 pb)
{
	D(bug(" fs_set_vol_info(%08lx)\n", pb));

	//!! times
	return noErr;
}

// Get volume parameter block
static int16 fs_get_vol_parms(uint32 pb)
{
//	D(bug(" fs_get_vol_parms(%08lx)\n", pb));

	// Return parameter block
	uint32 actual = ReadMacInt32(pb + ioReqCount);
	if (actual > SIZEOF_GetVolParmsInfoBuffer)
		actual = SIZEOF_GetVolParmsInfoBuffer;
	uint32 p = ReadMacInt32(pb + ioBuffer);
	/* A NULL ioBuffer is guest address 0, which is ordinary low memory, so the
	 * page check below would admit it and the record would land on the low-
	 * memory vectors; refuse it.  Port of asvitkine's kanjitalk755/macemu
	 * 9107beb254 (cebix 32b0e8757a), BasiliskII/src/extfs.cpp, GPL-2.0-or-later. */
	if (p == 0 && actual > 0)
		return paramErr;
	/* Build the whole big-endian record, then copy exactly `actual` bytes, so
	 * ioActCount matches what was written and ioReqCount = 1 writes one byte
	 * rather than the whole 2-byte vMVersion field.  Upstream instead writes a
	 * field only when it fits whole; the byte copy is our reimplementation.
	 * #1958: extfs_write_bytes proves every page of the `actual` bytes resolves
	 * before writing any, and refusal comes before ioActCount is written. */
	uint8 info[SIZEOF_GetVolParmsInfoBuffer] = {};
	const uint32 attrib = kNoMiniFndr | kNoVNEdit | kNoLclSync | kTrshOffLine | kNoSwitchTo | kNoBootBlks | kNoSysDir | kHasExtFSVol;
	info[vMVersion + 1] = 2;
	for (int i = 0; i < 4; ++i)
		info[vMAttrib + i] = (uint8)(attrib >> (24 - 8 * i));
	// vMLocalHand, vMServerAdr, vMVolumeGrade and vMForeignPrivID stay 0.
	if (!extfs_write_bytes(EXTFS_SITE(VOLPARMS), p, info, actual))
		return paramErr;
	WriteMacInt32(pb + ioActCount, actual);
	return noErr;
}

// Get default volume (WDParam for PBHGetVol, IOParam for PBGetVol)
static int16 fs_get_vol(uint32 pb, bool hfs)
{
	D(bug(" fs_get_vol(%08lx)\n", pb));
	M68kRegisters r = {};

	/* UTGetDefaultVol fills a WDParam, including ioWDDirID at 48..51.  A
	 * non-HFS PBGetVol passes a 50-byte IOParam, so hand UTGetDefaultVol a
	 * zeroed scratch WDParam in our own fs_data and copy back only the IOParam
	 * outputs (ioVRefNum; the name is written through the caller's ioNamePtr).
	 * Port of asvitkine's kanjitalk755/macemu 9107beb254 (cebix 32b0e8757a),
	 * BasiliskII/src/extfs.cpp, GPL-2.0-or-later; the scratch is cleared with
	 * typed writes instead of Mac_memset.  PBHGetVol keeps the caller's block. */
	const uint32 wdpb = hfs ? pb : fs_data + fsReturn;
	if (!hfs) {
		for (uint32 i = 0; i < SIZEOF_WDParam; i += 4)
			WriteMacInt32(wdpb + i, 0);
		WriteMacInt32(wdpb + ioNamePtr, ReadMacInt32(pb + ioNamePtr));
	}

	// Getting default volume
	D(bug("  getting default volume\n"));
	r.a[0] = wdpb;
	Execute68k(fs_data + fsGetDefaultVol, &r);
	D(bug("  UTGetDefaultVol() returned %d\n", r.d[0]));
	const int16 err = (int16)r.d[0];
	if (!hfs && err == noErr)
		WriteMacInt16(pb + ioVRefNum, ReadMacInt16(wdpb + ioVRefNum));
	return err;
}

// Set default volume (WDParam)
static int16 fs_set_vol(uint32 pb, bool hfs, uint32 vcb)
{
	D(bug(" fs_set_vol(%08lx), vRefNum %d, name %.31s, dirID %d\n", pb, ReadMacInt16(pb + ioVRefNum), Mac2HostAddr(ReadMacInt32(pb + ioNamePtr) + 1), ReadMacInt32(pb + ioWDDirID)));
	M68kRegisters r = {};

	/* #1958: `vcb` is the File Manager's pointer to our VCB, read off the 68k
	 * stack; both branches below read its vcbVRefNum flat. */
	if (!extfs_fields_ok(EXTFS_SITE(VCB), vcb + vcbVRefNum, 2, VMGB_ACCESS_READ))
		return paramErr;

	// Determine parameters
	uint32 dirID;
	int16 refNum;
	if (hfs) {

		// Find FSItem for given dir
		FSItem *fs_item;
		int16 result = get_item_and_path(pb, ReadMacInt32(pb + ioWDDirID), fs_item, false, false);
		if (result != noErr)
			return result;

		// Is it a directory?
		int dir_fd = extfs_open_dir_anchored(fs_item);
		if (dir_fd < 0)
			return dirNFErr;
		struct stat st;
		const int sres = fstat(dir_fd, &st);
		close(dir_fd);
		if (sres < 0 || !S_ISDIR(st.st_mode))
			return dirNFErr;

		// Get dirID and refNum
		dirID = fs_item->id;
		refNum = ReadMacInt16(vcb + vcbVRefNum);

	} else {

		// Is the given vRefNum a working directory number?
		D(bug("  checking for WDRefNum\n"));
		r.d[0] = ReadMacInt16(pb + ioVRefNum);
		Execute68k(fs_data + fsCheckWDRefNum, &r);
		D(bug("  UTCheckWDRefNum() returned %d\n", r.d[0]));
		if (r.d[0] & 0xffff) {
			// Volume refNum
			dirID = ROOT_ID;
			refNum = ReadMacInt16(vcb + vcbVRefNum);
		} else {
			// WD refNum
			dirID = 0;
			refNum = ReadMacInt16(pb + ioVRefNum);
		}
	}

	// Setting default volume
	D(bug("  setting default volume\n"));
	r.d[0] = 0;
	r.d[1] = dirID;
	r.d[2] = refNum;
	Execute68k(fs_data + fsSetDefaultVol, &r);
	D(bug("  UTSetDefaultVol() returned %d\n", r.d[0]));
	return (int16)r.d[0];
}

static int16 extfs_resolve_indexed_item(FSItem *p, int dir_index, FSItem *&out_item)
{
	if (p->id == ROOT_ID) {
		const int n_mounts = (int)g_mount_roots.size();
		if (dir_index >= 1 && dir_index <= n_mounts) {
			out_item = g_mount_roots[(size_t)(dir_index - 1)];
			get_path_for_fsitem(out_item);
			return noErr;
		}
		if (g_virtual_root_mode || RootPath[0] == 0)
			return fnfErr;
		char entry_name[MAX_PATH_LENGTH];
		if (!extfs_dir_entry_at(p, full_path, dir_index - n_mounts, entry_name, sizeof(entry_name))) {
			int dir_fd = extfs_open_dir_anchored(p);
			if (dir_fd < 0)
				return dirNFErr;
			close(dir_fd);
			return fnfErr;
		}
		add_path_comp(entry_name);
		out_item = find_fsitem(entry_name, p);
		return noErr;
	}
	char entry_name[MAX_PATH_LENGTH];
	if (!extfs_dir_entry_at(p, full_path, dir_index, entry_name, sizeof(entry_name))) {
		int dir_fd = extfs_open_dir_anchored(p);
		if (dir_fd < 0)
			return dirNFErr;
		close(dir_fd);
		return fnfErr;
	}
	add_path_comp(entry_name);
	out_item = find_fsitem(entry_name, p);
	return noErr;
}

// Query file attributes (HFileParam)
static int16 fs_get_file_info(uint32 pb, uint32 dirID)
{
	D(bug(" fs_get_file_info(%08lx), vRefNum %d, name %.31s, idx %d, dirID %d\n", pb, ReadMacInt16(pb + ioVRefNum), Mac2HostAddr(ReadMacInt32(pb + ioNamePtr) + 1), ReadMacInt16(pb + ioFDirIndex), dirID));

	FSItem *fs_item;
	int16 dir_index = ReadMacInt16(pb + ioFDirIndex);
	if (dir_index <= 0) {		// Query item specified by ioDirID and ioNamePtr

		// Find FSItem for given file
		int16 result = get_item_and_path(pb, dirID, fs_item, false, false);
		if (result != noErr)
			return result;

	} else {					// Query item in directory specified by ioDirID by index

		// Find FSItem for parent directory
		int16 result;
		uint32 current_dir;
		if ((result = get_current_dir(pb, dirID, current_dir, true)) != noErr)
			return result;
		FSItem *p = find_fsitem_by_id(current_dir);
		if (p == NULL)
			return dirNFErr;
		get_path_for_fsitem(p);

		if ((result = extfs_resolve_indexed_item(p, dir_index, fs_item)) != noErr)
			return result;
	}

	// Get stats
	if (fs_item->id == ROOT_ID && g_virtual_root_mode)
		return fnfErr;
	char leaf[MAX_PATH_LENGTH];
	int parent_fd = extfs_open_parent_anchored(fs_item, leaf, sizeof(leaf));
	if (parent_fd < 0) {
		const int saved = errno;
		if (dir_index <= 0 && (saved == ENOENT || saved == ENOTDIR))
			retire_fsitem(fs_item);
		return (saved == ENOTDIR) ? dirNFErr : fnfErr;
	}
	if (strcmp(leaf, ".") == 0) {
		close(parent_fd);
		return fnfErr;
	}
	struct stat st;
	if (fstatat(parent_fd, leaf, &st, AT_SYMLINK_NOFOLLOW) < 0) {
		const int saved = errno;
		close(parent_fd);
		if (dir_index <= 0 && (saved == ENOENT || saved == ENOTDIR))
			retire_fsitem(fs_item);
		return (saved == ENOTDIR) ? dirNFErr : fnfErr;
	}
	if (S_ISLNK(st.st_mode) || S_ISDIR(st.st_mode)) {
		close(parent_fd);
		return fnfErr;
	}

	// Fill in struct from fs_item and stats
	/* With ioFDirIndex <= 0, ioNamePtr is the caller's input (a name or partial
	 * path, possibly a constant); only an indexed call returns a name (Inside
	 * Macintosh: Files, PBHGetFInfo).  Overwriting the input was tied upstream
	 * to NavigationLib / NavChooseFolder crashes.  Port of asvitkine's
	 * kanjitalk755/macemu 9107beb254 (cebix 32b0e8757a), GPL-2.0-or-later. */
	if (dir_index > 0 && ReadMacInt32(pb + ioNamePtr) && !extfs_put_guest_name(ReadMacInt32(pb + ioNamePtr), fs_item->guest_name)) {
		close(parent_fd);
		return paramErr;	// #1958: output name we cannot resolve
	}
	if (!extfs_finfo_blocks_ok(pb + ioFlFndrInfo, 0, VMGB_ACCESS_WRITE)) {	// #1958
		close(parent_fd);
		return paramErr;
	}

	const int64 rf_raw_size = get_rfork_size_at(parent_fd, leaf);
	WriteMacInt16(pb + ioFRefNum, 0);
	// An oversized host file (data or resource fork) or read-only mount is locked to the guest.
	WriteMacInt8(pb + ioFlAttrib, (!extfs_item_is_read_only(fs_item) && faccessat(parent_fd, leaf, W_OK, AT_SYMLINK_NOFOLLOW) == 0 && !extfs_size_oversized(st.st_size) && !extfs_size_oversized(rf_raw_size)) ? 0 : faLocked);
	WriteMacInt32(pb + ioDirID, fs_item->id);

#if defined(__BEOS__) || defined(WIN32)
	WriteMacInt32(pb + ioFlCrDat, TimeToMacTime(st.st_crtime));
#elif defined __APPLE__ && defined __MACH__
	WriteMacInt32(pb + ioFlCrDat, get_creation_time_at(parent_fd, leaf));
#else
	WriteMacInt32(pb + ioFlCrDat, 0);
#endif
	WriteMacInt32(pb + ioFlMdDat, TimeToMacTime(st.st_mtime));

	/* PBGetFInfo / PBHGetFInfo return a FileParam / HFileParam, which ends at
	 * ioFlMdDat (80 bytes).  ioFlXFndrInfo, ioFlBkDat, ioFlParID and ioFlClpSiz
	 * (80..107) exist only in CInfoPBRec (PBGetCatInfo), so writing them here
	 * overran a caller's bare 80-byte block.  Inside Macintosh: Files lists no
	 * such outputs for PBHGetFInfo; upstream deleted the same branch
	 * (asvitkine, kanjitalk755/macemu 9107beb254 / cebix 32b0e8757a, port). */
	get_finfo_at(parent_fd, leaf, pb + ioFlFndrInfo, 0, false);
	close(parent_fd);

	WriteMacInt16(pb + ioFlStBlk, 0);
	uint32 file_size = extfs_size_to_mac(st.st_size);
	WriteMacInt32(pb + ioFlLgLen, file_size);
	WriteMacInt32(pb + ioFlPyLen, (file_size | (AL_BLK_SIZE - 1)) + 1);
	WriteMacInt16(pb + ioFlRStBlk, 0);
	uint32 rf_size = extfs_size_to_mac(rf_raw_size);
	WriteMacInt32(pb + ioFlRLgLen, rf_size);
	WriteMacInt32(pb + ioFlRPyLen, (rf_size | (AL_BLK_SIZE - 1)) + 1);
	return noErr;
}

// Set file attributes (HFileParam)
static int16 fs_set_file_info(uint32 pb, uint32 dirID)
{
	D(bug(" fs_set_file_info(%08lx), vRefNum %d, name %.31s, idx %d, dirID %d\n", pb, ReadMacInt16(pb + ioVRefNum), Mac2HostAddr(ReadMacInt32(pb + ioNamePtr) + 1), ReadMacInt16(pb + ioFDirIndex), dirID));

	// Find FSItem for given file/dir
	FSItem *fs_item;
	int16 result = get_item_and_path(pb, dirID, fs_item, false, false);
	if (result != noErr)
		return result;
	if (extfs_item_is_read_only(fs_item))
		return wPrErr;

	// Get stats
	char leaf[MAX_PATH_LENGTH];
	int parent_fd = extfs_open_parent_anchored(fs_item, leaf, sizeof(leaf));
	if (parent_fd < 0) {
		const int saved = errno;
		if (saved == ENOENT || saved == ENOTDIR)
			retire_fsitem(fs_item);
		errno = saved;
		return errno2oserr();
	}
	if (strcmp(leaf, ".") == 0) {
		close(parent_fd);
		return fnfErr;
	}
	struct stat st;
	if (fstatat(parent_fd, leaf, &st, AT_SYMLINK_NOFOLLOW) < 0) {
		const int saved = errno;
		close(parent_fd);
		if (saved == ENOENT || saved == ENOTDIR)
			retire_fsitem(fs_item);
		errno = saved;
		return errno2oserr();
	}
	if (S_ISLNK(st.st_mode)) {
		close(parent_fd);
		return permErr;
	}
	if (S_ISDIR(st.st_mode)) {
		close(parent_fd);
		return fnfErr;
	}

	/* Set Finder info.  An HFileParam has no extended Finder info: bytes
	 * 84..99 (ioFlXFndrInfo in CInfoPBRec) are past its 80-byte end, so with
	 * the HFS bit set every PBHSetFInfo / FSpSetFInfo used to copy whatever sat
	 * there (union tail or stack residue) into the host file's extended Finder
	 * info.  Only PBSetCatInfo (fs_set_cat_info) may set it.  Port of
	 * asvitkine's kanjitalk755/macemu 9107beb254 (cebix 32b0e8757a). */
	if (!extfs_finfo_blocks_ok(pb + ioFlFndrInfo, 0, VMGB_ACCESS_READ)) {	// #1958
		close(parent_fd);
		return paramErr;
	}
	set_finfo_at(parent_fd, leaf, pb + ioFlFndrInfo, 0, false);

	extfs_set_dates_at(parent_fd, leaf, ReadMacInt32(pb + ioFlCrDat), ReadMacInt32(pb + ioFlMdDat));
	close(parent_fd);
	return noErr;
}

// Query file/directory attributes
static int16 fs_get_cat_info(uint32 pb)
{
	D(bug(" fs_get_cat_info(%08lx), vRefNum %d, name %.31s, idx %d, dirID %d\n", pb, ReadMacInt16(pb + ioVRefNum), Mac2HostAddr(ReadMacInt32(pb + ioNamePtr) + 1), ReadMacInt16(pb + ioFDirIndex), ReadMacInt32(pb + ioDirID)));

	FSItem *fs_item;
	int16 dir_index = ReadMacInt16(pb + ioFDirIndex);
	if (dir_index < 0) {			// Query directory specified by ioDirID

		// Find FSItem for directory
		fs_item = find_fsitem_by_id(ReadMacInt32(pb + ioDrDirID));
		if (fs_item == NULL)
			return dirNFErr;
		get_path_for_fsitem(fs_item);

	} else if (dir_index == 0) {	// Query item specified by ioDirID and ioNamePtr

		// Find FSItem for given file/dir
		int16 result = get_item_and_path(pb, ReadMacInt32(pb + ioDirID), fs_item, false, false);
		if (result != noErr)
			return result;

	} else {							// Query item in directory specified by ioDirID by index

		// Find FSItem for parent directory
		int16 result;
		uint32 current_dir;
		if ((result = get_current_dir(pb, ReadMacInt32(pb + ioDirID), current_dir, true)) != noErr)
			return result;
		FSItem *p = find_fsitem_by_id(current_dir);
		if (p == NULL)
			return dirNFErr;
		get_path_for_fsitem(p);

		if ((result = extfs_resolve_indexed_item(p, dir_index, fs_item)) != noErr)
			return result;
	}
	D(bug("  path %s\n", full_path));

	const bool is_virtual_root = (fs_item->id == ROOT_ID && g_virtual_root_mode);
	// Get stats
	struct stat st;
	int parent_fd = -1;
	char leaf[MAX_PATH_LENGTH] = {};
	if (is_virtual_root) {
		memset(&st, 0, sizeof(st));
		st.st_mode = S_IFDIR | 0555;
		st.st_mtime = g_extfs_root_virtual_mtime;
	} else {
		parent_fd = extfs_open_parent_anchored(fs_item, leaf, sizeof(leaf));
		if (parent_fd < 0) {
			const int saved = errno;
			if (saved == ENOENT || saved == ENOTDIR)
				retire_fsitem(fs_item);
			errno = saved;
			return (dir_index < 0) ? dirNFErr : errno2oserr();
		}
		const int sres = (strcmp(leaf, ".") == 0)
			? fstat(parent_fd, &st)
			: fstatat(parent_fd, leaf, &st, AT_SYMLINK_NOFOLLOW);
		if (sres < 0) {
			const int saved = errno;
			close(parent_fd);
			if (saved == ENOENT || saved == ENOTDIR)
				retire_fsitem(fs_item);
			errno = saved;
			return (dir_index < 0) ? dirNFErr : errno2oserr();
		}
		if (strcmp(leaf, ".") != 0 && S_ISLNK(st.st_mode)) {
			close(parent_fd);
			return (dir_index < 0) ? dirNFErr : fnfErr;
		}
	}
	if (dir_index < 0 && !S_ISDIR(st.st_mode)) {
		if (parent_fd >= 0) close(parent_fd);
		return dirNFErr;
	}

	// Fill in struct from fs_item and stats
	/* ioFDirIndex = 0 names the item by ioNamePtr, which is then input only;
	 * a negative or positive index returns the item's name there (Inside
	 * Macintosh: Files, PBGetCatInfo).  Port of asvitkine's
	 * kanjitalk755/macemu 9107beb254 (cebix 32b0e8757a), GPL-2.0-or-later. */
	if (dir_index != 0 && ReadMacInt32(pb + ioNamePtr) && !extfs_put_guest_name(ReadMacInt32(pb + ioNamePtr), fs_item->guest_name)) {
		if (parent_fd >= 0) close(parent_fd);
		return paramErr;	// #1958: output name we cannot resolve
	}
	if (!extfs_finfo_blocks_ok(pb + ioFlFndrInfo, pb + ioFlXFndrInfo, VMGB_ACCESS_WRITE)) {	// #1958
		if (parent_fd >= 0) close(parent_fd);
		return paramErr;
	}

	const int64 rf_raw_size = (is_virtual_root || S_ISDIR(st.st_mode)) ? 0 : get_rfork_size_at(parent_fd, leaf);
	WriteMacInt16(pb + ioFRefNum, 0);
	// An oversized host file (data or resource fork) or read-only mount is locked to the guest.
	const bool host_writable = !is_virtual_root && !extfs_item_is_read_only(fs_item) &&
		faccessat(parent_fd, leaf, W_OK, AT_SYMLINK_NOFOLLOW) == 0;
	WriteMacInt8(pb + ioFlAttrib, (S_ISDIR(st.st_mode) ? faIsDir : 0) | (host_writable && !extfs_size_oversized(st.st_size) && !extfs_size_oversized(rf_raw_size) ? 0 : faLocked));
	WriteMacInt8(pb + ioACUser, 0);
	WriteMacInt32(pb + ioDirID, fs_item->id);
	WriteMacInt32(pb + ioFlParID, fs_item->parent_id);
#if defined(__BEOS__) || defined(WIN32)
	WriteMacInt32(pb + ioFlCrDat, TimeToMacTime(st.st_crtime));
#elif defined __APPLE__ && defined __MACH__
	WriteMacInt32(pb + ioFlCrDat, is_virtual_root ? get_creation_time(extfs_vol_stat_path()) : get_creation_time_at(parent_fd, leaf));
#else
	WriteMacInt32(pb + ioFlCrDat, 0);
#endif
	time_t mtime = st.st_mtime;
	if (fs_item->id == ROOT_ID && g_extfs_root_virtual_mtime > mtime)
		mtime = g_extfs_root_virtual_mtime;
	bool cached = true;
	if (mtime > fs_item->mtime) {
		fs_item->mtime = mtime;
		cached = false;
	}
	WriteMacInt32(pb + ioFlMdDat, TimeToMacTime(mtime));
	WriteMacInt32(pb + ioFlBkDat, 0);

	if (is_virtual_root) {
		extfs_zero_fields(EXTFS_SITE(HFS_PB), pb + ioFlFndrInfo, 16);
		extfs_zero_fields(EXTFS_SITE(HFS_PB), pb + ioFlXFndrInfo, 16);
	} else {
		get_finfo_at(parent_fd, leaf, pb + ioFlFndrInfo, pb + ioFlXFndrInfo, S_ISDIR(st.st_mode));
	}

	if (S_ISDIR(st.st_mode)) {

		// Determine number of files in directory (cached)
		int count;
		if (is_virtual_root) {
			count = (int)g_mount_roots.size();
			fs_item->cache_dircount = count;
		} else if (cached) {
			count = fs_item->cache_dircount;
		} else {
			count = (fs_item->id == ROOT_ID) ? (int)g_mount_roots.size() : 0;
			int dir_fd = (strcmp(leaf, ".") == 0)
				? dup(parent_fd)
				: openat(parent_fd, leaf, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			if (dir_fd >= 0) {
				DIR *d = fdopendir(dir_fd);
				if (d) {
					struct dirent *de;
					for (;;) {
						de = readdir(d);
						if (de == NULL)
							break;
						if (de->d_name[0] == '.')
							continue;	// Suppress names beginning with '.'
						count++;
					}
					closedir(d);
				} else {
					close(dir_fd);
				}
			}
			fs_item->cache_dircount = count;
		}
		if (parent_fd >= 0) close(parent_fd);
		WriteMacInt16(pb + ioDrNmFls, count);
	} else {
		if (parent_fd >= 0) close(parent_fd);
		WriteMacInt16(pb + ioFlStBlk, 0);
		uint32 file_size = extfs_size_to_mac(st.st_size);
		WriteMacInt32(pb + ioFlLgLen, file_size);
		WriteMacInt32(pb + ioFlPyLen, (file_size | (AL_BLK_SIZE - 1)) + 1);
		WriteMacInt16(pb + ioFlRStBlk, 0);
		uint32 rf_size = extfs_size_to_mac(rf_raw_size);
		WriteMacInt32(pb + ioFlRLgLen, rf_size);
		WriteMacInt32(pb + ioFlRPyLen, (rf_size | (AL_BLK_SIZE - 1)) + 1);
		WriteMacInt32(pb + ioFlClpSiz, 0);
	}
	return noErr;
}

// Set file/directory attributes
static int16 fs_set_cat_info(uint32 pb)
{
	D(bug(" fs_set_cat_info(%08lx), vRefNum %d, name %.31s, idx %d, dirID %d\n", pb, ReadMacInt16(pb + ioVRefNum), Mac2HostAddr(ReadMacInt32(pb + ioNamePtr) + 1), ReadMacInt16(pb + ioFDirIndex), ReadMacInt32(pb + ioDirID)));

	// Find FSItem for given file/dir
	FSItem *fs_item;
	int16 result = get_item_and_path(pb, ReadMacInt32(pb + ioDirID), fs_item, false, false);
	if (result != noErr)
		return result;
	if (extfs_item_is_read_only(fs_item))
		return wPrErr;

	// Get stats
	char leaf[MAX_PATH_LENGTH];
	int parent_fd = extfs_open_parent_anchored(fs_item, leaf, sizeof(leaf));
	if (parent_fd < 0)
		return errno2oserr();
	struct stat st;
	const int sres = (strcmp(leaf, ".") == 0)
		? fstat(parent_fd, &st)
		: fstatat(parent_fd, leaf, &st, AT_SYMLINK_NOFOLLOW);
	if (sres < 0) {
		const int saved = errno;
		close(parent_fd);
		errno = saved;
		return errno2oserr();
	}
	if (strcmp(leaf, ".") != 0 && S_ISLNK(st.st_mode)) {
		close(parent_fd);
		return permErr;
	}

	// Set Finder info
	if (!extfs_finfo_blocks_ok(pb + ioFlFndrInfo, pb + ioFlXFndrInfo, VMGB_ACCESS_READ)) {	// #1958
		close(parent_fd);
		return paramErr;
	}
	set_finfo_at(parent_fd, leaf, pb + ioFlFndrInfo, pb + ioFlXFndrInfo, S_ISDIR(st.st_mode));

	extfs_set_dates_at(parent_fd, leaf, ReadMacInt32(pb + ioFlCrDat), ReadMacInt32(pb + ioFlMdDat));
	close(parent_fd);
	return noErr;
}

/*
 *  Build an FSSpec (kFSMMakeFSSpec). Tier 3 port of Alexei Svitkine (asvitkine),
 *  kanjitalk755/macemu#330 (9107beb254) / cebix/macemu#298, GPL-2.0-or-later;
 *  adapted to use #1958/#2871 page-safe guest writes instead of flat Mac2HostAddr/Mac_memset.
 */
static int16 fs_make_fsspec(uint32 pb, uint32 dirID, uint32 vcb)
{
	const uint32 spec = ReadMacInt32(pb + ioMisc);
	if (spec == 0)
		return paramErr;
	if (!extfs_zero_fields(EXTFS_SITE(NAME_OUT), spec, SIZEOF_FSSpec))
		return paramErr;

	const uint32 name_ptr = ReadMacInt32(pb + ioNamePtr);
	bool dir_target = (name_ptr == 0);
	if (name_ptr != 0) {
		if (!extfs_fields_ok(EXTFS_SITE(NAME_IN), name_ptr, 1, VMGB_ACCESS_READ))
			return bdNamErr;
		const uint8 plen = ReadMacInt8(name_ptr);
		if (plen == 0) {
			dir_target = true;
		} else {
			if (!extfs_fields_ok(EXTFS_SITE(NAME_IN), name_ptr + plen, 1, VMGB_ACCESS_READ))
				return bdNamErr;
			dir_target = (ReadMacInt8(name_ptr + plen) == ':');
		}
	}

	FSItem *fs_item = NULL;
	int16 result = get_item_and_path(pb, dirID, fs_item, false, true);
	if (result != noErr)
		return result;
	if (fs_item == NULL || fs_item->id < ROOT_ID || (fs_item->parent_id == ROOT_PARENT_ID && fs_item->id != ROOT_ID)) {
		retire_fsitem(fs_item);
		return dirNFErr;
	}

	int16 vol_ref_num = 0;
	if (vcb) {
		if (!extfs_fields_ok(EXTFS_SITE(VCB), vcb + vcbVRefNum, 2, VMGB_ACCESS_READ))
			return paramErr;
		vol_ref_num = (int16)ReadMacInt16(vcb + vcbVRefNum);
	}

	struct stat st;
	char item_leaf[MAX_PATH_LENGTH];
	int item_pfd = extfs_open_parent_anchored(fs_item, item_leaf, sizeof(item_leaf));
	int stat_res = -1;
	if (item_pfd >= 0) {
		stat_res = (strcmp(item_leaf, ".") == 0)
			? fstat(item_pfd, &st)
			: fstatat(item_pfd, item_leaf, &st, AT_SYMLINK_NOFOLLOW);
		const int saved = errno;
		close(item_pfd);
		errno = saved;
	}
	if (stat_res == 0) {
		if (strcmp(item_leaf, ".") != 0 && S_ISLNK(st.st_mode))
			return permErr;
		if (dir_target && !S_ISDIR(st.st_mode))
			return dirNFErr;
		WriteMacInt16(spec + fsSpecVRefNum, vol_ref_num);
		WriteMacInt32(spec + fsSpecParID, fs_item->parent_id);
		if (!extfs_put_guest_name(spec + fsSpecName, fs_item->guest_name))
			return paramErr;
		return noErr;
	}
	if (errno != ENOENT && errno != ENOTDIR)
		return errno2oserr();

	FSItem *parent_item = fs_item->parent;
	char leaf[32];
	strcpy(leaf, fs_item->guest_name);
	retire_fsitem(fs_item);
	for (bool check_leaf_parent = !dir_target; parent_item != NULL && parent_item->id >= ROOT_ID; check_leaf_parent = false) {
		int pfd = extfs_open_dir_anchored(parent_item);
		int p_res = -1;
		if (pfd >= 0) {
			p_res = fstat(pfd, &st);
			const int saved = errno;
			close(pfd);
			errno = saved;
		}
		if (p_res == 0) {
			if (check_leaf_parent && S_ISDIR(st.st_mode)) {
				WriteMacInt16(spec + fsSpecVRefNum, vol_ref_num);
				WriteMacInt32(spec + fsSpecParID, parent_item->id);
				if (!extfs_put_guest_name(spec + fsSpecName, leaf))
					return paramErr;
				return fnfErr;
			}
			break;
		}
		if (parent_item->id <= ROOT_ID || (errno != ENOENT && errno != ENOTDIR))
			break;
		FSItem *anc = parent_item->parent;
		retire_fsitem(parent_item);
		parent_item = anc;
	}
	return dirNFErr;
}

// Open file
static int16 fs_open(uint32 pb, uint32 dirID, uint32 vcb, bool resource_fork)
{
	D(bug(" fs_open(%08lx), %s, vRefNum %d, name %.31s, dirID %d, perm %d\n", pb, resource_fork ? "rsrc" : "data", ReadMacInt16(pb + ioVRefNum), Mac2HostAddr(ReadMacInt32(pb + ioNamePtr) + 1), dirID, ReadMacInt8(pb + ioPermssn)));
	M68kRegisters r = {};

	// Find FSItem for given file
	FSItem *fs_item;
	int16 result = get_item_and_path(pb, dirID, fs_item, false, false);
	if (result != noErr)
		return result;

	char leaf[MAX_PATH_LENGTH];
	int parent_fd = extfs_open_strict_parent_anchored(fs_item, leaf, sizeof(leaf));
	if (parent_fd < 0) {
		if (errno == 0)
			errno = ENOENT;
		return errno2oserr();
	}
	struct stat leaf_st;
	if (fstatat(parent_fd, leaf, &leaf_st, AT_SYMLINK_NOFOLLOW) < 0) {
		const int err = errno;
		close(parent_fd);
		errno = err;
		return errno2oserr();
	}
	if (S_ISLNK(leaf_st.st_mode)) {
		close(parent_fd);
		errno = ELOOP;
		return errno2oserr();
	}
	// Only a regular file has forks to open.  A FIFO in the shared folder
	// blocked the emulation thread inside openat() until a peer appeared, and
	// a directory opened with read permission got a real FCB.  fnfErr is what
	// the guest already received for a directory opened read-write (EISDIR).
	// Not covered: a host actor swapping the leaf between this check and the
	// open below.
	if (!S_ISREG(leaf_st.st_mode)) {
		close(parent_fd);
		return fnfErr;
	}

	// Convert ioPermssn to open() flag
	int flag = 0;
	const bool mount_ro = extfs_item_is_read_only(fs_item);
	const uint8 permssn = ReadMacInt8(pb + ioPermssn);
	if (mount_ro && permssn != fsCurPerm && permssn != fsRdPerm) {
		close(parent_fd);
		return permErr;
	}
	bool write_ok = !mount_ro && (faccessat(parent_fd, leaf, W_OK, AT_SYMLINK_NOFOLLOW) == 0);
	switch (permssn) {
		case fsCurPerm:		// Whatever is currently allowed
			if (write_ok)
				flag = O_RDWR;
			else
				flag = O_RDONLY;
			break;
		case fsRdPerm:		// Exclusive read
			flag = O_RDONLY;
			break;
		case fsWrPerm:		// Exclusive write
			flag = O_WRONLY;
			break;
		case fsRdWrPerm:	// Exclusive read/write
		case fsRdWrShPerm:	// Shared read/write
		default:
			flag = O_RDWR;
			break;
	}

	// Try to open and stat the file
	int fd = -1;
	struct stat st;
	if (resource_fork) {
		errno = 0;
		fd = open_rfork_at(parent_fd, leaf, flag);
		if (fd >= 0) {
			if (fstat(fd, &st) < 0) {
				const int err = errno;
				close(fd);
				close(parent_fd);
				errno = err;
				return errno2oserr();
			}
		} else if (errno == ELOOP) {
			close(parent_fd);
			errno = ELOOP;
			return errno2oserr();
		} else {	// Resource fork not supported, silently ignore it ("pseudo" resource fork)
			st.st_size = 0;
			st.st_mode = 0;
		}
	} else {
		fd = openat(parent_fd, leaf, flag | O_NOFOLLOW | O_CLOEXEC);
		if (fd < 0) {
			const int err = errno;
			close(parent_fd);
			errno = err;
			return errno2oserr();
		}
		if (fstat(fd, &st) < 0) {
			const int err = errno;
			close(fd);
			close(parent_fd);
			errno = err;
			return errno2oserr();
		}
	}

	/* A fork over the classic size limit is read-only to the guest (see
	 * extfs_size_to_mac): it is reported locked, fsCurPerm gets a read-only
	 * open, and an explicit write permission is refused with permErr, the
	 * Inside Macintosh: Files result for opening a locked file for writing.
	 * The size is known only after the open, so a writable descriptor is
	 * closed unused and, for fsCurPerm, reopened read-only. */
	if (fd >= 0 && extfs_size_oversized(st.st_size)) {
		write_ok = false;
		if (flag != O_RDONLY) {
			close(fd);
			if (permssn != fsCurPerm) {
				close(parent_fd);
				return permErr;
			}
			flag = O_RDONLY;
			fd = resource_fork ? open_rfork_at(parent_fd, leaf, flag)
			                   : openat(parent_fd, leaf, flag | O_NOFOLLOW | O_CLOEXEC);
			if (fd < 0) {
				const int err = errno;
				close(parent_fd);
				errno = err;
				return errno2oserr();
			}
			if (fstat(fd, &st) < 0) {
				const int err = errno;
				close(fd);
				close(parent_fd);
				errno = err;
				return errno2oserr();
			}
		}
	}

	// Copy scalar identity and strings before Execute68k(): guest code can
	// re-enter ExtFS and retire/free fs_item while allocating the FCB.
	const uint32 item_id = fs_item->id;
	const uint32 item_parent_id = fs_item->parent_id;
	const size_t fcb_name_slen = strlen(fs_item->guest_name);
	char saved_guest_name[32];
	if (fcb_name_slen <= 31)
		memcpy(saved_guest_name, fs_item->guest_name, fcb_name_slen + 1);
	else
		saved_guest_name[0] = 0;
	uint32 saved_mount_root_id = 0;
	if (FSItem *m = extfs_item_mount_root(fs_item))
		saved_mount_root_id = m->id;
	fs_item = NULL;

	// File open, allocate FCB
	D(bug("  allocating FCB\n"));
	r.a[0] = pb + ioRefNum;
	r.a[1] = fs_data + fsReturn;
	Execute68k(fs_data + fsAllocateFCB, &r);
	uint32 fcb = ReadMacInt32(fs_data + fsReturn);
	D(bug("  UTAllocateFCB() returned %d, fRefNum %d, fcb %08lx\n", r.d[0], ReadMacInt16(pb + ioRefNum), fcb));
	if (r.d[0] & 0xffff) {
		if (fd >= 0)
			close(fd);
		close(parent_fd);
		return (int16)r.d[0];
	}

	/* #1958/#2871: the FCB came back from guest code.  Prove all FCB fields
	 * (including fcbCName) resolve BEFORE initialising any of it; otherwise
	 * release the FCB, close fd, and fail with paramErr. */
	if (fcb_name_slen > 31 ||
	    !extfs_fields_ok(EXTFS_SITE(FCB), fcb, EXTFS_FCB_EXTENT, VMGB_ACCESS_WRITE)) {
		r.d[0] = ReadMacInt16(pb + ioRefNum);
		Execute68k(fs_data + fsReleaseFCB, &r);
		if (fd >= 0)
			close(fd);
		close(parent_fd);
		return paramErr;
	}

	const bool is_pseudo_rfork = (fd < 0);
	const uint32 handle = extfs_handle_alloc(fd, item_id, is_pseudo_rfork);
	if (handle == 0) {
		r.d[0] = ReadMacInt16(pb + ioRefNum);
		Execute68k(fs_data + fsReleaseFCB, &r);
		if (fd >= 0)
			close(fd);
		close(parent_fd);
		return tmfoErr;
	}

	// Initialize FCB, opaque handle is stored in fcbCatPos
	WriteMacInt32(fcb + fcbFlNm, item_id);
	WriteMacInt8(fcb + fcbFlags, ((flag == O_WRONLY || flag == O_RDWR) ? fcbWriteMask : 0) | (resource_fork ? fcbResourceMask : 0) | (write_ok ? 0 : fcbFileLockedMask));
	uint32 file_size = extfs_size_to_mac(st.st_size);
	WriteMacInt32(fcb + fcbEOF, file_size);
	WriteMacInt32(fcb + fcbPLen, (file_size | (AL_BLK_SIZE - 1)) + 1);
	WriteMacInt32(fcb + fcbCrPs, 0);
	WriteMacInt32(fcb + fcbVPtr, vcb);
	WriteMacInt32(fcb + fcbClmpSize, CLUMP_SIZE);

	get_finfo_at(parent_fd, leaf, fs_data + fsPB, 0, false);
	close(parent_fd);
	WriteMacInt32(fcb + fcbFType, ReadMacInt32(fs_data + fsPB + fdType));

	WriteMacInt32(fcb + fcbCatPos, handle);
	WriteMacInt32(fcb + fcbDirID, item_parent_id);
	char fcb_pbuf[32];
	cstr2pstr(fcb_pbuf, saved_guest_name);
	for (uint32 i = 0; i < 1 + (uint32)fcb_name_slen; ++i)
		WriteMacInt8(fcb + fcbCName + i, (uint8)fcb_pbuf[i]);
	if (!is_pseudo_rfork && fd >= 0) {
		ss_extfs_note_handle_open();
		uint32 mount_id = saved_mount_root_id;
		if (FSItem *cur = find_fsitem_by_id(item_id)) {
			if (FSItem *m = extfs_item_mount_root(cur))
				mount_id = m->id;
		}
		if (mount_id != 0) {
			g_open_fcb_mount[fcb] = mount_id;
			g_mount_open_handles[mount_id]++;
		}
	}
	return noErr;
}

// Close file
static int16 fs_close(uint32 pb)
{
	D(bug(" fs_close(%08lx), refNum %d\n", pb, ReadMacInt16(pb + ioRefNum)));
	M68kRegisters r = {};

	// Find FCB and opaque handle for file
	uint32 fcb = find_fcb(ReadMacInt16(pb + ioRefNum));
	if (fcb == 0)
		return rfNumErr;
	const uint32 cnid = ReadMacInt32(fcb + fcbFlNm);
	if (cnid == 0)
		return fnOpnErr;
	const uint32 handle = ReadMacInt32(fcb + fcbCatPos);

	// Validate handle against active table + CNID before closing any host FD
	bool was_real_fd = false;
	if (!extfs_handle_close(handle, cnid, &was_real_fd))
		return rfNumErr;

	FSItem *item = find_fsitem_by_id(cnid);
	if (was_real_fd) {
		ss_extfs_note_handle_close();
		uint32 mount_id = 0;
		auto fit = g_open_fcb_mount.find(fcb);
		if (fit != g_open_fcb_mount.end()) {
			mount_id = fit->second;
			g_open_fcb_mount.erase(fit);
		} else if (FSItem *m = extfs_item_mount_root(item)) {
			mount_id = m->id;
		}
		if (mount_id != 0) {
			auto mit = g_mount_open_handles.find(mount_id);
			if (mit != g_mount_open_handles.end()) {
				if (mit->second <= 1)
					g_mount_open_handles.erase(mit);
				else
					mit->second--;
			}
		}
	}
	WriteMacInt32(fcb + fcbCatPos, 0);

	// Release FCB
	D(bug("  releasing FCB\n"));
	r.d[0] = ReadMacInt16(pb + ioRefNum);
	Execute68k(fs_data + fsReleaseFCB, &r);
	D(bug("  UTReleaseFCB() returned %d\n", r.d[0]));
	return (int16)r.d[0];
}

// Query information about FCB (FCBPBRec)
static int16 fs_get_fcb_info(uint32 pb, uint32 vcb)
{
	D(bug(" fs_get_fcb_info(%08lx), vRefNum %d, refNum %d, idx %d\n", pb, ReadMacInt16(pb + ioVRefNum), ReadMacInt16(pb + ioRefNum), ReadMacInt16(pb + ioFCBIndx)));
	M68kRegisters r = {};

	uint32 fcb = 0;
	if (ReadMacInt16(pb + ioFCBIndx) == 0) {	// Get information about single file

		// Find FCB for file
		fcb = find_fcb(ReadMacInt16(pb + ioRefNum));

	} else {					// Get information about file specified by index

		// Find FCB by index
		WriteMacInt16(pb + ioRefNum, 0);
		for (int i=0; i<(int)ReadMacInt16(pb + ioFCBIndx); i++) {
			D(bug("  indexing FCBs\n"));
			r.a[0] = vcb;
			r.a[1] = pb + ioRefNum;
			r.a[2] = fs_data + fsReturn;
			Execute68k(fs_data + fsIndexFCB, &r);
			fcb = ReadMacInt32(fs_data + fsReturn);
			D(bug("  UTIndexFCB() returned %d, fcb %p\n", r.d[0], fcb));
			if (r.d[0] & 0xffff)
				return (int16)r.d[0];
		}
	}
	if (fcb == 0)
		return rfNumErr;
	/* #1958: the indexed path's FCB comes from UTIndexFCB, not find_fcb, so it
	 * has not been checked yet (re-checking a find_fcb result is harmless). */
	if (!extfs_fields_ok(EXTFS_SITE(FCB), fcb, EXTFS_FCB_EXTENT, VMGB_ACCESS_READ))
		return rfNumErr;
	/* ...and the VCB it points at, whose vcbVRefNum is copied out below. */
	const uint32 fcb_vcb = ReadMacInt32(fcb + fcbVPtr);
	if (!extfs_fields_ok(EXTFS_SITE(VCB), fcb_vcb + vcbVRefNum, 2, VMGB_ACCESS_READ))
		return paramErr;

	// Copy information from FCB
	if (ReadMacInt32(pb + ioNamePtr)) {
		/* #1958/#2871: copy 1 + length bytes from fcbCName into caller's ioNamePtr
		 * via page-safe byte I/O so discontiguous VM pages succeed. */
		const uint32 name_len = 1 + (uint32)ReadMacInt8(fcb + fcbCName);
		if (!extfs_copy_guest_bytes(EXTFS_SITE(NAME_OUT), ReadMacInt32(pb + ioNamePtr),
		        EXTFS_SITE(FCB), fcb + fcbCName, name_len))
			return paramErr;
	}
	WriteMacInt32(pb + ioFCBFlNm, ReadMacInt32(fcb + fcbFlNm));
	WriteMacInt8(pb + ioFCBFlags, ReadMacInt8(fcb + fcbFlags));
	WriteMacInt16(pb + ioFCBStBlk, ReadMacInt16(fcb + fcbSBlk));
	WriteMacInt32(pb + ioFCBEOF, ReadMacInt32(fcb + fcbEOF));
	WriteMacInt32(pb + ioFCBPLen, ReadMacInt32(fcb + fcbPLen));
	WriteMacInt32(pb + ioFCBCrPs, ReadMacInt32(fcb + fcbCrPs));
	WriteMacInt16(pb + ioFCBVRefNum, ReadMacInt16(fcb_vcb + vcbVRefNum));
	WriteMacInt32(pb + ioFCBClpSiz, ReadMacInt32(fcb + fcbClmpSize));
	WriteMacInt32(pb + ioFCBParID, ReadMacInt32(fcb + fcbDirID));
	return noErr;
}

// Obtain logical size of an open file
static int16 fs_get_eof(uint32 pb)
{
	D(bug(" fs_get_eof(%08lx), refNum %d\n", pb, ReadMacInt16(pb + ioRefNum)));
	M68kRegisters r = {};

	// Find FCB and opaque handle for file
	uint32 fcb = find_fcb(ReadMacInt16(pb + ioRefNum));
	if (fcb == 0)
		return rfNumErr;
	const uint32 cnid = ReadMacInt32(fcb + fcbFlNm);
	if (cnid == 0)
		return fnOpnErr;
	bool is_pseudo = false;
	int fd = extfs_handle_lookup(ReadMacInt32(fcb + fcbCatPos), cnid, &is_pseudo);
	if (fd < 0) {
		if (is_pseudo && (ReadMacInt8(fcb + fcbFlags) & fcbResourceMask)) {	// "pseudo" resource fork
			WriteMacInt32(pb + ioMisc, 0);
			return noErr;
		} else
			return rfNumErr;
	}

	// Get file size
	struct stat st;
	if (fstat(fd, &st) < 0)
		return errno2oserr();

	// Adjust FCBs
	uint32 file_size = extfs_size_to_mac(st.st_size);
	WriteMacInt32(fcb + fcbEOF, file_size);
	WriteMacInt32(fcb + fcbPLen, (file_size | (AL_BLK_SIZE - 1)) + 1);
	WriteMacInt32(pb + ioMisc, file_size);
	D(bug("  adjusting FCBs\n"));
	r.d[0] = ReadMacInt16(pb + ioRefNum);
	Execute68k(fs_data + fsAdjustEOF, &r);
	D(bug("  UTAdjustEOF() returned %d\n", r.d[0]));
	return noErr;
}

// Truncate file
static int16 fs_set_eof(uint32 pb)
{
	D(bug(" fs_set_eof(%08lx), refNum %d, size %d\n", pb, ReadMacInt16(pb + ioRefNum), ReadMacInt32(pb + ioMisc)));
	M68kRegisters r = {};

	// Find FCB and opaque handle for file
	uint32 fcb = find_fcb(ReadMacInt16(pb + ioRefNum));
	if (fcb == 0)
		return rfNumErr;
	const uint32 cnid = ReadMacInt32(fcb + fcbFlNm);
	if (cnid == 0)
		return fnOpnErr;
	if (FSItem *item = find_fsitem_by_id(cnid)) {
		if (extfs_item_is_read_only(item))
			return wrPermErr;
	}
	bool is_pseudo = false;
	int fd = extfs_handle_lookup(ReadMacInt32(fcb + fcbCatPos), cnid, &is_pseudo);
	if (fd < 0) {
		if (is_pseudo && (ReadMacInt8(fcb + fcbFlags) & fcbResourceMask))	// "pseudo" resource fork
			return noErr;
		else
			return rfNumErr;
	}
	if (!(ReadMacInt8(fcb + fcbFlags) & fcbWriteMask))
		return wrPermErr;

	/* An oversized fork is read-only to the guest (see extfs_size_to_mac); a
	 * guest SetEOF would otherwise truncate the real host file.  This also
	 * covers a file that grew past the limit after a writable open. */
	struct stat st;
	if (fstat(fd, &st) < 0)
		return errno2oserr();
	if (extfs_size_oversized(st.st_size))
		return wrPermErr;

	// Truncate file (refuse growing past the classic 2 GiB clamped limit)
	uint32 size = ReadMacInt32(pb + ioMisc);
	if (extfs_size_oversized((int64)size))
		return dskFulErr;
	if (ftruncate(fd, size) < 0)
		return errno2oserr();

	// Adjust FCBs
	WriteMacInt32(fcb + fcbEOF, size);
	WriteMacInt32(fcb + fcbPLen, (size | (AL_BLK_SIZE - 1)) + 1);
	D(bug("  adjusting FCBs\n"));
	r.d[0] = ReadMacInt16(pb + ioRefNum);
	Execute68k(fs_data + fsAdjustEOF, &r);
	D(bug("  UTAdjustEOF() returned %d\n", r.d[0]));
	return noErr;
}

// Query current file position
static int16 fs_get_fpos(uint32 pb)
{
	D(bug(" fs_get_fpos(%08lx), refNum %d\n", pb, ReadMacInt16(pb + ioRefNum)));

	WriteMacInt32(pb + ioReqCount, 0);
	WriteMacInt32(pb + ioActCount, 0);
	WriteMacInt16(pb + ioPosMode, 0);

	// Find FCB and opaque handle for file
	uint32 fcb = find_fcb(ReadMacInt16(pb + ioRefNum));
	if (fcb == 0)
		return rfNumErr;
	const uint32 cnid = ReadMacInt32(fcb + fcbFlNm);
	if (cnid == 0)
		return fnOpnErr;
	bool is_pseudo = false;
	int fd = extfs_handle_lookup(ReadMacInt32(fcb + fcbCatPos), cnid, &is_pseudo);
	if (fd < 0) {
		if (is_pseudo && (ReadMacInt8(fcb + fcbFlags) & fcbResourceMask)) {	// "pseudo" resource fork
			WriteMacInt32(pb + ioPosOffset, 0);
			return noErr;
		} else
			return rfNumErr;
	}

	// Get file position
	uint32 pos = (uint32) lseek(fd, 0, SEEK_CUR);
	WriteMacInt32(fcb + fcbCrPs, pos);
	WriteMacInt32(pb + ioPosOffset, pos);
	return noErr;
}

// Set current file position
static int16 fs_set_fpos(uint32 pb)
{
	D(bug(" fs_set_fpos(%08lx), refNum %d, posMode %d, offset %d\n", pb, ReadMacInt16(pb + ioRefNum), ReadMacInt16(pb + ioPosMode), ReadMacInt32(pb + ioPosOffset)));

	// Find FCB and opaque handle for file
	uint32 fcb = find_fcb(ReadMacInt16(pb + ioRefNum));
	if (fcb == 0)
		return rfNumErr;
	const uint32 cnid = ReadMacInt32(fcb + fcbFlNm);
	if (cnid == 0)
		return fnOpnErr;
	bool is_pseudo = false;
	int fd = extfs_handle_lookup(ReadMacInt32(fcb + fcbCatPos), cnid, &is_pseudo);
	if (fd < 0) {
		if (is_pseudo && (ReadMacInt8(fcb + fcbFlags) & fcbResourceMask)) {	// "pseudo" resource fork
			WriteMacInt32(pb + ioPosOffset, 0);
			return noErr;
		} else
			return rfNumErr;
	}

	// An oversized fork positions against its clamped EOF (see extfs_size_to_mac)
	struct stat st;
	if (fstat(fd, &st) < 0)
		return errno2oserr();
	int16 result = noErr;
	if (extfs_size_oversized(st.st_size)) {
		result = extfs_size_seek(fd, ReadMacInt16(pb + ioPosMode), ReadMacInt32(pb + ioPosOffset), extfs_size_to_mac(st.st_size));
		if (result == posErr)
			return posErr;
	} else {
		// Set file position
		switch (ReadMacInt16(pb + ioPosMode) & 3) {
			case fsFromStart:
				if (lseek(fd, ReadMacInt32(pb + ioPosOffset), SEEK_SET) < 0)
					return posErr;
				break;
			case fsFromLEOF:
				if (lseek(fd, (int32)ReadMacInt32(pb + ioPosOffset), SEEK_END) < 0)
					return posErr;
				break;
			case fsFromMark:
				if (lseek(fd, (int32)ReadMacInt32(pb + ioPosOffset), SEEK_CUR) < 0)
					return posErr;
				break;
			default:
				break;
		}
	}
	uint32 pos = (uint32) lseek(fd, 0, SEEK_CUR);
	WriteMacInt32(fcb + fcbCrPs, pos);
	WriteMacInt32(pb + ioPosOffset, pos);
	return result;
}

static ssize_t extfs_iobuf_io(int fd, uint32 buf_addr, uint32 count, bool is_write)
{
	uint8 zero_byte; // zero-count host I/O needs no guest pointer or permission
	if (count == 0)
		return is_write ? extfs_write(fd, &zero_byte, 0) : extfs_read(fd, &zero_byte, 0);
#ifdef SHEEPSHAVER
	if (!ns_m18_hle_guest_buffer_xlate_on()) {
		void *const flat = (void *)Mac2HostAddr(buf_addr);
		return is_write ? extfs_write(fd, flat, count) : extfs_read(fd, flat, count);
	}
	const int access = is_write ? VMGB_ACCESS_READ : VMGB_ACCESS_WRITE;
	if (uint8 *const whole = vm_guest_buffer_host_access_ex(buf_addr, count, access, NULL, NULL, NULL))
		return is_write ? extfs_write(fd, whole, count) : extfs_read(fd, whole, count);
	/* #2871: under guest VM-on, multi-page ioBuffer spans (e.g. Photoshop 256 KiB
	 * TIFF reads) cross discontiguous physical frames.  Pre-checked by
	 * extfs_fields_ok before lseek; stream each 4 KiB page chunk cleanly. */
	uint64 a = buf_addr;
	const uint64 end = a + (uint64)count;
	ssize_t total = 0;
	while (a < end) {
		const uint64 page_end = (a & ~UINT64_C(0xfff)) + 0x1000u;
		const uint32 chunk = (uint32)((page_end < end ? page_end : end) - a);
		uint8 *const host = vm_guest_buffer_host_access_ex((uint32)a, chunk, access, NULL, NULL, NULL);
		if (host == NULL) {
			errno = EFAULT;
			return total > 0 ? total : -1;
		}
		const ssize_t got = is_write ? extfs_write(fd, host, chunk) : extfs_read(fd, host, chunk);
		if (got < 0)
			return total > 0 ? total : -1;
		total += got;
		if ((uint32)got < chunk)
			break;
		a = page_end;
	}
	return total;
#else
	void *const flat = (void *)Mac2HostAddr(buf_addr);
	return is_write ? extfs_write(fd, flat, count) : extfs_read(fd, flat, count);
#endif
}

/* #2871 Phase B: under Coherent Memory VM-on, a guest PBRead/PBWrite ioBuffer
 * (e.g. a freshly allocated multi-page Handle in SimpleText/Finder/Photoshop)
 * can contain demand-paged or swapped-out pages that have no HTAB/FlatPageList
 * translation yet.  Unlike a real Mac hardware driver behind the OS Block
 * Manager, ExtFS runs as a host HLE filesystem (fe75) without the OS calling
 * HoldMemory first, so extfs_fields_ok() refuses unfaulted pages with
 * VMGB_REFUSED_NO_TRANSLATION -> paramErr.
 *
 * When a silent pre-probe sees VMGB_REFUSED_NO_TRANSLATION on Coherent VM-on
 * with live VMGlobals ([$0B78] > 0), ask Mac OS 9's own _MemoryDispatch
 * ($A05C) HoldMemory (selector 0) to fault and pin the span for the duration
 * of the I/O, and always UnholdMemory (selector 1) on scope exit.  Fast-path
 * resident spans, Routed runs, and VM-off runs never issue a trap; invalid
 * addresses where HoldMemory fails (or pages stay untranslatable) still fail
 * closed in extfs_fields_ok() -> paramErr.
 *
 * #3386 interrupt-level guard:
 * WHY (technical): Mac OS Virtual Memory forbids calling HoldMemory ($A05C) at
 * interrupt time because demand-paging can invoke the disk driver re-entrantly,
 * and requires any memory touched at interrupt time to be held beforehand.  A
 * correctly written completion-routine or deferred-task caller therefore hits
 * the resident fast path FIRST with zero traps.  An unheld buffer at interrupt
 * time is the caller's bug: if a span is unfaulted and the 68k IPL saved in
 * XLM_68K_R25 (bits 2..0) is nonzero, refuse HoldMemory, record a bounded skip,
 * and let the caller's extfs_fields_ok() fail closed with paramErr.
 * WHY ioTrap & kAsyncMask is NOT refused at IPL 0: kAsyncMask (0x0400) marks
 * the File Manager request type (PBReadAsync/PBWriteAsync), not the execution
 * context.  App-level async reads/writes at IPL 0 with paged-out buffers are
 * legitimate (they execute in the caller's synchronous context where HoldMemory
 * is safe) and now call HoldMemory normally.  Both async-at-IPL-0 holds and
 * IPL != 0 skips are counted and reported at exit (including when 0) so every
 * live run explicitly shows whether either path fired.
 * WHY (plain): at hardware interrupt levels 1..7, asking Mac OS 9 to page in a
 * swapped-out buffer could deadlock or crash the guest, so we fail safely with
 * paramErr; at IPL 0, both sync and legitimate app-level async calls may safely
 * fault in their buffer while well-behaved resident callers take the zero-trap
 * fast path.
 * DELIBERATE LIMIT: checking XLM_68K_R25 & 7 excludes hardware interrupt levels
 * 1..7; Deferred Tasks or I/O completion routines executing at IPL 0 cannot be
 * distinguished by 68k IPL alone (well-behaved ones hold their buffers
 * beforehand and take the resident fast path). */
struct ExtfsVmHoldGuard {
	struct Counts {
		uint32 holds;
		uint32 async_ipl0_holds;
		uint32 irq_skips;
	};

	static Counts &counts()
	{
		static Counts c = {};
		return c;
	}

	static void emit_summary()
	{
#ifdef SHEEPSHAVER
		if (!ns_coherent_vmon_active)
			return;
		const Counts &c = counts();
		fprintf(stderr,
		        "[EXTFS-VM-HOLD] SUMMARY holds=%u async_ipl0_holds=%u irq_skips=%u\n",
		        (unsigned)c.holds, (unsigned)c.async_ipl0_holds,
		        (unsigned)c.irq_skips);
#endif
	}

	uint32 addr = 0;
	uint32 count = 0;
	bool held = false;

	void hold_if_unmapped(uint32 buf_addr, uint32 len, int access, uint16 io_trap, const char *op)
	{
#ifdef SHEEPSHAVER
		if (!ns_coherent_vmon_active || len == 0 || !ns_m18_hle_guest_buffer_xlate_on())
			return;
		if ((int32)ReadMacInt32(0x0b78) <= 0)
			return;
		int reason = VMGB_REFUSED_ZERO_LEN;
		if (vm_guest_buffer_host_access_ex(buf_addr, len, access, &reason, NULL, NULL) != NULL)
			return;
		const uint64 end = (uint64)buf_addr + (uint64)len;
		if (reason == VMGB_REFUSED_WRAP || end > UINT64_C(0x100000000))
			return;
		bool needs_hold = false;
		if (((uint64)(buf_addr & 0xfffu) + (uint64)len) > 0x1000u) {
			uint64 a = buf_addr;
			while (a < end) {
				const uint64 page_end = (a & ~UINT64_C(0xfff)) + 0x1000u;
				const uint32 chunk = (uint32)((page_end < end ? page_end : end) - a);
				int page_reason = VMGB_REFUSED_ZERO_LEN;
				if (vm_guest_buffer_host_access_ex((uint32)a, chunk, access,
				                                   &page_reason, NULL, NULL) == NULL) {
					if (page_reason == VMGB_REFUSED_NO_TRANSLATION)
						needs_hold = true;
					else
						return;
				}
				a = page_end;
			}
		} else {
			needs_hold = (reason == VMGB_REFUSED_NO_TRANSLATION);
		}
		if (!needs_hold)
			return;
		Counts &c = counts();
		const bool is_async = (io_trap & kAsyncMask) != 0;
		const uint32 ipl = ReadMacInt32(XLM_68K_R25) & 7u;
		if (ipl != 0u) {
			if (c.irq_skips < ~uint32(0))
				++c.irq_skips;
			static uint32 s_skip_logs = 0;
			if (s_skip_logs < 8u) {
				++s_skip_logs;
				fprintf(stderr,
				        "[EXTFS-VM-HOLD] skip #%u reason=irq op=%s io_trap=%04x async=%u ipl=%u addr=%08x len=%u\n",
				        s_skip_logs, op, (unsigned)io_trap, (unsigned)is_async,
				        (unsigned)ipl, (unsigned)buf_addr, (unsigned)len);
			}
			return;
		}
		if (c.holds < ~uint32(0))
			++c.holds;
		if (is_async && c.async_ipl0_holds < ~uint32(0))
			++c.async_ipl0_holds;
		M68kRegisters r = {};
		r.d[0] = 0;          // _MemoryDispatch selector 0: HoldMemory
		r.a[0] = buf_addr;   // logical start address
		r.a[1] = len;        // byte count
		Execute68kTrap(0xa05c, &r);
		const int16 err = (int16)(r.d[0] & 0xffff);
		static uint32 s_hold_logs = 0;
		if (s_hold_logs < 8u) {
			++s_hold_logs;
			fprintf(stderr,
			        "[EXTFS-VM-HOLD] #%u op=%s io_trap=%04x async=%u async_ipl0_holds=%u addr=%08x len=%u err=%d\n",
			        s_hold_logs, op, (unsigned)io_trap, (unsigned)is_async,
			        (unsigned)c.async_ipl0_holds, (unsigned)buf_addr, (unsigned)len, (int)err);
		}
		if (err == noErr) {
			addr = buf_addr;
			count = len;
			held = true;
		}
#else
		(void)buf_addr;
		(void)len;
		(void)access;
		(void)io_trap;
		(void)op;
#endif
	}

	~ExtfsVmHoldGuard()
	{
#ifdef SHEEPSHAVER
		if (held) {
			M68kRegisters r = {};
			r.d[0] = 1;      // _MemoryDispatch selector 1: UnholdMemory
			r.a[0] = addr;
			r.a[1] = count;
			Execute68kTrap(0xa05c, &r);
			held = false;
		}
#endif
	}
};

#ifdef SHEEPSHAVER
static void extfs_vm_hold_emit_summary(void)
{
	ExtfsVmHoldGuard::emit_summary();
}
#endif

// Read from file
static int16 fs_read(uint32 pb)
{
	D(bug(" fs_read(%08lx), refNum %d, buffer %p, count %d, posMode %d, posOffset %d\n", pb, ReadMacInt16(pb + ioRefNum), ReadMacInt32(pb + ioBuffer), ReadMacInt32(pb + ioReqCount), ReadMacInt16(pb + ioPosMode), ReadMacInt32(pb + ioPosOffset)));

	// Check parameters
	if ((int32)ReadMacInt32(pb + ioReqCount) < 0)
		return paramErr;

	// Find FCB and opaque handle for file
	uint32 fcb = find_fcb(ReadMacInt16(pb + ioRefNum));
	if (fcb == 0)
		return rfNumErr;
	const uint32 cnid = ReadMacInt32(fcb + fcbFlNm);
	if (cnid == 0)
		return fnOpnErr;
	bool is_pseudo = false;
	int fd = extfs_handle_lookup(ReadMacInt32(fcb + fcbCatPos), cnid, &is_pseudo);
	if (fd < 0) {
		if (is_pseudo && (ReadMacInt8(fcb + fcbFlags) & fcbResourceMask)) {	// "pseudo" resource fork
			WriteMacInt32(pb + ioActCount, 0);
			return eofErr;
		} else
			return rfNumErr;
	}

	/* #1958/#2871: validate every page of ioBuffer BEFORE the seek so a refusal
	 * (paramErr) moves neither a byte nor the file mark.  Contiguous spans use
	 * a single read(); discontiguous VM-on spans stream page-by-page. */
	const uint32 read_count = ReadMacInt32(pb + ioReqCount);
	const uint32 read_buf_addr = ReadMacInt32(pb + ioBuffer);
	ExtfsVmHoldGuard vm_hold;
	if (read_count)
		vm_hold.hold_if_unmapped(read_buf_addr, read_count, VMGB_ACCESS_WRITE,
		                         ReadMacInt16(pb + ioTrap), "read");
	if (read_count && !extfs_fields_ok(EXTFS_SITE(IOBUF), read_buf_addr, read_count, VMGB_ACCESS_WRITE))
		return paramErr;

	/* An oversized fork reads only up to its clamped EOF (see
	 * extfs_size_to_mac): position against that EOF and shorten the transfer
	 * so the guest never sees bytes past the size it was told.  A short count
	 * returns eofErr through the ordinary actual != ioReqCount check below. */
	struct stat st;
	if (fstat(fd, &st) < 0)
		return errno2oserr();
	uint32 io_count = read_count;
	int16 seek_err = noErr;
	if (extfs_size_oversized(st.st_size)) {
		const uint32 eof = extfs_size_to_mac(st.st_size);
		seek_err = extfs_size_seek(fd, ReadMacInt16(pb + ioPosMode), ReadMacInt32(pb + ioPosOffset), eof);
		if (seek_err == posErr)
			return posErr;
		const off_t mark = lseek(fd, 0, SEEK_CUR);
		if (mark < 0)
			return posErr;
		if ((uint64)mark + io_count > eof)
			io_count = mark < (off_t)eof ? (uint32)(eof - mark) : 0;
	} else {
		// Seek
		switch (ReadMacInt16(pb + ioPosMode) & 3) {
			case fsFromStart:
				if (lseek(fd, ReadMacInt32(pb + ioPosOffset), SEEK_SET) < 0)
					return posErr;
				break;
			case fsFromLEOF:
				if (lseek(fd, (int32)ReadMacInt32(pb + ioPosOffset), SEEK_END) < 0)
					return posErr;
				break;
			case fsFromMark:
				if (lseek(fd, (int32)ReadMacInt32(pb + ioPosOffset), SEEK_CUR) < 0)
					return posErr;
				break;
		}
	}

	// Read
	ssize_t actual = extfs_iobuf_io(fd, read_buf_addr, io_count, false);
	int16 read_err = errno2oserr();
	D(bug("  actual %d\n", actual));
	WriteMacInt32(pb + ioActCount, actual >= 0 ? actual : 0);
	uint32 pos = (uint32) lseek(fd, 0, SEEK_CUR);
	WriteMacInt32(fcb + fcbCrPs, pos);
	WriteMacInt32(pb + ioPosOffset, pos);
	if (actual != (ssize_t)ReadMacInt32(pb + ioReqCount))
		return actual < 0 ? read_err : eofErr;
	else
		return seek_err;	// eofErr when a zero-count read was positioned past the clamped EOF
}

// Write to file
static int16 fs_write(uint32 pb)
{
	D(bug(" fs_write(%08lx), refNum %d, buffer %p, count %d, posMode %d, posOffset %d\n", pb, ReadMacInt16(pb + ioRefNum), ReadMacInt32(pb + ioBuffer), ReadMacInt32(pb + ioReqCount), ReadMacInt16(pb + ioPosMode), ReadMacInt32(pb + ioPosOffset)));

	// Check parameters
	if ((int32)ReadMacInt32(pb + ioReqCount) < 0)
		return paramErr;

	// Find FCB and fd for file
	uint32 fcb = find_fcb(ReadMacInt16(pb + ioRefNum));
	if (fcb == 0)
		return rfNumErr;
	const uint32 cnid = ReadMacInt32(fcb + fcbFlNm);
	if (cnid == 0)
		return fnOpnErr;
	if (FSItem *item = find_fsitem_by_id(cnid)) {
		if (extfs_item_is_read_only(item)) {
			WriteMacInt32(pb + ioActCount, 0);
			return wrPermErr;
		}
	}
	bool is_pseudo = false;
	int fd = extfs_handle_lookup(ReadMacInt32(fcb + fcbCatPos), cnid, &is_pseudo);
	if (fd < 0) {
		if (is_pseudo && (ReadMacInt8(fcb + fcbFlags) & fcbResourceMask)) {	// "pseudo" resource fork
			const uint32 requested = ReadMacInt32(pb + ioReqCount);
			WriteMacInt32(pb + ioActCount, requested);
			if (save_trace_current) save_trace_field("pseudo-fork-write", requested);
			return noErr;
		} else
			return rfNumErr;
	}
	if (!(ReadMacInt8(fcb + fcbFlags) & fcbWriteMask)) {
		WriteMacInt32(pb + ioActCount, 0);
		return wrPermErr;
	}

	/* An oversized fork is read-only to the guest (see extfs_size_to_mac);
	 * this also covers a file that grew past the limit after a writable open,
	 * whose fsFromLEOF writes would otherwise land at the real host end. */
	struct stat st;
	if (fstat(fd, &st) < 0)
		return errno2oserr();
	if (extfs_size_oversized(st.st_size)) {
		WriteMacInt32(pb + ioActCount, 0);
		return wrPermErr;
	}

	/* #1958/#2871: the write-side twin of fs_read's buffer validation, also
	 * before the seek. */
	const uint32 write_count = ReadMacInt32(pb + ioReqCount);
	const uint32 write_buf_addr = ReadMacInt32(pb + ioBuffer);
	ExtfsVmHoldGuard vm_hold;
	if (write_count)
		vm_hold.hold_if_unmapped(write_buf_addr, write_count, VMGB_ACCESS_READ,
		                         ReadMacInt16(pb + ioTrap), "write");
	if (write_count && !extfs_fields_ok(EXTFS_SITE(IOBUF), write_buf_addr, write_count, VMGB_ACCESS_READ))
		return paramErr;

	// Refuse writes that would grow an ordinary file past the classic 2 GiB clamped limit
	const uint16 pos_mode = ReadMacInt16(pb + ioPosMode);
	const uint32 pos_offset = ReadMacInt32(pb + ioPosOffset);
	int64_t write_target = 0;
	switch (pos_mode & 3) {
		case fsFromStart:
			write_target = (int64_t)pos_offset;
			break;
		case fsFromLEOF:
			write_target = (int64_t)st.st_size + (int32)pos_offset;
			break;
		case fsFromMark: {
			const off_t mark = lseek(fd, 0, SEEK_CUR);
			if (mark < 0)
				return posErr;
			write_target = (int64_t)mark + (int32)pos_offset;
			break;
		}
		default: {	// fsAtMark
			const off_t mark = lseek(fd, 0, SEEK_CUR);
			if (mark < 0)
				return posErr;
			write_target = (int64_t)mark;
			break;
		}
	}
	if (write_target < 0)
		return posErr;
	if (extfs_size_oversized(write_target + (int64_t)write_count)) {
		WriteMacInt32(pb + ioActCount, 0);
		return dskFulErr;
	}

	// Seek
	switch (pos_mode & 3) {
		case fsFromStart:
			if (lseek(fd, pos_offset, SEEK_SET) < 0)
				return posErr;
			break;
		case fsFromLEOF:
			if (lseek(fd, (int32)pos_offset, SEEK_END) < 0)
				return posErr;
			break;
		case fsFromMark:
			if (lseek(fd, (int32)pos_offset, SEEK_CUR) < 0)
				return posErr;
			break;
	}

	// Write
	ssize_t actual = extfs_iobuf_io(fd, write_buf_addr, write_count, true);
	const int write_errno = errno;
	int16 write_err = errno2oserr();
	save_trace_field("host-write", write_count, actual, actual < 0 ? write_errno : 0);
	D(bug("  actual %d\n", actual));
	WriteMacInt32(pb + ioActCount, actual >= 0 ? actual : 0);
	uint32 pos = (uint32) lseek(fd, 0, SEEK_CUR);
	WriteMacInt32(fcb + fcbCrPs, pos);
	WriteMacInt32(pb + ioPosOffset, pos);
	if (actual != (ssize_t)ReadMacInt32(pb + ioReqCount))
		return write_err;
	else
		return noErr;
}

// allow_missing_leaf can return a live folder or a new placeholder. Retiring
// the former also drops every descendant CNID. Check the same anchored leaf
// without following links before discarding a failed create's placeholder.
// On inconclusive errors (including EMFILE) a later lookup can reuse it.
// Likewise, only ENOENT/ENOTDIR from opening the parent establishes absence.
static void retire_missing_create_leaf(FSItem *item, int parent_fd, const char *leaf)
{
	struct stat st;
	if (fstatat(parent_fd, leaf, &st, AT_SYMLINK_NOFOLLOW) < 0 && errno == ENOENT)
		retire_fsitem(item);
}

// Create file
static int16 fs_create(uint32 pb, uint32 dirID)
{
	D(bug(" fs_create(%08lx), vRefNum %d, name %.31s, dirID %d\n", pb, ReadMacInt16(pb + ioVRefNum), Mac2HostAddr(ReadMacInt32(pb + ioNamePtr) + 1), dirID));

	// Find FSItem for given file
	FSItem *fs_item;
	int16 result = get_item_and_path(pb, dirID, fs_item);
	if (result != noErr)
		return result;
	if (fs_item->mount_root_path != NULL)
		return dupFNErr;
	char leaf[MAX_PATH_LENGTH];
	int parent_fd = extfs_open_strict_parent_anchored(fs_item, leaf, sizeof(leaf));
	// Captured here: the read-only test below may change errno.
	const int parent_errno = (parent_fd < 0) ? (errno ? errno : ENOENT) : 0;
	if (extfs_item_is_read_only(fs_item->parent ? fs_item->parent : fs_item)) {
		if (parent_fd < 0) {
			if (parent_errno == ENOENT || parent_errno == ENOTDIR)
				retire_fsitem(fs_item);
			return wPrErr;
		}
		retire_missing_create_leaf(fs_item, parent_fd, leaf);
		close(parent_fd);
		return wPrErr;
	}
	if (parent_fd < 0) {
		if (parent_errno == ENOENT || parent_errno == ENOTDIR)
			retire_fsitem(fs_item);
		errno = parent_errno;
		return errno2oserr();
	}

	// Create file atomically with O_EXCL | O_NOFOLLOW to avoid access()+creat()
	// TOCTOU races and refuse symlinks (dangling or live) inside the root.
	int fd = openat(parent_fd, leaf, O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0666);
	const int create_errno = errno;
	if (fd < 0 && create_errno != EEXIST)
		retire_missing_create_leaf(fs_item, parent_fd, leaf);
	close(parent_fd);
	save_trace_field("host-creat", fd >= 0, fd < 0 ? create_errno : 0);
	if (fd < 0) {
		errno = create_errno;
		return errno2oserr();
	} else {
		close(fd);
		return noErr;
	}
}

// Create directory
static int16 fs_dir_create(uint32 pb)
{
	D(bug(" fs_dir_create(%08lx), vRefNum %d, name %.31s, dirID %d\n", pb, ReadMacInt16(pb + ioVRefNum), Mac2HostAddr(ReadMacInt32(pb + ioNamePtr) + 1), ReadMacInt32(pb + ioDirID)));

	// Find FSItem for given directory
	FSItem *fs_item;
	int16 result = get_item_and_path(pb, ReadMacInt32(pb + ioDirID), fs_item, false, true);
	if (result != noErr)
		return result;
	if (fs_item->mount_root_path != NULL)
		return dupFNErr;
	char leaf[MAX_PATH_LENGTH];
	int parent_fd = extfs_open_strict_parent_anchored(fs_item, leaf, sizeof(leaf));
	// Captured here: the read-only test below may change errno.
	const int parent_errno = (parent_fd < 0) ? (errno ? errno : ENOENT) : 0;
	if (extfs_item_is_read_only(fs_item->parent ? fs_item->parent : fs_item)) {
		if (parent_fd < 0) {
			if (parent_errno == ENOENT || parent_errno == ENOTDIR)
				retire_fsitem(fs_item);
			return wPrErr;
		}
		retire_missing_create_leaf(fs_item, parent_fd, leaf);
		close(parent_fd);
		return wPrErr;
	}
	if (parent_fd < 0) {
		if (parent_errno == ENOENT || parent_errno == ENOTDIR)
			retire_fsitem(fs_item);
		errno = parent_errno;
		return errno2oserr();
	}
	struct stat exist_st;
	const bool exists = (fstatat(parent_fd, leaf, &exist_st, AT_SYMLINK_NOFOLLOW) == 0);

	// Does the directory (or a symlink with that name) already exist?
	if (exists) {
		close(parent_fd);
		return dupFNErr;
	}

	// Create directory anchored under verified parent directory FD
	if (mkdirat(parent_fd, leaf, 0777) < 0) {
		const int err = errno;
		if (err != EEXIST)
			retire_missing_create_leaf(fs_item, parent_fd, leaf);
		close(parent_fd);
		errno = err;
		return errno2oserr();
	} else {
		close(parent_fd);
		extfs_dir_invalidate(fs_item->parent);
		WriteMacInt32(pb + ioDirID, fs_item->id);
		return noErr;
	}
}

// Unlike the compatibility ExtFS accessor, deletion admission must establish
// backing even when the historical XLATE opt-out is set. Failure is no authority
// to unlink. The non-SheepShaver path retains its existing flat-access contract.
static bool extfs_delete_record_ok(uint32 addr, uint32 length)
{
	if (!addr || (uint64)addr + length > UINT64_C(0x100000000)) return false;
#ifdef SHEEPSHAVER
	int reason = -1, arch = -1;
	uint32 pa = 0;
	return vm_guest_buffer_host_access_ex(addr, length, VMGB_ACCESS_READ, &reason, &pa, &arch) &&
		(reason == VMGB_SERVED_HOST_REGION || reason == VMGB_SERVED_TRANSLATED);
#else
	return extfs_fields_ok(EXTFS_SITE(FCB), addr, length, VMGB_ACCESS_READ);
#endif
}

static bool extfs_delete_volume_current(uint32 vcb, uint64 epoch)
{
	return epoch != UINT64_MAX && epoch == extfs_delete_mount.epoch &&
		vcb && vcb == extfs_delete_mount.vcb && extfs_delete_mount.vref < 0 &&
		drive_number && drive_number == extfs_delete_mount.drive &&
		extfs_delete_record_ok(vcb, vcbVRefNum + 2) &&
		(int16)ReadMacInt16(vcb + vcbFSID) == MY_FSID &&
		(int16)ReadMacInt16(vcb + vcbVRefNum) == extfs_delete_mount.vref &&
		(int16)ReadMacInt16(vcb + vcbDrvNum) == extfs_delete_mount.drive;
}

// Rebuild the delete identity after a session restore (#170), where no mount
// ran in this process. Called only from fs_delete(), on the CPU thread inside a
// File Manager call, so the guest's own volume queue is live and consistent.
//
// The dispatched VCB is adopted ONLY IF ALL of these hold:
//  - host state: ExtFS is ready and mounted, fs_data is set and drive_number is
//    a valid drive (the loader takes both from the saved record unvalidated);
//  - the UTLocateFCB stub at fs_data + fsLocateFCB is byte-identical to the one
//    this build installs. Restore accepts sessions from other builds; with an
//    empty identity the lookup never ran, so adoption is what first lets host
//    code execute guest bytes at that address and must not do so on trust;
//  - the guest's VCB queue (VCBQHdr.qHead, low memory 0x358) contains it;
//  - it is the single queued VCB carrying our file system ID;
//  - its drive is the restored drive_number and its volume reference negative.
// Anything else leaves the identity empty, so deletes stay refused.
//
// This proves the File Manager currently has exactly one ExtFS volume queued
// and dispatched it to us. It does NOT prove that VCB is the one the saved
// machine mounted (the saved record has no VCB address to compare), and it
// does NOT weaken the open-file lookup, the completion marker or the epoch
// checks, which run unchanged afterwards. Adoption opens a new epoch, so reset,
// unmount, remount and a further restore invalidate it like a mounted identity.
//
// Bounds: at most 128 queue entries per walk (the disk.cpp walkers' bound). An
// unreadable head or entry, a cycle, or no nil link within the bound REFUSES;
// skipping or truncating could hide a second ExtFS VCB. A failed proof is
// retried by each later delete, without limit, because every attempt must pass
// this same complete proof (a retry grants nothing a first attempt could not)
// and a one-shot would silently bring #170 back until remount. Only the failure
// log is limited: attempts 1, 2, 4, 8, ... so a retry loop cannot flood.
static bool extfs_delete_adopt_restored(uint32 vcb)
{
	// Never over a published identity: restore, guest Restart, fresh mount.
	if (!extfs_delete_mount.restore_pending || extfs_delete_mount.vcb) return false;
	const uint32 attempt = extfs_delete_mount.restore_pending;
	const uint32 vcb_qhead = 0x0358;
	const int max_queue_entries = 128;
	const uint32 installed_data = fs_data;
	const char *reason = NULL;
	int entries = 0, ours = 0;
	bool queued = false;
	int16 vref = 0, drive = 0;
	if (!vcb || !ready || !g_extfs_volume_mounted || !installed_data ||
	    (uint64)installed_data + SIZEOF_fsdat > UINT64_C(0x100000000) ||
	    drive_number < 1 || drive_number > 32767)
		reason = "host-state";
	else if (!extfs_delete_record_ok(installed_data + fsLocateFCB, SIZEOF_fsLocateFCB))
		reason = "stub-unreadable";
	// Bound: compared only here. Later deletes run the stub unverified, exactly
	// as they do for a mount-published identity.
	for (unsigned i = 0; !reason && i < SIZEOF_fsLocateFCB / 2; ++i)
		if (ReadMacInt16(installed_data + fsLocateFCB + 2 * i) != extfs_locate_fcb_stub_words[i])
			reason = "stub-mismatch";
	uint32 entry = 0;
	if (reason) {
	} else if (ns_m18_natmem_emu_base) {
		// Same read as disk.cpp's ns_m18_read_68k_lowmem32(): below 0x3000 the
		// 68k File Manager's low memory is the NATMEM_EMU view, which the
		// emulator maps itself. With coherent low memory (the only configured
		// mode) it is the same bytes as the translated guest address; using the
		// walkers' accessor keeps this correct if the views ever differ again.
		const uint8 *lm = (const uint8 *)(uintptr)(ns_m18_natmem_emu_base + vcb_qhead);
		entry = ((uint32)lm[0] << 24) | ((uint32)lm[1] << 16) | ((uint32)lm[2] << 8) | lm[3];
	} else if (extfs_delete_record_ok(vcb_qhead, 4)) {
		entry = ReadMacInt32(vcb_qhead);
	} else {
		reason = "queue-head-unreadable";
	}
	for (; !reason && entry; entry = ReadMacInt32(entry + qLink)) {
		if (++entries > max_queue_entries) { reason = "queue-bound"; break; }
		if (!extfs_delete_record_ok(entry, vcbVRefNum + 2)) { reason = "vcb-unreadable"; break; }
		if ((int16)ReadMacInt16(entry + vcbFSID) != MY_FSID) continue;
		++ours;
		if (entry != vcb) continue;
		queued = true;
		vref = (int16)ReadMacInt16(entry + vcbVRefNum);
		drive = (int16)ReadMacInt16(entry + vcbDrvNum);
	}
	if (reason) {}
	else if (!queued) reason = "vcb-not-queued";
	else if (ours != 1) reason = "fsid-not-unique";
	else if (drive != drive_number) reason = "drive-mismatch";
	else if (vref >= 0) reason = "vref-not-negative";
	if (reason) {
		if ((attempt & (attempt - 1)) == 0)
			fprintf(stderr, "[EXTFS] delete identity not rebuilt after restore reason=%s"
			        " queue=%d extfs=%d attempt=%u\n", reason, entries, ours, attempt);
		if (extfs_delete_mount.restore_pending != UINT32_MAX) ++extfs_delete_mount.restore_pending;
		return false;
	}
	extfs_delete_mount_clear();	// new epoch; also ends the pending state
	extfs_delete_mount.vcb = vcb;
	extfs_delete_mount.vref = vref;
	extfs_delete_mount.drive = drive;
	fprintf(stderr, "[EXTFS] delete identity adopted after restore vcb=%08x vref=%d"
	        " drive=%d queue=%d attempt=%u\n", vcb, vref, drive, entries, attempt);
	return true;
}

static int16 extfs_delete_check_open(uint32 vcb, uint32 cnid, uint64 epoch)
{
	const uint32 installed_data = fs_data;
	if (!cnid || !installed_data || (uint64)installed_data + SIZEOF_fsdat > UINT64_C(0x100000000) ||
	    !extfs_delete_volume_current(vcb, epoch) ||
	    !extfs_delete_record_ok(installed_data + fsLocateFCB, SIZEOF_fsLocateFCB))
		return paramErr;
	M68kRegisters r = {};
	r.a[0] = vcb;
	r.d[0] = cnid; // nonzero fileNum means namePtr (a1 == NULL) is ignored
	Execute68k(installed_data + fsLocateFCB, &r);
	// No guest reads or use of old FSItems before the lifetime/completion check.
	if (epoch != extfs_delete_mount.epoch || installed_data != fs_data ||
	    r.d[2] != 0x55464c43 || !extfs_delete_volume_current(vcb, epoch))
		return paramErr;
	const int16 result = (int16)r.d[0];
	const int16 ref = (int16)r.d[1];
	save_trace_field("delete-fcb-lookup", result, result == noErr ? ref : 0, cnid);
	// Apple's FSM 1.2 selector-2 implementation returns fnfErr (-43) for no
	// matching VCB/fileNum; its manual prints a contradictory -38. Never accept
	// -38, nil outputs, or any other error as permission to unlink. Real 9.2.2
	// open/closed qualification is still required for this source candidate.
	if (result == fnfErr) return ref == 0 && r.a[0] == 0 ? noErr : paramErr;
	if (result != noErr) return result;
	const uint32 fcb = r.a[0];
	if (ref <= 0 || !extfs_delete_record_ok(fcb, fcbVPtr + 4) ||
	    ReadMacInt32(fcb + fcbFlNm) != cnid || ReadMacInt32(fcb + fcbVPtr) != vcb)
		return paramErr;
	// UTLocateFCB returns the first matching file+volume, regardless of fork.
	// A data fork, resource fork, or pseudo resource fork is sufficient to block.
	if (save_trace_current)
		save_trace_field("delete-fcb-match", ref, cnid,
			(ReadMacInt8(fcb + fcbFlags) & fcbResourceMask) != 0, 1);
	return fBsyErr;
}

// PBHDelete requires closed forks and returns fBsyErr for an open file (Apple
// Inside Macintosh: Files, File Manager p. 2-189). POSIX unlink permits open
// handles: doing it here could leave guest writes targeting an unnamed file.
// Primary reference and lookup qualification: docs/dev/EXTFS-DELETE-OPEN-GUARD.md.
// Delete file/directory
static int16 fs_delete(uint32 pb, uint32 dirID, uint32 vcb)
{
	D(bug(" fs_delete(%08lx), vRefNum %d, name %.31s, dirID %d\n", pb, ReadMacInt16(pb + ioVRefNum), Mac2HostAddr(ReadMacInt32(pb + ioNamePtr) + 1), dirID));
	FSItem *fs_item;
	int16 result = get_item_and_path(pb, dirID, fs_item, false, false);
	if (result != noErr) return result;

	// Guest execution can reenter ExtFS, clobber full_path, or reset/free FSItems.
	// Keep only copied identity across it, then re-resolve CNID and anchored parent.
	const uint32 cnid = fs_item->id;
	if (cnid <= 2 || fs_item->mount_root_path != NULL)	// ROOT_ID, ROOT_PARENT_ID, and live mount roots cannot be deleted
		return fBsyErr;
	if (extfs_item_is_read_only(fs_item))
		return wPrErr;
	char before_leaf[MAX_PATH_LENGTH];
	int parent_fd = extfs_open_strict_parent_anchored(fs_item, before_leaf, sizeof(before_leaf));
	if (parent_fd < 0)
		return errno2oserr();
	struct stat before;
	if (fstatat(parent_fd, before_leaf, &before, AT_SYMLINK_NOFOLLOW) < 0) {
		const int err = errno;
		close(parent_fd);
		errno = err;
		return errno2oserr();
	}
	close(parent_fd);

	// Before the epoch capture, so every check below sees the adopted lifetime.
	if (extfs_delete_mount.restore_pending) extfs_delete_adopt_restored(vcb);
	const uint64 epoch = extfs_delete_mount.epoch;
	const uint32 old_parent_id = fs_item->parent_id;
	const std::string saved_leaf(before_leaf);
	result = extfs_delete_check_open(vcb, cnid, epoch);
	if (result != noErr) return result;
	FSItem *current = find_fsitem_by_id(cnid);
	if (!current || !extfs_delete_volume_current(vcb, epoch)) return paramErr;
	if (current->parent_id != old_parent_id || !current->name || saved_leaf != current->name)
		return fBsyErr;
	char after_leaf[MAX_PATH_LENGTH];
	parent_fd = extfs_open_strict_parent_anchored(current, after_leaf, sizeof(after_leaf));
	if (parent_fd < 0)
		return errno2oserr();
	struct stat after;
	if (fstatat(parent_fd, after_leaf, &after, AT_SYMLINK_NOFOLLOW) < 0) {
		const int err = errno;
		close(parent_fd);
		errno = err;
		return errno2oserr();
	}
	if (before.st_dev != after.st_dev || before.st_ino != after.st_ino ||
	    (before.st_mode & S_IFMT) != (after.st_mode & S_IFMT)) {
		close(parent_fd);
		return fBsyErr;
	}

	// This also removes helper forks/metadata, so it must follow the busy check.
	const bool removed = extfs_remove_at(parent_fd, after_leaf);
	const int rm_errno = errno;
	close(parent_fd);
	save_trace_field("host-remove", removed, removed ? 0 : rm_errno);
	if (!removed) {
		errno = rm_errno;
		return errno2oserr();
	}
	retire_fsitem(current);
	return noErr;
}

// Rename file/directory in place (preserving CNID and all child parent links)
// Tier 3 technique from Alexei Svitkine (asvitkine), cebix/macemu#297, GPL-2.0-or-later.
static int16 fs_rename(uint32 pb, uint32 dirID)
{
	D(bug(" fs_rename(%08lx), vRefNum %d, name %.31s, dirID %d, new name %.31s\n", pb, ReadMacInt16(pb + ioVRefNum), Mac2HostAddr(ReadMacInt32(pb + ioNamePtr) + 1), dirID, Mac2HostAddr(ReadMacInt32(pb + ioMisc) + 1)));

	// Find path of given file/dir (must exist)
	FSItem *fs_item;
	int16 result = get_item_and_path(pb, dirID, fs_item, false, false);
	if (result != noErr)
		return result;
	if (fs_item->id <= ROOT_ID || fs_item->parent == NULL || fs_item->mount_root_path != NULL || extfs_item_is_read_only(fs_item))
		return wPrErr;

	// Anchor existing item under verified parent dir (using fstatat AT_SYMLINK_NOFOLLOW
	// so symlinks carry their own st_dev/st_ino rather than their target's).
	char old_leaf[MAX_PATH_LENGTH];
	int old_parent_fd = extfs_open_strict_parent_anchored(fs_item, old_leaf, sizeof(old_leaf));
	if (old_parent_fd < 0)
		return errno2oserr();
	struct stat src_st;
	if (fstatat(old_parent_fd, old_leaf, &src_st, AT_SYMLINK_NOFOLLOW) < 0) {
		const int err = errno;
		close(old_parent_fd);
		if (err == ENOENT || err == ENOTDIR)
			retire_fsitem(fs_item);
		errno = err;
		return errno2oserr();
	}

	// Read new leaf name from ioMisc via page-safe access (#1958/#2871)
	const uint32 new_name_ptr = ReadMacInt32(pb + ioMisc);
	if (!new_name_ptr || !extfs_fields_ok(EXTFS_SITE(NAME_IN), new_name_ptr, 1, VMGB_ACCESS_READ)) {
		close(old_parent_fd);
		return bdNamErr;
	}
	const uint8 raw_len = ReadMacInt8(new_name_ptr);
	if (raw_len == 0) {
		close(old_parent_fd);
		return bdNamErr;
	}
	uint8 raw_bytes[256];
	if (!extfs_read_bytes(EXTFS_SITE(NAME_IN), new_name_ptr + 1, raw_bytes, raw_len)) {
		close(old_parent_fd);
		return bdNamErr;
	}
	if (memchr(raw_bytes, '\0', raw_len) != NULL) {
		close(old_parent_fd);
		return bdNamErr;
	}

	// Extract requested guest leaf component (after any ':' path delimiters) BEFORE path resolution
	size_t end = raw_len;
	while (end > 0 && raw_bytes[end - 1] == ':')
		--end;
	size_t start = end;
	while (start > 0 && raw_bytes[start - 1] != ':')
		--start;
	const size_t leaf_len = end - start;
	if (leaf_len == 0 || leaf_len > 31 ||
	    !extfs_raw_mac_component_ok((const char *)(raw_bytes + start), leaf_len)) {
		close(old_parent_fd);
		return bdNamErr;
	}

	// Save source identity before get_item_and_path() enters Execute68k():
	// reentrant guest calls can retire/free or move fs_item.
	const uint32 src_id = fs_item->id;
	const uint32 src_parent_id = fs_item->parent_id;
	fs_item = NULL;

	// Find destination FSItem for new name
	if (!extfs_copy_pb_to_scratch(pb)) {	// #1958: was Mac2Mac_memcpy(fs_data + fsPB, pb, SIZEOF_IOParam)
		close(old_parent_fd);
		return paramErr;
	}
	WriteMacInt32(fs_data + fsPB + ioNamePtr, new_name_ptr);
	FSItem *dst_item = NULL;
	result = get_item_and_path(fs_data + fsPB, dirID, dst_item, false, true);
	if (result != noErr) {
		close(old_parent_fd);
		return result;
	}

	fs_item = find_fsitem_by_id(src_id);
	if (!fs_item || fs_item->id <= ROOT_ID || fs_item->parent == NULL ||
	    fs_item->parent_id != src_parent_id || fs_item->mount_root_path != NULL ||
	    extfs_item_is_read_only(fs_item) || !fs_item->name ||
	    strcmp(old_leaf, fs_item->name) != 0) {
		if (dst_item && dst_item != fs_item && dst_item->mount_root_path == NULL) {
			char tmp_leaf[MAX_PATH_LENGTH];
			int tmp_pfd = extfs_open_strict_parent_anchored(dst_item, tmp_leaf, sizeof(tmp_leaf));
			if (tmp_pfd >= 0) {
				struct stat tmp_st;
				const bool present = fstatat(tmp_pfd, tmp_leaf, &tmp_st, AT_SYMLINK_NOFOLLOW) == 0;
				const int st_err = present ? 0 : errno;
				close(tmp_pfd);
				if (!present && st_err == ENOENT)
					retire_fsitem(dst_item);
			}
		}
		close(old_parent_fd);
		if (!fs_item)
			return fnfErr;
		return extfs_item_is_read_only(fs_item) ? wPrErr : fBsyErr;
	}

	char req_leaf[32];
	strn2cstr(req_leaf, (const char *)(raw_bytes + start), (int)leaf_len);
	const char *host_cand = macroman_to_host_encoding(req_leaf);
	const bool valid_name = host_cand && extfs_host_component_ok(host_cand) && host_cand[0] != '.';
	const std::string new_host_str = valid_name ? host_cand : "";

	// Lookup may return a live folder with cached descendants. Only ENOENT
	// from the anchored leaf proves absence, even for an invalid new name.
	if (dst_item != fs_item) {
		if (dst_item->mount_root_path != NULL) {
			close(old_parent_fd);
			return valid_name ? dupFNErr : bdNamErr;
		}
		char dst_leaf[MAX_PATH_LENGTH];
		int dst_pfd = extfs_open_strict_parent_anchored(dst_item, dst_leaf, sizeof(dst_leaf));
		if (dst_pfd < 0) {
			close(old_parent_fd);
			return ioErr;
		}
		struct stat dst_st;
		const bool dst_present = fstatat(dst_pfd, dst_leaf, &dst_st, AT_SYMLINK_NOFOLLOW) == 0;
		const int dst_errno = dst_present ? 0 : errno;
		close(dst_pfd);
		if (!dst_present && dst_errno != ENOENT) {
			close(old_parent_fd);
			return ioErr;
		}
		// Case-only aliases on case-insensitive APFS refer to the source.
		const bool same_entry = dst_present &&
			dst_st.st_dev == src_st.st_dev && dst_st.st_ino == src_st.st_ino;
		if (!valid_name || dst_item->parent != fs_item->parent) {
			if (!dst_present)
				retire_fsitem(dst_item);
			close(old_parent_fd);
			return !valid_name ? bdNamErr : (dst_present ? dupFNErr : badMovErr);
		}
		if (dst_present && !same_entry) {
			close(old_parent_fd);
			return dupFNErr;
		}
		// Do not leave a transient destination FSItem in the catalog
		retire_fsitem(dst_item);
	}

	if (!valid_name) {
		close(old_parent_fd);
		return bdNamErr;
	}

	// Guard the final target entry under fs_item->parent using fstatat identity.
	struct stat target_st;
	const int target_result = fstatat(old_parent_fd, new_host_str.c_str(), &target_st, AT_SYMLINK_NOFOLLOW);
	if (target_result < 0 && errno != ENOENT) {
		close(old_parent_fd);
		return ioErr;
	}
	if (target_result == 0 &&
	    (target_st.st_dev != src_st.st_dev || target_st.st_ino != src_st.st_ino)) {
		close(old_parent_fd);
		return dupFNErr;
	}

	D(bug("  renaming %s -> %s\n", old_leaf, new_host_str.c_str()));
	bool renamed = true;
	int rename_errno = 0;
	if (strcmp(old_leaf, new_host_str.c_str()) != 0) {
		renamed = extfs_rename_at(old_parent_fd, old_leaf, old_parent_fd, new_host_str.c_str());
		rename_errno = errno;
		save_trace_field("host-rename", renamed, renamed ? 0 : rename_errno);
	}
	close(old_parent_fd);
	if (!renamed) {
		errno = rename_errno;
		return errno2oserr();
	}

	// Update fs_item in place so its CNID and every child's parent pointer stay intact
	extfs_index_detach_parent(fs_item);
	delete[] fs_item->name;
	fs_item->name = new char[new_host_str.size() + 1];
	memcpy(fs_item->name, new_host_str.c_str(), new_host_str.size() + 1);
	char raw_mac[MAX_PATH_LENGTH];
	const char *mr = host_encoding_to_macroman(fs_item->name);
	strncpy(raw_mac, mr ? mr : fs_item->name, sizeof(raw_mac) - 1);
	raw_mac[sizeof(raw_mac) - 1] = 0;
	extfs_unique_guest_name(fs_item->name, raw_mac, fs_item->parent, fs_item->guest_name);
	extfs_index_attach_parent(fs_item);
	extfs_dir_invalidate(fs_item->parent);
	return noErr;
}

// Move file/directory (CMovePBRec) in place (preserving CNID and child parent links)
// Tier 3 technique from Alexei Svitkine (asvitkine), cebix/macemu#297, GPL-2.0-or-later.
static int16 fs_cat_move(uint32 pb)
{
	D(bug(" fs_cat_move(%08lx), vRefNum %d, name %.31s, dirID %d, new name %.31s, new dirID %d\n", pb, ReadMacInt16(pb + ioVRefNum), Mac2HostAddr(ReadMacInt32(pb + ioNamePtr) + 1), ReadMacInt32(pb + ioDirID), Mac2HostAddr(ReadMacInt32(pb + ioNewName) + 1), ReadMacInt32(pb + ioNewDirID)));

	// Find path of given file/dir (must exist)
	FSItem *fs_item;
	int16 result = get_item_and_path(pb, ReadMacInt32(pb + ioDirID), fs_item, false, false);
	if (result != noErr)
		return result;
	if (fs_item->id <= ROOT_ID || fs_item->parent == NULL || fs_item->mount_root_path != NULL)
		return badMovErr;
	if (!extfs_host_component_ok(fs_item->name) || !extfs_guest_component_ok(fs_item->guest_name))
		return bdNamErr;

	// Save source identity before get_item_and_path() enters Execute68k():
	// reentrant guest calls can retire/free or reparent fs_item.
	const uint32 src_id = fs_item->id;
	const uint32 src_parent_id = fs_item->parent_id;
	fs_item = NULL;

	// Find new directory (must exist and be a directory)
	if (!extfs_copy_pb_to_scratch(pb))	// #1958: was Mac2Mac_memcpy(fs_data + fsPB, pb, SIZEOF_IOParam)
		return paramErr;
	WriteMacInt32(fs_data + fsPB + ioNamePtr, ReadMacInt32(pb + ioNewName));
	FSItem *new_dir_item;
	result = get_item_and_path(fs_data + fsPB, ReadMacInt32(pb + ioNewDirID), new_dir_item, false, false);
	if (result != noErr)
		return result == fnfErr ? dirNFErr : result;

	fs_item = find_fsitem_by_id(src_id);
	if (!fs_item)
		return fnfErr;
	if (fs_item->id <= ROOT_ID || fs_item->parent == NULL || fs_item->mount_root_path != NULL)
		return badMovErr;
	if (fs_item->parent_id != src_parent_id)
		return fBsyErr;
	if (!extfs_host_component_ok(fs_item->name) || !extfs_guest_component_ok(fs_item->guest_name))
		return bdNamErr;

	if (new_dir_item->id < ROOT_ID || (new_dir_item->id == ROOT_ID && g_virtual_root_mode))
		return badMovErr;
	if (extfs_item_mount_root(fs_item) != extfs_item_mount_root(new_dir_item))
		return badMovErr;
	if (extfs_item_is_read_only(fs_item) || extfs_item_is_read_only(new_dir_item))
		return wPrErr;

	// Reject moving a directory into itself or any descendant, or same directory
	for (FSItem *anc = new_dir_item; anc != NULL; anc = anc->parent) {
		if (anc == fs_item)
			return badMovErr;
	}
	if (new_dir_item == fs_item->parent)
		return dupFNErr;

	// Reject colliding with a mounted secondary root at ROOT_ID
	if (new_dir_item->id == ROOT_ID && find_fsitem_guest(fs_item->guest_name, new_dir_item, false) != NULL)
		return dupFNErr;

	char old_leaf[MAX_PATH_LENGTH];
	int old_parent_fd = extfs_open_strict_parent_anchored(fs_item, old_leaf, sizeof(old_leaf));
	if (old_parent_fd < 0)
		return errno2oserr();
	int new_dir_fd = extfs_open_dir_anchored(new_dir_item);
	if (new_dir_fd < 0) {
		const int err = errno;
		close(old_parent_fd);
		errno = err;
		return badMovErr;
	}
	struct stat dst_st;
	if (fstat(new_dir_fd, &dst_st) < 0 || !S_ISDIR(dst_st.st_mode)) {
		close(new_dir_fd);
		close(old_parent_fd);
		return badMovErr;
	}
	struct stat existing_st;
	if (fstatat(new_dir_fd, fs_item->name, &existing_st, AT_SYMLINK_NOFOLLOW) == 0) {
		close(new_dir_fd);
		close(old_parent_fd);
		return dupFNErr;
	}

	// Move item
	D(bug("  moving %s -> new dir %u\n", old_leaf, (unsigned)new_dir_item->id));
	const bool renamed = extfs_rename_at(old_parent_fd, old_leaf, new_dir_fd, fs_item->name);
	const int rename_errno = errno;
	close(new_dir_fd);
	close(old_parent_fd);
	save_trace_field("host-rename", renamed, renamed ? 0 : rename_errno);
	if (!renamed) {
		errno = rename_errno;
		return errno2oserr();
	}

	// Re-parent fs_item in place so its CNID and cached children stay valid
	FSItem *old_parent = fs_item->parent;
	extfs_index_detach_parent(fs_item);
	extfs_dir_invalidate(old_parent);
	fs_item->parent = new_dir_item;
	fs_item->parent_id = new_dir_item->id;
	char raw_mac[MAX_PATH_LENGTH];
	const char *mr = host_encoding_to_macroman(fs_item->name);
	strncpy(raw_mac, mr ? mr : fs_item->name, sizeof(raw_mac) - 1);
	raw_mac[sizeof(raw_mac) - 1] = 0;
	extfs_unique_guest_name(fs_item->name, raw_mac, new_dir_item, fs_item->guest_name);
	extfs_index_attach_parent(fs_item);
	extfs_dir_invalidate(new_dir_item);
	return noErr;
}

// Open working directory (WDParam)
static int16 fs_open_wd(uint32 pb)
{
	D(bug(" fs_open_wd(%08lx), vRefNum %d, name %.31s, dirID %d\n", pb, ReadMacInt16(pb + ioVRefNum), Mac2HostAddr(ReadMacInt32(pb + ioNamePtr) + 1), ReadMacInt32(pb + ioWDDirID)));
	M68kRegisters r = {};

	// Allocate WDCB
	D(bug("  allocating WDCB\n"));
	r.a[0] = pb;
	Execute68k(fs_data + fsAllocateWDCB, &r);
	D(bug("  UTAllocateWDCB returned %d, refNum is %d\n", r.d[0], ReadMacInt16(pb + ioVRefNum)));
	return (int16)r.d[0];
}

// Close working directory (WDParam)
static int16 fs_close_wd(uint32 pb)
{
	D(bug(" fs_close_wd(%08lx), vRefNum %d\n", pb, ReadMacInt16(pb + ioVRefNum)));
	M68kRegisters r = {};

	// Release WDCB
	D(bug("  releasing WDCB\n"));
	r.d[0] = ReadMacInt16(pb + ioVRefNum);
	Execute68k(fs_data + fsReleaseWDCB, &r);
	D(bug("  UTReleaseWDCB returned %d\n", r.d[0]));
	return (int16)r.d[0];
}

// Query information about working directory (WDParam)
static int16 fs_get_wd_info(uint32 pb, uint32 vcb)
{
	D(bug(" fs_get_wd_info(%08lx), vRefNum %d, idx %d, procID %d\n", pb, ReadMacInt16(pb + ioVRefNum), ReadMacInt16(pb + ioWDIndex), ReadMacInt32(pb + ioWDProcID)));
	M68kRegisters r = {};

	/* #1958: `vcb` (the FSM's pointer to our VCB) is read below whatever the
	 * index says. */
	if (!extfs_fields_ok(EXTFS_SITE(VCB), vcb + vcbVRefNum, 2, VMGB_ACCESS_READ))
		return paramErr;

	// Querying volume?
	if (ReadMacInt16(pb + ioWDIndex) == 0 && ReadMacInt16(pb + ioVRefNum) == ReadMacInt16(vcb + vcbVRefNum)) {
		if (ReadMacInt32(pb + ioNamePtr)) {
			/* #1958/#2871: copy 28-byte VCB name into caller's ioNamePtr via
			 * page-safe byte I/O before writing any reply field. */
			if (!extfs_copy_guest_bytes(EXTFS_SITE(NAME_OUT), ReadMacInt32(pb + ioNamePtr),
			        EXTFS_SITE(VCB), vcb + vcbVN, 28))
				return paramErr;
		}
		WriteMacInt32(pb + ioWDProcID, 0);
		WriteMacInt16(pb + ioWDVRefNum, ReadMacInt16(vcb + vcbVRefNum));
		WriteMacInt32(pb + ioWDDirID, ROOT_ID);
		return noErr;
	}

	// Resolve WDCB
	D(bug("  resolving WDCB\n"));
	r.d[0] = ReadMacInt32(pb + ioWDProcID);
	r.d[1] = ReadMacInt16(pb + ioWDIndex);
	r.d[2] = ReadMacInt16(pb + ioVRefNum);
	r.a[0] = fs_data + fsReturn;
	Execute68k(fs_data + fsResolveWDCB, &r);
	uint32 wdcb = ReadMacInt32(fs_data + fsReturn);
	D(bug("  UTResolveWDCB() returned %d, dirID %d\n", r.d[0], ReadMacInt32(wdcb + wdDirID)));
	if (r.d[0] & 0xffff)
		return (int16)r.d[0];

	/* #1958/#2871: the WDCB came back from guest code, and its wdVCBPtr is a
	 * second pointer read out of guest memory.  Validate the WDCB, VCB word, and
	 * (if requested) the 28-byte name copy before writing any reply field. */
	if (!extfs_fields_ok(EXTFS_SITE(WDCB), wdcb, SIZEOF_WDCBRec, VMGB_ACCESS_READ))
		return paramErr;
	const uint32 wd_vcb = ReadMacInt32(wdcb + wdVCBPtr);
	if (!extfs_fields_ok(EXTFS_SITE(VCB), wd_vcb + vcbVRefNum, 2, VMGB_ACCESS_READ))
		return paramErr;
	const uint32 wd_name_dst = ReadMacInt32(pb + ioNamePtr);
	if (wd_name_dst) {
		if (!extfs_fields_ok(EXTFS_SITE(VCB), wd_vcb + vcbVN, 28, VMGB_ACCESS_READ) ||
		    !extfs_fields_ok(EXTFS_SITE(NAME_OUT), wd_name_dst, 28, VMGB_ACCESS_WRITE))
			return paramErr;
	}

	// Return information
	WriteMacInt32(pb + ioWDProcID, ReadMacInt32(wdcb + wdProcID));
	WriteMacInt16(pb + ioWDVRefNum, ReadMacInt16(wd_vcb + vcbVRefNum));
	if (wd_name_dst) {
		for (uint32 i = 0; i < 28; ++i)
			WriteMacInt8(wd_name_dst + i, ReadMacInt8(wd_vcb + vcbVN + i));
	}
	WriteMacInt32(pb + ioWDDirID, ReadMacInt32(wdcb + wdDirID));
	return noErr;
}

/*
 *  #1958: how many bytes of the param block the handler for `trapWord` touches
 *  through a flat accessor -- the LAST BYTE any of its own reads or writes
 *  reaches, callees included (get_current_dir/get_item_and_path: ioNamePtr and
 *  ioVRefNum; get_finfo/set_finfo: 16 bytes at each Finder-info pointer they are
 *  handed; fs_rename/fs_cat_move: the SIZEOF_IOParam block copy).  NOT the size of
 *  the Mac OS record: a bound larger than what we touch could refuse a record
 *  whose unused tail sits on an unresolvable page.  0 = the handler touches no
 *  field itself (it only hands `pb` to guest code, or ignores it).
 *
 *  hfs matters only where the handler's own code branches on it.
 *
 *  ⚠ tools/test_hle_guest_span.py re-derives this table from the handlers'
 *  source and fails if an entry is smaller OR larger than what the code
 *  touches; a new field access in a handler must move its entry here.
 */
static uint32 extfs_hfs_pb_extent(uint16 trapWord, bool hfs)
{
	switch (trapWord) {
		case kFSMOpen:
		case kFSMOpenRF:      return hfs ? ioDirID + 4 : ioPermssn + 1;
		case kFSMOpenDF:      return ioDirID + 4;
		case kFSMClose:       return ioRefNum + 2;
		case kFSMRead:
		case kFSMWrite:       return ioPosOffset + 4;
		case kFSMGetVolInfo:  return hfs ? ioVFndrInfo + 32 : ioVFrBlk + 2;
		case kFSMCreate:
		case kFSMDelete:      return hfs ? ioDirID + 4 : ioVRefNum + 2;
		case kFSMRename:      return hfs ? ioDirID + 4 : SIZEOF_IOParam;
		case kFSMGetFileInfo: return ioFlMdDat + 4;	// FileParam/HFileParam end; not 80..107
		case kFSMSetFileInfo: return ioFlMdDat + 4;
		case kFSMMountVol:    return ioVRefNum + 2;
		case kFSMAllocate:    return ioActCount + 4;
		case kFSMGetEOF:
		case kFSMSetEOF:      return ioMisc + 4;
		case kFSMGetVol:      return ioVRefNum + 2;	// non-HFS reads ioNamePtr, writes ioVRefNum
		case kFSMSetVol:      return hfs ? ioWDDirID + 4 : ioVRefNum + 2;
		case kFSMGetFPos:
		case kFSMSetFPos:     return ioPosOffset + 4;
		case kFSMCloseWD:     return ioVRefNum + 2;
		case kFSMCatMove:     return ioDirID + 4;
		case kFSMDirCreate:   return ioDirID + 4;
		case kFSMGetWDInfo:   return ioWDDirID + 4;
		case kFSMGetFCBInfo:  return ioFCBParID + 4;
		case kFSMGetCatInfo:  return ioFlClpSiz + 4;
		case kFSMSetCatInfo:  return ioFlXFndrInfo + 16;
		case kFSMSetVolInfo:  return 0;
		case kFSMXGetVolInfo: return ioVFreeBytes + 8;
		case kFSMMakeFSSpec:  return ioDirID + 4;
		case kFSMGetVolParms: return ioActCount + 4;
		case kFSMVolumeMount: return ioVRefNum + 2;
		default:              return 0;
	}
}

// Only these admitted fields are sampled; no observer borrows a larger PB
// layout from a different selector. In particular Close has no name pointer.
static int save_trace_name(uint32 pointer)
{
    if (!pointer || !save_trace_fields_ok(EXTFS_SITE(NAME_IN), pointer, 1, VMGB_ACCESS_READ)) return 0;
    const uint8 length = ReadMacInt8(pointer);
    if ((uint64)pointer + 1 + length > UINT32_MAX ||
        !save_trace_fields_ok(EXTFS_SITE(NAME_IN), pointer + 1, length, VMGB_ACCESS_READ)) return 0;
    unsigned char name[255];
    for (unsigned i = 0; i < length; ++i) name[i] = ReadMacInt8(pointer + 1 + i);
    return save_trace.classify(name, length);
}
ExtFSSaveTraceCall ExtFSSaveTraceBegin(uint32 vcb, uint16 selector, uint32 pb, int16 fsid)
{
    ExtFSSaveTraceCall call = {0, save_trace_current, pb, selector};
    if (!save_trace_enabled()) return call;
    ns_extfs_save_trace::ErrnoGuard saved;
    const uint16 trap = selector & 0xf0ff;
    const bool hfs = (selector & kHFSMask) != 0;
    int category = 3;
    switch (trap) {
        case kFSMGetVol: case kFSMSetVol: case kFSMOpenWD: case kFSMCloseWD:
        case kFSMGetWDInfo: category = 1; break;
        case kFSMCreate: case kFSMOpen: case kFSMOpenRF: case kFSMWrite:
        case kFSMClose: case kFSMDelete: case kFSMRename: case kFSMCatMove:
        case kFSMDirCreate: case kFSMSetEOF: category = 2; break;
    }
    call.id = save_trace.begin(category, selector, call.previous);
    save_trace_current = call.id;
    if (!call.id) return call;
    save_trace_field("dispatch", vcb, fsid);
    // Unclassified selectors have a separate distinct-selector budget and only
    // boundary receipts. Do not decode their PB or inherit a parent helper ID.
    if (category == 3) { save_trace_current = 0; return call; }
    if (!save_trace_admission_available()) {
        save_trace_field("admission-unavailable", 1);
        save_trace_current = 0;
        return call;
    }
    // OpenWD is guest-only in the ordinary handler, hence its production extent
    // is zero. This observer's new reads require their own explicit admission.
    const uint32 extent = trap == kFSMOpenWD ? ioWDDirID + 4 : extfs_hfs_pb_extent(trap, hfs);
    if (extent && ((uint64)pb + extent > UINT64_C(0x100000000) ||
        !save_trace_fields_ok(EXTFS_SITE(HFS_PB), pb, extent, VMGB_ACCESS_READ))) {
        save_trace_field("pb-unreadable", 1); return call;
    }
    switch (trap) {
        case kFSMCreate: case kFSMOpen: case kFSMOpenRF: case kFSMDelete:
        case kFSMRename: case kFSMCatMove: case kFSMDirCreate:
        case kFSMOpenWD: case kFSMSetVol:
            save_trace_field("name-vref", save_trace_name(ReadMacInt32(pb + ioNamePtr)),
                (int16)ReadMacInt16(pb + ioVRefNum));
            // HFS variants carry directory IDs. WD selectors use ioWDDirID.
            if (trap == kFSMOpenWD || (trap == kFSMSetVol && hfs))
                save_trace_field("input-directory", ReadMacInt32(pb + ioWDDirID));
            else if (hfs || trap == kFSMCatMove || trap == kFSMDirCreate)
                save_trace_field("input-directory", ReadMacInt32(pb + ioDirID));
            if (trap == kFSMRename || trap == kFSMCatMove)
                save_trace_field("new-name", save_trace_name(ReadMacInt32(pb + (trap == kFSMRename ? ioMisc : ioNewName))));
            break;
        case kFSMWrite: case kFSMClose: case kFSMSetEOF:
            save_trace_field("input-refnum", (int16)ReadMacInt16(pb + ioRefNum)); break;
        case kFSMGetWDInfo: case kFSMCloseWD:
            save_trace_field("input-vref", (int16)ReadMacInt16(pb + ioVRefNum)); break;
    }
    return call;
}
void ExtFSSaveTraceEnd(ExtFSSaveTraceCall call, int16 result, bool written)
{
    if (call.id) {
        ns_extfs_save_trace::ErrnoGuard saved;
        const uint16 trap = call.selector & 0xf0ff;
        // Re-prove outputs after nested guest execution; never trust the entry
        // admission to still hold after a trap or reset changed guest mappings.
        const bool hfs = (call.selector & kHFSMask) != 0;
        uint32 field = 0, length = 0;
        if (trap == kFSMOpen || trap == kFSMOpenRF) { field = ioRefNum; length = 2; }
        if (trap == kFSMWrite) { field = ioActCount; length = 4; }
        if (trap == kFSMOpenWD || (trap == kFSMGetVol && !hfs)) { field = ioVRefNum; length = 2; }
        if (length && result != noErr && trap != kFSMWrite)
            save_trace.field(call.id, "output-unavailable", result);
        else if (length && save_trace.may_sample(call.id) && (uint64)call.pb + field + length <= UINT64_C(0x100000000) &&
            save_trace_fields_ok(EXTFS_SITE(HFS_PB), call.pb + field, length, VMGB_ACCESS_READ))
        {
            if (trap == kFSMWrite) save_trace.field(call.id, "output-actual", ReadMacInt32(call.pb + field));
            else save_trace.field(call.id, field == ioRefNum ? "output-refnum" : "output-vref",
                (int16)ReadMacInt16(call.pb + field));
        }
        else if (length) save_trace.field(call.id, "output-unreadable", 1);
        // Apple File Manager: PBHGetVol pp2-152 returns all three; PBOpenWD
        // pp2-202 only returns ioVRefNum. Plain GetVol does not return WD fields.
        const bool hgetvol = trap == kFSMGetVol && hfs;
        const bool wdinfo = trap == kFSMGetWDInfo;
        if (hgetvol || wdinfo) {
            if (result == noErr && save_trace.may_sample(call.id) &&
                (uint64)call.pb + ioWDDirID + 4 <= UINT64_C(0x100000000) &&
                save_trace_fields_ok(EXTFS_SITE(HFS_PB), call.pb, ioWDDirID + 4, VMGB_ACCESS_READ)) {
                if (hgetvol) save_trace.field(call.id, "output-hgetvol", (int16)ReadMacInt16(call.pb + ioVRefNum),
                    (int16)ReadMacInt16(call.pb + ioWDVRefNum), ReadMacInt32(call.pb + ioWDDirID));
                else save_trace.field(call.id, "output-wdinfo", (int16)ReadMacInt16(call.pb + ioWDVRefNum),
                    ReadMacInt32(call.pb + ioWDDirID));
            } else save_trace.field(call.id, "output-unavailable", result);
        }
        save_trace.end(call.id, result, written);
    }
    save_trace_current = call.previous;
}

// Main dispatch routine
int16 ExtFSHFS(uint32 vcb, uint16 selectCode, uint32 paramBlock, uint32 globalsPtr, int16 fsid)
{
	std::lock_guard<std::recursive_mutex> extfs_lock(g_extfs_mutex);
	uint16 trapWord = selectCode & 0xf0ff;
	bool hfs = (selectCode & kHFSMask) != 0;

	/* #1958: the param block is the one pointer every handler below reads, and
	 * it came off the 68k stack.  Prove each page of the bytes this trap's
	 * handler touches resolves, else fail the call with paramErr before any of
	 * them is read or written.  The handlers keep their flat per-field accessors;
	 * this only admits them (hle_guest_span.h, page-wise mode).  It does not
	 * cover the param block across the Execute68k calls several handlers make. */
	if (!extfs_fields_ok(EXTFS_SITE(HFS_PB), paramBlock, extfs_hfs_pb_extent(trapWord, hfs), VMGB_ACCESS_READWRITE))
		return paramErr;

	switch (trapWord) {
		case kFSMOpen:
			return fs_open(paramBlock, hfs ? ReadMacInt32(paramBlock + ioDirID) : 0, vcb, false);

		case kFSMOpenDF: {
			// Mac OS 9's FSM strips kHFSMask from selectCode on kFSMOpenDF, so also check ioTrap.
			// Tier 3 port of Alexei Svitkine (asvitkine), kanjitalk755/macemu#330 (9107beb254) / cebix/macemu#298.
			const bool has_dir_id = ((selectCode | ReadMacInt16(paramBlock + ioTrap)) & kHFSMask) != 0;
			const uint32 dir_id = has_dir_id ? ReadMacInt32(paramBlock + ioDirID) : 0;
			return fs_open(paramBlock, dir_id, vcb, false);
		}

		case kFSMClose:
			return fs_close(paramBlock);

		case kFSMRead:
			return fs_read(paramBlock);

		case kFSMWrite:
			return fs_write(paramBlock);

		case kFSMGetVolInfo:
			return fs_get_vol_info(paramBlock, hfs, vcb);

		case kFSMCreate:
			return fs_create(paramBlock, hfs ? ReadMacInt32(paramBlock + ioDirID) : 0);

		case kFSMDelete:
			return fs_delete(paramBlock, hfs ? ReadMacInt32(paramBlock + ioDirID) : 0, vcb);

		case kFSMOpenRF:
			return fs_open(paramBlock, hfs ? ReadMacInt32(paramBlock + ioDirID) : 0, vcb, true);

		case kFSMRename:
			return fs_rename(paramBlock, hfs ? ReadMacInt32(paramBlock + ioDirID) : 0);

		case kFSMGetFileInfo:
			return fs_get_file_info(paramBlock, hfs ? ReadMacInt32(paramBlock + ioDirID) : 0);

		case kFSMSetFileInfo:
			return fs_set_file_info(paramBlock, hfs ? ReadMacInt32(paramBlock + ioDirID) : 0);

		case kFSMUnmountVol:
			return fs_unmount_vol(vcb);

		case kFSMMountVol:
			return fs_mount_vol(paramBlock);

		case kFSMAllocate: {
			D(bug(" allocate\n"));
			const uint32 req_count = ReadMacInt32(paramBlock + ioReqCount);
			uint32 fcb = find_fcb(ReadMacInt16(paramBlock + ioRefNum));
			if (fcb != 0) {
				if (FSItem *item = find_fsitem_by_id(ReadMacInt32(fcb + fcbFlNm))) {
					if (extfs_item_is_read_only(item)) {
						WriteMacInt32(paramBlock + ioActCount, 0);
						return wrPermErr;
					}
				}
			}
			WriteMacInt32(paramBlock + ioActCount, req_count);
			return noErr;
		}

		case kFSMGetEOF:
			return fs_get_eof(paramBlock);

		case kFSMSetEOF:
			return fs_set_eof(paramBlock);

		case kFSMGetVol:
			return fs_get_vol(paramBlock, hfs);

		case kFSMSetVol:
			return fs_set_vol(paramBlock, hfs, vcb);

		case kFSMEject:
			D(bug(" eject\n"));
			return noErr;

		case kFSMGetFPos:
			return fs_get_fpos(paramBlock);

		case kFSMOffline:
			D(bug(" offline\n"));
			return noErr;

		case kFSMSetFilLock:
			return noErr;	//!!

		case kFSMRstFilLock:
			return noErr;	//!!

		case kFSMSetFPos:
			return fs_set_fpos(paramBlock);

		case kFSMOpenWD:
			return fs_open_wd(paramBlock);

		case kFSMCloseWD:
			return fs_close_wd(paramBlock);

		case kFSMCatMove:
			return fs_cat_move(paramBlock);

		case kFSMDirCreate:
			return fs_dir_create(paramBlock);

		case kFSMGetWDInfo:
			return fs_get_wd_info(paramBlock, vcb);

		case kFSMGetFCBInfo:
			return fs_get_fcb_info(paramBlock, vcb);

		case kFSMGetCatInfo:
			return fs_get_cat_info(paramBlock);

		case kFSMSetCatInfo:
			return fs_set_cat_info(paramBlock);

		case kFSMSetVolInfo:
			return fs_set_vol_info(paramBlock);

		case kFSMXGetVolInfo:
			return fs_x_get_vol_info(paramBlock, vcb);

		case kFSMMakeFSSpec:
			// _HFSDispatch 0x001B (PBMakeFSSpecSync) always passes HParmBlkPtr without kHFSMask
			return fs_make_fsspec(paramBlock, ReadMacInt32(paramBlock + ioDirID), vcb);

		case kFSMGetVolParms:
			return fs_get_vol_parms(paramBlock);

		case kFSMVolumeMount:
			return fs_volume_mount(paramBlock);

		case kFSMFlushVol:
		case kFSMFlushFile:
			D(bug(" flush_vol/flush_file\n"));
			return noErr;

		default:
			D(bug("ExtFSHFS(%08lx, %04x, %08lx, %08lx, %d)\n", vcb, selectCode, paramBlock, globalsPtr, fsid));
			return paramErr;
	}
}
