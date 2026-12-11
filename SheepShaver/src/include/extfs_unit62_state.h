/*
 *  extfs_unit62_state.h - pure decision + census logic for NS_EXTFS_DISK_UNIT62 (#1650)
 *
 *  Header-only and free of guest-memory access so the admission rules and the call
 *  census can be unit-tested (extfs_unit62_state_test.cpp) without an emulator.
 *
 *  THE INVARIANT THIS SERVES.  Upstream SheepShaver (cebix rom_patches.cpp InstallDrivers)
 *  installs and opens `.Disk` at DiskRefNum (-63, unit 62) on every boot, and ExtFS stamps
 *  that same refNum onto its drive-queue element.  So upstream never has a drive-queue
 *  element whose refNum names an empty Unit Table slot.  NewSheep's NewWorld path skips the
 *  classic InstallDrivers() (#42), so unit 62 is empty while ExtFS's drive 1 still says -63.
 *  Mac OS code that walks the drive queue and dereferences UTableBase[unit] without a nil
 *  check (System gpch 16 at 002d517c; File Manager flush helper 001e1ece) then reads through
 *  address 0.  Whether that is benign depends on heap layout: with NS_ROM_RUN_DIAGS the host
 *  SIGSEGVs at shutdown (#1639, #1650).
 */

#ifndef EXTFS_UNIT62_STATE_H
#define EXTFS_UNIT62_STATE_H

#include <stdint.h>

/* Everything the install decision reads, gathered by the caller from guest memory and
 * host state.  Kept as plain values so each refusal can be tested. */
struct NsUnit62Inputs {
	bool gate_on;				/* NS_EXTFS_DISK_UNIT62=1 */
	bool newworld;				/* MachineProfileIsNewWorld() */
	bool extfs_mounted;			/* the NewWorld ExtFS idle install reported mounted */
	bool utable_readable;		/* UTableBase != 0 and UnitNtryCnt in (0, 512] */
	uint32_t unit_count;		/* UnitNtryCnt */
	uint32_t unit62_handle;		/* UTableBase[62], 0 = empty */
	bool extfs_dqe_found;		/* a drive-queue element with dQRefNum == -63 exists */
	bool disk_driver_open;		/* DiskDriverIsOpen(): some .Disk instance already opened */
	int disk_volume_count;		/* drives the host .Disk backend holds (DiskVolumeCount) */
	bool classic_path_armed;	/* NS_M18_DISK_CLASSIC idle install will run on this boot */
	bool coherent_vmon_active;	/* ns_coherent_vmon_active (Coherent VM-on); receipt only, never refuses */
	bool newclassic;			/* MachineProfileIsNewClassic() (#3737); kept last so {} defaults false */
};

enum NsUnit62Verdict {
	NS_UNIT62_OFF = 0,				/* gate not set: do nothing, print nothing */
	NS_UNIT62_NOT_NEWWORLD,			/* OldWorld runs the full classic InstallDrivers() */
	NS_UNIT62_WAIT_EXTFS,			/* ExtFS not mounted (yet); keep waiting */
	NS_UNIT62_REFUSE_UTABLE,		/* unit table unreadable or too small to have unit 62 */
	NS_UNIT62_ALREADY_LIVE,			/* unit 62 already has a DCE: the invariant holds already */
	NS_UNIT62_REFUSE_NO_DQE,		/* no drive-queue element names -63: nothing to back */
	NS_UNIT62_REFUSE_CLASSIC,		/* the #1010 supplementary .Disk owns the backend */
	NS_UNIT62_REFUSE_DRIVES,		/* the backend holds drives; Open would _AddDrive them */
	NS_UNIT62_INSTALL
};

/* Admission.  Order matters only for which reason is printed; every refusal is fail-closed.
 *
 * WHY REFUSE WHEN THE BACKEND HOLDS DRIVES OR ANOTHER .Disk IS OPEN.  disk.cpp keeps ONE
 * drive list and ONE DiskDrvrRefNum for every .Disk DCE.  DiskOpen() _AddDrive()s every
 * drive in that list, so opening a second instance would put the same host image in the
 * drive queue twice (two mounts of one writable image - the corruption class measured under
 * #1012).  Restricting the install to an EMPTY backend is also what makes the fix safe: a
 * .Disk that owns no drives answers every drive-specific Prime/Control/Status with nsDrvErr
 * (disk.cpp get_drive_info), so a request routed by ExtFS's -63 label cannot reach data.
 * What this does NOT establish: that a volume attached LATER over the #1012 RPC is safe to
 * serve from unit 62; that path is not measured with this gate on. */
