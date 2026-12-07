/*
 *  test_disk_partmap.cpp - Unit tests for the Apple Partition Map reader.
 *
 *  Structure-level, no emulator / no boot: synthetic big-endian APM images stand
 *  in for a real disk (fed through an in-memory block callback with the same shape
 *  as dev_ata's backend).  Vectors pin VALUES, not echoes: DDR block size + driver
 *  descriptor map, PM enumeration + classification, driver/HFS partition selection
 *  (incl. DDR-block cross-match), the bare-HFS flat fallback (the measured boot
 *  .dsk shape), 'LK' boot-block parse (System/Finder names), pmMapBlkCnt bounding,
 *  and the error / degenerate paths.  Faithful to Inside Macintosh: Devices +
 *  Technote 1189 (see disk_partmap.h).
 */
#include "disk_partmap.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

// ---- big-endian writers into a byte image ----------------------------------
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}
// Pascal string (length byte + chars) at p, capacity `cap` bytes total.
static void put_pstr(uint8_t *p, size_t cap, const char *s) {
	size_t n = strlen(s);
	if (n > cap - 1) n = cap - 1;
	p[0] = (uint8_t)n;
	memcpy(p + 1, s, n);
}

// ---- in-memory disk image + block callback ----------------------------------
#define NBLK 4096u
static uint8_t g_disk[NBLK * APM_BLOCK_SIZE];
static int g_fail_block = -1;   // if >=0, reads of that block return -1

static uint8_t *blkptr(uint32_t lba) { return g_disk + (size_t)lba * APM_BLOCK_SIZE; }

static int disk_read(void *opaque, uint64_t lba, uint8_t *buf) {
	(void)opaque;
	if (g_fail_block >= 0 && lba == (uint64_t)g_fail_block) return -1;
	if (lba >= NBLK) return -1;
	memcpy(buf, blkptr((uint32_t)lba), APM_BLOCK_SIZE);
	return 0;
}

// Write a DDR into block 0.
static void make_ddr(uint16_t blksz, uint32_t blkcount,
                     uint32_t ddBlock, uint16_t ddSize, uint16_t ddType) {
	uint8_t *b = blkptr(0);
	memset(b, 0, APM_BLOCK_SIZE);
	put16(b + 0x00, APM_DDR_SIG);
	put16(b + 0x02, blksz);
	put32(b + 0x04, blkcount);
	put16(b + 0x10, 1);              // sbDrvrCount
	put32(b + 0x12, ddBlock);
	put16(b + 0x16, ddSize);
	put16(b + 0x18, ddType);
}

// Write a PM entry into block `lba`.
static void make_pm(uint32_t lba, uint32_t mapBlkCnt, uint32_t pyStart,
                    uint32_t blkCount, const char *name, const char *type,
                    uint32_t status) {
	uint8_t *b = blkptr(lba);
	memset(b, 0, APM_BLOCK_SIZE);
	put16(b + 0x00, APM_PART_SIG);
	put32(b + 0x04, mapBlkCnt);
	put32(b + 0x08, pyStart);
	put32(b + 0x0C, blkCount);
	strncpy((char *)(b + 0x10), name, APM_NAME_LEN - 1);
	strncpy((char *)(b + 0x30), type, APM_NAME_LEN - 1);
	put32(b + 0x58, status);
	put32(b + 0x64, 0x00040000);     // pmBootAddr (dummy)
	put32(b + 0x6C, 0x00040100);     // pmBootEntry (dummy)
}

// Write an HFS 'LK' boot block into block `lba`.
static void make_bootblock(uint32_t lba, uint32_t entry, uint16_t version,
                           const char *sys, const char *shell) {
	uint8_t *b = blkptr(lba);
	memset(b, 0, APM_BLOCK_SIZE);
	put16(b + 0x00, APM_HFS_BB_SIG);
	put32(b + 0x02, entry);
	put16(b + 0x06, version);
	put_pstr(b + 0x0A, 16, sys);
	put_pstr(b + 0x1A, 16, shell);
}

static void wipe(void) { memset(g_disk, 0, sizeof(g_disk)); g_fail_block = -1; }

#define STAT_BOOT (APM_STATUS_VALID | APM_STATUS_ALLOCATED | APM_STATUS_IN_USE | \
                   APM_STATUS_BOOTABLE | APM_STATUS_READABLE | APM_STATUS_WRITABLE)

