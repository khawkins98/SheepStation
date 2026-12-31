/*
 *  ata_image_open.cpp - open an ATA disk image at boot, or stop the engine if it is in use.
 *
 *  dev_ata.cpp takes the one-writer lock and only reports that somebody else has it. This file
 *  turns that into a stop that says who, and what to do. It is separate from
 *  newworld_bus_wiring.cpp so that test_newworld_machine can run the refusal, exit code included.
 */
#include "ata_image_open.h"
#include "newworld_machine.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <fcntl.h>
#include <libproc.h>
#include <sys/proc_info.h>
#include <vector>
#endif

extern "C" void NSSetFatalExitCode(int code);
extern void QuitEmulator(void);

#ifdef __APPLE__
static bool same_file(const char *path, const struct stat &want)
{
	struct stat st;
	return stat(path, &st) == 0 && st.st_dev == want.st_dev && st.st_ino == want.st_ino;
}

/* macOS publishes every attached disk image in the I/O Registry. This is the only place a normal
 * user can see it: the newer attach runs in a daemon with its own account, whose open files are
 * hidden from us. The two classes are the older and the newer mechanism; macOS 27 uses both. */
static bool attached_by_macos(const struct stat &want)
{
	static const struct { const char *service, *key; } kinds[] = {
		{ "IOHDIXHDDrive", "image-path" },          // CFData: a plain path
		{ "AppleDiskImageDevice", "DiskImageURL" }, // CFString: a file URL
	};
	bool found = false;
	for (const auto &kind : kinds) {
		io_iterator_t it = 0;
		if (IOServiceGetMatchingServices(MACH_PORT_NULL, IOServiceMatching(kind.service), &it) != KERN_SUCCESS)
			continue;
		CFStringRef key = CFStringCreateWithCString(NULL, kind.key, kCFStringEncodingUTF8);
		while (io_object_t drive = IOIteratorNext(it)) {
			char path[PATH_MAX] = "";
			CFTypeRef value = IORegistryEntryCreateCFProperty(drive, key, NULL, 0);
			if (value && CFGetTypeID(value) == CFDataGetTypeID()) {
				const CFIndex n = CFDataGetLength((CFDataRef)value);
				if (n < (CFIndex)sizeof(path)) {
					memcpy(path, CFDataGetBytePtr((CFDataRef)value), n);
					path[n] = 0;
				}
			} else if (value && CFGetTypeID(value) == CFStringGetTypeID()) {
				CFURLRef url = CFURLCreateWithString(NULL, (CFStringRef)value, NULL);
				if (url) {
					if (!CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path))) path[0] = 0;
					CFRelease(url);
				}
			}
			if (path[0] && same_file(path, want)) found = true;
			if (value) CFRelease(value);
			IOObjectRelease(drive);
		}
		CFRelease(key);
		IOObjectRelease(it);
	}
	return found;
}

static const char *base_name(const char *path)
{
	const char *slash = strrchr(path, '/');
	return slash ? slash + 1 : path;
}

/* The engine process (this program, by name) that has the image open for writing, or 0. A read-only
 * open does not count: it takes no lock, so it cannot be what refused us. */
static pid_t engine_writing(const char *image, const struct stat &want)
{
	char own[PROC_PIDPATHINFO_MAXSIZE] = "", other[PROC_PIDPATHINFO_MAXSIZE];
	if (proc_pidpath(getpid(), own, sizeof(own)) <= 0) return 0;
	std::vector<pid_t> pids(1024);
	const int bytes = proc_listpidspath(PROC_ALL_PIDS, 0, image, 0, pids.data(),
	                                    (int)(pids.size() * sizeof(pid_t)));
	for (int i = 0; i < bytes / (int)sizeof(pid_t); i++) {
		if (proc_pidpath(pids[i], other, sizeof(other)) <= 0 || strcmp(base_name(own), base_name(other)))
			continue;
		std::vector<proc_fdinfo> fds(4096);
		const int got = proc_pidinfo(pids[i], PROC_PIDLISTFDS, 0, fds.data(),
		                             (int)(fds.size() * sizeof(proc_fdinfo)));
		for (int k = 0; k < got / (int)sizeof(proc_fdinfo); k++) {
			struct vnode_fdinfo file;
			if (fds[k].proc_fdtype == PROX_FDTYPE_VNODE &&
			    proc_pidfdinfo(pids[i], fds[k].proc_fd, PROC_PIDFDVNODEINFO, &file, sizeof(file)) == (int)sizeof(file) &&
			    file.pvi.vi_stat.vst_dev == (uint32_t)want.st_dev &&
			    file.pvi.vi_stat.vst_ino == want.st_ino && (file.pfi.fi_openflags & FWRITE))
				return pids[i];
		}
	}
	return 0;
}
#endif

const char *AtaImageHolder(const char *path)
{
#ifdef __APPLE__
	struct stat want;
	if (path && stat(path, &want) == 0) {
		if (attached_by_macos(want)) return "macos";
		if (const pid_t pid = engine_writing(path, want)) return pid == getpid() ? "self" : "mac";
	}
#else
	(void)path;
#endif
	// Released in the meantime, held by some other program, or not visible to this user.
	return "unknown";
}

bool AtaImageOpenOrQuit(NewWorldMachine &machine, AtaDrive drive, const char *path)
{
	bool in_use = false;
	if (drive == ATA_DRIVE_MASTER ? machine.OpenAtaBackend(path, &in_use)
	                              : machine.OpenAtaSlaveBackend(path, &in_use))
		return true;
	if (!in_use) return false;
	const char *holder = AtaImageHolder(path);
	const char *who = "another program is using it. Close that program";
	// The lookup sees an engine with the file open, not whose engine it is. It can be this same Mac.
	if (!strcmp(holder, "mac")) who = "another Mac, or an earlier run of this Mac that is still closing, "
	                                  "is using it. Shut that Mac down or wait for it to close";
	if (!strcmp(holder, "self")) who = "this Mac already uses it as its other disk. Remove one of the two";
	// An image attached without a volume does not show in the Finder.
	if (!strcmp(holder, "macos")) who = "macOS has it mounted or attached. Eject it in the Finder, or in "
	                                    "Disk Utility if the Finder does not show it";
	fprintf(stderr, "[ATA] IN-USE: holder=%s cannot open disk image '%s': %s, then start this Mac "
	        "again.\n", holder, path, who);
	/* Stop here. Booting on with an empty drive would show a Mac with no disk and hide the reason,
	 * and there is no retry: the user decides (maintainer, 2026-12-31). Exit 70 is the code the
	 * app reports as a deliberate stop; the default 0 would look like a normal shutdown. */
	NSSetFatalExitCode(70);
	QuitEmulator();
	return false;
}
