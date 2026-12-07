/*
 *  test_dev_ata_dbdma_bridge.cpp - #449 exploration: proves the model-level shape
 *  of a DbdmaTransferFn that bridges dev_dbdma's descriptor executor to dev_ata's
 *  Data-port FIFO, decoupled from main_unix.cpp (which is not unit-testable in
 *  isolation — it is the whole emulator entry point and touches Mac2HostAddr /
 *  RAMBase / RAMSize live globals). This file reimplements the SAME bridge logic
 *  main_unix.cpp's ata_dbdma_transfer/ata_dbdma_memory use, against a plain host
 *  array standing in for guest RAM, and proves:
 *
 *    - a full-sector READ SECTORS descriptor (INPUT: device -> memory) drains
 *      dev_ata's FIFO via the Data port and lands the exact backend bytes in the
 *      "guest memory" buffer, with dev_ata's own multi-sector auto-advance
 *      (data_read()'s FIFO-drained refill) exercised across a 2-sector transfer;
 *    - a full-sector WRITE SECTORS descriptor (OUTPUT: memory -> device) round-
 *      trips guest bytes through the Data port into the backend.
 *
 *  This is NOT a claim that this is the real captured KeyLargo DBDMA descriptor
 *  contract (unmeasured — see docs/newworld-boot/BOOT-MEDIA-FORMATS.md) — it is a
 *  test that the plumbing choice (drive dev_ata's Data port programmatically,
 *  exactly as a polled-PIO driver would, and move the bytes via DbdmaReadGuest/
 *  DbdmaWriteGuest) is internally consistent and byte-exact.
 */
#include "dev_ata.h"
#include "dev_dbdma.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

#define ATA_BASE 0xF3020000u
#define NSECT 8u
static uint8_t g_img[NSECT * ATA_SECTOR_SIZE];

static void stamp_sector(uint64_t lba)
{
	uint8_t *s = g_img + lba * ATA_SECTOR_SIZE;
	for (unsigned i = 0; i < ATA_SECTOR_SIZE; i++)
		s[i] = (uint8_t)((lba * 37u + i) & 0xFF);
}

static int mem_read(void *, uint64_t lba, uint8_t *buf)
{
	if (lba >= NSECT) return -1;
	memcpy(buf, g_img + lba * ATA_SECTOR_SIZE, ATA_SECTOR_SIZE);
	return 0;
}
static int mem_write(void *, uint64_t lba, const uint8_t *buf)
{
	if (lba >= NSECT) return -1;
	memcpy(g_img + lba * ATA_SECTOR_SIZE, buf, ATA_SECTOR_SIZE);
	return 0;
}

// --- Fake guest RAM (host array; a real bridge uses Mac2HostAddr + RAM bounds) ---
static uint8_t g_ram[16384];

static int fake_guest_memory(void *opaque, uint32_t addr, void *buf, size_t len, int write)
{
	(void)opaque;
	if (addr + len > sizeof g_ram) return -1;
	if (write) memcpy(g_ram + addr, buf, len);
	else memcpy(buf, g_ram + addr, len);
	return 0;
}

// --- The bridge under test: same shape as main_unix.cpp's ata_dbdma_transfer ---
static int ata_dbdma_transfer(DbdmaChannel *chan, void *opaque, int output,
                               uint32_t guest_addr, uint16_t request,
                               int is_last, uint16_t *residual)
{
	(void)is_last;
	AtaDevice *dev = (AtaDevice *)opaque;
	if (request == 0 || (request & 1) || request > sizeof(dev->buf)) {
		*residual = request;
		return -1;
	}
	uint8_t local[ATA_SECTOR_SIZE];
	if (output) {
		if (DbdmaReadGuest(chan, guest_addr, local, request))
			return -1;
		for (uint16_t i = 0; i < request; i += 2) {
			uint16_t word = (uint16_t)local[i] | ((uint16_t)local[i + 1] << 8);
			AtaWrite(dev, ATA_BASE + ATA_REG_DATA, 2, word);
		}
	} else {
		for (uint16_t i = 0; i < request; i += 2) {
			const uint32_t word = (uint32_t)AtaRead(dev, ATA_BASE + ATA_REG_DATA, 2);
			local[i] = (uint8_t)word;
			local[i + 1] = (uint8_t)(word >> 8);
		}
		if (DbdmaWriteGuest(chan, guest_addr, local, request))
			return -1;
	}
	*residual = 0;
	return 0;
}

static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v) { p[0]=(uint8_t)v; p[1]=(uint8_t)(v>>8); p[2]=(uint8_t)(v>>16); p[3]=(uint8_t)(v>>24); }

