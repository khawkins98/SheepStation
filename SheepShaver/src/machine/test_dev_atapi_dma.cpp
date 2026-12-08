/*
 *  test_dev_atapi_dma.cpp - #2524 packet DMA on the shared ATA taskfile.
 *
 *  Drives the embedded ATAPI CD through dev_ata's MMIO surface and the ATA
 *  DBDMA channel the way a KeyLargo driver would, with a host array standing in
 *  for guest RAM. The transfer function below has the same shape as the
 *  NS_M18_ATAPI_DMA branch of main_unix.cpp's ata_dbdma_transfer (main_unix is
 *  not unit-testable in isolation). Contracts checked, each against QEMU master
 *  (hw/ide/core.c ide_atapi_identify / cmd_set_features / cmd_packet,
 *  hw/ide/atapi.c validate_bcl, hw/ide/macio.c pmac_ide_atapi_transfer_cb):
 *
 *    - flag off: IDENTIFY PACKET is byte-identical to the PIO-only device, MWDMA
 *      SET FEATURES aborts, and PACKET Features bit 0 is ignored (PIO + INTRQ);
 *    - flag on: words 49/53/63/64-68 advertise MWDMA 0-2, SET FEATURES MWDMA2
 *      sets the word-63 selected bit, SWDMA/UDMA still abort;
 *    - a DMA READ(10) crosses a multi-descriptor list with no per-block INTRQ,
 *      ignores the byte count limit, raises exactly one completion INTRQ,
 *      writes res_count for the descriptor that outlived the data, and leaves
 *      the Data-port read counter untouched;
 *    - RUN set before PACKET waits (not DEAD) and the device kick restarts it;
 *    - a small static reply (INQUIRY) goes by DMA as one chunk.
 */
#include "dev_ata.h"
#include "dev_atapi.h"
#include "dev_dbdma.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int n_pass = 0;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); abort(); } n_pass++; } while (0)

#define ATA_BASE 0xF3020000u
#define NBLK 8u
static uint8_t g_iso[NBLK * 2048];

static int iso_read(void *, uint64_t lba, uint8_t *buf)
{
	if (lba >= NBLK) return -1;
	memcpy(buf, g_iso + lba * 2048, 2048);
	return 0;
}

static uint8_t g_ram[65536];
static int ram(void *, uint32_t addr, void *buf, size_t len, int write)
{
	if (addr > sizeof g_ram || len > sizeof g_ram - addr) return -1;
	if (write) memcpy(g_ram + addr, buf, len);
	else memcpy(buf, g_ram + addr, len);
	return 0;
}

