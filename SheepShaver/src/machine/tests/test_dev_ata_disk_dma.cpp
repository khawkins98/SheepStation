/*
 *  test_dev_ata_disk_dma.cpp - Fixed-disk Multiword DMA (NS_M18_ATA_DISK_DMA)
 *  unit tests through dev_ata's MMIO surface and dev_dbdma's descriptor engine.
 *
 *  Covers:
 *    1. Flag-OFF parity (unset, "0", refused value; IDENTIFY, SET FEATURES,
 *       0xC8-0xCB refusal, AtaFormatStats unchanged).
 *    2. Flag-ON IDENTIFY advertisement (words 49/53/63/64-68/88) and SET
 *       FEATURES MWDMA 0-2 / PIO 0-4 selection & SWDMA/UDMA refusal, plus
 *       removable-slave exclusion.
 *    3. 32 x 4 KiB scatter-gather 128 KiB (seccount=0 => 256 sectors) READ/WRITE
 *       DMA round-trip (1 IRQ/cmd, 0 PIO commands/data accesses), plus 0xC9/0xCB.
 *    4. 2 x 64 KiB reqCount==0 READ/WRITE DMA round-trip (128 KiB).
 *    5. CMD-first and RUN-first ordering for both READ DMA and WRITE DMA.
 *    6. Over-provisioned tail descriptor (partial residual + extra descriptor).
 *    7. Atomic discard of uncommitted short WRITE DMA on SRST, DRV switch, and
 *       replacing command.
 *    8. Error paths: past-end, read-only, direction mismatch (DBDMA DEAD), and
 *       commit-time backend write failure.
 *    9. File-backed AtaFileBackend 256-sector round-trip (batch_write_syscalls==1,
 *       batch_read_syscalls==1).
 *   10. Shared-bus ATA disk DMA + ATAPI CD DMA alternation on one channel.
 */
#include "dev_ata.h"
#include "dev_atapi.h"
#include "dev_dbdma.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int n_pass = 0;
#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); \
		abort(); \
	} \
	n_pass++; \
} while (0)

#define ATA_BASE 0xF3020000u
#define NSECT    512u
#define CD_NBLK  8u

static uint8_t g_disk[NSECT * ATA_SECTOR_SIZE];
static uint8_t g_slave_disk[64u * ATA_SECTOR_SIZE];
static uint8_t g_iso[CD_NBLK * 2048u];
static uint8_t g_ram[512u * 1024u];
static bool g_fail_disk_write = false;

static int disk_read(void *opaque, uint64_t lba, uint8_t *buf)
{
	const uint8_t *img = (const uint8_t *)opaque;
	const uint64_t limit = (img == g_disk) ? NSECT : 64u;
	if (lba >= limit) return -1;
	memcpy(buf, img + lba * ATA_SECTOR_SIZE, ATA_SECTOR_SIZE);
	return 0;
}

static int disk_write(void *opaque, uint64_t lba, const uint8_t *buf)
{
	if (g_fail_disk_write) return -1;
	uint8_t *img = (uint8_t *)opaque;
	const uint64_t limit = (img == g_disk) ? NSECT : 64u;
	if (lba >= limit) return -1;
	memcpy(img + lba * ATA_SECTOR_SIZE, buf, ATA_SECTOR_SIZE);
	return 0;
}

static int iso_read(void *, uint64_t lba, uint8_t *buf)
{
	if (lba >= CD_NBLK) return -1;
	memcpy(buf, g_iso + lba * 2048u, 2048u);
	return 0;
}

static int ram_io(void *, uint32_t addr, void *buf, size_t len, int write)
{
	if (addr > sizeof g_ram || len > sizeof g_ram - addr) return -1;
	if (write) memcpy(g_ram + addr, buf, len);
	else memcpy(buf, g_ram + addr, len);
	return 0;
}

// Same shape as main_unix.cpp's ata_dbdma_transfer for disk + ATAPI DMA.
static int bridge_transfer(DbdmaChannel *chan, void *opaque, int output,
                           uint32_t guest_addr, uint32_t request, int,
                           uint32_t *residual)
{
	static uint8_t local[65536];
	AtaDevice *dev = (AtaDevice *)opaque;
	if (request > sizeof(local))
		return -1;
	if (dev->disk_dma && AtaDiskDmaActive(dev)) {
		uint32_t moved = 0;
		int rc;
		if (output) {
			if (AtaDiskDmaActive(dev) != 2)
				return -1;
			if (DbdmaReadGuest(chan, guest_addr, local, request))
				return -1;
			rc = AtaDiskDmaWrite(dev, local, request, &moved);
		} else {
			rc = AtaDiskDmaRead(dev, local, request, &moved);
			if (rc == ATA_DMA_OK && moved &&
			    DbdmaWriteGuest(chan, guest_addr, local, moved))
				return -1;
		}
		if (rc == ATA_DMA_OK) {
			*residual = request - moved;
			return DBDMA_XFER_OK;
		}
		if (rc == ATA_DMA_NOT_READY)
			return DBDMA_XFER_NOT_READY;
		return -1;
	}
	if (dev->atapi_dma && !output) {
		uint32_t moved = 0;
		const int rc = AtaAtapiDmaRead(dev, local, request, &moved);
		if (rc == ATA_DMA_OK) {
			if (moved && DbdmaWriteGuest(chan, guest_addr, local, moved))
				return -1;
			*residual = request - moved;
			return DBDMA_XFER_OK;
		}
		if (rc != ATA_DMA_NOT_READY)
			return -1;
	} else if (dev->disk_dma) {
		uint32_t moved = 0;
		(void)(output ? AtaDiskDmaWrite(dev, NULL, 0, &moved)
		              : AtaDiskDmaRead(dev, NULL, 0, &moved));
	}
	return DBDMA_XFER_NOT_READY;
}

