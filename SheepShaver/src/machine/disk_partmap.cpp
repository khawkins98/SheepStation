/*
 *  disk_partmap.cpp - Apple Partition Map (APM) / Driver Descriptor Record reader.
 *
 *  See disk_partmap.h for the role in the classic NewWorld boot channel (#194) and
 *  the FORGE-LINE contract (reads only; never writes guest memory / mount signals).
 *
 *  BACKPORT HYGIENE / DONOR CITATION (backport_hygiene): the on-disk APM/DDR format
 *  is a decades-stable Apple structure.  This is a clean-room implementation FROM
 *  THE SPEC (Inside Macintosh: Devices Ch.3 SCSI Manager appendix; Technote 1189;
 *  Apple <SCSI.h> Block0/Partition), field offsets cross-checked against three
 *  public donor readers for correctness (no code copied):
 *    * DingusPPC  hdd.cpp / disk image code   (github.com/dingusdev/dingusppc)
 *    * PearPC     io/ide/ide.cc partition path (pearpc.sourceforge.net)
 *    * Linux      block/partitions/mac.c mac_partition() (kernel.git)
 *  DingusPPC bans AI *contributions into* their repo (dingusppc_anti_ai); reading
 *  their GPL for a format cross-check is fine, we never PR back.  Field offsets are
 *  also validated against this repo's own shared/disk.cpp find_hfs_partition().
 *
 *  PROSPECTIVE / NEEDS LIVE VALIDATION: proven offline (test_disk_partmap) against
 *  synthesized images.  Which partition/driver the live 9.0.1 ROM ATA Manager
 *  actually selects is INFERRED until a real mount drives it (integration-blocked
 *  on the #201 upstream park; see the readiness report in
 *  docs/archive/2026-07/planning/newsheep/2026-07-12-194-transport-hardening.md).
 */

#include "disk_partmap.h"

#include <string.h>
#include <stdio.h>

