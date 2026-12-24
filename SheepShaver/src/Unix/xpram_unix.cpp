/*
 *  xpram_unix.cpp - XPRAM handling, Unix specific stuff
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

#include <string>
using std::string;

#include "xpram.h"

#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <atomic>


/*
 *  Write the XPRAM image to `path`; true only if the bytes are durably there.
 *
 *  Why not write in place: SaveXPRAM runs at teardown, on the Cuda
 *  restart/powerdown event and from the 60 s watchdog thread.  Overwriting
 *  the live file meant a process killed mid-write (or a full volume) left a
 *  short or mixed image that the next LoadXPRAM accepted, and every error
 *  except a short write was ignored, so callers logged "persisted" for a
 *  save that never reached the disk.  Write a sibling temp file, fsync it,
 *  and rename it over the target: a reader sees the old image or the new one.
 *
 *  The temp name is unique per call (pid + counter) rather than guarded by a
 *  lock, because the watchdog thread and the emulation thread can both be in
 *  here and a teardown path may re-enter on a thread that was interrupted
 *  inside a save; a lock could deadlock there.
 *
 *  Bounds of this change: a target that is a symlink, or an existing file in
 *  a directory that refuses new files, is still written in place (rename would
 *  replace the user's link, or cannot run at all), now with the same error
 *  checks.  The containing directory is not fsynced, so a
 *  power loss right after the rename may still surface the previous image.
 *  Readers of XPRAM[] on other threads are not synchronised here; the image
 *  is copied once up front so one save writes one consistent-length buffer.
 */
static bool write_xpram_file(const char *path)
{
	uint8 image[XPRAM_SIZE];
	memcpy(image, XPRAM, XPRAM_SIZE);

	struct stat st;
	const bool exists = lstat(path, &st) == 0;
	bool in_place = exists && S_ISLNK(st.st_mode);

	// A target the user made read-only stays pinned: the old in-place open
	// failed on it, and rename() would silently replace it because rename
	// needs only directory permission.
	if (exists && !in_place && access(path, W_OK) != 0) {
		fprintf(stderr, "WARNING: Unable to save %s (%s)\n", path, strerror(errno));
		return false;
	}

	static std::atomic<unsigned> save_serial(0);
	string tmp_path;
	int fd;
	if (in_place) {
		fd = open(path, O_WRONLY | O_CREAT, 0666);
	} else {
		char suffix[48];
		snprintf(suffix, sizeof(suffix), ".tmp.%ld.%u", (long)getpid(), save_serial.fetch_add(1));
		tmp_path = string(path) + suffix;
		fd = open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0666);
		if (fd < 0 && errno == EEXIST) {
			// Left behind by an earlier process that had this pid and died mid-save.
			unlink(tmp_path.c_str());
			fd = open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0666);
		}
		if (fd < 0 && exists && (errno == EACCES || errno == EPERM || errno == EROFS)) {
			// Writable file in a directory we cannot create in: the old
			// in-place save worked there, so keep it working (without the
			// atomicity) rather than never persisting again.
			in_place = true;
			tmp_path.clear();
			fd = open(path, O_WRONLY);
		}
	}
	if (fd < 0) {
		fprintf(stderr, "WARNING: Unable to save %s (%s)\n", path, strerror(errno));
		return false;
	}

	const char *failed = NULL;
	int err = 0;
	size_t done = 0;
	while (done < (size_t)XPRAM_SIZE) {
		const ssize_t n = write(fd, image + done, XPRAM_SIZE - done);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			failed = "write"; err = (n < 0) ? errno : ENOSPC;
			break;
		}
		done += (size_t)n;
	}
	// Keep the mode of the file being replaced (a fresh one follows the umask).
	if (!failed && !in_place && exists && fchmod(fd, st.st_mode & 07777) != 0) {
		failed = "chmod"; err = errno;
	}
	// EINVAL/ENOTSUP mean the descriptor cannot be synced at all (a file
	// system without fsync); that is not evidence the data is bad.
	if (!failed && fsync(fd) != 0 && errno != EINVAL && errno != ENOTSUP) {
		failed = "fsync"; err = errno;
	}
	if (close(fd) != 0 && !failed) {
		failed = "close"; err = errno;
	}
	if (!failed && !in_place && rename(tmp_path.c_str(), path) != 0) {
		failed = "rename"; err = errno;
	}
	if (failed) {
		fprintf(stderr, "WARNING: Unable to save %s (%s: %s)\n", path, failed, strerror(err));
		if (!in_place)
			unlink(tmp_path.c_str());
		return false;
	}
	return true;
}