static inline NsUnit62Verdict ns_unit62_decide(const NsUnit62Inputs &in)
{
	if (!in.gate_on)
		return NS_UNIT62_OFF;
	if (!in.newworld && !in.newclassic)
		return NS_UNIT62_NOT_NEWWORLD;
	if (!in.extfs_mounted)
		return NS_UNIT62_WAIT_EXTFS;
	if (!in.utable_readable || in.unit_count <= 62)
		return NS_UNIT62_REFUSE_UTABLE;
	if (in.unit62_handle != 0)
		return NS_UNIT62_ALREADY_LIVE;
	if (!in.extfs_dqe_found)
		return NS_UNIT62_REFUSE_NO_DQE;
	if (in.classic_path_armed)
		return NS_UNIT62_REFUSE_CLASSIC;
	if (in.disk_driver_open || in.disk_volume_count != 0)
		return NS_UNIT62_REFUSE_DRIVES;
	/* Coherent VM-on must INSTALL (#3494): refusing it left ExtFS drive -63 with no
	 * unit-62 driver and stalled Mac OS 9.2.2 Shut Down before POWERDOWN. Routed VM-on
	 * (which previously refused here, #2071) was retired in #2871 Phase C. */
	return NS_UNIT62_INSTALL;
}

/* #3737: On New Classic, the boot .Disk seam (NsIiBootDiskInstall) runs before Finder/ExtFS
 * and installs the single .Disk instance. Claiming DiskRefNum (-63, unit 62) at boot when
 * unit 62 is free preserves upstream's single-driver unit-62 invariant without opening a
 * second .Disk DCE or touching shared/extfs.cpp. NewWorld keeps InstallDiskClassicNW(). */
static inline bool ns_unit62_use_boot_disk_refnum(bool newclassic,
                                                 bool utable_readable,
                                                 uint32_t unit_count,
                                                 uint32_t unit62_handle)
{
	return newclassic && utable_readable && unit_count > 62 && unit62_handle == 0;
}

/* #3737: Idle-time InstallExtFS() admission. NewWorld keeps its existing idle-time mount path
 * unchanged (unit 62 may still be filled afterwards by ns_extfs_disk_unit62_tick()). New
 * Classic admits InstallExtFS() only when unit 62 is already backed by a live DCE (normally
 * the boot .Disk claimed via ns_unit62_use_boot_disk_refnum), failing closed otherwise so
 * Shut Down cannot dereference an empty UTableBase[62] for drive -63. OldWorld keeps its
 * classic .Sony accRun path. */
static inline bool ns_extfs_idle_install_admit(bool newworld,
                                               bool newclassic,
                                               bool extfs_configured,
                                               bool boot_emitted,
                                               bool utable_readable,
                                               uint32_t unit_count,
                                               uint32_t unit62_handle)
{
	if (!extfs_configured || !boot_emitted)
		return false;
	if (newworld)
		return true;
	if (newclassic)
		return utable_readable && unit_count > 62 && unit62_handle != 0;
	return false;
}

static inline const char *ns_unit62_verdict_name(NsUnit62Verdict v)
{
	switch (v) {
	case NS_UNIT62_OFF:            return "OFF";
	case NS_UNIT62_NOT_NEWWORLD:   return "NOT-NEWWORLD";
	case NS_UNIT62_WAIT_EXTFS:     return "WAIT-EXTFS";
	case NS_UNIT62_REFUSE_UTABLE:  return "REFUSED-UTABLE-UNREADABLE";
	case NS_UNIT62_ALREADY_LIVE:   return "SKIPPED-UNIT62-ALREADY-LIVE";
	case NS_UNIT62_REFUSE_NO_DQE:  return "REFUSED-NO-EXTFS-DQE";
	case NS_UNIT62_REFUSE_CLASSIC: return "REFUSED-DISK-CLASSIC-ARMED";
	case NS_UNIT62_REFUSE_DRIVES:  return "REFUSED-DISK-BACKEND-NOT-EMPTY";
	case NS_UNIT62_INSTALL:        return "INSTALL";
	}
	return "?";
}