// ---- big-endian block readers (Apple on-disk structures are big-endian) ------
static inline uint16_t be16(const uint8_t *p) {
	return (uint16_t)((p[0] << 8) | p[1]);
}
static inline uint32_t be32(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

// Copy a fixed-width, possibly-unterminated field into a C string, NUL-terminated
// and NUL-padded, stripping any trailing garbage past the first NUL.  `dstcap`
// includes room for the terminator.
static void copy_cstr(char *dst, size_t dstcap, const uint8_t *src, size_t n) {
	if (dstcap == 0) return;
	if (n > dstcap - 1) n = dstcap - 1;
	size_t i = 0;
	for (; i < n && src[i] != 0; i++) dst[i] = (char)src[i];
	dst[i] = 0;
}

static ApmPartKind classify(const char *type) {
	// Case-sensitive match to the canonical Apple type strings.
	if (strcmp(type, "Apple_partition_map") == 0) return APM_KIND_PARTITION_MAP;
	if (strcmp(type, "Apple_HFS") == 0)           return APM_KIND_HFS;
	if (strcmp(type, "Apple_Free") == 0)          return APM_KIND_FREE;
	if (strcmp(type, "Apple_Patches") == 0)       return APM_KIND_PATCHES;
	// Any Apple_Driver* flavor (Apple_Driver, Apple_Driver43, Apple_Driver_ATA,
	// Apple_Driver_ATAPI, Apple_Driver43_CD, ...) is a driver partition.
	if (strncmp(type, "Apple_Driver", 12) == 0)   return APM_KIND_DRIVER;
	return APM_KIND_OTHER;
}

// Parse the DDR (block 0).  Fills has_ddr/block_size/block_count/drivers.
static void parse_ddr(const uint8_t *b0, DiskLayout *out) {
	if (be16(b0 + 0x00) != APM_DDR_SIG) return;   // not an "ER" record
	out->has_ddr = 1;
	uint16_t blksz = be16(b0 + 0x02);
	// Sanity: only accept a power-of-two-ish 512..4096 block size; else keep 512.
	if (blksz == 512 || blksz == 1024 || blksz == 2048 || blksz == 4096)
		out->block_size = blksz;
	out->block_count = be32(b0 + 0x04);

	uint16_t drvr_count = be16(b0 + 0x10);        // sbDrvrCount
	// ddMap starts at offset 0x12; each descriptor is 8 bytes: ddBlock(u32)
	// ddSize(u16) ddType(u16).  Bounded by APM_MAX_DRIVERS and the block.
	uint32_t n = drvr_count;
	if (n > APM_MAX_DRIVERS) n = APM_MAX_DRIVERS;
	for (uint32_t i = 0; i < n; i++) {
		const uint8_t *d = b0 + 0x12 + i * 8;
		if ((size_t)(0x12 + i * 8 + 8) > APM_BLOCK_SIZE) break;
		out->drivers[i].block = be32(d + 0);
		out->drivers[i].size  = be16(d + 4);
		out->drivers[i].type  = be16(d + 6);
		out->driver_count++;
	}
}

// Parse one PM entry from block buffer `p` into `pp`.  Returns pmMapBlkCnt (the
// declared count of map entries), or 0 if `p` is not a valid "PM" block.
static uint32_t parse_pm_entry(const uint8_t *p, ApmPartition *pp) {
	if (be16(p + 0x00) != APM_PART_SIG) return 0;
	uint32_t map_blk_cnt = be32(p + 0x04);        // pmMapBlkCnt
	pp->py_start   = be32(p + 0x08);              // pmPyPartStart
	pp->blk_count  = be32(p + 0x0C);              // pmPartBlkCnt
	copy_cstr(pp->name, sizeof(pp->name), p + 0x10, APM_NAME_LEN);   // pmPartName
	copy_cstr(pp->type, sizeof(pp->type), p + 0x30, APM_NAME_LEN);   // pmParType
	pp->status     = be32(p + 0x58);              // pmPartStatus
	pp->boot_start = be32(p + 0x5C);              // pmLgBootStart
	pp->boot_size  = be32(p + 0x60);              // pmBootSize
	pp->boot_addr  = be32(p + 0x64);              // pmBootAddr
	pp->boot_entry = be32(p + 0x6C);              // pmBootEntry
	pp->kind       = classify(pp->type);
	return map_blk_cnt ? map_blk_cnt : 1;
}

int DiskParseLayout(DiskReadBlockFn read_block, void *opaque,
                    uint64_t total_blocks, DiskLayout *out) {
	if (!read_block || !out) return -1;
	memset(out, 0, sizeof(*out));
	out->block_size = APM_BLOCK_SIZE;
	out->driver_part_index = -1;
	out->hfs_part_index = -1;
	out->boot_part_index = -1;

	uint8_t blk[APM_BLOCK_SIZE];

	// --- block 0: DDR ("ER")? ------------------------------------------------
	if (read_block(opaque, 0, blk) == 0)
		parse_ddr(blk, out);

	// --- partition map: scan from block 1.  pmMapBlkCnt (from the first entry)
	//     bounds how many map blocks exist; we also stop at the first non-PM
	//     block, matching the classic driver behavior + the disk.cpp stub. ----
	uint32_t declared = 0;   // pmMapBlkCnt from entry 0
	for (uint32_t i = 0; i < APM_MAX_PARTS; i++) {
		uint64_t lba = 1 + i;
		if (total_blocks && lba >= total_blocks) break;
		if (read_block(opaque, lba, blk) != 0) break;

		ApmPartition pp;
		memset(&pp, 0, sizeof(pp));
		uint32_t cnt = parse_pm_entry(blk, &pp);
		if (cnt == 0) break;                      // not a PM entry -> map ends
		if (i == 0) declared = cnt;

		out->parts[out->part_count++] = pp;
		out->has_partition_map = 1;

		// Track selections.
		int idx = (int)out->part_count - 1;
		if (pp.kind == APM_KIND_HFS && out->hfs_part_index < 0)
			out->hfs_part_index = idx;
		if (pp.kind == APM_KIND_DRIVER && out->driver_part_index < 0)
			out->driver_part_index = idx;

		// Stop once we've consumed the declared map length.
		if (declared && (i + 1) >= declared) break;
	}

	// Prefer a driver partition whose py_start matches a DDR driver block (the
	// descriptor the ROM actually loads); fall back to the first Apple_Driver*.
	if (out->has_ddr && out->driver_count) {
		for (uint32_t i = 0; i < out->part_count; i++) {
			if (out->parts[i].kind != APM_KIND_DRIVER) continue;
			for (uint32_t d = 0; d < out->driver_count; d++) {
				if (out->parts[i].py_start == out->drivers[d].block) {
					out->driver_part_index = (int)i;
					goto driver_done;
				}
			}
		}
	}
driver_done:;

	// --- locate the HFS volume region ----------------------------------------
	if (out->hfs_part_index >= 0) {
		const ApmPartition *h = &out->parts[out->hfs_part_index];
		out->hfs_start_block = h->py_start;
		out->hfs_block_count = h->blk_count;
		// Bootability from the status flag (a valid 'LK' block can further
		// confirm it via DiskReadBootBlock; done by the caller to keep this
		// read-count bounded).
		if (h->status & APM_STATUS_BOOTABLE)
			out->boot_part_index = out->hfs_part_index;
		out->valid = 1;
	} else if (!out->has_partition_map) {
		// No APM at all -> treat as a bare/flat HFS image (the classic SS
		// fallback; the boot .dsk measured in the A2 recon is exactly this).
		// The whole medium is the volume; boot block (if any) is at block 0.
		out->flat_fallback = 1;
		out->hfs_start_block = 0;
		out->hfs_block_count = (total_blocks > 0xFFFFFFFFULL)
		                         ? 0xFFFFFFFFu : (uint32_t)total_blocks;
		out->valid = 1;
	} else {
		// Had a partition map but no Apple_HFS partition: valid layout, no
		// mountable volume located here.
		out->valid = 1;
	}

	return 0;
}

int DiskReadBootBlock(DiskReadBlockFn read_block, void *opaque,
                      uint64_t boot_block_lba, DiskBootBlock *out) {
	if (!read_block || !out) return -1;
	memset(out, 0, sizeof(*out));

	uint8_t blk[APM_BLOCK_SIZE];
	if (read_block(opaque, boot_block_lba, blk) != 0) return -1;

	if (be16(blk + 0x00) != APM_HFS_BB_SIG)           // 'LK'
		return 0;                                     // valid_lk stays 0

	out->valid_lk = 1;
	out->entry   = be32(blk + 0x02);                  // bbEntry
	out->version = be16(blk + 0x06);                  // bbVersion
	// bbSysName is a Str15 (pascal string) at 0x0A; bbShellName at 0x1A.
	{
		uint8_t n = blk[0x0A];
		if (n > 15) n = 15;
		copy_cstr(out->sys_name, sizeof(out->sys_name), blk + 0x0B, n);
	}
	{
		uint8_t n = blk[0x1A];
		if (n > 15) n = 15;
		copy_cstr(out->shell_name, sizeof(out->shell_name), blk + 0x1B, n);
	}
	return 0;
}

size_t DiskFormatLayout(const DiskLayout *l, char *buf, size_t buflen) {
	if (!buf || buflen == 0) return 0;
	if (!l) { buf[0] = 0; return 0; }
	const char *drv = (l->driver_part_index >= 0)
	                    ? l->parts[l->driver_part_index].type : "-";
	int n = snprintf(buf, buflen,
		"disk-layout: ddr=%d pmap=%d flat=%d bs=%u parts=%u drivers=%u "
		"drv_part=%d(%s) hfs_part=%d hfs=[%u+%u] boot_part=%d",
		l->has_ddr, l->has_partition_map, l->flat_fallback,
		l->block_size, l->part_count, l->driver_count,
		l->driver_part_index, drv, l->hfs_part_index,
		l->hfs_start_block, l->hfs_block_count, l->boot_part_index);
	if (n < 0) { buf[0] = 0; return 0; }
	return (size_t)n < buflen ? (size_t)n : buflen - 1;
}
