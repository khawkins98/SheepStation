/*
 *  rom_patches.h - ROM patches
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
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

#ifndef ROM_PATCHES_H
#define ROM_PATCHES_H

// ROM types
enum {
	ROMTYPE_TNT,
	ROMTYPE_ALCHEMY,
	ROMTYPE_ZANZIBAR,
	ROMTYPE_GAZELLE,
	ROMTYPE_GOSSAMER,
	ROMTYPE_NEWWORLD
};
extern int ROMType;

extern bool DecodeROM(uint8 *data, uint32 size);
extern bool PatchROM(void);
/* True only when PatchROM refused a recognized default-off research identity.
 * The platform launcher uses this to leave before the normal guest teardown,
 * whose lifecycle prerequisites have not been established yet. */
extern bool RomCompatLaunchRefused(void);
/* Runtime capabilities are published only after an exact admitted identity's
 * sealed plan, private image, and runtime manifest have all committed.  Keep
 * semantic exceptions behind these capabilities so an identity match alone
 * can never enable behavior after a later plan/refusal failure. */
enum RomCompatRuntimeCapability {
	ROM_COMPAT_RUNTIME_MP_POOL_FLAT_PAGE_INVERSE = 0,
	ROM_COMPAT_RUNTIME_DIRECT_EXTERNAL_INT_RFI
};
extern bool RomCompatRuntimeHasCapability(RomCompatRuntimeCapability capability);
/* Return the exact relocated ExternalInt6 publication rfi for the committed
 * runtime schema.  False means the family uses the generic reload-tail seam. */
extern bool RomCompatDirectExternalIntRfiPC(uint32 *rfi_pc);
/* Compatibility query retained for family-specific diagnostics and older
 * consumers.  Like the capability API, it is false until sealed commit. */
extern bool RomCompatIsV0213(void);
/* True only for the exact v02.27 manifest row after the same sealed plan,
 * private-image, and runtime-manifest publication as every capability above.
 * The earlier ROM identity bind is input evidence, never runtime authority. */
extern bool RomCompatIsV0227(void);
/* Same sealed post-commit authority, restricted to the exact v02.24 manifest
 * row -- the NanoKernel family the Mac OS 9.2.1 boot medium's ROM carries. */
extern bool RomCompatIsV0224(void);
/* Same sealed post-commit authority, restricted to the exact v02.28 manifest
 * row used by the primary supported Mac OS 9.2 ROM. */
extern bool RomCompatIsV0228(void);
enum RomCompatParityProbeStatus {
	ROM_COMPAT_PARITY_INACTIVE = 0,
	ROM_COMPAT_PARITY_REJECTED,
	ROM_COMPAT_PARITY_FAILED,
	ROM_COMPAT_PARITY_MATCHED
};
// True only after the explicit NS_ROM_COMPAT_PARITY diagnostic has compared
// all 4 MiB at the four-modeled-mutator boundary with the sealed private result.
extern bool RomCompatParityProbeCompleted(void);
extern RomCompatParityProbeStatus RomCompatParityProbeStatusValue(void);
/* Runtime recipe for the Trampoline-expanded copy of the sealed plan's
 * `nk-fe0a-selector-0a` site. PatchROM publishes this only after the exact
 * identity plan commits. The expected words are the immutable decoded-source
 * preimage; callers must refuse every mismatch. */
extern bool RomCompatRelocatedV2PRecipe(uint32 *decoded_offset,
	                                    uint32 expected_words[3]);
/* Arena PCs for the versioned relocated-68k-emulator EmulOp bridge.  These
 * are published from exact-one schemas in the sealed Trampoline plan only
 * after the production transaction commits. */
extern bool RomCompatEmulOpBridgeRecipe(uint32 *raise_pc, uint32 *loop_top_pc);
/* The static EmulatorCode image at decoded-ROM offset 0x360000 (0x20000 bytes) is relocated
 * to LA_EmulatorCode 0x68060000 in the arena; the EmulOp bridge PCs are derived from it. */
static const uint32 kEmulatorCodeRomOffset = 0x360000, kEmulatorCodeSize = 0x20000;
static const uint32 kEmulatorCodeArenaBase = 0x68060000;
extern void InstallDrivers(void);

// #334 NewWorld HLE/native ADB compatibility seam. Returns the guest address
// of the guarded ROM-resident pure-68k callback adapter installed by
// PatchROM(), or 0 when the bridge is disabled or the supported ROM signature
// did not match.
extern uint32 ADBHLECompletionProc(void);

// Guest address of the sealed ROM's signature-resolved native Cuda completion
// veneer. The HLE/native input bridge uses this to validate the live request
// slot without repeating a ROM-family offset.
extern uint32 ADBNativeCompletionProc(void);