// Same shape as main_unix.cpp's NS_M18_ATAPI_DMA branch.
static int atapi_dma_transfer(DbdmaChannel *chan, void *opaque, int output,
                              uint32_t guest_addr, uint32_t request, int,
                              uint32_t *residual)
{
	static uint8_t local[65536];
	AtaDevice *dev = (AtaDevice *)opaque;
	if (output)
		return DBDMA_XFER_NOT_READY;
	if (request > sizeof(local))
		return -1;
	uint32_t moved = 0;
	const int rc = AtaAtapiDmaRead(dev, local, request, &moved);
	if (rc == ATA_DMA_NOT_READY) return DBDMA_XFER_NOT_READY;
	if (rc != ATA_DMA_OK) return -1;
	if (moved && DbdmaWriteGuest(chan, guest_addr, local, moved)) return -1;
	*residual = request - moved;
	return DBDMA_XFER_OK;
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
static void kick(void *) { DbdmaKick(&g_chan); }

static void wr8(uint32_t off, uint8_t v) { AtaWrite(&g_dev, ATA_BASE + off, 1, v); }
static uint8_t rd8(uint32_t off) { return (uint8_t)AtaRead(&g_dev, ATA_BASE + off, 1); }
static uint16_t rd16(uint32_t off) { return (uint16_t)AtaRead(&g_dev, ATA_BASE + off, 2); }

static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint16_t get_le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static void desc(uint32_t at, uint16_t req, uint16_t cmd, uint32_t addr)
{
	memset(g_ram + at, 0, 16);
	put_le16(g_ram + at, req);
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

static void setup(bool dma)
{
	setenv(ATA_ENV_ATAPI_DMA, dma ? "1" : "0", 1);
	AtaReset(&g_dev, ATA_BASE, NULL);
	AtapiBackend be = {};
	be.read_block = iso_read;
	be.total_blocks = NBLK;
	AtaConfigureAtapi(&g_dev, &be, false);   // CD = device 0 (installer topology)
	AtaSetAtapiDma(&g_dev, dma);
	AtaBindIRQOutput(&g_dev, irq_out, NULL);
	AtaBindDmaKick(&g_dev, kick, NULL);
	DbdmaReset(&g_chan, DBDMA_ATA_CORE99_BASE);
	DbdmaBindMemory(&g_chan, ram, NULL);
	DbdmaBindTransfer(&g_chan, atapi_dma_transfer, &g_dev);
	memset(g_ram, 0, sizeof g_ram);
	g_rises = 0;
	g_level = false;
	wr8(ATA_REG_DEVICE, 0x00);
	(void)rd8(ATA_REG_STATUS);   // retire the media-change UNIT ATTENTION edge
	// Retire the UNIT ATTENTION: TEST UNIT READY returns CHECK CONDITION once.
}

static void packet(uint8_t features, uint16_t bcl, const uint8_t cdb[12])
{
	wr8(ATA_REG_FEATURES, features);
	wr8(ATA_REG_LBA_MID, (uint8_t)bcl);
	wr8(ATA_REG_LBA_HIGH, (uint8_t)(bcl >> 8));
	wr8(ATA_REG_COMMAND, ATA_CMD_PACKET);
	for (int i = 0; i < 12; i += 2)
		AtaWrite(&g_dev, ATA_BASE + ATA_REG_DATA, 2, (uint32_t)(cdb[i] | (cdb[i + 1] << 8)));
}

static void clear_unit_attention(void)
{
	const uint8_t tur[12] = { 0x00 };
	packet(0, 0, tur);
	(void)rd8(ATA_REG_STATUS);
	g_rises = 0;
}

static void identify(uint8_t out[512])
{
	wr8(ATA_REG_COMMAND, ATA_CMD_IDENTIFY_PACKET);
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

static void read10(uint8_t cdb[12], uint32_t lba, uint16_t count)
{
	memset(cdb, 0, 12);
	cdb[0] = 0x28;
	cdb[2] = (uint8_t)(lba >> 24); cdb[3] = (uint8_t)(lba >> 16);
	cdb[4] = (uint8_t)(lba >> 8); cdb[5] = (uint8_t)lba;
	cdb[7] = (uint8_t)(count >> 8); cdb[8] = (uint8_t)count;
}

int main()
{
	for (unsigned i = 0; i < sizeof g_iso; i++)
		g_iso[i] = (uint8_t)((i / 2048) * 29u + i * 7u);

	// --- flag off: unchanged device ----------------------------------------
	setup(false);
	uint8_t id[512], ref[512];
	identify(id);
	AtapiBuildIdentifyPacket(ref);
	CHECK(memcmp(id, ref, 512) == 0);                 // byte-identical to PIO-only
	CHECK(get_le16(id + 2 * 49) == 0 && get_le16(id + 2 * 63) == 0);
	CHECK(!set_features_xfer(0x22));                  // MWDMA2 aborts
	CHECK(set_features_xfer(0x0c));                   // PIO4 still accepted
	clear_unit_attention();
	uint8_t cdb[12];
	read10(cdb, 1, 2);
	packet(0x01, 2048, cdb);                          // DMA bit ignored: PIO
	CHECK(g_rises == 1 && (rd8(ATA_REG_ALTSTATUS) & ATA_SR_DRQ));
	CHECK(g_dev.atapi.dma_cmds == 0);

	// --- default (env unset) is DMA on; =0 is the PIO-only rollback ----------
	// setup() sets the env and then forces the device bit, so check the env
	// parsing itself: AtaReset must follow NS_M18_ATAPI_DMA, not the caller.
	unsetenv(ATA_ENV_ATAPI_DMA);
	CHECK(AtaAtapiDmaRequested());                    // default on
	AtaReset(&g_dev, ATA_BASE, NULL);
	CHECK(g_dev.atapi_dma == 1);
	setenv(ATA_ENV_ATAPI_DMA, "0", 1);
	CHECK(!AtaAtapiDmaRequested());                   // =0 rollback
	AtaReset(&g_dev, ATA_BASE, NULL);
	CHECK(g_dev.atapi_dma == 0);                      // PIO-only exactly
	setenv(ATA_ENV_ATAPI_DMA, "2", 1);
	CHECK(!AtaAtapiDmaRequested());                   // REFUSED value -> PIO only

	// --- flag on: advertisement + SET FEATURES ------------------------------
	setup(true);
	identify(id);
	CHECK(get_le16(id + 2 * 49) == 0x0300);
	CHECK(get_le16(id + 2 * 53) == 0x0002);
	CHECK(get_le16(id + 2 * 63) == 0x0007);
	CHECK(get_le16(id + 2 * 64) == 0x0003 && get_le16(id + 2 * 65) == 0x00b4);
	CHECK(get_le16(id + 2 * 67) == 0x012c && get_le16(id + 2 * 88) == 0);
	CHECK(memcmp(id, ref, 98) == 0);                  // words 0-48 unchanged
	CHECK(!set_features_xfer(0x12));                  // SWDMA2: not advertised
	CHECK(!set_features_xfer(0x45));                  // UDMA5: not advertised
	CHECK(!set_features_xfer(0x23));                  // MWDMA3: not advertised
	CHECK(set_features_xfer(0x22));                   // MWDMA2
	identify(id);
	CHECK(get_le16(id + 2 * 63) == (0x0007 | (1u << 10)));
	CHECK(set_features_xfer(0x0c));                   // back to PIO deselects
	identify(id);
	CHECK(get_le16(id + 2 * 63) == 0x0007);
	CHECK(set_features_xfer(0x22));

	// --- DMA READ(10), PACKET then RUN, multi-descriptor, BCL ignored --------
	clear_unit_attention();
	const uint64_t pio_reads = g_dev.atapi.reads;
	read10(cdb, 2, 3);                                // 6144 bytes
	packet(0x01, 0x0800, cdb);                        // BCL 2048 would be 3 PIO blocks
	CHECK(g_rises == 0);                              // no INTRQ for the data phase
	CHECK(rd8(ATA_REG_ALTSTATUS) & ATA_SR_DRQ);
	CHECK(AtaAtapiDmaActive(&g_dev));
	desc(0x000, 4096, DBDMA_CMD_INPUT_MORE, 0x1000);
	desc(0x010, 4096, DBDMA_CMD_INPUT_LAST, 0x2000);
	desc(0x020, 0, DBDMA_CMD_STOP, 0);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);          // RUN
	CHECK(memcmp(g_ram + 0x1000, g_iso + 2 * 2048, 4096) == 0);
	CHECK(memcmp(g_ram + 0x2000, g_iso + 4 * 2048, 2048) == 0);
	CHECK(get_le16(g_ram + 0x00c) == 0);              // first descriptor filled
	CHECK(get_le16(g_ram + 0x01c) == 2048);           // second outlived the data
	CHECK(g_rises == 1);                              // one completion INTRQ
	const uint8_t st = rd8(ATA_REG_STATUS);
	CHECK((st & (ATA_SR_DRQ | ATA_SR_ERR)) == 0 && (st & ATA_SR_DRDY));
	CHECK(rd8(ATA_REG_SECCOUNT) == (ATAPI_IR_IO | ATAPI_IR_CD));
	// Taskfile register reads (Status, Sector Count) may forward to the packet
	// core; the 3072 Data-port word reads PIO would need are gone.
	CHECK(g_dev.atapi.reads - pio_reads < 8);
	CHECK(g_dev.atapi.dma_bytes == 6144 && g_dev.atapi.dma_cmds == 1);
	CHECK(dbdma_r(DBDMA_REG_STATUS) == DBDMA_RUN);    // STOP reached
	CHECK(g_dev.cur_cmd == 0);

	// --- RUN before PACKET: waits, then the device kick completes it --------
	dbdma_w(DBDMA_REG_CONTROL, 0x80000000u);          // clear RUN
	desc(0x100, 2048, DBDMA_CMD_INPUT_LAST, 0x4000);
	desc(0x110, 0, DBDMA_CMD_STOP, 0);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x100);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	CHECK(dbdma_r(DBDMA_REG_STATUS) == (DBDMA_RUN | DBDMA_ACTIVE));
	CHECK(g_chan.not_ready == 1 && g_chan.transfer_bytes == 6144);
	g_rises = 0;
	read10(cdb, 7, 1);
	packet(0x01, 0xfffe, cdb);
	CHECK(memcmp(g_ram + 0x4000, g_iso + 7 * 2048, 2048) == 0);
	CHECK(g_rises == 1 && g_chan.kicks == 2);         // one kick per DMA data phase
	CHECK(dbdma_r(DBDMA_REG_STATUS) == DBDMA_RUN);
	(void)rd8(ATA_REG_STATUS);

	// --- static reply by DMA: INQUIRY as one chunk --------------------------
	dbdma_w(DBDMA_REG_CONTROL, 0x80000000u);
	desc(0x200, 96, DBDMA_CMD_INPUT_LAST, 0x5000);
	desc(0x210, 0, DBDMA_CMD_STOP, 0);
	dbdma_w(DBDMA_REG_CMDPTR_LO, 0x200);
	g_rises = 0;
	uint8_t inq[12] = { 0x12, 0, 0, 0, 96, 0 };
	packet(0x01, 0x0010, inq);                        // BCL 16 ignored under DMA
	CHECK(g_rises == 0);
	dbdma_w(DBDMA_REG_CONTROL, 0x80008000u);
	const uint16_t inq_res = get_le16(g_ram + 0x20c);
	CHECK(inq_res < 96 && inq_res > 0);               // reply shorter than the buffer
	CHECK((g_ram[0x5000] & 0x1f) == ATAPI_PERIPHERAL_CDROM);
	CHECK(g_rises == 1);
	(void)rd8(ATA_REG_STATUS);

	// --- a PIO packet after DMA ones still interrupts per block -------------
	g_rises = 0;
	read10(cdb, 0, 2);
	packet(0x00, 2048, cdb);
	CHECK(g_rises == 1 && (rd8(ATA_REG_ALTSTATUS) & ATA_SR_DRQ));
	CHECK(!AtaAtapiDmaActive(&g_dev));
	uint32_t moved = 99;
	CHECK(AtaAtapiDmaRead(&g_dev, g_ram, 16, &moved) == ATA_DMA_NOT_READY && moved == 0);

	char stats[1024];
	CHECK(AtapiFormatStats(&g_dev.atapi, stats, sizeof stats) > 0);
	CHECK(strstr(stats, " dma=on mwdma=2 dma_cmds=3 dma_bytes=") != NULL);
	printf("test_dev_atapi_dma: RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