int main() {
	DiskLayout L;
	char sbuf[256];

	// =====================================================================
	// A. Full APM disk: DDR + map + driver + HFS + free
	// =====================================================================
	wipe();
	make_ddr(512, NBLK, /*ddBlock*/64, /*ddSize*/32, /*ddType*/0x0001);
	make_pm(1, 4, 1,  4,      "Apple",        "Apple_partition_map", APM_STATUS_VALID);
	make_pm(2, 4, 64, 32,     "Macintosh",    "Apple_Driver_ATA",    APM_STATUS_VALID);
	make_pm(3, 4, 96, NBLK-96,"MacOS",        "Apple_HFS",           STAT_BOOT);
	make_pm(4, 4, 4,  60,     "Extra",        "Apple_Free",          APM_STATUS_VALID);
	make_bootblock(96, 0x400000, 0x0106, "System", "Finder");

	CHECK(DiskParseLayout(disk_read, NULL, NBLK, &L) == 0);
	CHECK(L.valid == 1);
	CHECK(L.has_ddr == 1);
	CHECK(L.has_partition_map == 1);
	CHECK(L.flat_fallback == 0);
	CHECK(L.block_size == 512);
	CHECK(L.block_count == NBLK);
	CHECK(L.driver_count == 1);
	CHECK(L.drivers[0].block == 64);
	CHECK(L.drivers[0].size == 32);
	CHECK(L.drivers[0].type == 0x0001);
	CHECK(L.part_count == 4);
	// classification
	CHECK(L.parts[0].kind == APM_KIND_PARTITION_MAP);
	CHECK(L.parts[1].kind == APM_KIND_DRIVER);
	CHECK(L.parts[2].kind == APM_KIND_HFS);
	CHECK(L.parts[3].kind == APM_KIND_FREE);
	// names/types copied + terminated
	CHECK(strcmp(L.parts[2].name, "MacOS") == 0);
	CHECK(strcmp(L.parts[2].type, "Apple_HFS") == 0);
	// selections
	CHECK(L.driver_part_index == 1);     // Apple_Driver_ATA, py_start 64 == ddBlock
	CHECK(L.hfs_part_index == 2);
	CHECK(L.boot_part_index == 2);       // BOOTABLE status set
	CHECK(L.hfs_start_block == 96);
	CHECK(L.hfs_block_count == NBLK - 96);
	// boot fields captured
	CHECK(L.parts[2].boot_addr == 0x00040000);
	CHECK(L.parts[2].boot_entry == 0x00040100);
	CHECK(L.parts[2].status == STAT_BOOT);

	// Boot block at the HFS start
	DiskBootBlock bb;
	CHECK(DiskReadBootBlock(disk_read, NULL, L.hfs_start_block, &bb) == 0);
	CHECK(bb.valid_lk == 1);
	CHECK(bb.entry == 0x400000);
	CHECK(bb.version == 0x0106);
	CHECK(strcmp(bb.sys_name, "System") == 0);
	CHECK(strcmp(bb.shell_name, "Finder") == 0);

	// Format summary contains the located HFS + driver type
	CHECK(DiskFormatLayout(&L, sbuf, sizeof(sbuf)) > 0);
	CHECK(strstr(sbuf, "hfs=[96+") != NULL);
	CHECK(strstr(sbuf, "Apple_Driver_ATA") != NULL);

	// =====================================================================
	// B. Driver selection WITHOUT a DDR match -> first Apple_Driver*
	//    (two driver partitions; DDR points at a block matching neither ->
	//     falls back to the first driver partition)
	// =====================================================================
	wipe();
	make_ddr(512, NBLK, /*ddBlock*/999, 8, 0x0001);   // matches no partition
	make_pm(1, 4, 1,  4,      "map",   "Apple_partition_map", APM_STATUS_VALID);
	make_pm(2, 4, 64, 16,     "drvA",  "Apple_Driver43",      APM_STATUS_VALID);
	make_pm(3, 4, 80, 16,     "drvB",  "Apple_Driver_ATA",    APM_STATUS_VALID);
	make_pm(4, 4, 96, NBLK-96,"vol",   "Apple_HFS",           STAT_BOOT);
	CHECK(DiskParseLayout(disk_read, NULL, NBLK, &L) == 0);
	CHECK(L.driver_count == 1);
	CHECK(L.driver_part_index == 1);     // first Apple_Driver* (no DDR match)
	CHECK(L.parts[1].kind == APM_KIND_DRIVER);
	CHECK(L.parts[2].kind == APM_KIND_DRIVER);
	CHECK(L.hfs_part_index == 3);

	// B2. DDR DOES match the SECOND driver's py_start -> pick that one
	wipe();
	make_ddr(512, NBLK, /*ddBlock*/80, 8, 0x0001);    // matches drvB @80
	make_pm(1, 4, 1,  4,      "map",   "Apple_partition_map", APM_STATUS_VALID);
	make_pm(2, 4, 64, 16,     "drvA",  "Apple_Driver43",      APM_STATUS_VALID);
	make_pm(3, 4, 80, 16,     "drvB",  "Apple_Driver_ATA",    APM_STATUS_VALID);
	make_pm(4, 4, 96, NBLK-96,"vol",   "Apple_HFS",           STAT_BOOT);
	CHECK(DiskParseLayout(disk_read, NULL, NBLK, &L) == 0);
	CHECK(L.driver_part_index == 2);     // drvB, matched by DDR ddBlock==80

	// =====================================================================
	// C. Bare/flat HFS image: no DDR, no PM (the measured boot .dsk shape)
	// =====================================================================
	wipe();
	make_bootblock(0, 0x400000, 0x0106, "System", "Finder");  // 'LK' at block 0
	CHECK(DiskParseLayout(disk_read, NULL, NBLK, &L) == 0);
	CHECK(L.valid == 1);
	CHECK(L.has_ddr == 0);
	CHECK(L.has_partition_map == 0);
	CHECK(L.flat_fallback == 1);
	CHECK(L.hfs_part_index == -1);
	CHECK(L.hfs_start_block == 0);
	CHECK(L.hfs_block_count == NBLK);
	CHECK(L.part_count == 0);
	// boot block at block 0 confirms bootable + names
	CHECK(DiskReadBootBlock(disk_read, NULL, 0, &bb) == 0);
	CHECK(bb.valid_lk == 1);
	CHECK(strcmp(bb.sys_name, "System") == 0);

	// =====================================================================
	// D. pmMapBlkCnt bounding: declared=2 stops after 2 entries even if a
	//    3rd valid PM block follows on disk
	// =====================================================================
	wipe();
	make_pm(1, 2, 1,  4,       "map", "Apple_partition_map", APM_STATUS_VALID);
	make_pm(2, 2, 64, 16,      "drv", "Apple_Driver_ATA",    APM_STATUS_VALID);
	make_pm(3, 2, 96, NBLK-96, "vol", "Apple_HFS",           STAT_BOOT); // beyond map
	CHECK(DiskParseLayout(disk_read, NULL, NBLK, &L) == 0);
	CHECK(L.part_count == 2);             // stopped at declared map length
	CHECK(L.hfs_part_index == -1);        // the HFS entry was outside the map

	// =====================================================================
	// E. Map ends at first non-PM block (no declared count relied upon)
	// =====================================================================
	wipe();
	// mapBlkCnt large, but block 3 is not a PM block -> scan stops after 2
	make_pm(1, 64, 1,  4,  "map", "Apple_partition_map", APM_STATUS_VALID);
	make_pm(2, 64, 64, 16, "drv", "Apple_Driver_ATA",    APM_STATUS_VALID);
	// block 3 left as zeros (not 'PM')
	CHECK(DiskParseLayout(disk_read, NULL, NBLK, &L) == 0);
	CHECK(L.part_count == 2);
	CHECK(L.has_partition_map == 1);

	// =====================================================================
	// F. PM present but no Apple_HFS -> valid, no HFS region, not flat
	// =====================================================================
	wipe();
	make_pm(1, 2, 1,  4,  "map", "Apple_partition_map", APM_STATUS_VALID);
	make_pm(2, 2, 64, 16, "drv", "Apple_Driver_ATA",    APM_STATUS_VALID);
	CHECK(DiskParseLayout(disk_read, NULL, NBLK, &L) == 0);
	CHECK(L.valid == 1);
	CHECK(L.flat_fallback == 0);
	CHECK(L.hfs_part_index == -1);
	CHECK(L.hfs_start_block == 0);
	CHECK(L.hfs_block_count == 0);

	// =====================================================================
	// G. Non-bootable HFS: status bit clear -> boot_part_index stays -1
	//    (a valid volume, but the caller must prove bootability via 'LK')
	// =====================================================================
	wipe();
	make_pm(1, 3, 1,  4,       "map", "Apple_partition_map", APM_STATUS_VALID);
	make_pm(2, 3, 64, 16,      "drv", "Apple_Driver_ATA",    APM_STATUS_VALID);
	make_pm(3, 3, 96, NBLK-96, "vol", "Apple_HFS",
	        APM_STATUS_VALID | APM_STATUS_READABLE);   // NOT bootable
	CHECK(DiskParseLayout(disk_read, NULL, NBLK, &L) == 0);
	CHECK(L.hfs_part_index == 2);
	CHECK(L.boot_part_index == -1);
	CHECK(L.hfs_start_block == 96);

	// =====================================================================
	// H. DDR with a non-512 block size is captured; odd sizes rejected to 512
	// =====================================================================
	wipe();
	make_ddr(2048, 1000, 64, 8, 1);
	make_pm(1, 1, 1, 4, "map", "Apple_partition_map", APM_STATUS_VALID);
	CHECK(DiskParseLayout(disk_read, NULL, NBLK, &L) == 0);
	CHECK(L.block_size == 2048);
	CHECK(L.block_count == 1000);

	wipe();
	{   // bogus 777-byte block size -> keep default 512
		uint8_t *b = blkptr(0);
		memset(b, 0, APM_BLOCK_SIZE);
		put16(b + 0x00, APM_DDR_SIG);
		put16(b + 0x02, 777);
		put32(b + 0x04, 500);
	}
	CHECK(DiskParseLayout(disk_read, NULL, NBLK, &L) == 0);
	CHECK(L.has_ddr == 1);
	CHECK(L.block_size == 512);          // rejected bogus size

	// =====================================================================
	// I. Degenerate / error paths
	// =====================================================================
	// I1. All-zero disk -> flat fallback, no boot block
	wipe();
	CHECK(DiskParseLayout(disk_read, NULL, NBLK, &L) == 0);
	CHECK(L.flat_fallback == 1);
	CHECK(L.valid == 1);
	CHECK(DiskReadBootBlock(disk_read, NULL, 0, &bb) == 0);
	CHECK(bb.valid_lk == 0);             // no 'LK' -> not bootable

	// I2. NULL args -> -1
	CHECK(DiskParseLayout(NULL, NULL, NBLK, &L) == -1);
	CHECK(DiskParseLayout(disk_read, NULL, NBLK, NULL) == -1);
	CHECK(DiskReadBootBlock(NULL, NULL, 0, &bb) == -1);
	CHECK(DiskReadBootBlock(disk_read, NULL, 0, NULL) == -1);

	// I3. Read failure at block 0 (DDR) -> DDR skipped; block 1 zero -> flat
	wipe();
	g_fail_block = 0;
	CHECK(DiskParseLayout(disk_read, NULL, NBLK, &L) == 0);
	CHECK(L.has_ddr == 0);
	CHECK(L.flat_fallback == 1);

	// I4. Boot-block read failure -> -1
	wipe();
	g_fail_block = 5;
	CHECK(DiskReadBootBlock(disk_read, NULL, 5, &bb) == -1);

	// I5. total_blocks=0 (unknown geometry): flat fallback clamps count to 0,
	//     scan still terminates (no infinite loop)
	wipe();
	make_bootblock(0, 1, 1, "System", "Finder");
	CHECK(DiskParseLayout(disk_read, NULL, 0, &L) == 0);
	CHECK(L.flat_fallback == 1);
	CHECK(L.hfs_block_count == 0);

	// =====================================================================
	// J. Bounds: more PM entries than APM_MAX_PARTS are not overrun
	// =====================================================================
	wipe();
	for (uint32_t i = 0; i < NBLK - 1 && i < 200; i++)
		make_pm(1 + i, 200, 64 + i, 1, "p", "Apple_Free", APM_STATUS_VALID);
	CHECK(DiskParseLayout(disk_read, NULL, NBLK, &L) == 0);
	CHECK(L.part_count == APM_MAX_PARTS);   // capped, no overflow

	printf("test_disk_partmap: RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
