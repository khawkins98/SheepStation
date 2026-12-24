/*
 *  disk.h - Generic disk driver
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

#ifndef DISK_H
#define DISK_H

const int DiskRefNum = -63;				// Classic RefNum of driver (OldWorld install)
const uint16 DiskDriverFlags = 0x6f04;	// Driver flags

extern const uint8 DiskIcon[258];		// Icon data (copied to ROM by PatchROM())

extern uint32 DiskIconAddr;				// Icon address (Mac address space, set by PatchROM())

/* RefNum the .Disk driver is ACTUALLY installed at.
 *
 * #1010: the classic OldWorld install owns unit 62 (DiskRefNum, -63) and this
 * stays -63 there, so that path is byte-identical.  ExtFS, however, stamps
 * DiskRefNum onto its OWN drive-queue element (extfs.cpp) while owning no unit
 * table entry at all — a label that pointed at nothing while unit 62 was empty.
 * A supplementary NewWorld install therefore must NOT claim unit 62, or a
 * Device-Manager request routed by ExtFS's DQE refnum would land in DiskPrime
 * for a drive this driver does not own.  InstallDiskClassicNW() picks a free
 * unit and publishes it here; DiskOpen()/DiskStatus() report THIS value, so the
 * collision is removed by construction rather than by hoping nothing routes.
 */
extern int16 DiskDrvrRefNum;

extern void DiskInit(void);
extern void DiskExit(void);

/* Cumulative observation of the classic .Disk Prime path.  This is kept in
 * disk.h rather than the phase-ledger header because disk.cpp is also built by
 * frontends which do not provide NewSheep's Unix ledger. */
struct DiskIoProfileSnapshot {
	uint64 read_calls, write_calls;
	uint64 read_bytes, write_bytes;
	uint64 read_ns, write_ns;
	uint64 sequential_reads, sequential_writes;
	uint64 generation;
	/* The legacy driver owns one aggregate counter set. Consumers may claim
	 * per-source attribution only when this is exactly one. */
	uint32 open_drives;
	bool observer_armed, clock_valid;
};

extern void DiskCaptureIoProfileSnapshot(DiskIoProfileSnapshot *out);

extern void DiskInterrupt(void);
extern void ns_m18_disk_newworld_mount_tick(void);
extern void ns_m18_disk_newworld_mount_reset(void);
extern void ns_m18_disk_dump_boot_vcb_acceptance(void);

extern bool DiskMountVolume(void *fh);

/* #1010 supplementary-volume support, used by the NewWorld native-display call
 * site in rom_patches.cpp.  All three are no-ops with a distinguishable log when
 * they cannot do their work; none of them ever reports success it did not have. */

/* Open `path` and add it to this driver's drive list.  Safe both BEFORE the
 * driver is opened (DiskOpen() enumerates the list and _AddDrive()s it) and
 * after: DiskInstallPendingDrives() completes a late arrival.  This entry point
 * performs NO guest traps, so it may be called from any thread.
 * Returns false (and says why) on open failure or a duplicate attach. */
extern bool DiskAttachHostVolume(const char *path, bool read_only);

/* ---------------------------------------------------------------------------
 * #1012 runtime writable volumes.
 *
 * Three capabilities on top of #1011's install-once driver:
 *   - a volume may be attached and detached while the driver is OPEN;
 *   - a "host write window" may be opened on one volume, during which the guest
 *     is denied block access to it, so the host can rewrite the image;
 *   - every guest block access is serialised against the window.
 *
 * The window is only HALF the mechanism.  Opening it here does not unmount the
 * guest's volume, and a host write to a MOUNTED volume is unconditionally unsafe
 * (measured: 141 structural violations from a single 4 KB guest file create --
 * commit de9ff3733 "feat(disk): writable volumes for a running Mac").  The unmount is
 * driven by the File Manager from the idle seam in rom_patches.cpp, which owns
 * the whole sequence; this layer refuses guest I/O and nothing more.
 * ------------------------------------------------------------------------- */

/* A drive this driver presents, as the host sees it.  `drive` is 0 until the
 * drive has been added to the guest's drive queue. */
struct DiskVolumeState {
	char path[1024];
	int16 drive;
	uint32 num_blocks;
	bool read_only;			/* effective, i.e. after SysIsReadOnly() */
	bool installed;			/* DrvSts built and _AddDrive'd */
	bool host_window;		/* a host write window is open on it */
	bool disk_in_place;
	/* #169: the HOST backend holds a medium, read from the host file handle
	 * only.  disk_in_place above is read from the guest's DrvSts and is
	 * therefore false for any drive that has none yet, which includes a drive
	 * pre-attached for a snapshot restore before its driver is re-bound. */
	bool host_media_present;
};

