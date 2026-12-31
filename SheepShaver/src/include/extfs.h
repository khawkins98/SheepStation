/*
 *  extfs.h - MacOS file system for access native file system access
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

#ifndef EXTFS_H
#define EXTFS_H

extern void ExtFSInit(void);
extern void ExtFSExit(void);
extern void ExtFSResetForRestart(void);

extern void ss_extfs_note_handle_open(void);
extern void ss_extfs_note_handle_close(void);
extern void ss_extfs_reset_open_handles(void);
extern bool ss_extfs_has_open_handles(void);
extern bool ss_extfs_save_cnids(uint8 *buf, size_t cap, size_t *out_len);
extern bool ss_extfs_load_cnids(const uint8 *buf, size_t len);

// Multi-root live-mount API (NewSheep#3735; UX ref: insidegui/VirtualBuddy ff855c2808)
struct ExtFSMountRootInfo {
	uint32 cnid;
	char name[32];
	char path[1024];
	bool read_only;
	int32 open_handles;
};
extern bool ss_extfs_has_roots(void);
extern bool ss_extfs_has_writable_root(void);
extern bool ss_extfs_is_mounted(void);
extern bool ss_extfs_is_virtual_root(void);
extern const char *ss_extfs_primary_path(void);
extern size_t ss_extfs_list_roots(ExtFSMountRootInfo *out, size_t max_entries);
extern size_t ss_extfs_get_snapshot(bool *out_mounted, bool *out_virtual_root,
                                    char *primary_buf, size_t primary_cap,
                                    ExtFSMountRootInfo *out, size_t max_entries);
extern bool ss_extfs_add_root(const char *host_path, const char *label, bool read_only,
                              ExtFSMountRootInfo *out_info, char *err_buf, size_t err_cap);
extern bool ss_extfs_remove_root(const char *host_path, uint32 *out_cnid,
                                 char *err_buf, size_t err_cap);

// Optional guard wired at startup by rpc_server.cpp so writable root addition
// checks and commits under the guest-agent bridge reservation lock (g_bridge.mu
// -> g_extfs_mutex), keeping standalone extfs test slices decoupled.
typedef bool (*ExtFSWritableCommitFn)(void *opaque);
typedef bool (*ExtFSWritableAddGuardFn)(ExtFSWritableCommitFn commit, void *opaque,
                                        char *err_buf, size_t err_cap);
inline ExtFSWritableAddGuardFn &ss_extfs_writable_add_guard_slot(void)
{
	static ExtFSWritableAddGuardFn fn = nullptr;
	return fn;
}

extern bool InstallExtFS(void);
// #38: refnum InstallExtFS() stamps on the Unix drive-queue element. DiskRefNum (-63)
// unless a verified single-owner .Disk is installed elsewhere (rom_patches.cpp).
extern int16 ExtFSUnixDriveRefNum(void);

extern int16 ExtFSComm(uint16 message, uint32 paramBlock, uint32 globalsPtr);
extern int16 ExtFSHFS(uint32 vcb, uint16 selectCode, uint32 paramBlock, uint32 globalsPtr, int16 fsid);

// Diagnostic only. Begin runs after the EmulOp stack admission; it separately
// proves only selector-specific PB/name fields. End records refused writeback.
struct ExtFSSaveTraceCall { uint32 id, previous, pb; uint16 selector; };
extern ExtFSSaveTraceCall ExtFSSaveTraceBegin(uint32 vcb, uint16 selector, uint32 pb, int16 fsid);
extern void ExtFSSaveTraceEnd(ExtFSSaveTraceCall call, int16 result, bool written);
extern void ExtFSSaveTraceControl(int action, uint32 token, const char *leaf, char *reply, size_t size);

// System specific and internal functions/data
extern void extfs_init(void);
extern void extfs_exit(void);
extern void add_path_component(char *path, const char *component);
extern void get_finfo(const char *path, uint32 finfo, uint32 fxinfo, bool is_dir);
extern void set_finfo(const char *path, uint32 finfo, uint32 fxinfo, bool is_dir);
extern void extfs_set_dates(const char *path, uint32_t cr_date, uint32_t mod_date);
extern int64_t get_rfork_size(const char *path);
extern int open_rfork(const char *path, int flag);
extern void close_rfork(const char *path, int fd);
extern void get_finfo_at(int parent_fd, const char *leaf, uint32 finfo, uint32 fxinfo, bool is_dir);
extern void set_finfo_at(int parent_fd, const char *leaf, uint32 finfo, uint32 fxinfo, bool is_dir);
extern void extfs_set_dates_at(int parent_fd, const char *leaf, uint32_t cr_date, uint32_t mod_date);
extern int64_t get_rfork_size_at(int parent_fd, const char *leaf);
extern int open_rfork_at(int parent_fd, const char *leaf, int flag);
extern ssize_t extfs_read(int fd, void *buffer, size_t length);
extern ssize_t extfs_write(int fd, void *buffer, size_t length);
extern bool extfs_remove(const char *path);
extern bool extfs_remove_at(int parent_fd, const char *leaf);
extern bool extfs_rename(const char *old_path, const char *new_path);
extern bool extfs_rename_at(int old_parent_fd, const char *old_leaf, int new_parent_fd, const char *new_leaf);
extern const char *host_encoding_to_macroman(const char *filename); // What if the guest OS is using MacJapanese or MacArabic? Oh well...
extern const char *macroman_to_host_encoding(const char *filename); // What if the guest OS is using MacJapanese or MacArabic? Oh well...

// Maximum length of full path name
const int MAX_PATH_LENGTH = 1024;

#endif
