/*
 *  disk_partmap.h - Apple Partition Map (APM) / Driver Descriptor Record reader
 *  for the classic NewWorld boot channel (epic #194, disk-load substrate).
 *
 *  -------------------------------------------------------------------------------
 *  ROLE IN THE CLASSIC CHANNEL (settled; docs/planning/newsheep/
 *  2026-07-09-substrate-A2-producer-task0.md).  A real NewWorld boot mounts its
 *  boot volume through the CLASSIC Device-Manager path, NOT ndrv/NameRegistry:
 *
 *      block transport (dev_ata / disk.cpp)   <- raw 512B sectors
 *          |
 *          v
 *      [THIS MODULE] Apple Partition Map reader   <- interprets the on-disk layout
 *          |   * DDR (block 0, "ER") -> block size + driver descriptor map
 *          |   * PM  (block 1.., "PM") -> enumerate partitions
 *          |   * locate the DRIVER partition (Apple_Driver*) the ROM loads its
 *          |     .Disk driver from -> that DRVR's Open calls the guest's own
 *          |     _AddDrive (builds [0x308] DrvQEl) -- FAITHFUL, guest-run
 *          |   * locate the Apple_HFS partition -> the volume _MountVol mounts,
 *          |     whose System file 'cfrg' the CFM loader reads
 *          v
 *      guest _AddDrive / _MountVol / 'cfrg' loader   (68k ROM + System, NOT here)
 *
 *  This module is the host-side DATA-INTERPRETATION layer between raw blocks and
 *  the guest mount.  It is FAITHFUL by construction: it only READS real disk bytes
 *  (through a caller-supplied sector callback) and returns a parsed layout.  It
 *  NEVER writes guest memory, NEVER host-writes a DrvQEl/DCE/VCB, NEVER forges the
 *  mount signals -- the guest's own ROM/DeviceMgr does that (forge line, #209).
 *
 *  REFERENCES (faithful to):
 *    * Inside Macintosh: Devices, Ch. 3 "SCSI Manager" (Appendix: the partition
 *      map + Driver Descriptor Record on-disk format; pmPartStatus flags).
 *    * Technote 1189 "The Monster Disk Driver Technote" (driver partition, the
 *      Apple_Driver_ATA/Apple_Driver43 types, boot blocks, ROM load sequence).
 *    * Apple's <SCSI.h> Block0 / Partition structs.
 *  Cross-checked against the existing SheepShaver stub shared/disk.cpp
 *  find_hfs_partition() (pmSig@0, pmPyPartStart@8, pmPartBlkCnt@12, pmParType@48).
 *  Format also matches the public donor readers (DingusPPC hdd/disk, PearPC, and
 *  Linux block/partitions/mac.c) -- see disk_partmap.cpp header for SHAs/citation.
 *
 *  PROSPECTIVE / NEEDS LIVE VALIDATION: the parse is validated OFFLINE against
 *  synthesized APM images (test_disk_partmap).  The exact partition the 9.0.1
 *  parcels ROM ATA Manager selects, and its driver-descriptor matching, are
 *  INFERRED from the format spec until a real Mac ATA Manager drives it on a live
 *  HEAVY mount (integration-blocked: the mount seam is upstream-unreached, #201).
 *  -------------------------------------------------------------------------------
 *
 *  House rules: no malloc, no stdio, no global state.  All parsing works on
 *  512-byte block buffers the caller supplies via a read callback (same shape as
 *  dev_ata's AtaReadSectorFn), so the transport is proven with an in-memory image
 *  and no file I/O or boot.  Bounded fixed-size output arrays (no allocation).
 */

#ifndef DISK_PARTMAP_H
#define DISK_PARTMAP_H

#include <stddef.h>
#include <stdint.h>

// ---- On-disk signatures (big-endian words) ----------------------------------
#define APM_DDR_SIG      0x4552u   // 'ER'  Driver Descriptor Record (block 0)
#define APM_PART_SIG     0x504Du   // 'PM'  partition map entry
#define APM_HFS_BB_SIG   0x4C4Bu   // 'LK'  HFS boot block (block 0 of the volume)
#define APM_HFS_MDB_SIG  0x4244u   // 'BD'  HFS Master Directory Block (block 2)

// ---- pmPartStatus flags (Inside Macintosh: Devices) -------------------------
#define APM_STATUS_VALID      0x00000001u
#define APM_STATUS_ALLOCATED  0x00000002u
#define APM_STATUS_IN_USE     0x00000004u
#define APM_STATUS_BOOTABLE   0x00000008u   // partition contains valid boot info
#define APM_STATUS_READABLE   0x00000010u
#define APM_STATUS_WRITABLE   0x00000020u

// ---- Bounds (fixed-size, no allocation) -------------------------------------
#define APM_MAX_PARTS    64u
#define APM_MAX_DRIVERS  8u
#define APM_BLOCK_SIZE   512u
#define APM_NAME_LEN     32u