static unsigned g_rises;
static bool g_level;
static void irq_out(void *, bool asserted)
{
	if (asserted && !g_level) g_rises++;
	g_level = asserted;
}

static AtaDevice g_dev;
static DbdmaChannel g_chan;
static void kick_cb(void *) { DbdmaKick(&g_chan); }

static void wr8(uint32_t off, uint8_t v) { AtaWrite(&g_dev, ATA_BASE + off, 1, v); }
static uint8_t rd8(uint32_t off) { return (uint8_t)AtaRead(&g_dev, ATA_BASE + off, 1); }
static uint16_t rd16(uint32_t off) { return (uint16_t)AtaRead(&g_dev, ATA_BASE + off, 2); }

static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint16_t get_le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static void put_desc(uint32_t at, uint16_t req, uint16_t cmd, uint32_t addr)
{
	memset(g_ram + at, 0, 16);
	put_le16(g_ram + at + 0, req);
	put_le16(g_ram + at + 2, cmd);
	put_le32(g_ram + at + 4, addr);
}

static void dbdma_w(uint32_t off, uint32_t natural)
{
	DbdmaWrite(&g_chan, g_chan.base + off, 4, __builtin_bswap32(natural));
}
static uint32_t dbdma_r(uint32_t off)
{
	return __builtin_bswap32((uint32_t)DbdmaRead(&g_chan, g_chan.base + off, 4));
}

static void setup_disk(bool disk_dma, bool read_only = false, bool atapi_slave = false)
{
	setenv(ATA_ENV_DISK_DMA, disk_dma ? "1" : "0", 1);
	setenv(ATA_ENV_ATAPI_DMA, "1", 1);
	g_fail_disk_write = false;
	AtaBackend be = {};
	be.opaque = g_disk;
	be.read_sector = disk_read;
	be.write_sector = read_only ? NULL : disk_write;
	be.total_sectors = NSECT;
	be.read_only = read_only ? 1 : 0;
	AtaReset(&g_dev, ATA_BASE, &be);
	AtaSetDiskDma(&g_dev, disk_dma);
	if (atapi_slave) {
		AtapiBackend cbe = {};
		cbe.read_block = iso_read;
		cbe.total_blocks = CD_NBLK;
		AtaConfigureAtapi(&g_dev, &cbe, true);
		AtaSetAtapiDma(&g_dev, true);
	}
	AtaBindIRQOutput(&g_dev, irq_out, NULL);
	AtaBindDmaKick(&g_dev, kick_cb, NULL);
	DbdmaReset(&g_chan, DBDMA_ATA_CORE99_BASE);
	DbdmaBindMemory(&g_chan, ram_io, NULL);
	DbdmaBindTransfer(&g_chan, bridge_transfer, &g_dev);
	memset(g_ram, 0, sizeof g_ram);
	g_rises = 0;
	g_level = false;
	wr8(ATA_REG_DEVICE, ATA_DEV_LBA);
	(void)rd8(ATA_REG_STATUS);
}

