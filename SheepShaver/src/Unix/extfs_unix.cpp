/*
 *  extfs_unix.cpp - MacOS file system for access native file system access, Unix specific stuff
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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <utime.h>

#include "sysdeps.h"
#include "extfs.h"
#include "extfs_defs.h"

#define DEBUG 0
#include "debug.h"


// Default Finder flags
const uint16 DEFAULT_FINDER_FLAGS = kHasBeenInited;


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

static bool extfs_unix_component_ok(const char *comp, bool allow_dot = false)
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
 *  Finder info and resource forks are kept in helper files
 *
 *  Finder info:
 *    /path/.finf/file
 *  Resource fork:
 *    /path/.rsrc/file
 *
 *  The .finf files store a FInfo/DInfo, followed by a FXInfo/DXInfo
 *  (16+16 bytes)
 */

static bool make_helper_path(const char *src, char *dest, size_t dest_cap, const char *add, bool only_dir = false)
{
	if (!src || !dest || dest_cap == 0 || !add) {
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
	const int n = snprintf(dest, dest_cap, "%.*s%s%s", (int)dir_len, src, add, only_dir ? "" : last_part);
	if (n < 0 || (size_t)n >= dest_cap) {
		dest[0] = 0;
		errno = ENAMETOOLONG;
		return false;
	}
	return true;
}

// Root-anchored helper open: both the .finf/.rsrc directory and the helper leaf
// are opened with O_NOFOLLOW so symlinks inside a shared root cannot escape.
static int open_helper_at(int parent_fd, const char *leaf, const char *helper_dir, int flag)
{
	if (parent_fd < 0 || !extfs_unix_component_ok(leaf, false)) {
		errno = EINVAL;
		return -1;
	}
	struct stat lst;
	if (fstatat(parent_fd, leaf, &lst, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(lst.st_mode)) {
		errno = ELOOP;
		return -1;
	}

	const int accmode = flag & O_ACCMODE;
	const bool want_create = (accmode == O_RDWR || accmode == O_WRONLY);
	int open_flags = flag | O_NOFOLLOW | O_CLOEXEC;
	if (want_create)
		open_flags |= O_CREAT;

	// Check symlink status before openat so XNU's O_DIRECTORY|O_NOFOLLOW ENOTDIR is normalized to ELOOP.
	struct stat hst;
	if (fstatat(parent_fd, helper_dir, &hst, AT_SYMLINK_NOFOLLOW) == 0 && !S_ISDIR(hst.st_mode)) {
		errno = S_ISLNK(hst.st_mode) ? ELOOP : ENOTDIR;
		return -1;
	}
	int hdir_fd = openat(parent_fd, helper_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (hdir_fd < 0) {
		if (errno == ENOENT && want_create) {
			if (mkdirat(parent_fd, helper_dir, 0777) < 0 && errno != EEXIST)
				return -1;
			hdir_fd = openat(parent_fd, helper_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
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

static int open_parent_dir_for_path(const char *path, const char *&out_leaf, bool allow_dot = false)
{
	if (!path || path[0] == '\0') {
		errno = EINVAL;
		return -1;
	}
	if (strlen(path) >= (size_t)MAX_PATH_LENGTH) {
		errno = ENAMETOOLONG;
		return -1;
	}
	char dir_buf[MAX_PATH_LENGTH];
	const char *last_slash = strrchr(path, '/');
	const char *dir = ".";
	if (last_slash) {
		out_leaf = last_slash + 1;
		if (last_slash == path) {
			dir = "/";
		} else {
			const size_t dlen = (size_t)(last_slash - path);
			if (dlen >= sizeof(dir_buf)) {
				errno = ENAMETOOLONG;
				return -1;
			}
			memcpy(dir_buf, path, dlen);
			dir_buf[dlen] = 0;
			dir = dir_buf;
		}
	} else {
		out_leaf = path;
	}
	if (!extfs_unix_component_ok(out_leaf, allow_dot)) {
		errno = EINVAL;
		return -1;
	}
	return open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

static int open_finf_at(int parent_fd, const char *leaf, int flag)
{
	return open_helper_at(parent_fd, leaf, ".finf", flag);
}

static int open_rsrc_at(int parent_fd, const char *leaf, int flag)
{
	return open_helper_at(parent_fd, leaf, ".rsrc", flag);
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

void get_finfo_at(int parent_fd, const char *leaf, uint32 finfo, uint32 fxinfo, bool is_dir)
{
	// Set default finder info
	Mac_memset(finfo, 0, SIZEOF_FInfo);
	if (fxinfo)
		Mac_memset(fxinfo, 0, SIZEOF_FXInfo);
	WriteMacInt16(finfo + fdFlags, DEFAULT_FINDER_FLAGS);
	WriteMacInt32(finfo + fdLocation, (uint32)-1);

	if (parent_fd < 0 || !extfs_unix_component_ok(leaf, true))
		return;

	// Read Finder info file (root itself "." has no sibling .finf entry)
	if (strcmp(leaf, ".") != 0) {
		int fd = open_finf_at(parent_fd, leaf, O_RDONLY);
		if (fd >= 0) {
			uint8 finfo_buf[SIZEOF_FInfo];
			ssize_t actual = read(fd, finfo_buf, SIZEOF_FInfo);
			if (actual > 0) {
				for (ssize_t i = 0; i < actual; ++i)
					WriteMacInt8(finfo + (uint32)i, finfo_buf[i]);
			}
			if (fxinfo) {
				uint8 fxinfo_buf[SIZEOF_FXInfo];
				ssize_t fx_actual = read(fd, fxinfo_buf, SIZEOF_FXInfo);
				if (fx_actual > 0) {
					for (ssize_t i = 0; i < fx_actual; ++i)
						WriteMacInt8(fxinfo + (uint32)i, fxinfo_buf[i]);
					actual += fx_actual;
				}
			}
			close(fd);
			if (actual >= SIZEOF_FInfo)
				return;
		}
	}

	// No Finder info file, translate file name extension to MacOS type/creator
	if (!is_dir) {
		int path_len = strlen(leaf);
		for (int i=0; e2t_translation[i].ext; i++) {
			int ext_len = strlen(e2t_translation[i].ext);
			if (path_len < ext_len)
				continue;
			if (!strcmp(leaf + path_len - ext_len, e2t_translation[i].ext)) {
				WriteMacInt32(finfo + fdType, e2t_translation[i].type);
				WriteMacInt32(finfo + fdCreator, e2t_translation[i].creator);
				break;
			}
		}
	}
}

void get_finfo(const char *path, uint32 finfo, uint32 fxinfo, bool is_dir)
{
	const char *leaf = NULL;
	int pfd = open_parent_dir_for_path(path, leaf, true);
	if (pfd < 0) {
		Mac_memset(finfo, 0, SIZEOF_FInfo);
		if (fxinfo)
			Mac_memset(fxinfo, 0, SIZEOF_FXInfo);
		WriteMacInt16(finfo + fdFlags, DEFAULT_FINDER_FLAGS);
		WriteMacInt32(finfo + fdLocation, (uint32)-1);
		return;
	}
	get_finfo_at(pfd, leaf, finfo, fxinfo, is_dir);
	close(pfd);
}

/*
 *  Tier 3 port from upstream cat7/macemu-cat7, file BasiliskII/src/Unix/extfs_unix.cpp,
 *  revision e4af3fa079 (GPL-2.0-or-later). Local adaptation: split into explicit
 *  extfs_set_dates(path, cr_date, mod_date) called from shared/extfs.cpp after
 *  #1958/#2871 PB extent validation instead of offsetting backward from finfo inside
 *  set_finfo().
 *
 *  Set the modification date, but only if the guest changed it: the guest
 *  writes back the dates it read, and a local time in the hour repeated
 *  at the end of daylight saving time does not convert back exactly.
 *  The creation date cannot be set here (and reads as 0).
 */
void extfs_set_dates_at(int parent_fd, const char *leaf, uint32_t /*cr_date*/, uint32_t mod_date)
{
	if (parent_fd < 0 || !extfs_unix_component_ok(leaf, true) || mod_date == 0)
		return;
	struct stat st;
	if (fstatat(parent_fd, leaf, &st, AT_SYMLINK_NOFOLLOW) == 0 && !S_ISLNK(st.st_mode) &&
	    TimeToMacTime(st.st_mtime) != mod_date) {
		struct timespec times[2];
		times[0].tv_sec = 0;
		times[0].tv_nsec = UTIME_OMIT;
		times[1].tv_sec = MacTimeToTime(mod_date);
		times[1].tv_nsec = 0;
		if (times[1].tv_sec != -1 && utimensat(parent_fd, leaf, times, AT_SYMLINK_NOFOLLOW) < 0) {
			D(bug("utimensat failed on %s\n", leaf));
		}
	}
}

void extfs_set_dates(const char *path, uint32_t cr_date, uint32_t mod_date)
{
	const char *leaf = NULL;
	int pfd = open_parent_dir_for_path(path, leaf, true);
	if (pfd < 0)
		return;
	extfs_set_dates_at(pfd, leaf, cr_date, mod_date);
	close(pfd);
}

void set_finfo_at(int parent_fd, const char *leaf, uint32 finfo, uint32 fxinfo, bool is_dir)
{
	(void)is_dir;
	if (parent_fd < 0 || !extfs_unix_component_ok(leaf, false))
		return;

	// Open Finder info file
	int fd = open_finf_at(parent_fd, leaf, O_RDWR);
	if (fd < 0)
		return;

	// Write file
	uint8 finfo_buf[SIZEOF_FInfo];
	for (unsigned i = 0; i < SIZEOF_FInfo; ++i)
		finfo_buf[i] = ReadMacInt8(finfo + i);
	write(fd, finfo_buf, SIZEOF_FInfo);
	if (fxinfo) {
		uint8 fxinfo_buf[SIZEOF_FXInfo];
		for (unsigned i = 0; i < SIZEOF_FXInfo; ++i)
			fxinfo_buf[i] = ReadMacInt8(fxinfo + i);
		write(fd, fxinfo_buf, SIZEOF_FXInfo);
	}
	close(fd);
}

void set_finfo(const char *path, uint32 finfo, uint32 fxinfo, bool is_dir)
{
	char helper_path[MAX_PATH_LENGTH];
	if (!make_helper_path(path, helper_path, sizeof(helper_path), ".finf/", false))
		return;
	const char *leaf = NULL;
	int pfd = open_parent_dir_for_path(path, leaf, false);
	if (pfd < 0)
		return;
	set_finfo_at(pfd, leaf, finfo, fxinfo, is_dir);
	close(pfd);
}


/*
 *  Resource fork emulation functions
 */

int64_t get_rfork_size_at(int parent_fd, const char *leaf)
{
	// Open resource file
	int fd = open_rsrc_at(parent_fd, leaf, O_RDONLY);
	if (fd < 0)
		return 0;

	// Get size
	off_t size = lseek(fd, 0, SEEK_END);

	// Close file and return size
	close(fd);
	return size < 0 ? 0 : (int64_t)size;
}

int64_t get_rfork_size(const char *path)
{
	char helper_path[MAX_PATH_LENGTH];
	if (!make_helper_path(path, helper_path, sizeof(helper_path), ".rsrc/", false))
		return 0;
	const char *leaf = NULL;
	int pfd = open_parent_dir_for_path(path, leaf, false);
	if (pfd < 0)
		return 0;
	int64_t size = get_rfork_size_at(pfd, leaf);
	close(pfd);
	return size;
}

int open_rfork_at(int parent_fd, const char *leaf, int flag)
{
	return open_rsrc_at(parent_fd, leaf, flag);
}

int open_rfork(const char *path, int flag)
{
	char helper_path[MAX_PATH_LENGTH];
	if (!make_helper_path(path, helper_path, sizeof(helper_path), ".rsrc/", false))
		return -1;
	const char *leaf = NULL;
	int pfd = open_parent_dir_for_path(path, leaf, false);
	if (pfd < 0)
		return -1;
	int fd = open_rfork_at(pfd, leaf, flag);
	const int saved = errno;
	close(pfd);
	errno = saved;
	return fd;
}

void close_rfork(const char *path, int fd)
{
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
	if (parent_fd < 0 || !extfs_unix_component_ok(leaf, false)) {
		errno = EINVAL;
		return false;
	}
	// Remove target first so failed removals (e.g. non-empty dirs or permission
	// errors) never destroy FinderInfo/resource-fork helpers.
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
			    strcmp(de->d_name, ".finf") != 0 && strcmp(de->d_name, ".rsrc") != 0) {
				closedir(d);
				close(dir_fd);
				errno = ENOTEMPTY;
				return false;
			}
		}
		closedir(d);
		unlinkat(dir_fd, ".finf", AT_REMOVEDIR);
		unlinkat(dir_fd, ".rsrc", AT_REMOVEDIR);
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
	int rsrc_dir = openat(parent_fd, ".rsrc", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (rsrc_dir >= 0) {
		unlinkat(rsrc_dir, leaf, 0);
		close(rsrc_dir);
	}
	return true;
}

bool extfs_remove(const char *path)
{
	char helper_path[MAX_PATH_LENGTH];
	if (!make_helper_path(path, helper_path, sizeof(helper_path), ".finf/", false))
		return false;
	const char *leaf = NULL;
	int pfd = open_parent_dir_for_path(path, leaf, false);
	if (pfd < 0)
		return false;
	bool ok = extfs_remove_at(pfd, leaf);
	const int saved = errno;
	close(pfd);
	errno = saved;
	return ok;
}


/*
 *  Rename/move file/directory (and associated helper files),
 *  returns false on error (and sets errno)
 */

static void rename_helper_at(int old_parent_fd, const char *old_leaf,
                             int new_parent_fd, const char *new_leaf,
                             const char *helper_dir)
{
	int old_hdir = openat(old_parent_fd, helper_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (old_hdir < 0)
		return;
	struct stat st;
	if (fstatat(old_hdir, old_leaf, &st, AT_SYMLINK_NOFOLLOW) == 0) {
		int new_hdir = openat(new_parent_fd, helper_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (new_hdir < 0 && errno == ENOENT) {
			if (mkdirat(new_parent_fd, helper_dir, 0777) == 0 || errno == EEXIST)
				new_hdir = openat(new_parent_fd, helper_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		}
		if (new_hdir >= 0) {
			renameat(old_hdir, old_leaf, new_hdir, new_leaf);
			close(new_hdir);
		}
	}
	close(old_hdir);
}

bool extfs_rename_at(int old_parent_fd, const char *old_leaf, int new_parent_fd, const char *new_leaf)
{
	if (old_parent_fd < 0 || new_parent_fd < 0 ||
	    !extfs_unix_component_ok(old_leaf, false) ||
	    !extfs_unix_component_ok(new_leaf, false)) {
		errno = EINVAL;
		return false;
	}
	// Rename file/directory first so failed renames never orphan/clobber helpers.
	if (renameat(old_parent_fd, old_leaf, new_parent_fd, new_leaf) < 0)
		return false;

	rename_helper_at(old_parent_fd, old_leaf, new_parent_fd, new_leaf, ".finf");
	rename_helper_at(old_parent_fd, old_leaf, new_parent_fd, new_leaf, ".rsrc");
	return true;
}

bool extfs_rename(const char *old_path, const char *new_path)
{
	char helper_path[MAX_PATH_LENGTH];
	if (!make_helper_path(old_path, helper_path, sizeof(helper_path), ".finf/", false) ||
	    !make_helper_path(new_path, helper_path, sizeof(helper_path), ".finf/", false))
		return false;
	const char *old_leaf = NULL, *new_leaf = NULL;
	int old_pfd = open_parent_dir_for_path(old_path, old_leaf, false);
	if (old_pfd < 0)
		return false;
	int new_pfd = open_parent_dir_for_path(new_path, new_leaf, false);
	if (new_pfd < 0) {
		const int saved = errno;
		close(old_pfd);
		errno = saved;
		return false;
	}
	bool ok = extfs_rename_at(old_pfd, old_leaf, new_pfd, new_leaf);
	const int saved = errno;
	close(new_pfd);
	close(old_pfd);
	errno = saved;
	return ok;
}


// Convert from the host OS filename encoding to MacRoman
const char *host_encoding_to_macroman(const char *filename)
{
	return filename;
}

// Convert from MacRoman to host OS filename encoding
const char *macroman_to_host_encoding(const char *filename)
{
	return filename;
}