// Signature-derived DR r24 value for the authentic NewWorld ROM instruction
// `addq.l #1,$16a`. Zero means the signature was absent or the classic handler
// was patched, in which case the host Ticks fallback must remain active.
extern uint32 g_guest_ticks_instruction_r24;
extern void ns_publish_guest_ticks_producer(uint32 r24);   /* #2927 C4 3a: write + route bit */
/* #2851 PK-8: the newclassic Egret ($A092) veneer, patched to OP_POWEROFF+rts so a
 * guest POWERDOWN reaches the host; 0 on every other profile. */
extern uint32 g_pk_egret_veneer;
extern uint32 g_pk_cuda_send;   /* the newclassic Cuda send primitive (0x9bfa), same treatment */

// #194 disk-load substrate, Path-1 classic .Disk producer (NS_M18_DISK_CLASSIC,
// NewWorld-only, default OFF). Installs ONLY the classic synchronous .Disk driver so the
// guest's own ROM Device-Manager Open runs _AddDrive to build the Drive Queue [0x308]
// (poke-immune: real ROM writer, not a host store). Relocates the .Disk EMUL_OP stub AND
// the DiskIcon[] blob into guest RAM when sony_offset==0 (9.0.1 parcels have no ROM stub
// slot, and PatchROM's icon copy is inside the same `if`). Claims a FREE unit table slot
// rather than DiskRefNum, so it cannot collide with the label ExtFS stamps on its own DQE.
// Returns the guest address of the installed stub, or 0 on skip/failure.
// PR #211 (https://github.com/khawkins98/NewSheep/pull/211); issues #194, #1009, #1010.
extern uint32 InstallDiskClassicNW(void);

// #1010: the NewWorld native-display call site for the above, driven from the Process
// Manager idle seam (emul_op.cpp's ns_idle_time_service, beside the #332 mount producer).
// One-shot; entirely inert unless NS_M18_DISK_CLASSIC is set AND NS_M18_DISK_CLASSIC_IMAGE
// names a host HFS image. Issue #1010; evidence in #1009's third comment.
extern void ns_disk_classic_snapshot_restored(void);
// #169: restoring a session saved with a Work Disk.  preattach opens the image
// the launch environment names (host only, any thread) so the snapshot's disk
// inventory check can see it: 1 attached, 0 no image named, -1 open failed.
// bind reconnects it to the driver already open in the restored guest's RAM
// (reads guest RAM through the page-resolving reader, no traps; CPU thread, at
// restore completion) and reports why it could not in `err`.  A bind failure
// must fail the restore: the idle tick never binds and never installs over it.
extern int ns_disk_classic_restore_preattach(void);
extern bool ns_disk_classic_restore_bind(char *err, unsigned err_size);
extern void ns_disk_classic_nw_install_tick(void);

// #2847 option (ii) D0: boot-time .Disk HLE serving the boot disk (NS_II_BOOT_DISK_HLE,
// default OFF, research only; see rom_patches.cpp "#2847 option (ii)"). When armed, the
// image named by NS_M18_ATA_IMAGE is handed to the classic .Disk driver instead of the ATA
// model, and a 68k seam after the genuine 0x500009c4 driver/display routine installs it.
//   NsIiBootDiskHleArmed()     the gate (NewWorld profile + NS_II_BOOT_DISK_HLE=1)
//   NsIiBootDiskPatchSeam()    PatchROM, after the sealed plan commits; fail-closed
//   NsIiBootDiskSeamOwnsInstallDriversOp()  true once the seam is written
//   NsIiBootDiskInstall()      the seam's EMUL_OP body (MODE_EMUL_OP, nested traps)
//   NsIiBootDiskReceiptTick()  idle seam: one post-[READY] boot-volume receipt
extern bool NsIiBootDiskHleArmed(void);
extern void NsIiBootDiskPatchSeam(void);
extern bool NsIiBootDiskSeamOwnsInstallDriversOp(void);
extern void NsIiBootDiskInstall(void);
/* #2847 (ii) follow-up: the StartLib-identity seam stub (0x30 bytes) is live, and the guest
 * address of its lookup block the OP_INSTALL_DRIVERS EMUL_OP returns in a0 (0 = none). */
extern bool NsIiBootDiskStartLibStub(void);
extern uint32 NsIiBootDiskStartLibBlock(void);
extern void NsIiBootDiskReceiptTick(bool ready);
/* #1650: install .Disk at unit 62 once ExtFS has mounted (NS_EXTFS_DISK_UNIT62, NewWorld default on).
 * Idle seam only; `extfs_mounted` is the NewWorld ExtFS idle install's own verdict.
 * #3360: ns_extfs_disk_unit62_reset() clears per-generation state on same-PID Restart so Gen-2's
 * fresh InstallExtFS() mount re-arms unit-62 backing instead of leaving drive -63 unbacked. */
extern void ns_extfs_disk_unit62_tick(bool extfs_mounted);
extern void ns_extfs_disk_unit62_reset(void);
/* Default-off, exact 9.2.2/v02.28 experiment. Read-only owner admission (no
 * guest traps); WAIT and FAILED both leave Unix unpublished. */