extern int DiskVolumeCount(void);
extern bool DiskVolumeStateAt(int index, DiskVolumeState *out);
extern bool DiskVolumeStateForPath(const char *path, DiskVolumeState *out);
/* Read-only registration/VCB witnesses for the single-owner experiment. */
extern bool DiskRegisteredVolumesMatchRefNum(int16 refnum);
extern bool DiskBackendsAwaitFreshRegistration(void);
extern bool DiskFindMountedVolumeForPath(const char *path, int16 refnum,
                                        int16 *drive_out, char *name, unsigned name_size);
extern bool DiskFindExtfsVolume(int16 refnum, int16 *drive_out, char *name, unsigned name_size);


/* True once DiskOpen() has run, i.e. the guest's Device Manager holds this
 * driver open and a runtime attach can be completed. */
extern bool DiskDriverIsOpen(void);

/* Reconnect an already verified open guest driver without replaying DiskOpen. */
extern bool DiskRestoreEmptyDriver(int16 refnum);

/* #169: reconnect the open guest driver at `refnum` (its DCE at `dce`) to the
 * ONE host volume attached before a snapshot restore, without replaying
 * DiskOpen.  Reads guest RAM only: no trap and no guest write, so it is safe
 * before the restored guest has executed anything.
 *
 * Refuses, changing nothing and saying why in `err`, unless the driver is
 * closed on the host side, exactly one backend is attached and unregistered,
 * exactly one OCCUPIED non-ExtFS drive queue element carries `refnum` (ExtFS's
 * Unix element and the empty element a detach leaves are not candidates), and
 * that element's installed/in-place/write-protect/size fields agree with the
 * host file.  Any guest byte that cannot be resolved also refuses.
 *
 * DELIBERATE BOUND: one backend.  A snapshot records no host identity per
 * drive queue element, so pairing several elements with several files would
 * be a guess.
 *
 * What agreement does NOT establish: that the file holds
 * the same bytes the guest last saw; the snapshot's own sha256 check
 * (VmSnapshotVerifyCompat) owns that and runs before this. */
extern bool DiskRestoreBindDriver(int16 refnum, uint32 dce, char *err, unsigned err_size);

/* #169: read guest memory at a Mac OS LOGICAL address correctly from any of
 * the contexts the disk layer is called in: the CPU thread inside an HLE
 * translation scope (ordinary translated accessor), the CPU thread outside one
 * (restore completion), or another thread (RPC, save).  Returns false, with
 * `out` unspecified, if any byte cannot be resolved; never falls back to a
 * flat read.  Reason and limits are with the definition. */
extern bool DiskRestoreReadGuest(uint32 addr, uint8 *out, uint32 len);

/* #3360: Clear guest-side .Disk driver open/accRun latches on same-PID Restart
 * (when guest RAM and the Unit Table are wiped) without touching host-side
 * attached volume descriptors. When clear_relocated_icon is true (NewWorld,
 * sony_offset == 0), also zeroes DiskIconAddr so Gen-2 DiskRelocateIcon()
 * allocates a fresh icon block instead of reusing a wiped guest RAM address;
 * OldWorld (sony_offset != 0) keeps its ROM-resident DiskIconAddr intact. */
extern void DiskResetGuestDriverState(bool clear_relocated_icon);

/* Build the DrvSts, _AddDrive and post the diskEvt for every attached drive that
 * does not have one yet.  ENTERS 68k TRAPS: call only from the idle seam, never
 * from an RPC thread.  Returns the number of drives it completed. */
extern int DiskInstallPendingDrives(void);

/* Remove an attached volume.  REFUSES (returns false, `*live_vcb_out` true) when
 * a VCB still names its drive -- the caller must unmount first, because pulling
 * a drive queue element out from under a mounted volume is the corruption this
 * whole feature is trying to avoid.  ENTERS 68k TRAPS: idle seam only. */
extern bool DiskDetachHostVolume(const char *path, bool *live_vcb_out);

/* Re-present a drive: re-read the host file's geometry, re-assert
 * dsDiskInPlace, and retire the exact (drive, DiskDrvrRefNum) #332 episode.
 * This function neither posts diskEvt nor mounts. The writable-volume RPC
 * window-close owner follows it with guest PBMountVol; standalone callers do
 * not thereby mount. If no VCB appears, #332's existing guarded, bounded queue
 * walk is the separate diskEvt fallback.
 *
 * B5: this is deliberately NOT eject-then-insert.  DiskControl(7) clears
 * dsDiskInPlace and nothing re-asserts it, after which every PBMountVol on this
 * driver returns -65 for the rest of the boot (measured).
 * ENTERS 68k TRAPS: idle seam only.  Returns false if `drive` is not ours. */
extern bool DiskRepresentDrive(int16 drive);

/* Open or close the host write window on `drive`.  While it is open DiskPrime()
 * refuses every request for that drive with offLinErr and counts the refusal,
 * and the 1 Hz mount pass leaves the drive alone.  No guest traps; any thread. */