/* Does this final verdict leave ExtFS's -63 drive with no DCE in unit 62?  If so, the #1858
 * hardware word at [$0] (NS_LOWMEM_ZERO_CANONICAL) must go back to the historical reseed.
 *
 * WHY (technical).  The System's Shut Down .EDisk drive-queue walk dereferences the Unit
 * Table entry of every drive without a nil check (#1909).  For ExtFS's drive that entry is
 * unit 62; when it is empty the walk reads through [$0], and with [$0] = 0xFFC10000 it takes
 * the ROM bytes "Entr" (0x456e7472) as a DCE pointer and faults at 0x456e7484.  Measured on
 * the classic-armed refusal (#2298: `e2e-hle-disk` ON arm, host SIGSEGV r17=456e7484 in the
 * Shut Down dialog; the classic .Disk took unit 95, not 62).
 * WHY (plain).  Giving address 0 the real Mac's value is only safe when the drive the
 * shutdown code walks has a real driver behind it.  If we decline to install one, put the
 * old value back so shutdown does not crash.
 *
 * Every refusal reached AFTER the DQE check (CLASSIC, DRIVES) leaves the -63 element present
 * and unit 62 empty: the measured case and the same structure unmeasured.  UTABLE cannot
 * show unit 62 either way, so it fails closed.  NO_DQE has no -63 element for the walk to
 * reach; ALREADY_LIVE and INSTALL back it; OFF/NOT_NEWWORLD/WAIT_EXTFS are not final
 * (gate off, OldWorld, or a later tick decides).  Does NOT establish: that a drive added
 * later over the #1012 RPC keeps the walk safe, that an INSTALL whose stub fails is covered
 * (it is not: that path prints "install FAILED" and keeps [$0]), or that [$0] is the walk's
 * only fallback. */
static inline bool ns_unit62_verdict_leaves_extfs_unbacked(NsUnit62Verdict v)
{
	return v == NS_UNIT62_REFUSE_CLASSIC || v == NS_UNIT62_REFUSE_DRIVES ||
	       v == NS_UNIT62_REFUSE_UTABLE;
}

/* Single-owner experiment. Identity WAIT is distinct from OFF: the
	* caller must not publish Unix or select the old high-slot route while OS identity
	* is unresolved. No member below claims that a trap or queue publication succeeded.
	* FALLBACK (#38) is an in-scope request refused BEFORE any guest mutation; the
	* status accessor reports it as OFF so every caller takes the classic path. */
enum NsSharedOwnerPhase {
	NS_SHARED_OWNER_OFF, NS_SHARED_OWNER_WAIT, NS_SHARED_OWNER_INSTALLING,
	NS_SHARED_OWNER_VERIFIED, NS_SHARED_OWNER_FAILED, NS_SHARED_OWNER_FALLBACK
};

static inline NsSharedOwnerPhase ns_shared_owner_scope(bool gate, bool newworld,
	bool exact_rom, bool extfs, bool classic_armed, bool unit62_policy, uint16_t sysv)
{
	if (!gate || !newworld || !exact_rom || !extfs || !classic_armed || !unit62_policy)
		return NS_SHARED_OWNER_OFF;
	if (sysv == 0) return NS_SHARED_OWNER_WAIT;
	return sysv == 0x0922 ? NS_SHARED_OWNER_VERIFIED : NS_SHARED_OWNER_OFF;
}

/* `refnum` (#38) is the driver refnum the owner was installed and opened at. It is
	* chosen by the free-unit picker and is never -63: unit 62 is left to whatever the
	* guest put there (on app Macs, Apple's .AppleCD), to the #1650 empty-backend
	* .Disk and to New Classic's boot .Disk. 0 means "no owner recorded". */
struct NsSharedOwnerRecord {
	NsSharedOwnerPhase phase;
	uint32_t generation, handle, dce, stub;
	int16_t refnum;
};

/* A usable owner refnum: a real unit (refnum <= -1) other than unit 62 (-63). */
static inline bool ns_shared_owner_refnum_ok(int16_t refnum)
{
	return refnum < 0 && refnum != -63;
}

static inline bool ns_shared_owner_matches(const NsSharedOwnerRecord &r,
	uint32_t generation, uint32_t handle, uint32_t dce, uint32_t stub,
	int16_t refnum, bool opened)
{
	return r.phase == NS_SHARED_OWNER_VERIFIED && r.generation == generation &&
		r.handle != 0 && r.dce != 0 && r.stub != 0 && r.handle == handle &&
		r.dce == dce && r.stub == stub && ns_shared_owner_refnum_ok(r.refnum) &&
		refnum == r.refnum && opened;
}

/* Device Manager DCE: capabilities occupy the high byte; dOpened/dRAMBased
 * are bits 5/6 of the low byte (macos_util.h). DiskControl(1) clears the
 * 0x2000 periodic-action bit, so it is deliberately not part of this mask.
 * drvrActive (0x80) changes during dispatch and is not ownership evidence. */