static void identify_disk(uint8_t out[512])
{
	wr8(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
	for (int i = 0; i < 256; i++) {
		const uint16_t w = rd16(ATA_REG_DATA);
		out[2 * i] = (uint8_t)w;
		out[2 * i + 1] = (uint8_t)(w >> 8);
	}
	(void)rd8(ATA_REG_STATUS);
}

static bool set_features_xfer(uint8_t mode)
{
	wr8(ATA_REG_FEATURES, ATA_FEAT_SET_TRANSFER_MODE);
	wr8(ATA_REG_SECCOUNT, mode);
	wr8(ATA_REG_COMMAND, ATA_CMD_SET_FEATURES);
	return (rd8(ATA_REG_STATUS) & ATA_SR_ERR) == 0;
}

static void issue_lba_cmd(uint64_t lba, uint8_t seccount, uint8_t cmd, bool slave = false)
{
	wr8(ATA_REG_DEVICE, (uint8_t)(ATA_DEV_LBA | (slave ? ATA_DEV_DRV : 0) | ((lba >> 24) & 0x0fu)));
	wr8(ATA_REG_SECCOUNT, seccount);
	wr8(ATA_REG_LBA_LOW, (uint8_t)(lba & 0xffu));
	wr8(ATA_REG_LBA_MID, (uint8_t)((lba >> 8) & 0xffu));
	wr8(ATA_REG_LBA_HIGH, (uint8_t)((lba >> 16) & 0xffu));
	wr8(ATA_REG_COMMAND, cmd);
}

static void packet_cmd(uint8_t features, uint16_t bcl, const uint8_t cdb[12])
{
	wr8(ATA_REG_FEATURES, features);
	wr8(ATA_REG_LBA_MID, (uint8_t)bcl);
	wr8(ATA_REG_LBA_HIGH, (uint8_t)(bcl >> 8));
	wr8(ATA_REG_COMMAND, ATA_CMD_PACKET);
	for (int i = 0; i < 12; i += 2)
		AtaWrite(&g_dev, ATA_BASE + ATA_REG_DATA, 2, (uint32_t)(cdb[i] | (cdb[i + 1] << 8)));
}

static void fill_pattern(uint8_t *p, size_t len, uint32_t seed)
{
	for (size_t i = 0; i < len; i++)
		p[i] = (uint8_t)((seed * 31u + i * 17u + (i >> 8) * 13u) & 0xffu);
}

static void test_flag_off_parity(void)
{
	// Env parsing: unset -> ON (default), "1" -> ON, "0" -> OFF, refused value -> OFF.
	unsetenv(ATA_ENV_DISK_DMA);
	CHECK(AtaDiskDmaRequested());
	AtaReset(&g_dev, ATA_BASE, NULL);
	CHECK(g_dev.disk_dma == 1);

	setenv(ATA_ENV_DISK_DMA, "0", 1);
	CHECK(!AtaDiskDmaRequested());
	AtaReset(&g_dev, ATA_BASE, NULL);
	CHECK(g_dev.disk_dma == 0);

	setenv(ATA_ENV_DISK_DMA, "bogus", 1);
	CHECK(!AtaDiskDmaRequested());
	AtaReset(&g_dev, ATA_BASE, NULL);
	CHECK(g_dev.disk_dma == 0);

	setenv(ATA_ENV_DISK_DMA, "1", 1);
	CHECK(AtaDiskDmaRequested());
	AtaReset(&g_dev, ATA_BASE, NULL);
	CHECK(g_dev.disk_dma == 1);

	// Flag OFF: IDENTIFY, SET FEATURES, 0xC8-0xCB, AtaFormatStats unchanged.
	setup_disk(false);
	uint8_t id_off[512];
	identify_disk(id_off);
	CHECK(get_le16(id_off + 2 * 49) == 0x0200);
	CHECK(get_le16(id_off + 2 * 53) == 0x0000);
	CHECK(get_le16(id_off + 2 * 63) == 0x0000);
	CHECK(get_le16(id_off + 2 * 64) == 0x0000);
	CHECK(get_le16(id_off + 2 * 88) == 0x0000);

	CHECK(set_features_xfer(0x08));    // default PIO stays accepted
	CHECK(!set_features_xfer(0x22));   // MWDMA2 aborted when flag OFF
	CHECK(!set_features_xfer(0x0c));   // PIO4 aborted when flag OFF

	const uint8_t dma_cmds[] = {
		ATA_CMD_READ_DMA, ATA_CMD_READ_DMA_NORET,
		ATA_CMD_WRITE_DMA, ATA_CMD_WRITE_DMA_NORET
	};
	for (unsigned i = 0; i < 4; i++) {
		g_rises = 0;
		issue_lba_cmd(0, 1, dma_cmds[i]);
		const uint8_t st = rd8(ATA_REG_STATUS);
		CHECK((st & ATA_SR_ERR) != 0 && rd8(ATA_REG_ERROR) == ATA_ER_ABRT);
		CHECK(g_rises == 1);
		CHECK(!AtaDiskDmaActive(&g_dev));
	}
	char stats[2048];
	CHECK(AtaFormatStats(&g_dev, stats, sizeof stats) > 0);
	CHECK(strstr(stats, "disk_dma=") == NULL);
}

static void test_identify_and_set_features(void)
{
	setup_disk(true);
	uint8_t id[512];
	identify_disk(id);
	CHECK(get_le16(id + 2 * 49) == 0x0300);
	CHECK(get_le16(id + 2 * 53) == 0x0002);
	CHECK(get_le16(id + 2 * 63) == 0x0007);
	CHECK(get_le16(id + 2 * 64) == 0x0003);
	CHECK(get_le16(id + 2 * 65) == 0x0078);
	CHECK(get_le16(id + 2 * 66) == 0x0078);
	CHECK(get_le16(id + 2 * 67) == 0x0078);
	CHECK(get_le16(id + 2 * 68) == 0x0078);
	CHECK(get_le16(id + 2 * 88) == 0x0000);

	// Reject SWDMA, UDMA, MWDMA3, invalid PIO modes.
	CHECK(!set_features_xfer(0x10));
	CHECK(!set_features_xfer(0x12));
	CHECK(!set_features_xfer(0x23));
	CHECK(!set_features_xfer(0x40));
	CHECK(!set_features_xfer(0x45));
	CHECK(!set_features_xfer(0x0d));

	// Accept MWDMA 0, 1, 2 and reflect selection in word 63.
	for (uint8_t m = 0; m <= 2; m++) {
		CHECK(set_features_xfer((uint8_t)(0x20u + m)));
		identify_disk(id);
		CHECK(get_le16(id + 2 * 63) == (uint16_t)(0x0007u | (1u << (8u + m))));
	}

	// Accept PIO 0x00, 0x01, 0x08..0x0C and clear MWDMA selection.
	const uint8_t pio_modes[] = { 0x00, 0x01, 0x08, 0x09, 0x0a, 0x0b, 0x0c };
	for (unsigned i = 0; i < sizeof(pio_modes); i++) {
		CHECK(set_features_xfer(0x22));
		CHECK(set_features_xfer(pio_modes[i]));
		identify_disk(id);
		CHECK(get_le16(id + 2 * 63) == 0x0007);
	}
	CHECK(set_features_xfer(0x22));

	// Removable slave stays PIO-only (no DMA advertised, MWDMA refused).
	AtaBackend sbe = {};
	sbe.opaque = g_slave_disk;
	sbe.read_sector = disk_read;
	sbe.write_sector = disk_write;
	sbe.total_sectors = 64u;
	AtaConfigureRemovableSlave(&g_dev, &sbe);
	wr8(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);
	identify_disk(id);
	CHECK(get_le16(id + 2 * 49) == 0x0200);
	CHECK(get_le16(id + 2 * 63) == 0x0000);
	CHECK(!set_features_xfer(0x22));
	CHECK(set_features_xfer(0x08));
}

static void test_scatter_gather_128k_roundtrip(void)
{
	setup_disk(true);
	CHECK(set_features_xfer(0x22));

	// Prepare 128 KiB payload at g_ram + 0x10000..0x30000.
	const uint32_t tx_buf = 0x10000u;
	const uint32_t rx_buf = 0x30000u;
	const uint32_t desc_base = 0x0000u;
	fill_pattern(g_ram + tx_buf, 128u * 1024u, 42u);
	memset(g_disk, 0, sizeof g_disk);

	// Build 32 x 4 KiB OUTPUT descriptors + STOP (128 KiB = 256 sectors).
	for (unsigned i = 0; i < 32; i++) {
		const uint16_t cmd = (i == 31) ? DBDMA_CMD_OUTPUT_LAST : DBDMA_CMD_OUTPUT_MORE;
		put_desc(desc_base + i * 16u, 4096u, cmd, tx_buf + i * 4096u);
	}
	put_desc(desc_base + 32u * 16u, 0, DBDMA_CMD_STOP, 0);

	// CMD-first WRITE DMA (seccount=0 => 256 sectors) at LBA 100.
	g_rises = 0;
	issue_lba_cmd(100, 0, ATA_CMD_WRITE_DMA);
	CHECK(g_rises == 0);   // no INTRQ before DMA completes
	CHECK((rd8(ATA_REG_ALTSTATUS) & ATA_SR_DRQ) != 0);
	CHECK(AtaDiskDmaActive(&g_dev) == 2);
	// Disk untouched prior to DMA completion.
	CHECK(g_disk[100 * ATA_SECTOR_SIZE] == 0);

	dbdma_w(DBDMA_REG_CMDPTR_LO, desc_base);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);   // RUN
	CHECK(g_rises == 1);
	CHECK(rd8(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(!AtaDiskDmaActive(&g_dev));
	CHECK(dbdma_r(DBDMA_REG_STATUS) == DBDMA_RUN);
	CHECK(g_chan.transfer_bytes == 128u * 1024u);
	CHECK(g_dev.write_cmds == 0 && g_dev.write_dma_cmds == 1);
	CHECK(g_dev.sectors_written == 256u && g_dev.dma_sectors_written == 256u);
	CHECK(memcmp(g_disk + 100u * ATA_SECTOR_SIZE, g_ram + tx_buf, 128u * 1024u) == 0);

	// Build 32 x 4 KiB INPUT descriptors + STOP, READ DMA (0xC9 alias) back.
	dbdma_w(DBDMA_REG_CONTROL, 0x80000000u);   // stop RUN
	for (unsigned i = 0; i < 32; i++) {
		const uint16_t cmd = (i == 31) ? DBDMA_CMD_INPUT_LAST : DBDMA_CMD_INPUT_MORE;
		put_desc(desc_base + i * 16u, 4096u, cmd, rx_buf + i * 4096u);
	}
	put_desc(desc_base + 32u * 16u, 0, DBDMA_CMD_STOP, 0);

	g_rises = 0;
	issue_lba_cmd(100, 0, ATA_CMD_READ_DMA_NORET);
	CHECK(g_rises == 0);
	CHECK(AtaDiskDmaActive(&g_dev) == 1);
	dbdma_w(DBDMA_REG_CMDPTR_LO, desc_base);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(g_rises == 1);
	CHECK(rd8(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(g_dev.read_cmds == 0 && g_dev.read_dma_cmds == 1);
	CHECK(g_dev.sectors_read == 256u && g_dev.dma_sectors_read == 256u);
	CHECK(memcmp(g_ram + rx_buf, g_ram + tx_buf, 128u * 1024u) == 0);
}

static void test_two_64k_reqcount_zero_roundtrip(void)
{
	setup_disk(true);
	const uint32_t tx_buf = 0x10000u;
	const uint32_t rx_buf = 0x30000u;
	fill_pattern(g_ram + tx_buf, 128u * 1024u, 99u);
	memset(g_disk, 0, sizeof g_disk);

	// 2 x 64 KiB (reqCount == 0) OUTPUT descriptors -> WRITE DMA 0xCB (256 sectors).
	put_desc(0x00, 0, DBDMA_CMD_OUTPUT_MORE, tx_buf);
	put_desc(0x10, 0, DBDMA_CMD_OUTPUT_LAST, tx_buf + 65536u);
	put_desc(0x20, 0, DBDMA_CMD_STOP, 0);
	g_rises = 0;
	issue_lba_cmd(64, 0, ATA_CMD_WRITE_DMA_NORET);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x00);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(g_rises == 1);
	CHECK(rd8(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(get_le16(g_ram + 0x0c) == 0 && get_le16(g_ram + 0x1c) == 0);
	CHECK(g_chan.transfer_bytes == 128u * 1024u);
	CHECK(memcmp(g_disk + 64u * ATA_SECTOR_SIZE, g_ram + tx_buf, 128u * 1024u) == 0);

	// 2 x 64 KiB (reqCount == 0) INPUT descriptors -> READ DMA 0xC8 (256 sectors).
	dbdma_w(DBDMA_REG_CONTROL, 0x80000000u);
	put_desc(0x00, 0, DBDMA_CMD_INPUT_MORE, rx_buf);
	put_desc(0x10, 0, DBDMA_CMD_INPUT_LAST, rx_buf + 65536u);
	put_desc(0x20, 0, DBDMA_CMD_STOP, 0);
	g_rises = 0;
	issue_lba_cmd(64, 0, ATA_CMD_READ_DMA);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x00);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(g_rises == 1);
	CHECK(rd8(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(get_le16(g_ram + 0x0c) == 0 && get_le16(g_ram + 0x1c) == 0);
	CHECK(g_chan.transfer_bytes == 256u * 1024u);
	CHECK(memcmp(g_ram + rx_buf, g_ram + tx_buf, 128u * 1024u) == 0);
}

static void test_run_first_and_overprovisioned_tail(void)
{
	setup_disk(true);
	fill_pattern(g_ram + 0x10000u, 8192u, 7u);
	memset(g_disk, 0, sizeof g_disk);

	// RUN-first WRITE DMA: channel waits ACTIVE, then CMD kicks and finishes it.
	put_desc(0x00, 8192u, DBDMA_CMD_OUTPUT_LAST, 0x10000u);
	put_desc(0x10, 0, DBDMA_CMD_STOP, 0);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x00);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(dbdma_r(DBDMA_REG_STATUS) == (DBDMA_RUN | DBDMA_ACTIVE));
	CHECK(g_chan.not_ready == 1 && g_chan.transfer_bytes == 0);
	CHECK(g_dev.disk_dma_not_ready >= 1);

	g_rises = 0;
	issue_lba_cmd(10, 16, ATA_CMD_WRITE_DMA);
	CHECK(g_rises == 1);
	CHECK(rd8(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(dbdma_r(DBDMA_REG_STATUS) == DBDMA_RUN);
	CHECK(g_chan.kicks == 1 && g_chan.transfer_bytes == 8192u);
	CHECK(memcmp(g_disk + 10u * ATA_SECTOR_SIZE, g_ram + 0x10000u, 8192u) == 0);

	// RUN-first READ DMA with over-provisioned tail descriptor + extra descriptor.
	dbdma_w(DBDMA_REG_CONTROL, 0x80000000u);
	put_desc(0x100, 4096u, DBDMA_CMD_INPUT_MORE, 0x20000u);
	put_desc(0x110, 8192u, DBDMA_CMD_INPUT_MORE, 0x21000u); // only 4096 bytes left -> res=4096
	put_desc(0x120, 4096u, DBDMA_CMD_INPUT_LAST, 0x23000u); // extra tail -> NOT_READY, not DEAD
	put_desc(0x130, 0, DBDMA_CMD_STOP, 0);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x100);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(dbdma_r(DBDMA_REG_STATUS) == (DBDMA_RUN | DBDMA_ACTIVE));

	g_rises = 0;
	issue_lba_cmd(10, 16, ATA_CMD_READ_DMA);   // 8192 bytes total
	CHECK(g_rises == 1);
	CHECK(rd8(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(get_le16(g_ram + 0x10c) == 0);
	CHECK(get_le16(g_ram + 0x11c) == 4096u);   // over-provisioned descriptor residual
	CHECK((dbdma_r(DBDMA_REG_STATUS) & DBDMA_DEAD) == 0);
	CHECK(dbdma_r(DBDMA_REG_STATUS) == (DBDMA_RUN | DBDMA_ACTIVE)); // parked on extra tail
	CHECK(dbdma_r(DBDMA_REG_CMDPTR_LO) == 0x120u);
	CHECK(memcmp(g_ram + 0x20000u, g_ram + 0x10000u, 8192u) == 0);
}

static void test_atomic_discard_on_short_write(void)
{
	setup_disk(true);
	fill_pattern(g_disk, 32u * ATA_SECTOR_SIZE, 123u);
	uint8_t orig[32u * ATA_SECTOR_SIZE];
	memcpy(orig, g_disk, sizeof orig);
	fill_pattern(g_ram + 0x10000u, 8192u, 250u);

	// 1. Short WRITE DMA (only 4096 of 8192 bytes sent) then SRST -> disk untouched.
	put_desc(0x00, 4096u, DBDMA_CMD_OUTPUT_LAST, 0x10000u);
	put_desc(0x10, 0, DBDMA_CMD_STOP, 0);
	g_rises = 0;
	issue_lba_cmd(4, 16, ATA_CMD_WRITE_DMA);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x00);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(g_rises == 0 && AtaDiskDmaActive(&g_dev) == 2);
	CHECK(g_dev.dma_offset == 4096u && g_dev.sectors_written == 0);
	CHECK(memcmp(g_disk, orig, sizeof orig) == 0);

	wr8(ATA_REG_DEVCTRL, ATA_DC_SRST);
	wr8(ATA_REG_DEVCTRL, 0);
	CHECK(!AtaDiskDmaActive(&g_dev) && g_dev.dma_active == 0);
	CHECK(g_dev.sectors_written == 0);
	CHECK(memcmp(g_disk, orig, sizeof orig) == 0);

	// 2. Short WRITE DMA then DRV switch -> discarded cleanly even if switched back.
	dbdma_w(DBDMA_REG_CONTROL, 0x80000000u);
	issue_lba_cmd(4, 16, ATA_CMD_WRITE_DMA);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x00);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(AtaDiskDmaActive(&g_dev) == 2 && g_dev.dma_offset == 4096u);

	wr8(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);
	wr8(ATA_REG_DEVICE, ATA_DEV_LBA);
	CHECK(!AtaDiskDmaActive(&g_dev) && g_dev.dma_active == 0);
	CHECK(g_dev.sectors_written == 0);
	CHECK(memcmp(g_disk, orig, sizeof orig) == 0);

	// 3. Short WRITE DMA then replacing command -> discarded cleanly.
	dbdma_w(DBDMA_REG_CONTROL, 0x80000000u);
	issue_lba_cmd(4, 16, ATA_CMD_WRITE_DMA);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x00);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(AtaDiskDmaActive(&g_dev) == 2);
	uint8_t id[512];
	identify_disk(id);
	CHECK(!AtaDiskDmaActive(&g_dev) && g_dev.sectors_written == 0);
	CHECK(memcmp(g_disk, orig, sizeof orig) == 0);
}

static void test_error_paths(void)
{
	// 1. Past-end READ DMA and WRITE DMA abort with ERR|ABRT + INTRQ.
	setup_disk(true);
	g_rises = 0;
	issue_lba_cmd(NSECT - 4, 8, ATA_CMD_READ_DMA);
	CHECK(g_rises == 1);
	CHECK((rd8(ATA_REG_STATUS) & ATA_SR_ERR) != 0 && rd8(ATA_REG_ERROR) == ATA_ER_ABRT);
	CHECK(!AtaDiskDmaActive(&g_dev) && g_dev.disk_dma_aborts == 1);

	g_rises = 0;
	issue_lba_cmd(NSECT, 1, ATA_CMD_WRITE_DMA);
	CHECK(g_rises == 1);
	CHECK((rd8(ATA_REG_STATUS) & ATA_SR_ERR) != 0 && rd8(ATA_REG_ERROR) == ATA_ER_ABRT);
	CHECK(!AtaDiskDmaActive(&g_dev) && g_dev.disk_dma_aborts == 2);

	// 2. Read-only WRITE DMA aborts with ERR|ABRT + INTRQ.
	setup_disk(true, /*read_only=*/true);
	g_rises = 0;
	issue_lba_cmd(0, 1, ATA_CMD_WRITE_DMA);
	CHECK(g_rises == 1);
	CHECK((rd8(ATA_REG_STATUS) & ATA_SR_ERR) != 0 && rd8(ATA_REG_ERROR) == ATA_ER_ABRT);
	CHECK(!AtaDiskDmaActive(&g_dev) && g_dev.disk_dma_aborts == 1);

	// 3. Direction mismatch: READ DMA + OUTPUT descriptor -> REFUSED & channel DEAD.
	setup_disk(true);
	issue_lba_cmd(0, 2, ATA_CMD_READ_DMA);
	uint32_t moved = 99;
	CHECK(AtaDiskDmaWrite(&g_dev, g_ram, 512, &moved) == ATA_DMA_REFUSED && moved == 0);
	put_desc(0x00, 1024u, DBDMA_CMD_OUTPUT_LAST, 0x10000u);
	put_desc(0x10, 0, DBDMA_CMD_STOP, 0);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x00);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK((dbdma_r(DBDMA_REG_STATUS) & DBDMA_DEAD) != 0);

	// 4. Direction mismatch: WRITE DMA + INPUT descriptor -> REFUSED & channel DEAD.
	setup_disk(true);
	issue_lba_cmd(0, 2, ATA_CMD_WRITE_DMA);
	CHECK(AtaDiskDmaRead(&g_dev, g_ram, 512, &moved) == ATA_DMA_REFUSED && moved == 0);
	put_desc(0x00, 1024u, DBDMA_CMD_INPUT_LAST, 0x10000u);
	put_desc(0x10, 0, DBDMA_CMD_STOP, 0);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x00);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK((dbdma_r(DBDMA_REG_STATUS) & DBDMA_DEAD) != 0);

	// 5. Commit-time backend write failure: sets ERR|ABRT + INTRQ, returns ATA_DMA_OK.
	setup_disk(true);
	g_fail_disk_write = true;
	g_rises = 0;
	issue_lba_cmd(0, 4, ATA_CMD_WRITE_DMA);
	put_desc(0x00, 2048u, DBDMA_CMD_OUTPUT_LAST, 0x10000u);
	put_desc(0x10, 0, DBDMA_CMD_STOP, 0);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x00);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(g_rises == 1);
	CHECK((rd8(ATA_REG_STATUS) & ATA_SR_ERR) != 0 && rd8(ATA_REG_ERROR) == ATA_ER_ABRT);
	CHECK(g_dev.backend_errors == 1 && g_dev.sectors_written == 0);
	CHECK((dbdma_r(DBDMA_REG_STATUS) & DBDMA_DEAD) == 0);
	g_fail_disk_write = false;
}

static void test_file_backend_256_sector_roundtrip(void)
{
	char path[] = "/tmp/test_ata_disk_dma_XXXXXX";
	const int fd = mkstemp(path);
	CHECK(fd >= 0);
	const size_t img_bytes = 512u * ATA_SECTOR_SIZE;
	uint8_t *zeros = (uint8_t *)calloc(1, img_bytes);
	CHECK(zeros != NULL);
	CHECK(write(fd, zeros, img_bytes) == (ssize_t)img_bytes);
	free(zeros);
	close(fd);

	AtaBackend fbe = {};
	CHECK(AtaBackendOpenFile(path, &fbe) == 0);
	CHECK(fbe.total_sectors == 512u && !fbe.read_only);

	setenv(ATA_ENV_DISK_DMA, "1", 1);
	AtaReset(&g_dev, ATA_BASE, &fbe);
	AtaSetDiskDma(&g_dev, true);
	AtaBindIRQOutput(&g_dev, irq_out, NULL);
	AtaBindDmaKick(&g_dev, kick_cb, NULL);
	DbdmaReset(&g_chan, DBDMA_ATA_CORE99_BASE);
	DbdmaBindMemory(&g_chan, ram_io, NULL);
	DbdmaBindTransfer(&g_chan, bridge_transfer, &g_dev);
	memset(g_ram, 0, sizeof g_ram);
	g_rises = 0; g_level = false;

	const uint32_t tx_buf = 0x10000u;
	const uint32_t rx_buf = 0x30000u;
	fill_pattern(g_ram + tx_buf, 128u * 1024u, 77u);

	// 256-sector WRITE DMA via 2 x 64 KiB descriptors -> exactly 1 batch_write_syscall.
	put_desc(0x00, 0, DBDMA_CMD_OUTPUT_MORE, tx_buf);
	put_desc(0x10, 0, DBDMA_CMD_OUTPUT_LAST, tx_buf + 65536u);
	put_desc(0x20, 0, DBDMA_CMD_STOP, 0);
	issue_lba_cmd(128, 0, ATA_CMD_WRITE_DMA);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x00);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(g_rises == 1);
	CHECK(rd8(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(g_dev.batch_write_syscalls == 1);
	CHECK(g_dev.sectors_written == 256u && g_dev.dma_sectors_written == 256u);

	// 256-sector READ DMA via 2 x 64 KiB descriptors -> exactly 1 batch_read_syscall.
	dbdma_w(DBDMA_REG_CONTROL, 0x80000000u);
	put_desc(0x00, 0, DBDMA_CMD_INPUT_MORE, rx_buf);
	put_desc(0x10, 0, DBDMA_CMD_INPUT_LAST, rx_buf + 65536u);
	put_desc(0x20, 0, DBDMA_CMD_STOP, 0);
	g_rises = 0;
	issue_lba_cmd(128, 0, ATA_CMD_READ_DMA);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x00);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(g_rises == 1);
	CHECK(rd8(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(g_dev.batch_read_syscalls == 1);
	CHECK(g_dev.sectors_read == 256u && g_dev.dma_sectors_read == 256u);
	CHECK(memcmp(g_ram + rx_buf, g_ram + tx_buf, 128u * 1024u) == 0);

	AtaBackendCloseFile(&fbe);
	unlink(path);
}

static void test_shared_bus_ata_and_atapi_alternation(void)
{
	fill_pattern(g_iso, sizeof g_iso, 211u);
	setup_disk(true, /*read_only=*/false, /*atapi_slave=*/true);

	// Select CD (slave) and clear UNIT ATTENTION.
	wr8(ATA_REG_DEVICE, ATA_DEV_DRV);
	(void)rd8(ATA_REG_STATUS);
	const uint8_t tur[12] = { 0x00 };
	packet_cmd(0, 0, tur);
	(void)rd8(ATA_REG_STATUS);
	CHECK(set_features_xfer(0x22));

	// Select master disk and enable MWDMA2.
	wr8(ATA_REG_DEVICE, ATA_DEV_LBA);
	CHECK(set_features_xfer(0x22));

	// 1. Disk WRITE DMA (8 sectors = 4096 bytes) at LBA 20.
	fill_pattern(g_ram + 0x10000u, 4096u, 55u);
	put_desc(0x00, 4096u, DBDMA_CMD_OUTPUT_LAST, 0x10000u);
	put_desc(0x10, 0, DBDMA_CMD_STOP, 0);
	g_rises = 0;
	issue_lba_cmd(20, 8, ATA_CMD_WRITE_DMA);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x00);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(g_rises == 1 && rd8(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));

	// 2. ATAPI CD DMA READ(10) (2 blocks = 4096 bytes) at LBA 3.
	dbdma_w(DBDMA_REG_CONTROL, 0x80000000u);
	wr8(ATA_REG_DEVICE, ATA_DEV_DRV);
	uint8_t cdb[12] = { 0x28, 0, 0, 0, 0, 3, 0, 0, 2, 0, 0, 0 };
	g_rises = 0;
	packet_cmd(0x01, 2048u, cdb);
	CHECK(g_rises == 0 && AtaAtapiDmaActive(&g_dev) && !AtaDiskDmaActive(&g_dev));
	put_desc(0x20, 4096u, DBDMA_CMD_INPUT_LAST, 0x20000u);
	put_desc(0x30, 0, DBDMA_CMD_STOP, 0);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x20);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(g_rises == 1 && (rd8(ATA_REG_STATUS) & (ATA_SR_DRQ | ATA_SR_ERR)) == 0);
	CHECK(memcmp(g_ram + 0x20000u, g_iso + 3u * 2048u, 4096u) == 0);

	// 3. Disk READ DMA back from LBA 20.
	dbdma_w(DBDMA_REG_CONTROL, 0x80000000u);
	wr8(ATA_REG_DEVICE, ATA_DEV_LBA);
	g_rises = 0;
	issue_lba_cmd(20, 8, ATA_CMD_READ_DMA);
	CHECK(g_rises == 0 && AtaDiskDmaActive(&g_dev) == 1 && !AtaAtapiDmaActive(&g_dev));
	put_desc(0x40, 4096u, DBDMA_CMD_INPUT_LAST, 0x30000u);
	put_desc(0x50, 0, DBDMA_CMD_STOP, 0);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x40);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(g_rises == 1 && rd8(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(memcmp(g_ram + 0x30000u, g_ram + 0x10000u, 4096u) == 0);

	// 4. Power management: STANDBY -> READ DMA wakes disk to ACTIVE.
	wr8(ATA_REG_COMMAND, ATA_CMD_STANDBY_IMMEDIATE);
	(void)rd8(ATA_REG_STATUS);
	CHECK(g_dev.pm_state[0] == ATA_PM_STANDBY);
	dbdma_w(DBDMA_REG_CONTROL, 0x80000000u);
	issue_lba_cmd(20, 1, ATA_CMD_READ_DMA);
	CHECK(g_dev.pm_state[0] == ATA_PM_ACTIVE && g_dev.pm_wakes == 1);
	put_desc(0x60, 512u, DBDMA_CMD_INPUT_LAST, 0x32000u);
	put_desc(0x70, 0, DBDMA_CMD_STOP, 0);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x60);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	(void)rd8(ATA_REG_STATUS);

	char stats[2048];
	CHECK(AtaFormatStats(&g_dev, stats, sizeof stats) > 0);
	CHECK(strstr(stats, " disk_dma=on mwdma=2/-1 read_dma=2 write_dma=1 ") != NULL);
}

static void test_slave_hotswap_and_removable_dma_gates(void)
{
	setup_disk(true);
	// 1. Slave rebind/eject/insert must NOT cancel an in-flight master DMA transfer.
	issue_lba_cmd(0, 4, ATA_CMD_READ_DMA);
	CHECK(AtaDiskDmaActive(&g_dev) == 1 && g_dev.dma_dev == 0);
	AtaBackend slave_be = {};
	slave_be.opaque = g_slave_disk;
	slave_be.total_sectors = 64u;
	slave_be.read_sector = disk_read;
	slave_be.write_sector = disk_write;
	AtaBindSlaveBackend(&g_dev, &slave_be);
	CHECK(AtaDiskDmaActive(&g_dev) == 1 && g_dev.dma_dev == 0);
	AtaConfigureRemovableSlave(&g_dev, &slave_be);
	CHECK(AtaDiskDmaActive(&g_dev) == 1 && g_dev.dma_dev == 0);
	AtaSetRemovableSlaveMedia(&g_dev, NULL);
	CHECK(AtaDiskDmaActive(&g_dev) == 1 && g_dev.dma_dev == 0);

	// 2. Fixed slave DMA transfer IS cancelled by slave rebind, clearing DRQ.
	setup_disk(true);
	AtaBindSlaveBackend(&g_dev, &slave_be);
	wr8(ATA_REG_SECCOUNT, 4);
	wr8(ATA_REG_LBA_LOW, 0);
	wr8(ATA_REG_LBA_MID, 0);
	wr8(ATA_REG_LBA_HIGH, 0);
	wr8(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);
	wr8(ATA_REG_COMMAND, ATA_CMD_READ_DMA);
	CHECK(AtaDiskDmaActive(&g_dev) == 1 && g_dev.dma_dev == 1);
	CHECK((rd8(ATA_REG_ALTSTATUS) & ATA_SR_DRQ) != 0);
	AtaBindSlaveBackend(&g_dev, NULL);
	CHECK(AtaDiskDmaActive(&g_dev) == 0);
	CHECK((rd8(ATA_REG_ALTSTATUS) & ATA_SR_DRQ) == 0);

	// 3. Removable slave refuses READ DMA and WRITE DMA with ERR|ABRT even when disk_dma=1.
	setup_disk(true);
	AtaConfigureRemovableSlave(&g_dev, &slave_be);
	wr8(ATA_REG_SECCOUNT, 1);
	wr8(ATA_REG_LBA_LOW, 0);
	wr8(ATA_REG_LBA_MID, 0);
	wr8(ATA_REG_LBA_HIGH, 0);
	wr8(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);
	wr8(ATA_REG_COMMAND, ATA_CMD_READ_DMA);
	CHECK((rd8(ATA_REG_STATUS) & ATA_SR_ERR) != 0 && rd8(ATA_REG_ERROR) == ATA_ER_ABRT);
	CHECK(AtaDiskDmaActive(&g_dev) == 0);

	wr8(ATA_REG_SECCOUNT, 1);
	wr8(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);
	wr8(ATA_REG_COMMAND, ATA_CMD_WRITE_DMA);
	CHECK((rd8(ATA_REG_STATUS) & ATA_SR_ERR) != 0 && rd8(ATA_REG_ERROR) == ATA_ER_ABRT);
	CHECK(AtaDiskDmaActive(&g_dev) == 0);
}

int main()
{
	test_flag_off_parity();
	test_identify_and_set_features();
	test_scatter_gather_128k_roundtrip();
	test_two_64k_reqcount_zero_roundtrip();
	test_run_first_and_overprovisioned_tail();
	test_atomic_discard_on_short_write();
	test_error_paths();
	test_file_backend_256_sector_roundtrip();
	test_shared_bus_ata_and_atapi_alternation();
	test_slave_hotswap_and_removable_dma_gates();
	printf("test_dev_ata_disk_dma: RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