extern bool ns_shared_disk_owner_requested(void);
extern uint32 ns_shared_disk_owner_generation(void);
extern int ns_shared_disk_owner_status(uint16 sysv);


// #1012 runtime writable volumes.  The RPC layer (main_unix.cpp) may not enter the
// guest itself -- it runs on the video refresh thread, and every guest trap here has
// to happen on the Process Manager idle seam.  So it posts a request and waits, and
// ns_disk_volume_service_tick() owns it after the idle opcode has produced its
// normal result. Exact v02.28 mounts resume as guest code before that continuation;
// the other volume primitives retain their nested idle-seam calls.
//
// The outcomes are the product contract, not debug text: SiliconSheep decides what to
// tell the user from them, and B1 (an open file blocks the unmount) has to be
// distinguishable from every other failure.
enum NsVolumeOutcome {
	NS_VOL_OK = 0,			// attached / detached / granted / re-presented
	NS_VOL_ALREADY,			// idempotent no-op: already attached, or window already open
	NS_VOL_NOT_ATTACHED,	// no volume is attached under that path
	NS_VOL_OPEN_FAILED,		// the host image could not be opened
	NS_VOL_BAD_PATH,		// empty path
	NS_VOL_NOT_INSTALLED,	// the .Disk driver is not open; nothing can be attached
	NS_VOL_BUSY,			// B1: PBUnmountVol returned -47 fBsyErr. The host write is REFUSED.
	NS_VOL_UNMOUNT_FAILED,	// PBUnmountVol failed for another reason
	NS_VOL_NO_DRIVE,		// attached but never made it into the drive queue
	NS_VOL_WINDOW_NOT_OPEN,	// close asked for on a volume with no open window
	NS_VOL_TIMEOUT,			// the idle seam did not run the request in time
	NS_VOL_QUEUE_FULL		// too many requests already in flight
};

struct NsVolumeResult {
	NsVolumeOutcome outcome;
	int16 drive;			// 0 when the volume has no drive queue entry
	int16 os_err;			// the File Manager's own error, 0 when none was taken
	bool was_mounted;		// window open: did a VCB have to be unmounted?
	uint32 num_blocks;
	uint32 elapsed_ms;		// measured at the seam, so a cost claim has a site
	char volume_name[32];	// the guest's name for it, empty when not mounted
	uint64 request_id;		// transport identity; never reused during this process
	uint64 enqueue_idle;		// independent idle-seam generation at publication
	uint64 dequeue_idle;		// zero means the seam never took ownership
	int16 mailbox_slot;		// exact slot owned by this request, -1 before enqueue
	bool mailbox_completed;	// execution produced this result
	bool mailbox_cleaned;		// the exact slot was released or cancellation recorded
	const char *loss_boundary;	// none | not-serviced | serviced-without-completion
};

extern const char *NsVolumeOutcomeName(NsVolumeOutcome outcome);

// All four block the calling thread until the idle seam has run the request or
// `timeout_ms` elapses (then NS_VOL_TIMEOUT).  Safe from any thread.
extern void NsVolumeRequestAttach(uint64 request_id, const char *path, bool read_only, unsigned timeout_ms,
                                  NsVolumeResult *out);
extern void NsVolumeRequestDetach(uint64 request_id, const char *path, unsigned timeout_ms,
                                  NsVolumeResult *out);
// PBUnmountVol, then deny the guest block access.  NS_VOL_BUSY means an application
// holds a file open: the host write must be refused and explained, never forced.
extern void NsVolumeRequestWindowOpen(uint64 request_id, const char *path, unsigned timeout_ms,
                                      NsVolumeResult *out);
// Re-present: re-read geometry and re-assert dsDiskInPlace; DiskRepresentDrive()
// neither posts diskEvt nor mounts. This RPC owner then asks guest PBMountVol;
// standalone DiskRepresentDrive() callers do not thereby mount. If no VCB appears,
// #332's existing guarded, bounded queue walk is the separate diskEvt fallback.
// B5: never eject-then-insert.
extern void NsVolumeRequestWindowClose(uint64 request_id, const char *path, unsigned timeout_ms,
                                       NsVolumeResult *out);

struct M68kRegisters;
extern void ns_disk_volume_service_tick(M68kRegisters *r);
extern void ns_disk_volume_mount_step(M68kRegisters *r);
extern void ns_disk_volume_mount_reset(void);

// #1012 gate instrument, DEFAULT OFF (NS_M18_DISK_VOLUME_PROBE_DIR). A file-based
// channel that asks the GUEST's own File Manager what it can see on one of our
// volumes, and can hold a file open so boundary B1 can be exercised on demand.
// Two acceptance criteria are statements about the guest's view and cannot be
// measured from the host; this is how they are measured.
extern void ns_disk_volume_probe_tick(void);

extern void AddSifter(uint32 type, int16 id);
extern bool FindSifter(uint32 type, int16 id);

extern void ns_soundin_newworld_install_reset(void);
extern void ns_soundin_newworld_install_tick(M68kRegisters *r);

#endif