int main()
{
	for (uint64_t s = 0; s < NSECT; s++) stamp_sector(s);

	AtaDevice dev;
	AtaBackend be;
	memset(&be, 0, sizeof(be));
	be.read_sector = mem_read;
	be.write_sector = mem_write;
	be.total_sectors = NSECT;
	AtaReset(&dev, ATA_BASE, &be);

	DbdmaChannel chan;
	DbdmaReset(&chan, DBDMA_ATA_CORE99_BASE);
	DbdmaBindMemory(&chan, fake_guest_memory, NULL);
	DbdmaBindTransfer(&chan, ata_dbdma_transfer, &dev);
	memset(g_ram, 0, sizeof g_ram);

	// --- READ SECTORS(2), LBA=1: two 512-byte INPUT descriptors into guest RAM ---
	AtaWrite(&dev, ATA_BASE + ATA_REG_DEVICE, 1, ATA_DEV_LBA);
	AtaWrite(&dev, ATA_BASE + ATA_REG_SECCOUNT, 1, 2);
	AtaWrite(&dev, ATA_BASE + ATA_REG_LBA_LOW, 1, 1);
	AtaWrite(&dev, ATA_BASE + ATA_REG_LBA_MID, 1, 0);
	AtaWrite(&dev, ATA_BASE + ATA_REG_LBA_HIGH, 1, 0);
	AtaWrite(&dev, ATA_BASE + ATA_REG_COMMAND, 1, ATA_CMD_READ_SECTORS);
	CHECK((AtaRead(&dev, ATA_BASE + ATA_REG_STATUS, 1) & ATA_SR_DRQ) != 0);

	// Descriptor program at guest addr 0: two INPUT_LAST descriptors of 512
	// bytes each, landing at guest RAM offsets 0x1000 and 0x1200, then STOP.
	uint32_t d0 = 0x0000, d1 = 0x0010, dstop = 0x0020;
	put_le16(g_ram + d0 + 0, ATA_SECTOR_SIZE);
	put_le16(g_ram + d0 + 2, DBDMA_CMD_INPUT_LAST);
	put_le32(g_ram + d0 + 4, 0x1000);
	put_le16(g_ram + d1 + 0, ATA_SECTOR_SIZE);
	put_le16(g_ram + d1 + 2, DBDMA_CMD_INPUT_LAST);
	put_le32(g_ram + d1 + 4, 0x1200);
	put_le16(g_ram + dstop + 2, DBDMA_CMD_STOP);

	DbdmaWrite(&chan, chan.base + DBDMA_REG_CMDPTR_LO, 4, d0);
	DbdmaWrite(&chan, chan.base + DBDMA_REG_CONTROL, 4, 0x00800080u);  // RUN mask+value

	CHECK((DbdmaRead(&chan, chan.base + DBDMA_REG_STATUS, 4) & 0xffffu) == 0);  // settled
	CHECK(chan.descriptor_completions == 2);
	CHECK(chan.transfer_failures == 0);
	CHECK(memcmp(g_ram + 0x1000, g_img + 1 * ATA_SECTOR_SIZE, ATA_SECTOR_SIZE) == 0);
	CHECK(memcmp(g_ram + 0x1200, g_img + 2 * ATA_SECTOR_SIZE, ATA_SECTOR_SIZE) == 0);
	// dev_ata's own multi-sector auto-advance retired the READ command cleanly.
	CHECK((AtaRead(&dev, ATA_BASE + ATA_REG_STATUS, 1) & (ATA_SR_DRQ | ATA_SR_BSY)) == 0);

	// --- WRITE SECTORS(1), LBA=5: one 512-byte OUTPUT descriptor from guest RAM ---
	memset(g_ram + 0x2000, 0xa5, ATA_SECTOR_SIZE);
	for (unsigned i = 0; i < ATA_SECTOR_SIZE; i++)
		g_ram[0x2000 + i] = (uint8_t)(i * 3 + 7);

	AtaWrite(&dev, ATA_BASE + ATA_REG_SECCOUNT, 1, 1);
	AtaWrite(&dev, ATA_BASE + ATA_REG_LBA_LOW, 1, 5);
	AtaWrite(&dev, ATA_BASE + ATA_REG_LBA_MID, 1, 0);
	AtaWrite(&dev, ATA_BASE + ATA_REG_LBA_HIGH, 1, 0);
	AtaWrite(&dev, ATA_BASE + ATA_REG_COMMAND, 1, ATA_CMD_WRITE_SECTORS);
	CHECK((AtaRead(&dev, ATA_BASE + ATA_REG_STATUS, 1) & ATA_SR_DRQ) != 0);

	put_le16(g_ram + d0 + 0, ATA_SECTOR_SIZE);
	put_le16(g_ram + d0 + 2, DBDMA_CMD_OUTPUT_LAST);
	put_le32(g_ram + d0 + 4, 0x2000);
	put_le16(g_ram + d1 + 2, DBDMA_CMD_STOP);   // just one descriptor this run

	DbdmaWrite(&chan, chan.base + DBDMA_REG_CMDPTR_LO, 4, d0);
	// RUN was cleared by the previous STOP; set it again (mask+value).
	DbdmaWrite(&chan, chan.base + DBDMA_REG_CONTROL, 4, 0x00800080u);

	CHECK(chan.descriptor_completions == 3);   // 2 from the read run + 1 here
	CHECK(chan.transfer_failures == 0);
	CHECK(memcmp(g_img + 5 * ATA_SECTOR_SIZE, g_ram + 0x2000, ATA_SECTOR_SIZE) == 0);
	CHECK((AtaRead(&dev, ATA_BASE + ATA_REG_STATUS, 1) & (ATA_SR_DRQ | ATA_SR_BSY)) == 0);

	printf("test_dev_ata_dbdma_bridge: RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
