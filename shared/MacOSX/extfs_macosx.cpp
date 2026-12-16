/*
 *  extfs_macosx.cpp - MacOS file system for access native file system access, MacOS X specific stuff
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

#include <sys/types.h>
#include <sys/stat.h>
#include <sys/attr.h>
#include <sys/xattr.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>

#include "sysdeps.h"
#include "prefs.h"
#include "extfs.h"
#include "extfs_defs.h"

// XXX: don't clobber with native definitions
#define noErr	native_noErr
#define Point	native_Point
#define Rect	native_Rect
#define ProcPtr	native_ProcPtr
# include <CoreFoundation/CFString.h>
#undef ProcPtr
#undef Rect
#undef Point
#undef noErr

#define DEBUG 0
#include "debug.h"


// Default Finder flags
const uint16 DEFAULT_FINDER_FLAGS = kHasBeenInited;


/*
 *  Extended attributes (Tiger+)
 *
 *  Tier 3 port of Alexei Svitkine (asvitkine), asvitkine/macemu 01c0f9ba3e,
 *  `asvitkine/macemu#16` (GPL-2.0-or-later): use <sys/xattr.h> directly and
 *  detect unsupported filesystems per call (ENOTSUP/EOPNOTSUPP) instead of
 *  writing a startup probe xattr in extfs_init(). Local #89 adaptations
 *  (extfs_set_dates, finfo_read_guest/finfo_write_guest, int64_t get_rfork_size,
 *  target-first extfs_remove/extfs_rename) are preserved.
 */

#define XATTR_FINFO  "org.BasiliskII.FinderInfo"
#define XATTR_FXINFO "org.BasiliskII.ExtendedFinderInfo"

static bool get_xattr(const char *path, const char *name, void *value, uint32 size)
{
	ssize_t n = getxattr(path, name, value, size, 0, XATTR_NOFOLLOW);
	if (n == (ssize_t)size)
		return true;
	// Avoid leaving a stale errno if the attribute existed with a mismatched size.
	if (n >= 0)
		errno = ERANGE;
	return false;
}

static bool set_xattr(const char *path, const char *name, const void *value, uint32 size)
{
	return setxattr(path, name, value, size, 0, XATTR_NOFOLLOW) == 0;
}

static bool get_xattr_fd(int fd, const char *name, void *value, uint32 size)
{
	ssize_t n = fgetxattr(fd, name, value, size, 0, 0);
	if (n == (ssize_t)size)
		return true;
	if (n >= 0)
		errno = ERANGE;
	return false;
}

static bool set_xattr_fd(int fd, const char *name, const void *value, uint32 size)
{
	return fsetxattr(fd, name, value, size, 0, 0) == 0;
}


/*
 *  Initialization
 */

void extfs_init(void)
{
}


/*
 *  Deinitialization
 */

void extfs_exit(void)
{
}


/*
 *  Add component to path name
 */

static bool extfs_macosx_component_ok(const char *comp, bool allow_dot = false)
{
	if (!comp || comp[0] == '\0')
		return false;
	if (strchr(comp, '/') != NULL)
		return false;
	if (strcmp(comp, "..") == 0)
		return false;
	if (!allow_dot && strcmp(comp, ".") == 0)
		return false;
	return true;
}

static bool append_path_component_checked(char *path, size_t cap, const char *component)
{
	if (!path || !component || cap == 0) {
		errno = EINVAL;
		return false;
	}
	const size_t cur_len = strnlen(path, cap);
	if (cur_len >= cap) {
		errno = ENAMETOOLONG;
		return false;
	}
	const size_t comp_len = strlen(component);
	const bool need_slash = (cur_len > 0 && path[cur_len - 1] != '/');
	const size_t add_len = (need_slash ? 1u : 0u) + comp_len;
	if (add_len >= cap - cur_len) {
		errno = ENAMETOOLONG;
		return false;
	}
	if (need_slash)
		path[cur_len] = '/';
	memcpy(path + cur_len + (need_slash ? 1u : 0u), component, comp_len + 1);
	return true;
}

void add_path_component(char *path, const char *component)
{
	// Clear path on overflow/error so void callers never open a truncated or parent path.
	if (!append_path_component_checked(path, MAX_PATH_LENGTH, component)) {
		const int saved = errno;
		if (path)
			path[0] = 0;
		errno = saved;
	}
}


/*
 *  Finder info manipulation helpers
 */

typedef uint8 FinderInfo[SIZEOF_FInfo];

struct FinderInfoAttrBuf {
	uint32 length;
	FinderInfo finderInfo;
	FinderInfo extendedFinderInfo;
};

// Do not merge extendedFinderInfo bytes 8..9 (APFS extended_flags) with native
// metadata: Classic Mac OS and APFS assign conflicting meanings to those bytes.
// Tier 3 port of Alexei Svitkine (asvitkine), asvitkine/macemu 01c0f9ba3e,
// `asvitkine/macemu#16` (GPL-2.0-or-later).
static const FinderInfo kNativeFInfoMask  = {0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x00,0x00,0x00};
static const FinderInfo kNativeFXInfoMask = {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00};
static const FinderInfo kNativeDInfoMask  = {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xff,0x00,0x00,0x00,0x00,0x00,0x00};
static const FinderInfo kNativeDXInfoMask = {0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00}; /* XXX: keep frScroll? */

static void finfo_merge(FinderInfo dst, const FinderInfo emu, const FinderInfo nat, const FinderInfo mask)
{
	for (int i = 0; i < SIZEOF_FInfo; i++)
		dst[i] = (emu[i] & ~mask[i]) | (nat[i] & mask[i]);
}

static void finfo_split(FinderInfo dst, const FinderInfo emu, const FinderInfo mask)
{
	for (int i = 0; i < SIZEOF_FInfo; i++)
		dst[i] = emu[i] & mask[i];
}


// The frontend retains its contiguous-span admission rule. These backend
// helpers also serve internal scratch callers and must not wrap a fixed record
// into low guest memory before the scalar accessors can validate its bytes.
static void finfo_require_extent(uint32 addr)
{
	if (addr > uint32(-1) - (SIZEOF_FInfo - 1)) {
		fprintf(stderr, "ExtFS Finder-info record wraps guest address space\n");
		abort();
	}
}

// Finder-info fields may cross independently mapped guest pages. Work on local
// records for host metadata calls, then use bounded byte access rather than retaining an
// unsized guest pointer or requiring contiguous physical backing. Existing scalar
// resolution remains authoritative for internal scratch callers without a front guard.
static void finfo_read_guest(uint32 addr, FinderInfo record)
{
	for (unsigned i = 0; i < SIZEOF_FInfo; ++i)
		record[i] = ReadMacInt8(addr + i);
}