static inline bool ns_shared_owner_dce_flags(uint16_t flags, uint16_t installed_flags)
{
 return (flags & 0x4f00) == (installed_flags & 0x4f00) &&
  (flags & 0x0020) != 0 && (flags & 0x0040) == 0;
}

/* `expected_refnum` is the unit the owner installed at; Open must resolve '.Disk' to
	* exactly that refnum (the Device Manager resolves by name across the unit table). */
static inline bool ns_shared_owner_open_admit(bool same_generation, int16_t trap_error,
	int16_t io_error, int16_t opened_refnum, int16_t expected_refnum, bool opened,
	bool identity, bool backends)
{
	return same_generation && trap_error == 0 && io_error == 0 &&
		ns_shared_owner_refnum_ok(expected_refnum) && opened_refnum == expected_refnum &&
		opened && identity && backends;
}

static inline bool ns_shared_owner_begin(NsSharedOwnerRecord &r, uint32_t generation)
{
	if (r.phase != NS_SHARED_OWNER_WAIT || r.generation != generation) return false;
	r.phase = NS_SHARED_OWNER_INSTALLING;
	return true;
}

static inline bool ns_shared_owner_finish(NsSharedOwnerRecord &r, uint32_t generation, bool ok)
{
	if (r.generation != generation || r.phase != NS_SHARED_OWNER_INSTALLING) return false;
	r.phase = ok ? NS_SHARED_OWNER_VERIFIED : NS_SHARED_OWNER_FAILED;
	return true;
}

/* Match a mounted volume by its actual drive as well as driver. Unix and Work
	* deliberately share the owner's refnum in the experiment; queue order must not
	* select a sibling. */
static inline bool ns_shared_volume_matches(int16_t drive, int16_t refnum,
	uint16_t signature, uint16_t fsid, int16_t expected_drive,
	int16_t expected_refnum, bool unix_volume, uint16_t extfs_fsid)
{
	return drive > 0 && drive == expected_drive && refnum == expected_refnum &&
		(signature == 0x4244 || signature == 0x482b) &&
		(unix_volume ? fsid == extfs_fsid : fsid != extfs_fsid);
}

/* ---------------------------------------------------------------------------
 * .Disk call census.  Counts every Prime/Control/Status the host .Disk backend answers,
 * keyed by (kind, ioVRefNum, csCode, result).  Prime rows use csCode 0 = read, 1 = write.
 * A bounded table: tuples beyond NS_DISK_CENSUS_ROWS are counted in `overflow`, never
 * dropped silently, so a printed table can always be checked against `total`.
 * ------------------------------------------------------------------------- */

enum { NS_DISK_CENSUS_ROWS = 64 };

struct NsDiskCensusRow {
	char kind;			/* 'P' Prime, 'C' Control, 'S' Status */
	int16_t vrefnum;
	uint16_t cscode;
	int16_t result;
	uint64_t count;
};

struct NsDiskCensus {
	NsDiskCensusRow rows[NS_DISK_CENSUS_ROWS];
	unsigned used;
	uint64_t total;
	uint64_t overflow;
};

static inline void ns_disk_census_record(NsDiskCensus *c, char kind, int16_t vrefnum,
                                         uint16_t cscode, int16_t result)
{
	c->total++;
	for (unsigned i = 0; i < c->used; i++) {
		NsDiskCensusRow &r = c->rows[i];
		if (r.kind == kind && r.vrefnum == vrefnum && r.cscode == cscode && r.result == result) {
			r.count++;
			return;
		}
	}
	if (c->used >= NS_DISK_CENSUS_ROWS) {
		c->overflow++;
		return;
	}
	NsDiskCensusRow &r = c->rows[c->used++];
	r.kind = kind; r.vrefnum = vrefnum; r.cscode = cscode; r.result = result; r.count = 1;
}

/* Calls of `kind` addressed to `vrefnum` (any csCode, any result).  The #1650 bad-path
 * criterion "any DiskPrime with ioVRefNum = 1" is ns_disk_census_count(c, 'P', 1). */
static inline uint64_t ns_disk_census_count(const NsDiskCensus *c, char kind, int16_t vrefnum)
{
	uint64_t n = 0;
	for (unsigned i = 0; i < c->used; i++)
		if (c->rows[i].kind == kind && c->rows[i].vrefnum == vrefnum)
			n += c->rows[i].count;
	return n;
}

#endif