#ifdef __linux__


// XPRAM file name, set by LoadPrefs() in prefs_unix.cpp
string xpram_name;

/*
 *  Load XPRAM from settings file
 */

void LoadXPRAM(const char* vmdir)
{
	assert(!xpram_name.empty());
	int fd;
	if ((fd = open(xpram_name.c_str(), O_RDONLY)) >= 0)
	{
		if (read(fd, XPRAM, XPRAM_SIZE) != XPRAM_SIZE)
			fprintf(stderr, "WARNING: Short read from %s\n", xpram_name.c_str());
		close(fd);
	}
}

/*
 *  Save XPRAM to settings file
 */

bool SaveXPRAM(void)
{
	// Early harness/startup fatal teardown before LoadPrefs() leaves xpram_name unset.
	if (xpram_name.empty())
		return false;
	return write_xpram_file(xpram_name.c_str());
}

/*
 *  Delete PRAM file
 */

void ZapPRAM(void)
{
	// Early harness/startup teardown before LoadPrefs() leaves xpram_name unset.
	if (xpram_name.empty())
		return;
	// Delete file
	unlink(xpram_name.c_str());
}


#else	// __linux__


// XPRAM file name and path
#if POWERPC_ROM
const char XPRAM_FILE_NAME[] = ".sheepshaver_nvram";
#else
const char XPRAM_FILE_NAME[] = ".basilisk_ii_xpram";
#endif
static char xpram_path[1024];


/*
 *  Load XPRAM from settings file
 */

void LoadXPRAM(const char *vmdir)
{
	if (vmdir) {
#if POWERPC_ROM
		snprintf(xpram_path, sizeof(xpram_path), "%s/nvram", vmdir);
#else
		snprintf(xpram_path, sizeof(xpram_path), "%s/xpram", vmdir);
#endif
	} else {
		// Construct XPRAM path
		const char *home = getenv("HOME");
		if (home != NULL && home[0] != '\0')
			snprintf(xpram_path, sizeof(xpram_path), "%s/%s", home, XPRAM_FILE_NAME);
		else
			snprintf(xpram_path, sizeof(xpram_path), "%s", XPRAM_FILE_NAME);
	}

	// Load XPRAM from settings file
	int fd;
	if ((fd = open(xpram_path, O_RDONLY)) >= 0) {
		if (read(fd, XPRAM, XPRAM_SIZE) != XPRAM_SIZE)
			fprintf(stderr, "WARNING: Short read from %s\n", xpram_path);
		close(fd);
	}
}


/*
 *  Save XPRAM to settings file
 */

bool SaveXPRAM(void)
{
	// Teardown before LoadXPRAM() ran leaves the path unset: nothing was saved.
	if (xpram_path[0] == '\0')
		return false;
	return write_xpram_file(xpram_path);
}


/*
 *  Delete PRAM file
 */

void ZapPRAM(void)
{
	// Construct PRAM path
	const char *home = getenv("HOME");
	if (home != NULL && home[0] != '\0')
		snprintf(xpram_path, sizeof(xpram_path), "%s/%s", home, XPRAM_FILE_NAME);
	else
		snprintf(xpram_path, sizeof(xpram_path), "%s", XPRAM_FILE_NAME);

	// Delete file
	unlink(xpram_path);
}


#endif	// __linux__