static void finfo_write_guest(uint32 addr, const FinderInfo record)
{
	for (unsigned i = 0; i < SIZEOF_FInfo; ++i)
		WriteMacInt8(addr + i, record[i]);
}

static void finfo_put32(FinderInfo record, unsigned offset, uint32 value)
{
	for (unsigned i = 0; i < 4; ++i)
		record[offset + i] = uint8(value >> (24 - 8 * i));
}

static void init_default_finfo(bool is_dir, FinderInfo dst)
{
	memset(dst, 0, SIZEOF_FInfo);
	// Default file flags/location belong only to FInfo (files), not DInfo (folders).
	if (!is_dir) {
		dst[fdFlags] = uint8(DEFAULT_FINDER_FLAGS >> 8);
		dst[fdFlags + 1] = uint8(DEFAULT_FINDER_FLAGS);
		finfo_put32(dst, fdLocation, uint32(-1));
	}
}


/*
 *  Finder info are kept in helper files (on anything below Tiger)
 *
 *  Finder info:
 *    /path/.finf/file
 *
 *  The .finf files store a FInfo/DInfo, followed by a FXInfo/DXInfo
 *  (16+16 bytes)
 */

static bool make_finf_path(const char *src, char *dest, size_t dest_cap, bool only_dir = false)
{
	if (!src || !dest || dest_cap == 0) {
		errno = EINVAL;
		return false;
	}
	dest[0] = 0;

	// Get pointer to last component of path
	const char *last_part = strrchr(src, '/');
	if (last_part)
		last_part++;
	else
		last_part = src;

	const size_t dir_len = (size_t)(last_part - src);
	if (dir_len > (size_t)INT_MAX) {
		errno = ENAMETOOLONG;
		return false;
	}
	const int n = snprintf(dest, dest_cap, "%.*s.finf/%s", (int)dir_len, src, only_dir ? "" : last_part);
	if (n < 0 || (size_t)n >= dest_cap) {
		dest[0] = 0;
		errno = ENAMETOOLONG;
		return false;
	}
	return true;
}

static int create_finf_dir(const char *path)
{
	char finf_dir[MAX_PATH_LENGTH];
	if (!make_finf_path(path, finf_dir, sizeof(finf_dir), true))
		return -1;
	size_t len = strlen(finf_dir);
	if (len > 0 && finf_dir[len - 1] == '/')	// Remove trailing "/"
		finf_dir[len - 1] = 0;
	return mkdir(finf_dir, 0777);
}

static int open_finf(const char *path, int flag)
{
	char finf_path[MAX_PATH_LENGTH];
	if (!make_finf_path(path, finf_path, sizeof(finf_path)))
		return -1;

	const int accmode = flag & O_ACCMODE;
	int open_flags = flag | O_NOFOLLOW | O_CLOEXEC;
	if (accmode == O_RDWR || accmode == O_WRONLY)
		open_flags |= O_CREAT;
	int fd = open(finf_path, open_flags, 0666);
	if (fd < 0) {
		if (errno == ENOENT && (open_flags & O_CREAT)) {
			// One path component was missing, probably the finf
			// directory. Try to create it and re-open the file.
			int ret = create_finf_dir(path);
			if (ret < 0 && errno != EEXIST)
				return ret;
			fd = open(finf_path, open_flags, 0666);
		}
	}
	return fd;
}