// Classification of a partition entry (from pmParType).
typedef enum {
	APM_KIND_OTHER = 0,
	APM_KIND_PARTITION_MAP,   // "Apple_partition_map"
	APM_KIND_DRIVER,          // "Apple_Driver*" (Apple_Driver_ATA, Apple_Driver43, ...)
	APM_KIND_HFS,             // "Apple_HFS"
	APM_KIND_FREE,            // "Apple_Free"
	APM_KIND_PATCHES          // "Apple_Patches"
} ApmPartKind;

// Driver descriptor (DDR ddMap entry): where a disk driver lives on the medium.
struct ApmDriver {
	uint32_t block;      // ddBlock: first physical block of the driver
	uint16_t size;       // ddSize:  size in blocks
	uint16_t type;       // ddType:  system type (0x0001 = Mac 68k driver, ...)
};

// One partition-map entry (the fields the classic channel actually consults).
struct ApmPartition {
	uint32_t py_start;       // pmPyPartStart: physical start block
	uint32_t blk_count;      // pmPartBlkCnt:  length in blocks
	uint32_t status;         // pmPartStatus flags
	uint32_t boot_start;     // pmLgBootStart: boot code start (rel. to py_start)
	uint32_t boot_size;      // pmBootSize:    boot code size in bytes
	uint32_t boot_addr;      // pmBootAddr:    load address
	uint32_t boot_entry;     // pmBootEntry:   entry point
	char     name[APM_NAME_LEN + 1];   // pmPartName (NUL-terminated copy)
	char     type[APM_NAME_LEN + 1];   // pmParType  (NUL-terminated copy)
	ApmPartKind kind;
};

// Parsed layout of the whole medium.
struct DiskLayout {
	int      valid;             // 1 = parse produced a usable layout
	int      has_ddr;           // 1 = block 0 was a valid DDR ("ER")
	int      has_partition_map; // 1 = at least one valid "PM" entry
	int      flat_fallback;     // 1 = no APM; treated as a bare/flat HFS image
	uint32_t block_size;        // from DDR sbBlkSize (else 512)
	uint32_t block_count;       // from DDR sbBlkCount (else derived)

	uint32_t driver_count;
	ApmDriver drivers[APM_MAX_DRIVERS];

	uint32_t part_count;        // number of parsed PM entries (<= APM_MAX_PARTS)
	ApmPartition parts[APM_MAX_PARTS];

	// Convenience selections (indices into parts[], or -1):
	int      driver_part_index; // first Apple_Driver* whose py_start matches a DDR
	                            //   driver block (else first Apple_Driver*)
	int      hfs_part_index;    // first Apple_HFS partition
	int      boot_part_index;   // first bootable Apple_HFS (status BOOTABLE set OR
	                            //   proven by a valid 'LK' boot block); -1 if none

	// The located HFS volume region (flat_fallback => 0 .. total_blocks).
	uint32_t hfs_start_block;
	uint32_t hfs_block_count;
};

// HFS boot-block ("LK") summary -- proves a volume is bootable + names its System.
struct DiskBootBlock {
	int      valid_lk;       // 1 = sig 'LK' present
	uint32_t entry;          // bbEntry (BRA target)
	uint16_t version;        // bbVersion
	char     sys_name[16];   // bbSysName  (e.g. "System")
	char     shell_name[16]; // bbShellName (e.g. "Finder")
};

// Sector read callback: read one APM_BLOCK_SIZE-byte block at absolute `lba` into
// `buf`.  Return 0 on success, -1 on error.  Same shape as dev_ata's backend; an
// adapter for AtaBackend is provided by the caller (see docs).
typedef int (*DiskReadBlockFn)(void *opaque, uint64_t lba, uint8_t *buf);

// Parse the medium's partition layout.  `total_blocks` bounds the flat fallback
// and range checks.  Returns 0 on success (out->valid set accordingly), -1 only
// on a NULL argument.  Never allocates.
extern int DiskParseLayout(DiskReadBlockFn read_block, void *opaque,
                           uint64_t total_blocks, DiskLayout *out);

// Read + summarize the HFS boot block at absolute `boot_block_lba` (usually
// layout.hfs_start_block).  Returns 0 on success (out->valid_lk set), -1 on read
// error / NULL arg.
extern int DiskReadBootBlock(DiskReadBlockFn read_block, void *opaque,
                             uint64_t boot_block_lba, DiskBootBlock *out);

// Format a one-line human summary of a parsed layout into `buf` (snprintf; no
// FILE*).  Returns the number of bytes written (excluding NUL).
extern size_t DiskFormatLayout(const DiskLayout *l, char *buf, size_t buflen);

#endif // DISK_PARTMAP_H