extern bool DiskSetHostWriteWindow(int16 drive, bool open);

/* Guest block requests refused because a host write window was open.  Expected
 * to be 0 in a correct sequence (the volume is unmounted first); a non-zero
 * count is the measurement that says otherwise. */
extern uint64 DiskHostWindowRefusals(void);

/* Serialise a host-side write to an attached image against DiskPrime().  Held
 * across the caller's whole write.  Recursive acquisition is NOT supported. */
extern void DiskBlockIoLock(void);
extern void DiskBlockIoUnlock(void);

/* Find the mounted volume on `drive` (rather than by refnum -- every volume this
 * driver presents shares one refnum, so a by-refnum lookup answers for whichever
 * mounted first). Returns true and fills the name when a VCB names that drive. */
extern bool DiskFindVolumeForDrive(int16 drive, char *name, unsigned name_size);

/* Copy DiskIcon[] into guest system heap and publish it as DiskIconAddr.
 * PatchROM() only does this inside `if (sony_offset)`, and sony_offset is forced
 * to 0 on the NewWorld native-display profile, so DiskControl(22) would otherwise
 * hand the Finder a NULL pointer and the volume mounts with an empty icon box.
 * Idempotent; returns the address, or 0 if it could not be allocated. */
extern uint32 DiskRelocateIcon(void);

/* Number of mounted HFS volumes in the guest's VCB queue, or -1 when the queue
 * head cannot be read (NOT a measured zero).  Used as the readiness signal for
 * the deferred install: a guest with a mounted boot volume is running its File
 * Manager and its Device Manager. */
extern int DiskGuestHfsVolumeCount(void);

/* Read-only, bounded walk of the guest's drive and volume queues, logged with a
 * caller-supplied tag.  This is how a gate observes that our drive was added
 * WITHOUT Apple's entries changing: the same walk runs before and after the
 * install and the two dumps are compared.  Never writes guest memory, never
 * enters a 68k trap, and says "CANNOT MEASURE" rather than printing an empty
 * queue when a head pointer is unreadable. */
extern void DiskDumpVolumeQueues(const char *tag);

/* Find the mounted volume owned by `refnum`.  Returns true and fills the drive
 * number and the volume name when one exists; false when it does not yet, or
 * when the VCB queue cannot be read. `name` is always NUL-terminated. */
extern bool DiskFindVolumeForRefNum(int16 refnum, int16 *drive_out,
                                    char *name, unsigned name_size);

/* #2847 option (ii): totals of guest block requests DiskPrime() served (completed
 * reads/writes and their bytes), across every drive this backend owns.  Lets a run
 * say the HLE path actually moved the boot volume's bytes, not just that a DQE
 * exists.  Read on the guest thread; plain counters, observation only. */
extern void DiskPrimeTotals(uint64 *reads, uint64 *writes, uint64 *bytes);

/* #2847 option (ii): print the next `max_lines` driver calls ([II-DISK-IO]); observation only. */
extern void DiskIoTraceArm(int max_lines);
/* #2847 option (ii): answer DriverGestalt 'boot' with statusErr (see disk.cpp for why). */
extern void DiskDeclineBootGestalt(bool decline);
/* #2847 option (ii) follow-up: StartLib boot-drive identity block (0 = off); when set, .Disk
 * answers DriverGestalt 'nmrg'/'dvrf'/'ofpt' and reports 'intf' as 'ata ' (see disk.cpp). */
extern void DiskSetStartLibIdentity(uint32 regentry_ptr);
/* #1621 S3 review gap 3 (B-prime): stage a Prime whose guest buffer the predicate says is not
 * one physically contiguous span (installed by NS_M18_XLATE's arming only); count of staged. */
extern void DiskSetSpanStagingHook(bool (*needs_staging)(uint32_t, uint32_t));
extern uint64 DiskPrimeSpanStaged(void);

/* #1650: arm the .Disk call census (every Prime/Control/Status the backend answers, keyed by
 * kind, ioVRefNum, csCode and result) and name the drive whose counts the exit summary
 * singles out.  Observation only.  Idempotent; printed once at DiskExit()/exit. */
extern void DiskCallCensusArm(int16 watch_drive);

/* #1650: true (and the drive number) when a drive-queue element carries `refnum`.
 * Bounded read-only walk; false also when the queue head cannot be read. */
extern bool DiskFindDriveQueueRefNum(int16 refnum, int16 *drive_out);

extern int16 DiskOpen(uint32 pb, uint32 dce);
extern int16 DiskPrime(uint32 pb, uint32 dce);
extern int16 DiskControl(uint32 pb, uint32 dce);
extern int16 DiskStatus(uint32 pb, uint32 dce);

#endif