static int open_finf_at(int parent_fd, const char *leaf, int flag)
{
	if (parent_fd < 0 || !extfs_macosx_component_ok(leaf, false)) {
		errno = EINVAL;
		return -1;
	}
	const int accmode = flag & O_ACCMODE;
	const bool want_create = (accmode == O_RDWR || accmode == O_WRONLY);
	int open_flags = flag | O_NOFOLLOW | O_CLOEXEC;
	if (want_create)
		open_flags |= O_CREAT;

	struct stat hst;
	if (fstatat(parent_fd, ".finf", &hst, AT_SYMLINK_NOFOLLOW) == 0 && !S_ISDIR(hst.st_mode)) {
		errno = S_ISLNK(hst.st_mode) ? ELOOP : ENOTDIR;
		return -1;
	}
	int hdir_fd = openat(parent_fd, ".finf", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (hdir_fd < 0) {
		if (errno == ENOENT && want_create) {
			if (mkdirat(parent_fd, ".finf", 0777) < 0 && errno != EEXIST)
				return -1;
			hdir_fd = openat(parent_fd, ".finf", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			if (hdir_fd < 0)
				return -1;
		} else {
			return -1;
		}
	}
	int fd = openat(hdir_fd, leaf, open_flags, 0666);
	const int saved = errno;
	close(hdir_fd);
	errno = saved;
	return fd;
}


/*
 *  Resource forks are kept into their native location
 *
 *  Resource fork:
 *    /path/file/..namedfork/rsrc
 */

static bool make_rsrc_path(const char *src, char *dest, size_t dest_cap)
{
	if (!src || !dest || dest_cap == 0) {
		errno = EINVAL;
		return false;
	}
	const int n = snprintf(dest, dest_cap, "%s/..namedfork/rsrc", src);
	if (n < 0 || (size_t)n >= dest_cap) {
		dest[0] = 0;
		errno = ENAMETOOLONG;
		return false;
	}
	return true;
}

static int open_rsrc(const char *path, int flag)
{
	struct stat st;
	if (lstat(path, &st) < 0)
		return -1;
	if (S_ISLNK(st.st_mode)) {
		errno = ELOOP;
		return -1;
	}
	if (S_ISDIR(st.st_mode)) {
		errno = EISDIR;
		return -1;
	}

	char rsrc_path[MAX_PATH_LENGTH];
	if (!make_rsrc_path(path, rsrc_path, sizeof(rsrc_path)))
		return -1;

	int fd = open(rsrc_path, flag | O_NOFOLLOW | O_CLOEXEC);
	// APFS creates a missing resource fork only on an O_CREAT open. open(2)
	// reads its third (mode) argument whenever O_CREAT is set, so leaving it
	// out passed stack garbage; 0666 lets the umask decide, as for any new
	// file. Test the access mode through O_ACCMODE so a caller that adds
	// another flag (O_APPEND, O_NONBLOCK, ...) still gets the APFS retry.
	// Tier 3 port of asvitkine's fix to BasiliskII/src/MacOSX/extfs_macosx.cpp,
	// cebix/macemu 32b0e8757a (GPL-2.0-or-later); local adaptation: const
	// accmode and this comment.
	const int accmode = flag & O_ACCMODE;
	if (fd < 0 && errno != ELOOP && (accmode == O_WRONLY || accmode == O_RDWR))
		fd = open(rsrc_path, flag | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0666);
	return fd;
}

static int open_rsrc_at(int parent_fd, const char *leaf, int flag)
{
	if (parent_fd < 0 || !extfs_macosx_component_ok(leaf, false)) {
		errno = EINVAL;
		return -1;
	}
	// Pin the leaf non-atomically-free against symlink replacement across
	// intermediate components before opening `<leaf>/..namedfork/rsrc`.
	int data_fd = openat(parent_fd, leaf, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (data_fd < 0)
		return -1;
	struct stat st_before;
	if (fstat(data_fd, &st_before) < 0) {
		close(data_fd);
		return -1;
	}
	if (S_ISDIR(st_before.st_mode)) {
		close(data_fd);
		errno = EISDIR;
		return -1;
	}
	char rsrc_rel[MAX_PATH_LENGTH];
	const int n = snprintf(rsrc_rel, sizeof(rsrc_rel), "%s/..namedfork/rsrc", leaf);
	if (n < 0 || (size_t)n >= sizeof(rsrc_rel)) {
		close(data_fd);
		errno = ENAMETOOLONG;
		return -1;
	}
	int fd = openat(parent_fd, rsrc_rel, flag | O_NOFOLLOW | O_CLOEXEC);
	const int accmode = flag & O_ACCMODE;
	if (fd < 0 && errno != ELOOP && (accmode == O_WRONLY || accmode == O_RDWR))
		fd = openat(parent_fd, rsrc_rel, flag | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0666);
	struct stat st_after;
	if (fstatat(parent_fd, leaf, &st_after, AT_SYMLINK_NOFOLLOW) < 0 ||
	    st_after.st_dev != st_before.st_dev || st_after.st_ino != st_before.st_ino) {
		if (fd >= 0)
			close(fd);
		close(data_fd);
		errno = ELOOP;
		return -1;
	}
	close(data_fd);
	return fd;
}


/*
 *  Get/set finder info for file/directory specified by full path
 */

struct ext2type {
	const char *ext;
	uint32 type;
	uint32 creator;
};

static const ext2type e2t_translation[] = {
	{".Z", FOURCC('Z','I','V','M'), FOURCC('L','Z','I','V')},
	{".gz", FOURCC('G','z','i','p'), FOURCC('G','z','i','p')},
	{".hqx", FOURCC('T','E','X','T'), FOURCC('S','I','T','x')},
	{".bin", FOURCC('T','E','X','T'), FOURCC('S','I','T','x')},
	{".pdf", FOURCC('P','D','F',' '), FOURCC('C','A','R','O')},
	{".ps", FOURCC('T','E','X','T'), FOURCC('t','t','x','t')},
	{".sit", FOURCC('S','I','T','!'), FOURCC('S','I','T','x')},
	{".tar", FOURCC('T','A','R','F'), FOURCC('T','A','R',' ')},
	{".uu", FOURCC('T','E','X','T'), FOURCC('S','I','T','x')},
	{".uue", FOURCC('T','E','X','T'), FOURCC('S','I','T','x')},
	{".zip", FOURCC('Z','I','P',' '), FOURCC('Z','I','P',' ')},
	{".8svx", FOURCC('8','S','V','X'), FOURCC('S','N','D','M')},
	{".aifc", FOURCC('A','I','F','C'), FOURCC('T','V','O','D')},
	{".aiff", FOURCC('A','I','F','F'), FOURCC('T','V','O','D')},
	{".au", FOURCC('U','L','A','W'), FOURCC('T','V','O','D')},
	{".mid", FOURCC('M','I','D','I'), FOURCC('T','V','O','D')},
	{".midi", FOURCC('M','I','D','I'), FOURCC('T','V','O','D')},
	{".mp2", FOURCC('M','P','G',' '), FOURCC('T','V','O','D')},
	// 'MPEG', not 'MPG ': per the upstream change, QuickTime and Audion claim
	// 'MPEG' in their BNDL, so an .mp3 typed 'MPG ' opened in neither. Tier 3
	// port of Mihai Parparita's one-line change to BasiliskII/src/Unix/
	// extfs_unix.cpp, mihaip/macemu 8a0941a1c7 (GPL-2.0-or-later; also
	// kanjitalk755/macemu a4e5c43093), applied to both type tables here.
	{".mp3", FOURCC('M','P','E','G'), FOURCC('T','V','O','D')},
	{".wav", FOURCC('W','A','V','E'), FOURCC('T','V','O','D')},
	{".bmp", FOURCC('B','M','P','f'), FOURCC('o','g','l','e')},
	{".gif", FOURCC('G','I','F','f'), FOURCC('o','g','l','e')},
	{".lbm", FOURCC('I','L','B','M'), FOURCC('G','K','O','N')},
	{".ilbm", FOURCC('I','L','B','M'), FOURCC('G','K','O','N')},
	{".jpg", FOURCC('J','P','E','G'), FOURCC('o','g','l','e')},
	{".jpeg", FOURCC('J','P','E','G'), FOURCC('o','g','l','e')},
	{".pict", FOURCC('P','I','C','T'), FOURCC('o','g','l','e')},
	{".png", FOURCC('P','N','G','f'), FOURCC('o','g','l','e')},
	{".sgi", FOURCC('.','S','G','I'), FOURCC('o','g','l','e')},
	{".tga", FOURCC('T','P','I','C'), FOURCC('o','g','l','e')},
	{".tif", FOURCC('T','I','F','F'), FOURCC('o','g','l','e')},
	{".tiff", FOURCC('T','I','F','F'), FOURCC('o','g','l','e')},
	{".htm", FOURCC('T','E','X','T'), FOURCC('M','O','S','S')},
	{".html", FOURCC('T','E','X','T'), FOURCC('M','O','S','S')},
	{".txt", FOURCC('T','E','X','T'), FOURCC('t','t','x','t')},
	{".rtf", FOURCC('T','E','X','T'), FOURCC('M','S','W','D')},
	{".c", FOURCC('T','E','X','T'), FOURCC('R','*','c','h')},
	{".C", FOURCC('T','E','X','T'), FOURCC('R','*','c','h')},
	{".cc", FOURCC('T','E','X','T'), FOURCC('R','*','c','h')},
	{".cpp", FOURCC('T','E','X','T'), FOURCC('R','*','c','h')},
	{".cxx", FOURCC('T','E','X','T'), FOURCC('R','*','c','h')},
	{".h", FOURCC('T','E','X','T'), FOURCC('R','*','c','h')},
	{".hh", FOURCC('T','E','X','T'), FOURCC('R','*','c','h')},
	{".hpp", FOURCC('T','E','X','T'), FOURCC('R','*','c','h')},
	{".hxx", FOURCC('T','E','X','T'), FOURCC('R','*','c','h')},
	{".s", FOURCC('T','E','X','T'), FOURCC('R','*','c','h')},
	{".S", FOURCC('T','E','X','T'), FOURCC('R','*','c','h')},
	{".i", FOURCC('T','E','X','T'), FOURCC('R','*','c','h')},
	{".mpg", FOURCC('M','P','E','G'), FOURCC('T','V','O','D')},
	{".mpeg", FOURCC('M','P','E','G'), FOURCC('T','V','O','D')},
	{".mov", FOURCC('M','o','o','V'), FOURCC('T','V','O','D')},
	{".fli", FOURCC('F','L','I',' '), FOURCC('T','V','O','D')},
	{".avi", FOURCC('V','f','W',' '), FOURCC('T','V','O','D')},
	{".qxd", FOURCC('X','D','O','C'), FOURCC('X','P','R','3')},
	{".hfv", FOURCC('D','D','i','m'), FOURCC('d','d','s','k')},
	{".dsk", FOURCC('D','D','i','m'), FOURCC('d','d','s','k')},
	{".img", FOURCC('r','o','h','d'), FOURCC('d','d','s','k')},
	{NULL, 0, 0}	// End marker
};

static void apply_extension_type_creator(const char *name, FinderInfo result)
{
	const size_t name_len = strlen(name);
	for (int i = 0; e2t_translation[i].ext; i++) {
		const size_t ext_len = strlen(e2t_translation[i].ext);
		if (name_len < ext_len)
			continue;
		if (!strcasecmp(name + name_len - ext_len, e2t_translation[i].ext)) {
			finfo_put32(result, fdType, e2t_translation[i].type);
			finfo_put32(result, fdCreator, e2t_translation[i].creator);
			break;
		}
	}
}

// Get emulated Finder info from metadata (Tiger+)
static bool get_finfo_from_xattr(const char *path, uint8 *finfo, uint8 *fxinfo)
{
	if (!get_xattr(path, XATTR_FINFO, finfo, SIZEOF_FInfo))
		return false;
	// Survive a missing ExtendedFinderInfo xattr when basic FinderInfo exists
	// (Tier 3 port of Alexei Svitkine's kanjitalk755/macemu#330 9107beb254,
	// cebix/macemu#298, GPL-2.0-or-later).
	if (fxinfo && !get_xattr(path, XATTR_FXINFO, fxinfo, SIZEOF_FXInfo))
		memset(fxinfo, 0, SIZEOF_FXInfo);
	return true;
}

static bool get_finfo_from_xattr_fd(int fd, uint8 *finfo, uint8 *fxinfo)
{
	if (!get_xattr_fd(fd, XATTR_FINFO, finfo, SIZEOF_FInfo))
		return false;
	if (fxinfo && !get_xattr_fd(fd, XATTR_FXINFO, fxinfo, SIZEOF_FXInfo))
		memset(fxinfo, 0, SIZEOF_FXInfo);
	return true;
}

// Get emulated Finder info from helper file
static bool get_finfo_from_helper_fd(int fd, uint8 *finfo, uint8 *fxinfo)
{
	if (fd < 0)
		return false;

	ssize_t actual = read(fd, finfo, SIZEOF_FInfo);
	if (fxinfo)
		actual += read(fd, fxinfo, SIZEOF_FXInfo);
	close(fd);
	return actual == (SIZEOF_FInfo + (fxinfo ? SIZEOF_FXInfo : 0));
}

static bool get_finfo_from_helper(const char *path, uint8 *finfo, uint8 *fxinfo)
{
	return get_finfo_from_helper_fd(open_finf(path, O_RDONLY), finfo, fxinfo);
}

// Get native Finder info
static bool get_finfo_from_native(const char *path, uint8 *finfo, uint8 *fxinfo)
{
	struct attrlist attrList;
	memset(&attrList, 0, sizeof(attrList));
	attrList.bitmapcount = ATTR_BIT_MAP_COUNT;
	attrList.commonattr  = ATTR_CMN_FNDRINFO;

	FinderInfoAttrBuf attrBuf;
	if (getattrlist(path, &attrList, &attrBuf, sizeof(attrBuf), FSOPT_NOFOLLOW) < 0)
		return false;

	memcpy(finfo, attrBuf.finderInfo, SIZEOF_FInfo);
	if (fxinfo)
		memcpy(fxinfo, attrBuf.extendedFinderInfo, SIZEOF_FXInfo);
	return true;
}

static bool get_finfo_from_native_at(int parent_fd, const char *leaf, uint8 *finfo, uint8 *fxinfo)
{
	struct attrlist attrList;
	memset(&attrList, 0, sizeof(attrList));
	attrList.bitmapcount = ATTR_BIT_MAP_COUNT;
	attrList.commonattr  = ATTR_CMN_FNDRINFO;

	FinderInfoAttrBuf attrBuf;
	const int r = (strcmp(leaf, ".") == 0)
		? fgetattrlist(parent_fd, &attrList, &attrBuf, sizeof(attrBuf), 0)
		: getattrlistat(parent_fd, leaf, &attrList, &attrBuf, sizeof(attrBuf), FSOPT_NOFOLLOW);
	if (r < 0)
		return false;

	memcpy(finfo, attrBuf.finderInfo, SIZEOF_FInfo);
	if (fxinfo)
		memcpy(fxinfo, attrBuf.extendedFinderInfo, SIZEOF_FXInfo);
	return true;
}

static bool do_get_finfo(const char *path, bool has_fxinfo, bool is_dir,
						 FinderInfo emu_finfo, FinderInfo emu_fxinfo,
						 FinderInfo nat_finfo, FinderInfo nat_fxinfo)
{
	init_default_finfo(is_dir, emu_finfo);
	if (has_fxinfo)
		memset(emu_fxinfo, 0, SIZEOF_FXInfo);

	struct stat st;
	if (lstat(path, &st) < 0 || S_ISLNK(st.st_mode))
		return false;

	if (!get_finfo_from_xattr(path, emu_finfo, has_fxinfo ? emu_fxinfo : NULL) &&
	    (errno == ENOTSUP || errno == EOPNOTSUPP)) {
		get_finfo_from_helper(path, emu_finfo, has_fxinfo ? emu_fxinfo : NULL);
	}

	if (!get_finfo_from_native(path, nat_finfo, has_fxinfo ? nat_fxinfo : NULL))
		return false;
	return true;
}

static bool do_get_finfo_at(int parent_fd, const char *leaf, bool has_fxinfo, bool is_dir,
                            FinderInfo emu_finfo, FinderInfo emu_fxinfo,
                            FinderInfo nat_finfo, FinderInfo nat_fxinfo)
{
	init_default_finfo(is_dir, emu_finfo);
	if (has_fxinfo)
		memset(emu_fxinfo, 0, SIZEOF_FXInfo);

	const bool is_dot = (strcmp(leaf, ".") == 0);
	if (!is_dot) {
		struct stat st;
		if (fstatat(parent_fd, leaf, &st, AT_SYMLINK_NOFOLLOW) < 0 || S_ISLNK(st.st_mode))
			return false;
	}

	int fd = is_dot ? dup(parent_fd) : openat(parent_fd, leaf, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd >= 0) {
		if (!get_finfo_from_xattr_fd(fd, emu_finfo, has_fxinfo ? emu_fxinfo : NULL) &&
		    (errno == ENOTSUP || errno == EOPNOTSUPP) && !is_dot) {
			get_finfo_from_helper_fd(open_finf_at(parent_fd, leaf, O_RDONLY),
			                         emu_finfo, has_fxinfo ? emu_fxinfo : NULL);
		}
		close(fd);
	}

	if (!get_finfo_from_native_at(parent_fd, leaf, nat_finfo, has_fxinfo ? nat_fxinfo : NULL))
		return false;
	return true;
}

void get_finfo(const char *path, uint32 finfo, uint32 fxinfo, bool is_dir)
{
	finfo_require_extent(finfo);
	if (fxinfo) finfo_require_extent(fxinfo);
	// Build the entire output on the host. A getter must not read its guest
	// destination merely to inspect type/creator it has just authored.
	FinderInfo result = {}, extended = {};
	init_default_finfo(is_dir, result);

	FinderInfo emu_finfo, emu_fxinfo;
	FinderInfo nat_finfo, nat_fxinfo;
	bool translate_extension = !is_dir;
	if (do_get_finfo(path, fxinfo != 0, is_dir, emu_finfo, emu_fxinfo, nat_finfo, nat_fxinfo)) {
		finfo_merge(result, emu_finfo, nat_finfo, is_dir ? kNativeDInfoMask : kNativeFInfoMask);
		if (fxinfo)
			finfo_merge(extended, emu_fxinfo, nat_fxinfo, is_dir ? kNativeDXInfoMask : kNativeFXInfoMask);
		const bool has_type = result[fdType] || result[fdType + 1] || result[fdType + 2] || result[fdType + 3];
		const bool has_creator = result[fdCreator] || result[fdCreator + 1] || result[fdCreator + 2] || result[fdCreator + 3];
		translate_extension = !is_dir && !(has_type && has_creator);
	}

	if (translate_extension)
		apply_extension_type_creator(path, result);

	// Classic Mac OS aliases require a resource fork ('alis'); macOS Finder
	// aliases or files lacking a resource fork cause broken-alias errors if kIsAlias stays set.
	if (!is_dir && (result[fdFlags] & (kIsAlias >> 8)) && get_rfork_size(path) == 0)
		result[fdFlags] &= ~(kIsAlias >> 8);

	finfo_write_guest(finfo, result);
	if (fxinfo)
		finfo_write_guest(fxinfo, extended);
}

void get_finfo_at(int parent_fd, const char *leaf, uint32 finfo, uint32 fxinfo, bool is_dir)
{
	finfo_require_extent(finfo);
	if (fxinfo) finfo_require_extent(fxinfo);
	FinderInfo result = {}, extended = {};
	init_default_finfo(is_dir, result);

	if (parent_fd < 0 || !extfs_macosx_component_ok(leaf, is_dir)) {
		finfo_write_guest(finfo, result);
		if (fxinfo)
			finfo_write_guest(fxinfo, extended);
		return;
	}

	FinderInfo emu_finfo, emu_fxinfo;
	FinderInfo nat_finfo, nat_fxinfo;
	bool translate_extension = !is_dir;
	if (do_get_finfo_at(parent_fd, leaf, fxinfo != 0, is_dir, emu_finfo, emu_fxinfo, nat_finfo, nat_fxinfo)) {
		finfo_merge(result, emu_finfo, nat_finfo, is_dir ? kNativeDInfoMask : kNativeFInfoMask);
		if (fxinfo)
			finfo_merge(extended, emu_fxinfo, nat_fxinfo, is_dir ? kNativeDXInfoMask : kNativeFXInfoMask);
		const bool has_type = result[fdType] || result[fdType + 1] || result[fdType + 2] || result[fdType + 3];
		const bool has_creator = result[fdCreator] || result[fdCreator + 1] || result[fdCreator + 2] || result[fdCreator + 3];
		translate_extension = !is_dir && !(has_type && has_creator);
	}

	if (translate_extension)
		apply_extension_type_creator(leaf, result);

	if (!is_dir && (result[fdFlags] & (kIsAlias >> 8)) && get_rfork_size_at(parent_fd, leaf) == 0)
		result[fdFlags] &= ~(kIsAlias >> 8);

	finfo_write_guest(finfo, result);
	if (fxinfo)
		finfo_write_guest(fxinfo, extended);
}

// Set emulated Finder info into metada (Tiger+)
static bool set_finfo_to_xattr(const char *path, const uint8 *finfo, const uint8 *fxinfo)
{
	struct stat st;
	if (lstat(path, &st) < 0 || S_ISLNK(st.st_mode))
		return false;
	if (!set_xattr(path, XATTR_FINFO, finfo, SIZEOF_FInfo))
		return false;
	if (fxinfo && !set_xattr(path, XATTR_FXINFO, fxinfo, SIZEOF_FXInfo))
		return false;
	return true;
}

static bool set_finfo_to_xattr_fd(int fd, const uint8 *finfo, const uint8 *fxinfo)
{
	if (!set_xattr_fd(fd, XATTR_FINFO, finfo, SIZEOF_FInfo))
		return false;
	if (fxinfo && !set_xattr_fd(fd, XATTR_FXINFO, fxinfo, SIZEOF_FXInfo))
		return false;
	return true;
}

// Set emulated Finder info into helper file
static bool set_finfo_to_helper_fd(int fd, const uint8 *finfo, const uint8 *fxinfo)
{
	if (fd < 0)
		return false;

	ssize_t actual = write(fd, finfo, SIZEOF_FInfo);
	if (fxinfo)
		actual += write(fd, fxinfo, SIZEOF_FXInfo);
	close(fd);
	return actual == (SIZEOF_FInfo + (fxinfo ? SIZEOF_FXInfo : 0));
}

static bool set_finfo_to_helper(const char *path, const uint8 *finfo, const uint8 *fxinfo)
{
	return set_finfo_to_helper_fd(open_finf(path, O_RDWR), finfo, fxinfo);
}

// Set native Finder info
static bool set_finfo_to_native(const char *path, const uint8 *finfo, const uint8 *fxinfo, bool is_dir)
{
	struct stat st;
	if (lstat(path, &st) < 0 || S_ISLNK(st.st_mode))
		return false;
	struct attrlist attrList;
	memset(&attrList, 0, sizeof(attrList));
	attrList.bitmapcount = ATTR_BIT_MAP_COUNT;
	attrList.commonattr  = ATTR_CMN_FNDRINFO;

	FinderInfoAttrBuf attrBuf;
	if (getattrlist(path, &attrList, &attrBuf, sizeof(attrBuf), FSOPT_NOFOLLOW) < 0)
		return false;

	finfo_merge(attrBuf.finderInfo, attrBuf.finderInfo, finfo, is_dir ? kNativeDInfoMask : kNativeFInfoMask);
	if (fxinfo)
		finfo_merge(attrBuf.extendedFinderInfo, attrBuf.extendedFinderInfo, fxinfo, is_dir ? kNativeDXInfoMask : kNativeFXInfoMask);

	attrList.commonattr = ATTR_CMN_FNDRINFO;
	if (setattrlist(path, &attrList, attrBuf.finderInfo, 2 * SIZEOF_FInfo, FSOPT_NOFOLLOW) < 0)
		return false;
	return true;
}

static bool set_finfo_to_native_at(int parent_fd, const char *leaf, const uint8 *finfo, const uint8 *fxinfo, bool is_dir)
{
	struct attrlist attrList;
	memset(&attrList, 0, sizeof(attrList));
	attrList.bitmapcount = ATTR_BIT_MAP_COUNT;
	attrList.commonattr  = ATTR_CMN_FNDRINFO;

	const bool is_dot = (strcmp(leaf, ".") == 0);
	FinderInfoAttrBuf attrBuf;
	const int gr = is_dot
		? fgetattrlist(parent_fd, &attrList, &attrBuf, sizeof(attrBuf), 0)
		: getattrlistat(parent_fd, leaf, &attrList, &attrBuf, sizeof(attrBuf), FSOPT_NOFOLLOW);
	if (gr < 0)
		return false;

	finfo_merge(attrBuf.finderInfo, attrBuf.finderInfo, finfo, is_dir ? kNativeDInfoMask : kNativeFInfoMask);
	if (fxinfo)
		finfo_merge(attrBuf.extendedFinderInfo, attrBuf.extendedFinderInfo, fxinfo, is_dir ? kNativeDXInfoMask : kNativeFXInfoMask);

	attrList.commonattr = ATTR_CMN_FNDRINFO;
	const int sr = is_dot
		? fsetattrlist(parent_fd, &attrList, attrBuf.finderInfo, 2 * SIZEOF_FInfo, 0)
		: setattrlistat(parent_fd, leaf, &attrList, attrBuf.finderInfo, 2 * SIZEOF_FInfo, FSOPT_NOFOLLOW);
	if (sr < 0)
		return false;
	return true;
}

/*
 *  Tier 3 port from upstream cat7/macemu-cat7, file BasiliskII/src/MacOSX/extfs_macosx.cpp,
 *  revision e4af3fa079 (GPL-2.0-or-later). Local adaptation: split into explicit
 *  extfs_set_dates(path, cr_date, mod_date) called from shared/extfs.cpp after
 *  #1958/#2871 PB extent validation instead of offsetting backward from finfo inside
 *  set_finfo() (which metadata fixtures call with only 32 bytes of FinderInfo).
 *
 *  Set the creation and modification dates, but only those the guest changed:
 *  the guest writes back the dates it read, and a local time in the hour
 *  repeated at the end of daylight saving time does not convert back exactly.
 */
struct FileDatesAttrBuf {
	u_int32_t length;
	struct timespec crtime;
	struct timespec modtime;
} __attribute__((aligned(4), packed));

static void apply_dates_buf(struct attrlist &attrList, const FileDatesAttrBuf &cur,
                            uint32_t cr_date, uint32_t mod_date,
                            struct timespec buf[2], int &n)
{
	n = 0;
	attrList.commonattr = 0;
	if (cr_date != 0 && TimeToMacTime(cur.crtime.tv_sec) != cr_date) {
		time_t t = MacTimeToTime(cr_date);
		if (t != -1) {
			attrList.commonattr |= ATTR_CMN_CRTIME;
			buf[n].tv_sec = t;
			buf[n++].tv_nsec = 0;
		}
	}
	if (mod_date != 0 && TimeToMacTime(cur.modtime.tv_sec) != mod_date) {
		time_t t = MacTimeToTime(mod_date);
		if (t != -1) {
			attrList.commonattr |= ATTR_CMN_MODTIME;
			buf[n].tv_sec = t;
			buf[n++].tv_nsec = 0;
		}
	}
}

void extfs_set_dates(const char *path, uint32_t cr_date, uint32_t mod_date)
{
	struct attrlist attrList;
	memset(&attrList, 0, sizeof(attrList));
	attrList.bitmapcount = ATTR_BIT_MAP_COUNT;
	attrList.commonattr  = ATTR_CMN_CRTIME | ATTR_CMN_MODTIME;

	FileDatesAttrBuf cur;
	if (getattrlist(path, &attrList, &cur, sizeof(cur), FSOPT_NOFOLLOW) < 0)
		return;

	// Attribute values are packed in bit order: creation before modification
	struct timespec buf[2];
	int n = 0;
	apply_dates_buf(attrList, cur, cr_date, mod_date, buf, n);
	if (n && setattrlist(path, &attrList, buf, n * sizeof(buf[0]), FSOPT_NOFOLLOW) < 0) {
		D(bug("setattrlist(dates) failed on %s\n", path));
	}
}

void extfs_set_dates_at(int parent_fd, const char *leaf, uint32_t cr_date, uint32_t mod_date)
{
	if (parent_fd < 0 || !extfs_macosx_component_ok(leaf, true))
		return;
	const bool is_dot = (strcmp(leaf, ".") == 0);
	if (!is_dot) {
		struct stat st;
		if (fstatat(parent_fd, leaf, &st, AT_SYMLINK_NOFOLLOW) < 0 || S_ISLNK(st.st_mode))
			return;
	}
	struct attrlist attrList;
	memset(&attrList, 0, sizeof(attrList));
	attrList.bitmapcount = ATTR_BIT_MAP_COUNT;
	attrList.commonattr  = ATTR_CMN_CRTIME | ATTR_CMN_MODTIME;

	FileDatesAttrBuf cur;
	const int gr = is_dot
		? fgetattrlist(parent_fd, &attrList, &cur, sizeof(cur), 0)
		: getattrlistat(parent_fd, leaf, &attrList, &cur, sizeof(cur), FSOPT_NOFOLLOW);
	if (gr < 0)
		return;

	struct timespec buf[2];
	int n = 0;
	apply_dates_buf(attrList, cur, cr_date, mod_date, buf, n);
	if (n) {
		const int sr = is_dot
			? fsetattrlist(parent_fd, &attrList, buf, n * sizeof(buf[0]), 0)
			: setattrlistat(parent_fd, leaf, &attrList, buf, n * sizeof(buf[0]), FSOPT_NOFOLLOW);
		if (sr < 0) {
			D(bug("setattrlistat(dates) failed on %s\n", leaf));
		}
	}
}

void set_finfo(const char *path, uint32 finfo, uint32 fxinfo, bool is_dir)
{
	finfo_require_extent(finfo);
	if (fxinfo) finfo_require_extent(fxinfo);
	// Extract native Finder info flags
	FinderInfo nat_finfo, nat_fxinfo;
	FinderInfo emu_finfo, extended;
	finfo_read_guest(finfo, emu_finfo);
	if (fxinfo)
		finfo_read_guest(fxinfo, extended);
	const uint8 *emu_fxinfo = fxinfo ? extended : NULL;
	finfo_split(nat_finfo, emu_finfo, is_dir ? kNativeDInfoMask : kNativeFInfoMask);
	if (fxinfo)
		finfo_split(nat_fxinfo, emu_fxinfo, is_dir ? kNativeDXInfoMask : kNativeFXInfoMask);

	// Update Finder info file (all flags), falling back to .finf only when xattrs are unsupported.
	if (!set_finfo_to_xattr(path, emu_finfo, emu_fxinfo) &&
	    (errno == ENOTSUP || errno == EOPNOTSUPP)) {
		set_finfo_to_helper(path, emu_finfo, emu_fxinfo);
	}

	// Update native Finder info flags
	// No extended guest record means preserve the native extended metadata.
	// Passing the uninitialized local array here would author arbitrary flags.
	set_finfo_to_native(path, nat_finfo, fxinfo ? nat_fxinfo : NULL, is_dir);
}

void set_finfo_at(int parent_fd, const char *leaf, uint32 finfo, uint32 fxinfo, bool is_dir)
{
	finfo_require_extent(finfo);
	if (fxinfo) finfo_require_extent(fxinfo);
	if (parent_fd < 0 || !extfs_macosx_component_ok(leaf, is_dir))
		return;
	const bool is_dot = (strcmp(leaf, ".") == 0);
	if (!is_dot) {
		struct stat st;
		if (fstatat(parent_fd, leaf, &st, AT_SYMLINK_NOFOLLOW) < 0 || S_ISLNK(st.st_mode))
			return;
	}

	FinderInfo nat_finfo, nat_fxinfo;
	FinderInfo emu_finfo, extended;
	finfo_read_guest(finfo, emu_finfo);
	if (fxinfo)
		finfo_read_guest(fxinfo, extended);
	const uint8 *emu_fxinfo = fxinfo ? extended : NULL;
	finfo_split(nat_finfo, emu_finfo, is_dir ? kNativeDInfoMask : kNativeFInfoMask);
	if (fxinfo)
		finfo_split(nat_fxinfo, emu_fxinfo, is_dir ? kNativeDXInfoMask : kNativeFXInfoMask);

	int fd = is_dot ? dup(parent_fd) : openat(parent_fd, leaf, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd >= 0) {
		if (!set_finfo_to_xattr_fd(fd, emu_finfo, emu_fxinfo) &&
		    (errno == ENOTSUP || errno == EOPNOTSUPP) && !is_dot) {
			set_finfo_to_helper_fd(open_finf_at(parent_fd, leaf, O_RDWR), emu_finfo, emu_fxinfo);
		}
		close(fd);
	}

	set_finfo_to_native_at(parent_fd, leaf, nat_finfo, fxinfo ? nat_fxinfo : NULL, is_dir);
}


/*
 *  Resource fork emulation functions
 */

int64_t get_rfork_size(const char *path)
{
	// Open resource file
	int fd = open_rsrc(path, O_RDONLY);
	if (fd < 0)
		return 0;

	// Get size
	off_t size = lseek(fd, 0, SEEK_END);
	
	// Close file and return size
	close(fd);
	return size < 0 ? 0 : (int64_t)size;
}

int64_t get_rfork_size_at(int parent_fd, const char *leaf)
{
	int fd = open_rsrc_at(parent_fd, leaf, O_RDONLY);
	if (fd < 0)
		return 0;

	off_t size = lseek(fd, 0, SEEK_END);
	close(fd);
	return size < 0 ? 0 : (int64_t)size;
}

int open_rfork(const char *path, int flag)
{
	return open_rsrc(path, flag);
}

int open_rfork_at(int parent_fd, const char *leaf, int flag)
{
	return open_rsrc_at(parent_fd, leaf, flag);
}

void close_rfork(const char *path, int fd)
{
	(void)path;
	close(fd);
}


/*
 *  Read "length" bytes from file to "buffer",
 *  returns number of bytes read (or -1 on error)
 */

ssize_t extfs_read(int fd, void *buffer, size_t length)
{
	return read(fd, buffer, length);
}


/*
 *  Write "length" bytes from "buffer" to file,
 *  returns number of bytes written (or -1 on error)
 */

ssize_t extfs_write(int fd, void *buffer, size_t length)
{
	return write(fd, buffer, length);
}


/*
 *  Remove file/directory (and associated helper files),
 *  returns false on error (and sets errno)
 */

bool extfs_remove_at(int parent_fd, const char *leaf)
{
	if (parent_fd < 0 || !extfs_macosx_component_ok(leaf, false)) {
		errno = EINVAL;
		return false;
	}
	// Remove target first so failed removals (e.g. non-empty dirs or permission
	// errors) never destroy FinderInfo/resource-fork metadata.
	struct stat st;
	if (fstatat(parent_fd, leaf, &st, AT_SYMLINK_NOFOLLOW) < 0)
		return false;
	if (S_ISDIR(st.st_mode)) {
		int dir_fd = openat(parent_fd, leaf, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (dir_fd < 0)
			return false;
		int scan_fd = dup(dir_fd);
		if (scan_fd < 0) {
			const int saved = errno;
			close(dir_fd);
			errno = saved;
			return false;
		}
		DIR *d = fdopendir(scan_fd);
		if (d == NULL) {
			const int saved = errno;
			close(scan_fd);
			close(dir_fd);
			errno = saved;
			return false;
		}
		struct dirent *de;
		while ((de = readdir(d)) != NULL) {
			if (strcmp(de->d_name, ".") != 0 && strcmp(de->d_name, "..") != 0 &&
			    strcmp(de->d_name, ".finf") != 0) {
				closedir(d);
				close(dir_fd);
				errno = ENOTEMPTY;
				return false;
			}
		}
		closedir(d);
		unlinkat(dir_fd, ".finf", AT_REMOVEDIR);
		close(dir_fd);
		if (unlinkat(parent_fd, leaf, AT_REMOVEDIR) < 0)
			return false;
	} else {
		if (unlinkat(parent_fd, leaf, 0) < 0)
			return false;
	}

	int finf_dir = openat(parent_fd, ".finf", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (finf_dir >= 0) {
		unlinkat(finf_dir, leaf, 0);
		close(finf_dir);
	}
	return true;
}

bool extfs_remove(const char *path)
{
	// Remove target first so failed removals (e.g. non-empty dirs or permission
	// errors) never destroy FinderInfo/resource-fork metadata.
	char helper_path[MAX_PATH_LENGTH];
	if (!make_finf_path(path, helper_path, sizeof(helper_path), false))
		return false;
	if (remove(path) < 0) {
		if (errno == EISDIR || errno == ENOTEMPTY) {
			DIR *d = opendir(path);
			if (d != NULL) {
				struct dirent *de;
				while ((de = readdir(d)) != NULL) {
					if (strcmp(de->d_name, ".") != 0 && strcmp(de->d_name, "..") != 0 &&
					    strcmp(de->d_name, ".finf") != 0) {
						closedir(d);
						errno = ENOTEMPTY;
						return false;
					}
				}
				closedir(d);
			}
			snprintf(helper_path, sizeof(helper_path), "%s", path);
			if (append_path_component_checked(helper_path, sizeof(helper_path), ".finf"))
				rmdir(helper_path);
			if (rmdir(path) < 0)
				return false;
		} else {
			return false;
		}
	}

	if (make_finf_path(path, helper_path, sizeof(helper_path), false))
		remove(helper_path);
	if (make_rsrc_path(path, helper_path, sizeof(helper_path)))
		remove(helper_path);
	return true;
}


/*
 *  Rename/move file/directory (and associated helper files),
 *  returns false on error (and sets errno)
 */

bool extfs_rename_at(int old_parent_fd, const char *old_leaf, int new_parent_fd, const char *new_leaf)
{
	if (old_parent_fd < 0 || new_parent_fd < 0 ||
	    !extfs_macosx_component_ok(old_leaf, false) ||
	    !extfs_macosx_component_ok(new_leaf, false)) {
		errno = EINVAL;
		return false;
	}
	// Rename file/directory first so failed renames never orphan/clobber helpers.
	if (renameat(old_parent_fd, old_leaf, new_parent_fd, new_leaf) < 0)
		return false;

	int old_hdir = openat(old_parent_fd, ".finf", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (old_hdir >= 0) {
		struct stat st;
		if (fstatat(old_hdir, old_leaf, &st, AT_SYMLINK_NOFOLLOW) == 0) {
			int new_hdir = openat(new_parent_fd, ".finf", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			if (new_hdir < 0 && errno == ENOENT) {
				if (mkdirat(new_parent_fd, ".finf", 0777) == 0 || errno == EEXIST)
					new_hdir = openat(new_parent_fd, ".finf", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			}
			if (new_hdir >= 0) {
				renameat(old_hdir, old_leaf, new_hdir, new_leaf);
				close(new_hdir);
			}
		}
		close(old_hdir);
	}
	return true;
}

bool extfs_rename(const char *old_path, const char *new_path)
{
	char old_helper_path[MAX_PATH_LENGTH], new_helper_path[MAX_PATH_LENGTH];
	if (!make_finf_path(old_path, old_helper_path, sizeof(old_helper_path), false) ||
	    !make_finf_path(new_path, new_helper_path, sizeof(new_helper_path), false))
		return false;

	// Rename file/directory first so failed renames never orphan/clobber helpers.
	if (rename(old_path, new_path) < 0)
		return false;

	struct stat st;
	if (lstat(old_helper_path, &st) == 0) {
		create_finf_dir(new_path);
		rename(old_helper_path, new_helper_path);
	}
	return true;
}


/*
 *  Strings (filenames) conversion
 */

// Convert string in the specified source and target encodings.
// Tier 3 port of Alexei Svitkine (asvitkine), asvitkine/macemu 01c0f9ba3e,
// `asvitkine/macemu#16` (GPL-2.0-or-later): guard NULL input and fall back to
// CFStringGetBytes with '?' loss-byte substitution rather than leaking raw UTF-8.
const char *convert_string(const char *str, CFStringEncoding from, CFStringEncoding to)
{
	if (!str)
		return NULL;
	const char *ostr = str;
	CFStringRef cfstr = CFStringCreateWithCString(NULL, str, from);
	if (cfstr) {
		thread_local char buffer[MAX_PATH_LENGTH];
		memset(buffer, 0, sizeof(buffer));
		if (CFStringGetCString(cfstr, buffer, sizeof(buffer), to)) {
			ostr = buffer;
		} else {
			CFIndex used = 0;
			if (CFStringGetBytes(cfstr, CFRangeMake(0, CFStringGetLength(cfstr)),
			                     to, '?', false, (UInt8 *)buffer,
			                     sizeof(buffer) - 1, &used) > 0) {
				buffer[used] = '\0';
				ostr = buffer;
			}
		}
		CFRelease(cfstr);
	}
	return ostr;
}

// Convert from the host OS filename encoding to MacRoman
const char *host_encoding_to_macroman(const char *filename)
{
	return convert_string(filename, kCFStringEncodingUTF8, PrefsFindInt32("name_encoding"));
}

// Convert from MacRoman to host OS filename encoding
const char *macroman_to_host_encoding(const char *filename)
{
	return convert_string(filename, PrefsFindInt32("name_encoding"), kCFStringEncodingUTF8);
}
