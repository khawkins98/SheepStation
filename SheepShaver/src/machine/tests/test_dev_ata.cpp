/*
 *  test_dev_ata.cpp - Unit tests for the native polled-PIO IDE/ATA transport.
 *
 *  Register-level, no emulator / no boot: an in-memory backend stands in for the
 *  HFS image (the file backend is proven separately by inspection — it is not on
 *  any tested path).  Vectors pin VALUES, not echoes: the reset signature, the
 *  IDENTIFY block (LBA-capable bit, capacity words, model string), READ SECTORS
 *  LBA/CHS math + multi-sector streaming, the BSY/DRQ/RDY status transitions,
 *  WRITE SECTORS round-trip, read-only abort, out-of-range/invalid-CHS abort,
 *  presence-detect readback, and unsupported-command abort. Conformance target: ATA-4/6 spec
 *  (the guest-driver identity is inferred — see dev_ata.h Rule-0 caveat).
 */
#include "dev_ata.h"
#include "device_state_codec.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>   // #2524 test: mkstemp
#include <unistd.h>   // #2524 test: dup/dup2/ftruncate

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

#define BASE 0xF3020000u

// --- In-memory backend: N sectors, each stamped with its own LBA + a pattern ---
#define NSECT 4096u   // 2 MB image
static uint8_t g_img[NSECT * ATA_SECTOR_SIZE];
static uint8_t g_slave_img[NSECT * ATA_SECTOR_SIZE];
static uint8_t g_cd_img[2 * ATAPI_BLOCK_SIZE];
static uint8_t g_zip_img[8 * ATAPI_ZIP_BLOCK_SIZE];
static int g_backend_ro = 0;

static void stamp_sector(uint64_t lba)
{
	uint8_t *s = g_img + lba * ATA_SECTOR_SIZE;
	// first 8 bytes: LBA little-endian; rest: (lba*31 + i) pattern
	for (int i = 0; i < 8; i++) s[i] = (uint8_t)((lba >> (8 * i)) & 0xFF);
	for (unsigned i = 8; i < ATA_SECTOR_SIZE; i++)
		s[i] = (uint8_t)((lba * 31u + i) & 0xFF);
}

static int mem_read(void *opaque, uint64_t lba, uint8_t *buf)
{
	(void)opaque;
	if (lba >= NSECT) return -1;
	memcpy(buf, g_img + lba * ATA_SECTOR_SIZE, ATA_SECTOR_SIZE);
	return 0;
}
static int mem_write(void *opaque, uint64_t lba, const uint8_t *buf)
{
	(void)opaque;
	if (lba >= NSECT || g_backend_ro) return -1;
	memcpy(g_img + lba * ATA_SECTOR_SIZE, buf, ATA_SECTOR_SIZE);
	return 0;
}
static int slave_read(void *, uint64_t lba, uint8_t *buf)
{
	if (lba >= NSECT) return -1;
	memcpy(buf, g_slave_img + lba * ATA_SECTOR_SIZE, ATA_SECTOR_SIZE);
	return 0;
}
static int cd_read(void *, uint64_t lba, uint8_t *buf)
{
	if (lba >= 2) return -1;
	memcpy(buf, g_cd_img + lba * ATAPI_BLOCK_SIZE, ATAPI_BLOCK_SIZE);
	return 0;
}
static int zip_read(void *, uint64_t lba, uint8_t *buf)
{
	if (lba >= 8) return -1;
	memcpy(buf, g_zip_img + lba * ATAPI_ZIP_BLOCK_SIZE, ATAPI_ZIP_BLOCK_SIZE);
	return 0;
}
static int zip_write(void *, uint64_t lba, const uint8_t *buf)
{
	if (lba >= 8) return -1;
	memcpy(g_zip_img + lba * ATAPI_ZIP_BLOCK_SIZE, buf, ATAPI_ZIP_BLOCK_SIZE);
	return 0;
}

static AtaDevice dev;
static int g_irq_edges;
static bool g_irq_level;

static void irq_edge(void *, bool asserted)
{
	g_irq_edges++;
	g_irq_level = asserted;
}

static void fresh(int read_only)
{
	for (uint64_t s = 0; s < NSECT; s++) stamp_sector(s);
	g_backend_ro = read_only;
	AtaBackend be;
	memset(&be, 0, sizeof(be));
	be.opaque = NULL;
	be.read_sector = mem_read;
	be.write_sector = read_only ? NULL : mem_write;
	be.total_sectors = NSECT;
	be.read_only = read_only;
	AtaReset(&dev, BASE, &be);
}

static uint8_t  rb(uint32_t off)              { return (uint8_t)AtaRead(&dev, BASE + off, 1); }
static void     wb(uint32_t off, uint8_t v)   { AtaWrite(&dev, BASE + off, 1, v); }
static uint16_t rdata16(void)                 { return (uint16_t)AtaRead(&dev, BASE + ATA_REG_DATA, 2); }
static void     wdata16(uint16_t v)           { AtaWrite(&dev, BASE + ATA_REG_DATA, 2, v); }
static uint32_t rtiming(void)                 { return (uint32_t)AtaRead(&dev, BASE + ATA_REG_TIMING, 4); }
static void     wtiming(uint32_t v)           { AtaWrite(&dev, BASE + ATA_REG_TIMING, 4, v); }

// Read one full 512-byte sector out of the FIFO into `out` (256 LE words).
static void drain_sector(uint8_t *out)
{
	for (unsigned i = 0; i < ATA_SECTOR_SIZE / 2; i++) {
		uint16_t w = rdata16();
		out[i * 2 + 0] = (uint8_t)(w & 0xFF);
		out[i * 2 + 1] = (uint8_t)(w >> 8);
	}
}

// Program the taskfile for an LBA28 access.
static void set_lba(uint64_t lba, uint8_t count)
{
	wb(ATA_REG_SECCOUNT, count);
	wb(ATA_REG_LBA_LOW,  (uint8_t)(lba & 0xFF));
	wb(ATA_REG_LBA_MID,  (uint8_t)((lba >> 8) & 0xFF));
	wb(ATA_REG_LBA_HIGH, (uint8_t)((lba >> 16) & 0xFF));
	wb(ATA_REG_DEVICE,   (uint8_t)(ATA_DEV_LBA | ((lba >> 24) & 0x0F)));
}

// ---------------------------------------------------------------------------
// #2524 [ATA-ERR] live receipt. Captures fd 2 (the receipt bypasses stdio).

static int g_cap_saved = -1, g_cap_fd = -1;
static char g_cap_path[64];

static void capture_begin(void)
{
	fflush(stderr);
	strcpy(g_cap_path, "/tmp/test_dev_ata_cap.XXXXXX");
	g_cap_fd = mkstemp(g_cap_path);
	assert(g_cap_fd >= 0);
	g_cap_saved = dup(2);
	dup2(g_cap_fd, 2);
}

static const char *capture_end(char *out, size_t cap)
{
	fflush(stderr);
	dup2(g_cap_saved, 2);
	close(g_cap_saved);
	lseek(g_cap_fd, 0, SEEK_SET);
	ssize_t n = read(g_cap_fd, out, cap - 1);
	out[n < 0 ? 0 : n] = 0;
	close(g_cap_fd);
	unlink(g_cap_path);
	return out;
}

static unsigned count_substr(const char *hay, const char *needle)
{
	unsigned n = 0;
	for (const char *p = strstr(hay, needle); p; p = strstr(p + 1, needle)) n++;
	return n;
}

static int fail_read_at7(void *, uint64_t lba, uint8_t *buf)
{
	if (lba == 7) return -1;
	memset(buf, 0, ATA_SECTOR_SIZE);
	return 0;
}

static void ata_read_one(uint64_t lba)
{
	wb(ATA_REG_SECCOUNT, 1);
	wb(ATA_REG_LBA_LOW,  (uint8_t)(lba & 0xFF));
	wb(ATA_REG_LBA_MID,  (uint8_t)((lba >> 8) & 0xFF));
	wb(ATA_REG_LBA_HIGH, (uint8_t)((lba >> 16) & 0xFF));
	wb(ATA_REG_DEVICE,   (uint8_t)(ATA_DEV_LBA | ((lba >> 24) & 0x0F)));
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
}

static void test_ata_err_receipt_2524(void)
{
	static char out[8192];
	uint8_t s[ATA_SECTOR_SIZE];
	AtaErrReceiptCounters c;

	// 1. Success path: silent, nothing counted.
	AtaErrReceiptResetForTest();
	fresh(0);
	capture_begin();
	ata_read_one(3);
	drain_sector(s);
	capture_end(out, sizeof(out));
	CHECK(out[0] == 0);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.read_errors == 0 && c.short_reads == 0 && c.suppressed == 0);

	// 2. Backend read failure: guest sees ERR/ABRT as before, one line printed.
	{
		AtaBackend be = {};
		be.read_sector = fail_read_at7;
		be.total_sectors = NSECT;
		AtaReset(&dev, BASE, &be);
	}
	capture_begin();
	ata_read_one(7);
	capture_end(out, sizeof(out));
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
	CHECK(dev.backend_errors == 1);
	CHECK(count_substr(out, "[ATA-ERR] read-error lba=7 dev=0 ") == 1);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.read_errors == 1);

	// 3. Host short read through the real file backend: still a zero-filled
	//    success sector (unchanged), first N printed, then suppressed.
	AtaErrReceiptResetForTest();
	char img_path[] = "/tmp/test_dev_ata_img.XXXXXX";
	int img = mkstemp(img_path);
	assert(img >= 0);
	{
		uint8_t fill[2 * ATA_SECTOR_SIZE];
		memset(fill, 0x5C, sizeof(fill));
		CHECK(write(img, fill, sizeof(fill)) == (ssize_t)sizeof(fill));
	}
	AtaBackend fbe;
	CHECK(AtaBackendOpenFile(img_path, &fbe) == 0);
	CHECK(ftruncate(img, ATA_SECTOR_SIZE + 40) == 0);
	AtaReset(&dev, BASE, &fbe);
	capture_begin();
	ata_read_one(0);
	drain_sector(s);
	CHECK(s[0] == 0x5C && s[ATA_SECTOR_SIZE - 1] == 0x5C);
	const unsigned reps = ATAPI_ERR_RECEIPT_FIRST_N + 2;
	for (unsigned i = 0; i < reps; i++) {
		ata_read_one(1);
		CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) == 0);
		drain_sector(s);
		CHECK(s[39] == 0x5C && s[40] == 0 && s[ATA_SECTOR_SIZE - 1] == 0);
	}
	capture_end(out, sizeof(out));
	CHECK(count_substr(out, "[ATA-ERR] short-read lba=1 want=512 got=40 zero_filled=472 (count=1)") == 1);
	CHECK(count_substr(out, "[ATA-ERR] short-read ") == ATAPI_ERR_RECEIPT_FIRST_N);
	CHECK(count_substr(out, "[ATA-ERR] further short-read receipts suppressed") == 1);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.short_reads == reps && c.short_zero_bytes == (uint64_t)reps * 472u);
	CHECK(c.suppressed == reps - ATAPI_ERR_RECEIPT_FIRST_N);
	CHECK(dev.backend_errors == 0);

	// 4. Exit summary carries the counters within main_unix's 768-byte buffer.
	{
		char sbuf[1024];
		CHECK(AtaFormatStats(&dev, sbuf, sizeof(sbuf)) < sizeof(sbuf));
		char want[96];
		snprintf(want, sizeof(want), " proc_short_rd=%u proc_short_zero_B=%u proc_host_rd_fail=0",
		         reps, reps * 472u);
		CHECK(strstr(sbuf, want) != NULL);
	}
	AtaBackendCloseFile(&fbe);
	close(img);
	unlink(img_path);
}

// #2524 follow-up: SRST-after-I/O and data-command abort receipts.
static void srst_pulse(void)
{
	wb(ATA_REG_DEVCTRL, ATA_DC_SRST);
	wb(ATA_REG_DEVCTRL, 0);
}

static void test_ata_reset_abort_receipt_2524(void)
{
	static char out[8192];
	uint8_t s[ATA_SECTOR_SIZE];
	AtaErrReceiptCounters c;

	// 1. Init-time resets (no data moved yet) are counted but silent, and so
	//    is a second reset with no I/O in between.
	AtaErrReceiptResetForTest();
	fresh(0);
	capture_begin();
	srst_pulse();
	srst_pulse();
	// Holding SRST asserted across two writes is ONE reset edge.
	wb(ATA_REG_DEVCTRL, ATA_DC_SRST);
	wb(ATA_REG_DEVCTRL, ATA_DC_SRST | ATA_DC_NIEN);
	wb(ATA_REG_DEVCTRL, 0);
	capture_end(out, sizeof(out));
	CHECK(out[0] == 0);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.srst == 3 && c.srst_after_io == 0 && c.data_aborts == 0);

	// 2. A reset after a sector moved prints one line naming the I/O since
	//    the previous reset; the next reset with no new I/O is silent again.
	capture_begin();
	ata_read_one(3);
	drain_sector(s);
	ata_read_one(4);
	drain_sector(s);
	srst_pulse();
	srst_pulse();
	capture_end(out, sizeof(out));
	CHECK(count_substr(out, "[ATA-ERR] srst after-io io_since_prev=2 cmd=0x00 "
	                        "sec_rd=2 sec_wr=0 atapi_blocks=0 ") == 1);
	CHECK(count_substr(out, "(count=1 of 4)") == 1);
	CHECK(count_substr(out, "[ATA-ERR] ") == 1);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.srst == 5 && c.srst_after_io == 1);

	// 3. A reset that interrupts a live multi-sector READ names the command.
	capture_begin();
	wb(ATA_REG_SECCOUNT, 2);
	wb(ATA_REG_LBA_LOW, 5); wb(ATA_REG_LBA_MID, 0); wb(ATA_REG_LBA_HIGH, 0);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	drain_sector(s);                    // first sector out, second still pending
	srst_pulse();
	capture_end(out, sizeof(out));
	CHECK(count_substr(out, "[ATA-ERR] srst after-io io_since_prev=2 cmd=0x20 ") == 1);

	// 4. Rate limit is the shared StorageErrReceipt rule.
	capture_begin();
	for (unsigned i = 0; i < ATAPI_ERR_RECEIPT_FIRST_N + 2; i++) {
		ata_read_one(1);
		drain_sector(s);
		srst_pulse();
	}
	capture_end(out, sizeof(out));
	CHECK(count_substr(out, "[ATA-ERR] srst after-io ") == ATAPI_ERR_RECEIPT_FIRST_N - 2);
	CHECK(count_substr(out, "[ATA-ERR] further srst receipts suppressed") == 1);

	// 5. Data-command refusals print; opcode refusals (bad_cmd class) do not.
	AtaErrReceiptResetForTest();
	fresh(1);                            // read-only medium
	capture_begin();
	wb(ATA_REG_COMMAND, 0xFF);           // genuinely unsupported opcode here
	ata_read_one(NSECT);                 // past end
	wb(ATA_REG_SECCOUNT, 1);
	wb(ATA_REG_LBA_LOW, 2); wb(ATA_REG_LBA_MID, 0); wb(ATA_REG_LBA_HIGH, 0);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	wb(ATA_REG_COMMAND, ATA_CMD_WRITE_SECTORS);   // read-only
	capture_end(out, sizeof(out));
	CHECK(count_substr(out, "0xff") == 0);
	char want[96];
	snprintf(want, sizeof(want), "[ATA-ERR] abort cmd=0x20 reason=past-end lba=%u dev=0 ",
	         (unsigned)NSECT);
	CHECK(count_substr(out, want) == 1);
	CHECK(count_substr(out, "[ATA-ERR] abort cmd=0x30 reason=read-only ") == 1);
	CHECK(count_substr(out, "[ATA-ERR] ") == 2);
	CHECK(dev.bad_cmds == 1);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.data_aborts == 2);

	// 6. Exit summary carries the new process-wide counts within 768 bytes.
	{
		char sbuf[1024];
		CHECK(AtaFormatStats(&dev, sbuf, sizeof(sbuf)) < sizeof(sbuf));
		CHECK(strstr(sbuf, " proc_srst=0 proc_srst_after_io=0 proc_data_abort=2") != NULL);
	}
}

// #2524 witness holes: a command abandoned mid-transfer, and an unsupported
// command after the channel has moved data. Both print; neither changes what
// the guest sees (the new command still runs exactly as before).
static void packet_cdb(const uint8_t cdb[12], uint16_t byte_count)
{
	wb(ATA_REG_LBA_MID, (uint8_t)byte_count); wb(ATA_REG_LBA_HIGH, (uint8_t)(byte_count >> 8));
	wb(ATA_REG_COMMAND, ATA_CMD_PACKET);
	for (unsigned i = 0; i < 12; i += 2)
		wdata16((uint16_t)cdb[i] | ((uint16_t)cdb[i + 1] << 8));
}

static void test_ata_witness_holes_2524(void)
{
	static char out[8192];
	uint8_t s[ATA_SECTOR_SIZE];
	AtaErrReceiptCounters c;

	// 1. Bring-up shape: unsupported opcodes before any I/O and fully drained
	//    reads followed by the next command are silent.
	AtaErrReceiptResetForTest();
	fresh(0);
	capture_begin();
	wb(ATA_REG_COMMAND, 0xFF);
	ata_read_one(3);
	drain_sector(s);
	ata_read_one(4);
	drain_sector(s);
	capture_end(out, sizeof(out));
	CHECK(out[0] == 0);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.abandons == 0 && c.unsupported_after_io == 0);
	CHECK(dev.bad_cmds == 1);

	// 2. The same opcode after a sector moved prints, with the opcode.
	capture_begin();
	wb(ATA_REG_COMMAND, 0xFF);
	capture_end(out, sizeof(out));
	CHECK(count_substr(out, "[ATA-ERR] unsupported-after-io cmd=0xff feature=0x00 dev=0 "
	                        "packet_dev=0 channel_io=2 ") == 1);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0 && rb(ATA_REG_ERROR) == ATA_ER_ABRT);

	// 2b. Routine refusals measured on every passing golden boot stay silent
	//     but counted: SET FEATURES 0x99/0x88 on the disk. Guest still sees ABRT.
	capture_begin();
	wb(ATA_REG_FEATURES, 0x99); wb(ATA_REG_COMMAND, ATA_CMD_SET_FEATURES);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0 && rb(ATA_REG_ERROR) == ATA_ER_ABRT);
	wb(ATA_REG_FEATURES, 0x88); wb(ATA_REG_COMMAND, ATA_CMD_SET_FEATURES);
	wb(ATA_REG_FEATURES, 0x00);
	capture_end(out, sizeof(out));
	CHECK(out[0] == 0);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.setfeatures_refused == 2 && c.unsupported_after_io == 1);

	// 3. A READ abandoned with one sector in the FIFO and one not yet loaded.
	//    The replacing READ still serves its own sector.
	capture_begin();
	set_lba(10, 3);
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	drain_sector(s);                     // sector 10 out; 11 in FIFO; 12 pending
	ata_read_one(20);
	capture_end(out, sizeof(out));
	CHECK(count_substr(out, "[ATA-ERR] abandon pending=ata-read op=0x20 new_cmd=0x20 "
	                        "next_lba=12 blocks_left=1 fifo=512 dev=0 ") == 1);
	CHECK(dev.cur_cmd == ATA_CMD_READ_SECTORS && (rb(ATA_REG_STATUS) & ATA_SR_DRQ));
	drain_sector(s);
	uint8_t want_s[ATA_SECTOR_SIZE];
	mem_read(NULL, 20, want_s);
	CHECK(memcmp(s, want_s, sizeof(s)) == 0);
	CHECK(dev.cur_cmd == 0);

	// 4. Shared ATAPI: a packet READ(10) abandoned mid-data, then a CDB
	//    abandoned half-sent, then an unsupported command (0x10 RECALIBRATE)
	//    after I/O. (DEVICE RESET 0x08 was the example here until #2658
	//    made the packet device accept it.)
	AtapiBackend cd = { NULL, cd_read, 2 };
	AtaBindAtapiBackend(&dev, &cd);
	wb(ATA_REG_DEVICE, 0);
	capture_begin();
	{
		const uint8_t rd[12] = { ATAPI_SCSI_READ_10, 0, 0, 0, 0, 0, 0, 0, 2 };
		packet_cdb(rd, ATAPI_BLOCK_SIZE);
		(void)rdata16();                 // one word of block 0
		const uint8_t tur[12] = { ATAPI_SCSI_TEST_UNIT_READY };
		packet_cdb(tur, 0);
		CHECK((rb(ATA_REG_STATUS) & (ATA_SR_ERR | ATA_SR_DRQ)) == 0);
		wb(ATA_REG_COMMAND, ATA_CMD_PACKET);
		wdata16(0x0000);                 // 2 of 12 CDB bytes
		wb(ATA_REG_COMMAND, 0x10);
		// Routine on every passing boot: SET FEATURES 0x03 and IDENTIFY
		// DEVICE to the packet device. Silent, counted, still aborted. Since
		// NS_M18_ATA_POWER_CMDS a PIO transfer mode is accepted on the packet
		// device, so this uses a DMA mode (0x22), which IDENTIFY PACKET does
		// not advertise and therefore still aborts.
		wb(ATA_REG_SECCOUNT, 0x22);
		wb(ATA_REG_FEATURES, 0x03); wb(ATA_REG_COMMAND, ATA_CMD_SET_FEATURES);
		CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0 && rb(ATA_REG_ERROR) == ATA_ER_ABRT);
		wb(ATA_REG_FEATURES, 0x00);
		wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
		CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0 && rb(ATA_REG_ERROR) == ATA_ER_ABRT);
	}
	capture_end(out, sizeof(out));
	CHECK(count_substr(out, "[ATA-ERR] abandon pending=packet-data op=0x28 new_cmd=0xa0 "
	                        "next_lba=1 blocks_left=1 fifo=2046 dev=0 ") == 1);
	CHECK(count_substr(out, "[ATA-ERR] abandon pending=packet-cdb op=0xa0 new_cmd=0x10 "
	                        "next_lba=") == 1);
	CHECK(count_substr(out, " fifo=2 ") == 1);
	CHECK(count_substr(out, "[ATA-ERR] unsupported-after-io cmd=0x10 ") == 1);
	CHECK(count_substr(out, "packet_dev=1 ") == 1);
	CHECK(count_substr(out, "cmd=0xef") == 0 && count_substr(out, "cmd=0xec") == 0);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0 && rb(ATA_REG_ERROR) == ATA_ER_ABRT);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.abandons == 3 && c.unsupported_after_io == 2);
	CHECK(c.setfeatures_refused == 3 && c.identify_on_packet_refused == 1);

	// 5. The exit summary carries both totals within a 1024-byte buffer.
	{
		char sbuf[1024];
		CHECK(AtaFormatStats(&dev, sbuf, sizeof(sbuf)) < sizeof(sbuf));
		CHECK(strstr(sbuf, " proc_abandon=3 proc_unsup_after_io=2 proc_sf_refused=3 "
		                   "proc_idpkt_refused=1") != NULL);
	}
	wb(ATA_REG_DEVCTRL, ATA_DC_SRST);
	wb(ATA_REG_DEVCTRL, 0);
}

// #2604/#2524 irq-cleared-before-iack receipt. A fake PIC stands in for the
// registered OpenPIC: the bound INTRQ output bumps its IDE0 raise count on each
// rising edge, and fake_iack() is the guest's IACK. The receipt must fire only
// when a Status read clears an asserted line with no IACK since our raise.
static uint64_t g_pic_raises, g_pic_iacks;
static void pic_irq_edge(void *, bool asserted)
{
	if (asserted) g_pic_raises++;
}
static bool fake_probe(uint64_t *r, uint64_t *i, uint32_t *pc, const char **kind)
{
	*r = g_pic_raises; *i = g_pic_iacks; *pc = 0x00012340u; *kind = "block";
	return true;
}
static void fake_iack(void) { g_pic_iacks++; }

static void irqclr_fresh(bool with_cd_slave)
{
	fresh(0);
	if (with_cd_slave) AtaConfigureAtapi(&dev, NULL, true);
	AtaBindIRQOutput(&dev, pic_irq_edge, NULL);
	g_pic_raises = g_pic_iacks = 0;
}

static void test_ata_irq_cleared_before_iack(void)
{
	static char out[8192];
	uint8_t s[ATA_SECTOR_SIZE];
	AtaErrReceiptCounters c;
	AtaErrReceiptResetForTest();
	AtaSetIRQAckProbe(fake_probe);

	// 1. Positive control: READ SECTORS raises INTRQ; a Status read before
	//    any IACK swallows it. One line, counter 1, the line drops as before.
	irqclr_fresh(false);
	ata_read_one(5);
	CHECK(dev.irq_asserted == 1 && g_pic_raises == 1);
	CHECK((rb(ATA_REG_ALTSTATUS) & ATA_SR_DRQ) != 0);   // AltStatus never clears
	capture_begin();
	const uint8_t st = rb(ATA_REG_STATUS);
	capture_end(out, sizeof(out));
	CHECK(dev.irq_asserted == 0 && dev.irq_pending == 0);   // behaviour unchanged
	CHECK(count_substr(out, "[ATA-ERR] irq-cleared-before-iack dev=0 pending_owner=disk "
	                        "owner_dev=0 cmd=0x20 op=0x00 ") == 1);
	char want[64];
	snprintf(want, sizeof want, "status=0x%02x pc=00012340 pc_kind=block pic_0d=r:1/i:0 ", (unsigned)st);
	CHECK(strstr(out, want) != NULL);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.irq_cleared_before_iack == 1);
	drain_sector(s);

	// 2. Negative control: raise, IACK, then the ISR's Status read. Silent.
	//    The raw PIC difference is still 1 from step 1's swallow; the receipt
	//    keys on "no IACK since OUR raise", so the normal ISR path stays quiet.
	ata_read_one(6);
	CHECK(dev.irq_asserted == 1 && g_pic_raises == 2);
	fake_iack();
	CHECK(g_pic_raises - g_pic_iacks == 1);
	capture_begin();
	(void)rb(ATA_REG_STATUS);
	(void)rb(ATA_REG_STATUS);   // a second read finds nothing asserted
	capture_end(out, sizeof(out));
	CHECK(out[0] == 0);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.irq_cleared_before_iack == 1);
	drain_sector(s);

	// 3. Cross-device, LEGACY latch (NS_M18_ATA_PER_DEVICE_INTRQ=0): the disk
	//    (device 0) completion is pending, the guest selects the CD (device 1)
	//    and reads ITS Status before the IACK. The shared clear drops the
	//    disk's interrupt; the line names both. This is the swallow #2604/#2524
	//    suspected, and the receipt's positive control for the per-device fix.
	irqclr_fresh(true);
	AtaSetPerDeviceIrq(&dev, false);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	ata_read_one(7);
	CHECK(dev.irq_asserted == 1 && dev.irq_owner == ATA_IRQ_OWNER_DISK);
	wb(ATA_REG_DEVICE, ATA_DEV_DRV);
	capture_begin();
	(void)rb(ATA_REG_STATUS);
	capture_end(out, sizeof(out));
	CHECK(count_substr(out, "[ATA-ERR] irq-cleared-before-iack dev=1 pending_owner=disk "
	                        "owner_dev=0 cmd=0x20 ") == 1);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.irq_cleared_before_iack == 2);

	// 3b. The same sequence with per-device INTRQ (the default): selecting the
	//     CD releases the line with the disk's pending parked, so the CD's
	//     Status read clears nothing the PIC saw and the receipt stays silent.
	//     Reselecting the disk drives INTRQ again with a fresh IACK sample and
	//     the disk named as owner; the ISR path after an IACK is silent too.
	irqclr_fresh(true);
	AtaSetPerDeviceIrq(&dev, true);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	ata_read_one(7);
	CHECK(dev.irq_asserted == 1 && g_pic_raises == 1);
	wb(ATA_REG_DEVICE, ATA_DEV_DRV);
	CHECK(dev.irq_asserted == 0 && dev.dev_irq_pending[0] == 1);
	capture_begin();
	(void)rb(ATA_REG_STATUS);
	capture_end(out, sizeof(out));
	CHECK(out[0] == 0);
	CHECK(dev.dev_irq_pending[0] == 1);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	CHECK(dev.irq_asserted == 1 && g_pic_raises == 2);
	CHECK(dev.irq_owner == ATA_IRQ_OWNER_DISK && dev.irq_owner_dev == 0);
	fake_iack();
	capture_begin();
	(void)rb(ATA_REG_STATUS);
	capture_end(out, sizeof(out));
	CHECK(out[0] == 0 && dev.dev_irq_pending[0] == 0 && dev.irq_asserted == 0);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.irq_cleared_before_iack == 2);
	drain_sector(s);

	// 4. nIEN masks the line: pending but never asserted, so polling Status
	//    swallows nothing the PIC saw. Silent.
	irqclr_fresh(false);
	wb(ATA_REG_DEVCTRL, ATA_DC_NIEN);
	ata_read_one(8);
	CHECK(dev.irq_pending == 1 && dev.irq_asserted == 0 && g_pic_raises == 0);
	capture_begin();
	(void)rb(ATA_REG_STATUS);
	capture_end(out, sizeof(out));
	CHECK(out[0] == 0);

	// 5. No probe registered: UNMEASURED, so nothing prints or counts.
	AtaSetIRQAckProbe(NULL);
	irqclr_fresh(false);
	ata_read_one(9);
	capture_begin();
	(void)rb(ATA_REG_STATUS);
	capture_end(out, sizeof(out));
	CHECK(out[0] == 0);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.irq_cleared_before_iack == 2);

	// 6. The exit summary carries the process-wide count.
	char sbuf[1024];
	CHECK(AtaFormatStats(&dev, sbuf, sizeof(sbuf)) < sizeof(sbuf));
	CHECK(strstr(sbuf, " proc_irq_cleared_before_iack=2") != NULL);
	AtaErrReceiptResetForTest();
}

// #2604: setting nIEN while INTRQ is asserted prints one receipt and counts;
// setting it while idle is silent. Run in both INTRQ modes: the #2617 receipt
// is mode-independent, and in per-device mode nIEN releases the line while the
// selected device's own pending survives (ATA-4 §9: nIEN gates the driver, it
// does not acknowledge).
static void test_ata_nien_lowered_2604(bool per_device)
{
	static char out[4096];
	uint8_t s[ATA_SECTOR_SIZE];
	AtaErrReceiptCounters c;
	AtaErrReceiptResetForTest();
	irqclr_fresh(false);
	AtaSetPerDeviceIrq(&dev, per_device);
	capture_begin();
	wb(ATA_REG_DEVCTRL, ATA_DC_NIEN);          // idle: nothing to lower
	capture_end(out, sizeof(out));
	CHECK(out[0] == 0);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.nien_lowered == 0);
	wb(ATA_REG_DEVCTRL, 0);

	ata_read_one(5);
	CHECK(dev.irq_asserted == 1);
	capture_begin();
	wb(ATA_REG_DEVCTRL, ATA_DC_NIEN);          // lowers a live INTRQ
	capture_end(out, sizeof(out));
	CHECK(dev.irq_asserted == 0 && dev.irq_pending == 1);
	if (per_device) CHECK(dev.dev_irq_pending[0] == 1 && dev.dev_irq_pending[1] == 0);
	CHECK(count_substr(out, "[ATA-ERR] irq-lowered-by-nien dev=0 owner_dev=0 cmd=0x20 ") == 1);
	AtaErrReceiptSnapshot(&c);
	CHECK(c.nien_lowered == 1);
	capture_begin();
	wb(ATA_REG_DEVCTRL, ATA_DC_NIEN);          // already set: silent
	capture_end(out, sizeof(out));
	CHECK(out[0] == 0);
	drain_sector(s);
	char sbuf[2048];
	CHECK(AtaFormatStats(&dev, sbuf, sizeof(sbuf)) < sizeof(sbuf));
	CHECK(strstr(sbuf, " proc_nien_lowered=1") != NULL);
	CHECK(strstr(sbuf, per_device ? " intrq=per-device " : " intrq=shared ") != NULL);

	// Clearing nIEN re-drives the surviving pending in both modes; a later
	// nIEN while a parked (deselected) pending is NOT on the line is silent.
	irqclr_fresh(false);
	AtaSetPerDeviceIrq(&dev, per_device);
	ata_read_one(6);
	wb(ATA_REG_DEVCTRL, ATA_DC_NIEN);
	CHECK(dev.irq_asserted == 0);
	wb(ATA_REG_DEVCTRL, 0);
	CHECK(dev.irq_asserted == 1);
	if (per_device) {
		wb(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);   // park device 0's pending
		CHECK(dev.irq_asserted == 0 && dev.dev_irq_pending[0] == 1);
		capture_begin();
		wb(ATA_REG_DEVCTRL, ATA_DC_NIEN);
		capture_end(out, sizeof(out));
		CHECK(out[0] == 0);
		wb(ATA_REG_DEVCTRL, 0);
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);
		CHECK(dev.irq_asserted == 1 && dev.irq_owner_dev == 0);
	}
	AtaErrReceiptSnapshot(&c);
	CHECK(c.nien_lowered == 2);
	drain_sector(s);
	AtaErrReceiptResetForTest();
}

// M/N: host media notification on the installed topology (disk master, CD
// slave), in both INTRQ modes. The deferred media edge (#657) must keep working
// under per-device INTRQ: it is a channel-level notification, not a CD pending.
static void test_media_irq_topologies(const AtapiBackend &cd, bool per_device)
{
	// M. Installed topology: ATA system master plus a discoverable, initially
	// empty ATAPI slave. Inserting media must not displace the system disk.
	fresh(0);
	AtaSetPerDeviceIrq(&dev, per_device);
	AtaConfigureAtapi(&dev, NULL, true);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) != 0);
	for (unsigned i = 0; i < ATA_SECTOR_SIZE / 2; i++) (void)rdata16();
	wb(ATA_REG_DEVICE, ATA_DEV_DRV);
	CHECK(rb(ATA_REG_SECCOUNT) == 1 && rb(ATA_REG_LBA_LOW) == 1);
	CHECK(rb(ATA_REG_LBA_MID) == 0x14 && rb(ATA_REG_LBA_HIGH) == 0xeb);
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY_PACKET);
	CHECK(rdata16() == 0x85c0);
	for (unsigned i = 1; i < ATA_SECTOR_SIZE / 2; i++) (void)rdata16();
	wb(ATA_REG_LBA_MID, 18); wb(ATA_REG_LBA_HIGH, 0);
	wb(ATA_REG_COMMAND, ATA_CMD_PACKET);
	uint8_t empty_tur[12] = { ATAPI_SCSI_TEST_UNIT_READY };
	for (unsigned i = 0; i < sizeof(empty_tur); i += 2)
		wdata16((uint16_t)empty_tur[i] | ((uint16_t)empty_tur[i + 1] << 8));
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
	CHECK((rb(ATA_REG_ERROR) >> 4) == ATAPI_SK_NOT_READY);
	g_irq_edges = 0; g_irq_level = false;
	AtaBindIRQOutput(&dev, irq_edge, NULL);
	AtaSetAtapiMedia(&dev, &cd);
	CHECK(g_irq_edges == 1 && g_irq_level);
	CHECK(dev.irq_pending == 1 && dev.irq_asserted == 1);
	// Legacy: the packet core's own flag stays set (a second memory). Per-device:
	// it is consumed; the event rides the channel-level media pending instead.
	if (per_device) CHECK(dev.atapi.irq_pending == 0 && dev.media_irq_pending == 1);
	else CHECK(dev.atapi.irq_pending == 1);
	(void)rb(ATA_REG_STATUS);
	CHECK(g_irq_edges == 2 && !g_irq_level);
	wb(ATA_REG_DEVICE, ATA_DEV_DRV);
	wb(ATA_REG_LBA_MID, 18); wb(ATA_REG_LBA_HIGH, 0);
	wb(ATA_REG_COMMAND, ATA_CMD_PACKET);
	for (unsigned i = 0; i < sizeof(empty_tur); i += 2)
		wdata16((uint16_t)empty_tur[i] | ((uint16_t)empty_tur[i + 1] << 8));
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
	CHECK((rb(ATA_REG_ERROR) >> 4) == ATAPI_SK_UNIT_ATTENTION);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) != 0);

	// N. A runtime insertion can race an ordinary master-disk transfer. Preserve
	// that media notification separately, then issue its own edge only after the
	// selected master has completed instead of merging it into the disk IRQ.
	fresh(0);
	AtaSetPerDeviceIrq(&dev, per_device);
	AtaConfigureAtapi(&dev, NULL, true);
	g_irq_edges = 0; g_irq_level = false;
	AtaBindIRQOutput(&dev, irq_edge, NULL);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	wb(ATA_REG_SECCOUNT, 1);
	wb(ATA_REG_LBA_LOW, 1);
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	CHECK(dev.irq_pending == 1 && g_irq_edges == 1 && g_irq_level);
	AtaSetAtapiMedia(&dev, &cd);
	CHECK(dev.irq_pending == 1 && dev.atapi.irq_pending == (per_device ? 0 : 1));
	CHECK(dev.atapi_media_irq_deferred == 1);
	CHECK(g_irq_edges == 1 && g_irq_level);
	(void)rb(ATA_REG_STATUS);
	CHECK(dev.irq_pending == 0 && dev.atapi.irq_pending == (per_device ? 0 : 1));
	CHECK(dev.atapi_media_irq_deferred == 1);
	CHECK(g_irq_edges == 2 && !g_irq_level);
	(void)rdata16();
	for (unsigned i = 1; i < ATA_SECTOR_SIZE / 2; i++) (void)rdata16();
	CHECK(dev.cur_cmd == 0 && dev.atapi_media_irq_deferred == 0);
	CHECK(dev.irq_pending == 1 && g_irq_edges == 3 && g_irq_level);
	wb(ATA_REG_DEVICE, ATA_DEV_DRV);
	(void)rb(ATA_REG_STATUS);
	CHECK(dev.atapi.irq_pending == 0);
	CHECK(g_irq_edges == 4 && !g_irq_level);

	// A shared software reset starts a new command epoch; it must not replay a
	// notification deferred behind work that the reset just cancelled.
	fresh(0);
	AtaSetPerDeviceIrq(&dev, per_device);
	AtaConfigureAtapi(&dev, NULL, true);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	wb(ATA_REG_SECCOUNT, 1);
	wb(ATA_REG_LBA_LOW, 1);
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	AtaSetAtapiMedia(&dev, &cd);
	CHECK(dev.atapi_media_irq_deferred == 1);
	wb(ATA_REG_DEVCTRL, ATA_DC_SRST);
	CHECK(dev.cur_cmd == 0 && dev.atapi_media_irq_deferred == 0);

}

// #2604/#2524 per-device INTRQ (ATA-4 §9). Two populated ATA disks unless noted.
// Each case states the contract it pins; the legacy rows pin what =0 restores.
static void fresh_two_disks(bool per_device)
{
	fresh(0);
	AtaSetPerDeviceIrq(&dev, per_device);
	AtaBackend be2;
	memset(&be2, 0, sizeof(be2));
	be2.read_sector = mem_read;
	be2.write_sector = mem_write;
	be2.total_sectors = NSECT;
	AtaBindSlaveBackend(&dev, &be2);
	g_irq_edges = 0; g_irq_level = false;
	AtaBindIRQOutput(&dev, irq_edge, NULL);
}

static void identify_and_drain(void)
{
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
	for (unsigned i = 0; i < ATA_SECTOR_SIZE / 2; i++) (void)rdata16();
}

static void test_per_device_intrq_2604(void)
{
	// P1. Cross-device park/restore: a Status read of the OTHER device must not
	// acknowledge device 0's completion. Deselecting releases the line (pending
	// kept); reselecting drives it again; device 0's own Status read clears it.
	fresh_two_disks(true);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	identify_and_drain();
	CHECK(dev.dev_irq_pending[0] == 1 && g_irq_edges == 1 && g_irq_level);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);
	CHECK(g_irq_edges == 2 && !g_irq_level);                 // released, not cleared
	CHECK(dev.dev_irq_pending[0] == 1 && dev.irq_pending == 0 && dev.irq_deselect_parks == 1);
	(void)rb(ATA_REG_STATUS);                                   // device 1's Status
	CHECK(dev.dev_irq_pending[0] == 1 && g_irq_edges == 2);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	CHECK(g_irq_edges == 3 && g_irq_level && dev.irq_reselect_raises == 1);
	(void)rb(ATA_REG_STATUS);                                   // device 0's Status
	CHECK(dev.dev_irq_pending[0] == 0 && g_irq_edges == 4 && !g_irq_level);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	CHECK(g_irq_edges == 4 && dev.irq_reselect_raises == 1);  // nothing parked, no edge

	// P1-legacy. =0 keeps the old latch exactly: the cross-device Status read
	// swallows device 0's completion and reselecting does not bring it back.
	fresh_two_disks(false);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	identify_and_drain();
	CHECK(dev.irq_pending == 1 && g_irq_edges == 1 && g_irq_level);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);
	CHECK(g_irq_edges == 1 && g_irq_level);                  // select changes nothing
	(void)rb(ATA_REG_STATUS);
	CHECK(dev.irq_pending == 0 && g_irq_edges == 2 && !g_irq_level);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	CHECK(g_irq_edges == 2 && !g_irq_level);                  // the swallow =0 restores
	CHECK(dev.irq_reselect_raises == 0 && dev.irq_deselect_parks == 0);

	// P2. Same-device swallow is hardware-faithful and stays: a Status read of
	// the selected device acknowledges it whether or not the host took the IRQ.
	// AltStatus never acknowledges.
	fresh_two_disks(true);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	identify_and_drain();
	(void)rb(ATA_REG_ALTSTATUS);
	CHECK(dev.dev_irq_pending[0] == 1 && g_irq_level);
	(void)rb(ATA_REG_STATUS);
	CHECK(dev.dev_irq_pending[0] == 0 && g_irq_edges == 2 && !g_irq_level);

	// P3. Both devices pending: each Status read clears only its own device.
	fresh_two_disks(true);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	identify_and_drain();                                      // dev 0 pending, edge 1
	wb(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);             // released, edge 2
	identify_and_drain();                                      // dev 1 pending, edge 3
	CHECK(dev.dev_irq_pending[0] == 1 && dev.dev_irq_pending[1] == 1);
	CHECK(g_irq_edges == 3 && g_irq_level);
	(void)rb(ATA_REG_STATUS);
	CHECK(dev.dev_irq_pending[1] == 0 && dev.dev_irq_pending[0] == 1);
	CHECK(g_irq_edges == 4 && !g_irq_level);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	CHECK(g_irq_edges == 5 && g_irq_level);
	(void)rb(ATA_REG_STATUS);
	CHECK(dev.dev_irq_pending[0] == 0 && g_irq_edges == 6 && !g_irq_level);

	// P4. SRST resets both devices: no pending survives to re-raise on reselect.
	fresh_two_disks(true);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	identify_and_drain();
	wb(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);
	identify_and_drain();
	CHECK(g_irq_level && dev.dev_irq_pending[0] && dev.dev_irq_pending[1]);
	wb(ATA_REG_DEVCTRL, ATA_DC_SRST);
	wb(ATA_REG_DEVCTRL, 0);
	CHECK(!g_irq_level && !dev.dev_irq_pending[0] && !dev.dev_irq_pending[1]);
	CHECK(dev.irq_pending == 0 && dev.media_irq_pending == 0);
	const int after_srst = g_irq_edges;
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);
	CHECK(g_irq_edges == after_srst && !g_irq_level);

	// P5. nIEN gates the selected device's line in both directions; a pending
	// survives the mask and drives INTRQ once nIEN clears with it selected.
	fresh_two_disks(true);
	wb(ATA_REG_DEVCTRL, ATA_DC_NIEN);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	identify_and_drain();
	CHECK(dev.dev_irq_pending[0] == 1 && dev.irq_asserted == 0 && g_irq_edges == 0);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	CHECK(g_irq_edges == 0 && dev.irq_reselect_raises == 0);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);
	wb(ATA_REG_DEVCTRL, 0);                                    // device 1 selected: nothing
	CHECK(g_irq_edges == 0);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	CHECK(g_irq_edges == 1 && g_irq_level);
	(void)rb(ATA_REG_STATUS);
	CHECK(g_irq_edges == 2 && !g_irq_level && dev.dev_irq_pending[0] == 0);

	// P6. ATAPI fold, installer topology (CD device 0, ATA target device 1):
	// one memory. The packet core's own flag is consumed at every hand-off, each
	// DRQ block raises exactly one edge, and the CD's pending survives a Status
	// read of the target disk.
	{
		AtapiBackend cd = { NULL, cd_read, 2 };
		fresh_two_disks(true);
		AtaConfigureAtapi(&dev, &cd, false);                   // CD = device 0
		wb(ATA_REG_DEVICE, 0);
		const uint8_t rd[12] = { ATAPI_SCSI_READ_10, 0, 0, 0, 0, 0, 0, 0, 2 };
		packet_cdb(rd, ATAPI_BLOCK_SIZE);                       // block 0 ready
		CHECK(dev.dev_irq_pending[0] == 1 && dev.atapi.irq_pending == 0);
		CHECK(g_irq_edges == 1 && g_irq_level);
		wb(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);           // the ATA target
		(void)rb(ATA_REG_STATUS);
		CHECK(dev.dev_irq_pending[0] == 1 && g_irq_edges == 2 && !g_irq_level);
		wb(ATA_REG_DEVICE, 0);                                   // back to the CD
		CHECK(g_irq_edges == 3 && g_irq_level);
		(void)rb(ATA_REG_STATUS);                                // CD ISR acknowledges
		CHECK(dev.dev_irq_pending[0] == 0 && g_irq_edges == 4 && !g_irq_level);
		for (unsigned i = 0; i < ATAPI_BLOCK_SIZE / 2; i++) (void)rdata16();
		CHECK(dev.dev_irq_pending[0] == 1 && dev.atapi.irq_pending == 0);
		CHECK(g_irq_edges == 5 && g_irq_level);                   // block 1: one edge
		(void)rb(ATA_REG_STATUS);
		CHECK(g_irq_edges == 6 && !g_irq_level);
		for (unsigned i = 0; i < 16; i++) (void)rdata16();
		CHECK(g_irq_edges == 6 && dev.atapi.irq_pending == 0);   // no per-word re-raise
		for (unsigned i = 16; i < ATAPI_BLOCK_SIZE / 2; i++) (void)rdata16();
		CHECK(dev.cur_cmd == 0 && dev.dev_irq_pending[0] == 1);  // status phase
		CHECK(g_irq_edges == 7 && g_irq_level);
		(void)rb(ATA_REG_STATUS);
		CHECK(g_irq_edges == 8 && !g_irq_level && dev.dev_irq_pending[1] == 0);
	}

	// P7. Installed topology (disk device 0, CD device 1): a CD completion is
	// parked across a disk Status read and the media notification stays a
	// channel-level edge (cleared by either device's Status read).
	{
		AtapiBackend cd = { NULL, cd_read, 2 };
		fresh(0);
		AtaSetPerDeviceIrq(&dev, true);
		AtaConfigureAtapi(&dev, &cd, true);
		g_irq_edges = 0; g_irq_level = false;
		AtaBindIRQOutput(&dev, irq_edge, NULL);
		wb(ATA_REG_DEVICE, ATA_DEV_DRV);
		const uint8_t tur[12] = { ATAPI_SCSI_TEST_UNIT_READY };
		packet_cdb(tur, 0);
		CHECK(dev.dev_irq_pending[1] == 1 && g_irq_edges == 1);
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);
		(void)rb(ATA_REG_STATUS);                                // the disk's Status
		CHECK(dev.dev_irq_pending[1] == 1 && !g_irq_level);
		wb(ATA_REG_DEVICE, ATA_DEV_DRV);
		CHECK(g_irq_level);
		(void)rb(ATA_REG_STATUS);
		CHECK(dev.dev_irq_pending[1] == 0 && !g_irq_level);
		const int before_media = g_irq_edges;
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);                         // disk selected, idle
		AtaSetAtapiMedia(&dev, &cd);
		CHECK(dev.media_irq_pending == 1 && dev.atapi.irq_pending == 0);
		CHECK(g_irq_edges == before_media + 1 && g_irq_level);   // fresh edge, any select
		(void)rb(ATA_REG_STATUS);
		CHECK(dev.media_irq_pending == 0 && !g_irq_level);
	}

	// P8. Absent device 1 selected: device 0 does not drive INTRQ for it, and
	// the absent device's Status (reads 0) does not acknowledge device 0.
	fresh(0);
	AtaSetPerDeviceIrq(&dev, true);
	g_irq_edges = 0; g_irq_level = false;
	AtaBindIRQOutput(&dev, irq_edge, NULL);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	identify_and_drain();
	wb(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);
	CHECK(rb(ATA_REG_STATUS) == 0 && dev.dev_irq_pending[0] == 1 && !g_irq_level);
	wb(ATA_REG_DEVICE, ATA_DEV_LBA);
	CHECK(g_irq_level);
	(void)rb(ATA_REG_STATUS);
	CHECK(!g_irq_level && dev.dev_irq_pending[0] == 0);
}

// #2524 ATA power management: disk master + packet CD slave (the installed
// topology), then a present ATA slave disk. Each command must complete with
// DRDY|DSC, no ERR, and raise INTRQ; CHECK POWER MODE reports the tracked mode;
// SLEEP aborts later commands until SRST; =0 restores the ABRT refusals.
static uint8_t pm_issue(uint8_t drv, uint8_t cmd, uint8_t sc, uint8_t feat = 0)
{
	wb(ATA_REG_DEVICE, (uint8_t)(ATA_DEV_LBA | drv));
	(void)rb(ATA_REG_STATUS);                  // ack anything older
	g_irq_edges = 0;
	wb(ATA_REG_FEATURES, feat);
	wb(ATA_REG_SECCOUNT, sc);
	wb(ATA_REG_COMMAND, cmd);
	CHECK(g_irq_level && g_irq_edges == 1);    // completion raised INTRQ
	return rb(ATA_REG_ALTSTATUS);
}

static bool pm_ok(uint8_t st) { return st == (ATA_SR_DRDY | ATA_SR_DSC) && rb(ATA_REG_ERROR) == 0; }
static bool pm_abrt(uint8_t st) { return (st & ATA_SR_ERR) && rb(ATA_REG_ERROR) == ATA_ER_ABRT; }

static uint8_t pm_check(uint8_t drv)
{
	CHECK(pm_ok(pm_issue(drv, ATA_CMD_CHECK_POWER_MODE, 0x5A)));
	return rb(ATA_REG_SECCOUNT);
}

static void pm_fresh_disk_cd(bool per_device, bool power)
{
	fresh(0);
	AtaConfigureAtapi(&dev, NULL, true);
	AtaSetPerDeviceIrq(&dev, per_device);
	AtaSetPowerCmds(&dev, power);
	g_irq_edges = 0; g_irq_level = false;
	AtaBindIRQOutput(&dev, irq_edge, NULL);
}

static void test_ata_power_mgmt_2524(bool per_device)
{
	const uint8_t D = 0, CD = ATA_DEV_DRV;
	uint8_t sec[ATA_SECTOR_SIZE];
	AtaErrReceiptCounters c;
	AtaErrReceiptResetForTest();

	// Disk: power-on Active; every register-delivered power command accepted.
	pm_fresh_disk_cd(per_device, true);
	CHECK(pm_check(D) == 0xFF);
	CHECK(pm_ok(pm_issue(D, ATA_CMD_STANDBY_IMMEDIATE, 0)));
	CHECK(pm_check(D) == 0x00);
	CHECK(pm_check(D) == 0x00);                         // CHECK does not change the mode
	CHECK(pm_check(CD) == 0xFF);                        // per-device state
	CHECK(pm_ok(pm_issue(D, ATA_CMD_IDLE_IMMEDIATE, 0)));
	CHECK(pm_check(D) == 0x80);
	CHECK(pm_ok(pm_issue(D, ATA_CMD_STANDBY, 0x10)));   // timer accepted, ignored
	CHECK(pm_check(D) == 0x00);
	CHECK(pm_ok(pm_issue(D, ATA_CMD_IDLE, 0x10)));
	CHECK(pm_check(D) == 0x80);
	// A media command wakes Idle/Standby to Active.
	CHECK(pm_ok(pm_issue(D, ATA_CMD_STANDBY_IMMEDIATE, 0)));
	ata_read_one(3);
	drain_sector(sec);
	CHECK(dev.pm_wakes == 1 && pm_check(D) == 0xFF);
	// Legacy ATA-3 aliases on the disk.
	CHECK(pm_ok(pm_issue(D, ATA_CMD_STANDBY_IMMEDIATE_OLD, 0)));
	CHECK(pm_ok(pm_issue(D, ATA_CMD_CHECK_POWER_MODE_OLD, 0x5A)) && rb(ATA_REG_SECCOUNT) == 0x00);
	CHECK(pm_ok(pm_issue(D, ATA_CMD_IDLE_IMMEDIATE_OLD, 0)) && pm_check(D) == 0x80);
	CHECK(pm_ok(pm_issue(D, ATA_CMD_STANDBY_OLD, 1)) && pm_check(D) == 0x00);
	CHECK(pm_ok(pm_issue(D, ATA_CMD_IDLE_OLD, 1)) && pm_check(D) == 0x80);

	// Disk SLEEP: accepted; every later command aborts (with INTRQ) until SRST.
	CHECK(pm_ok(pm_issue(D, ATA_CMD_SLEEP, 0)));
	CHECK(pm_abrt(pm_issue(D, ATA_CMD_CHECK_POWER_MODE, 0)));
	CHECK(pm_abrt(pm_issue(D, ATA_CMD_IDLE_IMMEDIATE, 0)));
	CHECK(pm_abrt(pm_issue(D, ATA_CMD_READ_SECTORS, 1)));
	CHECK(dev.data_len == 0 && dev.pm_state[0] == ATA_PM_SLEEP);
	CHECK(pm_check(CD) == 0xFF);                         // the other device is awake
	AtaErrReceiptSnapshot(&c);
	CHECK(c.sleep_aborts == 3 && dev.pm_sleep_aborts == 3);
	wb(ATA_REG_DEVCTRL, ATA_DC_SRST);
	wb(ATA_REG_DEVCTRL, 0);
	CHECK(pm_check(D) == 0xFF);
	ata_read_one(4);
	drain_sector(sec);
	CHECK(dev.pm_cmds >= 15);
	CHECK(c.unsupported_after_io == 0);

	// Packet CD: the ATA/ATAPI-6 §6.11 packet minimum is accepted.
	CHECK(pm_ok(pm_issue(CD, ATA_CMD_STANDBY_IMMEDIATE, 0)) && pm_check(CD) == 0x00);
	CHECK(pm_ok(pm_issue(CD, ATA_CMD_IDLE_IMMEDIATE, 0)) && pm_check(CD) == 0x80);
	CHECK(pm_check(D) == 0xFF);
	// IDLE / STANDBY (timer commands) and the aliases are not in the packet set.
	CHECK(pm_abrt(pm_issue(CD, ATA_CMD_IDLE, 1)));
	CHECK(pm_abrt(pm_issue(CD, ATA_CMD_STANDBY, 1)));
	CHECK(pm_abrt(pm_issue(CD, ATA_CMD_CHECK_POWER_MODE_OLD, 0)));
	CHECK(pm_abrt(pm_issue(CD, ATA_CMD_STANDBY_IMMEDIATE_OLD, 0)));
	// SET FEATURES 03 on the CD: PIO default / PIO mode n accepted, DMA aborts.
	CHECK(pm_ok(pm_issue(CD, ATA_CMD_SET_FEATURES, 0x00, ATA_FEAT_SET_TRANSFER_MODE)));
	CHECK(pm_ok(pm_issue(CD, ATA_CMD_SET_FEATURES, 0x0C, ATA_FEAT_SET_TRANSFER_MODE)));
	CHECK(pm_abrt(pm_issue(CD, ATA_CMD_SET_FEATURES, 0x22, ATA_FEAT_SET_TRANSFER_MODE)));
	CHECK(pm_abrt(pm_issue(CD, ATA_CMD_SET_FEATURES, 0x42, ATA_FEAT_SET_TRANSFER_MODE)));
	CHECK(pm_abrt(pm_issue(CD, ATA_CMD_SET_FEATURES, 0x00, ATA_FEAT_ENABLE_WRITE_CACHE)));
	CHECK(dev.pkt_xfer_mode_ok == 2);
	// PACKET is the CD's media command: it wakes Idle to Active.
	CHECK(pm_check(CD) == 0x80);
	wb(ATA_REG_DEVICE, (uint8_t)(ATA_DEV_LBA | CD));
	wb(ATA_REG_COMMAND, ATA_CMD_PACKET);
	CHECK(dev.pm_state[1] == ATA_PM_ACTIVE && dev.atapi_packet_phase == 1);
	wb(ATA_REG_DEVCTRL, ATA_DC_SRST);                  // abandon the CDB phase
	wb(ATA_REG_DEVCTRL, 0);
	// CD SLEEP: aborts IDENTIFY PACKET and PACKET until SRST.
	CHECK(pm_ok(pm_issue(CD, ATA_CMD_SLEEP, 0)));
	CHECK(pm_abrt(pm_issue(CD, ATA_CMD_IDENTIFY_PACKET, 0)));
	CHECK(pm_abrt(pm_issue(CD, ATA_CMD_PACKET, 0)));
	CHECK(dev.atapi_packet_phase == 0 && dev.data_len == 0);
	CHECK(pm_check(D) == 0xFF);
	wb(ATA_REG_DEVCTRL, ATA_DC_SRST);
	wb(ATA_REG_DEVCTRL, 0);
	CHECK(pm_check(CD) == 0xFF);

	// #2658: DEVICE RESET wakes a slept CD, raises no INTRQ (QEMU
	// cmd_device_reset) and restores the packet signature. Before the fix it
	// aborted with INTRQ, which the 9.2.2 wake path never acknowledged.
	CHECK(pm_ok(pm_issue(CD, ATA_CMD_SLEEP, 0)));
	const uint64_t aborts_before_reset = dev.pm_sleep_aborts;
	(void)rb(ATA_REG_STATUS);
	g_irq_edges = 0;
	wb(ATA_REG_COMMAND, ATA_CMD_DEVICE_RESET);
	CHECK(!g_irq_level && g_irq_edges == 0);
	CHECK(rb(ATA_REG_ALTSTATUS) == (ATA_SR_DRDY | ATA_SR_DSC) && rb(ATA_REG_ERROR) == 0);
	CHECK(rb(ATA_REG_LBA_MID) == 0x14 && rb(ATA_REG_LBA_HIGH) == 0xeb);
	CHECK(dev.pm_state[1] == ATA_PM_ACTIVE && dev.pm_device_resets == 1);
	CHECK(dev.pm_sleep_aborts == aborts_before_reset);
	CHECK(pm_check(CD) == 0xFF);
	// An unacknowledged CD completion is discarded by the reset: the line drops.
	wb(ATA_REG_DEVICE, (uint8_t)(ATA_DEV_LBA | CD));
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY_PACKET);
	CHECK(g_irq_level);
	wb(ATA_REG_COMMAND, ATA_CMD_DEVICE_RESET);
	CHECK(!g_irq_level && dev.data_len == 0 && dev.pm_device_resets == 2);
	// The register-delivered disk does not implement DEVICE RESET: still ABRT.
	CHECK(pm_abrt(pm_issue(D, ATA_CMD_DEVICE_RESET, 0)));
	CHECK(dev.pm_device_resets == 2);

	char sbuf[1536];
	CHECK(AtaFormatStats(&dev, sbuf, sizeof(sbuf)) < sizeof(sbuf));
	CHECK(strstr(sbuf, " pm=on pm_state=0/0 ") != NULL);
	CHECK(strstr(sbuf, " pkt_xfer_mode_ok=2") != NULL);

	// Present ATA slave disk: register-delivered set, per-device state.
	fresh_two_disks(per_device);
	AtaSetPowerCmds(&dev, true);
	CHECK(pm_ok(pm_issue(CD, ATA_CMD_STANDBY, 0)) && pm_check(CD) == 0x00);
	CHECK(pm_check(D) == 0xFF);
	CHECK(pm_ok(pm_issue(CD, ATA_CMD_SLEEP_OLD, 0)));
	CHECK(pm_abrt(pm_issue(CD, ATA_CMD_IDENTIFY, 0)));
	CHECK(pm_check(D) == 0xFF);

	// Rollback =0: every power command and the CD transfer mode abort as before.
	pm_fresh_disk_cd(per_device, false);
	static const uint8_t disk_cmds[] = {
		ATA_CMD_STANDBY_IMMEDIATE, ATA_CMD_IDLE_IMMEDIATE, ATA_CMD_STANDBY, ATA_CMD_IDLE,
		ATA_CMD_CHECK_POWER_MODE, ATA_CMD_SLEEP, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99 };
	for (unsigned i = 0; i < sizeof(disk_cmds); i++)
		CHECK(pm_abrt(pm_issue(D, disk_cmds[i], 0)));
	CHECK(pm_abrt(pm_issue(CD, ATA_CMD_CHECK_POWER_MODE, 0)));
	CHECK(pm_abrt(pm_issue(CD, ATA_CMD_STANDBY_IMMEDIATE, 0)));
	CHECK(pm_abrt(pm_issue(CD, ATA_CMD_SET_FEATURES, 0x00, ATA_FEAT_SET_TRANSFER_MODE)));
	// #2661: packet DEVICE RESET is mandatory (§8.10), not a power command, so
	// =0 still accepts it exactly as the default does: no INTRQ, DRDY|DSC,
	// packet signature, and an unacknowledged CD completion is discarded. The
	// 9.2.2 wake path sends it even when SLEEP was refused; refusing it here hung
	// the guest on wake as in #2658.
	wb(ATA_REG_DEVICE, (uint8_t)(ATA_DEV_LBA | CD));
	(void)rb(ATA_REG_STATUS);                  // ack the last abort
	g_irq_edges = 0;
	wb(ATA_REG_COMMAND, ATA_CMD_DEVICE_RESET);
	CHECK(!g_irq_level && g_irq_edges == 0);   // no INTRQ for the reset itself
	CHECK(rb(ATA_REG_ALTSTATUS) == (ATA_SR_DRDY | ATA_SR_DSC) && rb(ATA_REG_ERROR) == 0);
	CHECK(rb(ATA_REG_LBA_MID) == 0x14 && rb(ATA_REG_LBA_HIGH) == 0xeb);
	CHECK(dev.pm_device_resets == 1 && dev.pm_state[1] == ATA_PM_ACTIVE);
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY_PACKET);
	CHECK(g_irq_level);
	wb(ATA_REG_COMMAND, ATA_CMD_DEVICE_RESET);
	CHECK(!g_irq_level && dev.data_len == 0 && dev.pm_device_resets == 2);
	// The disk still aborts it, and the CD's power commands stay refused after it.
	CHECK(pm_abrt(pm_issue(D, ATA_CMD_DEVICE_RESET, 0)));
	CHECK(pm_abrt(pm_issue(CD, ATA_CMD_SLEEP, 0)));
	CHECK(dev.pm_device_resets == 2);
	CHECK(dev.pm_cmds == 0 && dev.pm_state[0] == ATA_PM_ACTIVE && dev.pkt_xfer_mode_ok == 0);
	CHECK(AtaFormatStats(&dev, sbuf, sizeof(sbuf)) < sizeof(sbuf));
	CHECK(strstr(sbuf, " pm=off ") != NULL);
	AtaErrReceiptResetForTest();
}

int main()
{
	// These checks cover the PIO-only device; packet DMA is default on since
	// 2026-10-24, so pin the =0 rollback (DMA: test_dev_atapi_dma).
	setenv(ATA_ENV_ATAPI_DMA, "0", 1);
	char buf[512];
	uint8_t sec[ATA_SECTOR_SIZE];

	// =====================================================================
	// A. Reset signature
	// =====================================================================
	fresh(0);
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC)); // ready/seek-complete, not BSY/DRQ
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_BSY) == 0);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) == 0);
	CHECK(rb(ATA_REG_SECCOUNT) == 1);                  // ATA reset signature
	CHECK(rb(ATA_REG_LBA_LOW) == 1);
	CHECK(rb(ATA_REG_ERROR) == 0);
	CHECK(rtiming() == 0);                                // controller latch reset value
	CHECK(AtaTakePendingWarning(&dev) == NULL);

	// The KeyLargo AIM writes an already byte-swapped controller timing word and
	// later reconstructs it from repeated 32-bit reads. Preserve the architectural
	// value exactly; the MacIO wrapper swaps only the ATA Data FIFO.
	wtiming(0x26050000u);
	CHECK(rtiming() == 0x26050000u);
	CHECK(dev.timing_writes == 1);
	CHECK(dev.timing_reads == 2);
	wtiming(0x267d0f00u);
	CHECK(rtiming() == 0x267d0f00u);

	// =====================================================================
	// B. Presence detect: register readback (the 0x55/0xAA IDE probe)
	// =====================================================================
	fresh(0);
	wb(ATA_REG_SECCOUNT, 0x55);
	wb(ATA_REG_LBA_LOW,  0xAA);
	CHECK(rb(ATA_REG_SECCOUNT) == 0x55);
	CHECK(rb(ATA_REG_LBA_LOW)  == 0xAA);
	wb(ATA_REG_SECCOUNT, 0xAA);
	wb(ATA_REG_LBA_LOW,  0x55);
	CHECK(rb(ATA_REG_SECCOUNT) == 0xAA);
	CHECK(rb(ATA_REG_LBA_LOW)  == 0x55);
	const uint8_t master_seccount = dev.seccount;
	const uint8_t master_lba_low = dev.lba_low;
	const uint8_t master_lba_mid = dev.lba_mid;
	const uint8_t master_lba_high = dev.lba_high;

	// QEMU Core99 differential: the unpopulated slave still accepts taskfile
	// probe-pattern writes, but Status/AltStatus are 0 and commands do not run.
	wb(ATA_REG_DEVICE, ATA_DEV_DRV);
	CHECK(rb(ATA_REG_STATUS) == 0);
	CHECK(rb(ATA_REG_ALTSTATUS) == 0);
	wb(ATA_REG_SECCOUNT, 0x55);
	wb(ATA_REG_LBA_LOW, 0xAA);
	CHECK(rb(ATA_REG_SECCOUNT) == 0x55);
	CHECK(rb(ATA_REG_LBA_LOW) == 0xAA);
	CHECK(rb(ATA_REG_LBA_MID) == 0xFF);
	CHECK(rb(ATA_REG_LBA_HIGH) == 0xFF);
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
	CHECK(dev.identify_cmds == 0);
	CHECK(dev.cur_cmd == 0);
	CHECK(dev.slave_selects == 1);
	CHECK(dev.slave_commands == 1);
	wb(ATA_REG_DEVICE, 0);
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(rb(ATA_REG_SECCOUNT) == master_seccount);
	CHECK(rb(ATA_REG_LBA_LOW) == master_lba_low);
	CHECK(rb(ATA_REG_LBA_MID) == master_lba_mid);
	CHECK(rb(ATA_REG_LBA_HIGH) == master_lba_high);
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
	CHECK(dev.identify_cmds == 1);

	// =====================================================================
	// C. IDENTIFY DEVICE (0xEC): sane 256-word block
	// =====================================================================
	fresh(0);
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) != 0);     // data ready
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_BSY) == 0);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) == 0);
	{
		uint16_t w[256];
		for (int i = 0; i < 256; i++) w[i] = rdata16();
		CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) == 0); // FIFO drained -> DRQ clears
		CHECK(dev.cur_cmd == 0);
		CHECK(w[0] == 0x0040);                          // non-removable ATA
		CHECK((w[49] & 0x0200) != 0);                   // LBA supported bit 9
		uint32_t total = (uint32_t)w[60] | ((uint32_t)w[61] << 16);
		CHECK(total == NSECT);                          // capacity in words 60/61
		// Model string (words 27..46, char[2n] in high byte)
		char model[41];
		for (int i = 0; i < 20; i++) {
			model[i * 2 + 0] = (char)(w[27 + i] >> 8);
			model[i * 2 + 1] = (char)(w[27 + i] & 0xFF);
		}
		model[40] = 0;
		CHECK(strncmp(model, "SHEEPSHAVER NATIVE ATA DISK", 27) == 0);
	}

	// =====================================================================
	// C2. Standard INTRQ: command-ready assert, Status-only acknowledge, nIEN
	// =====================================================================
	fresh(0);
	g_irq_edges = 0; g_irq_level = false;
	AtaBindIRQOutput(&dev, irq_edge, NULL);
	wb(ATA_REG_DEVCTRL, 0x08);                         // AIM's measured value; nIEN clear
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
	CHECK(g_irq_edges == 1 && g_irq_level);
	CHECK(dev.irq_pending == 1 && dev.irq_asserted == 1);
	CHECK((rb(ATA_REG_ALTSTATUS) & ATA_SR_DRQ) != 0);  // alternate status preserves INTRQ
	CHECK(g_irq_edges == 1 && g_irq_level);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) != 0);     // command status acknowledges it
	CHECK(g_irq_edges == 2 && !g_irq_level);
	CHECK(dev.irq_pending == 0 && dev.irq_asserted == 0);

	fresh(0);
	g_irq_edges = 0; g_irq_level = false;
	AtaBindIRQOutput(&dev, irq_edge, NULL);
	wb(ATA_REG_DEVCTRL, ATA_DC_NIEN);
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
	CHECK(dev.irq_pending == 1 && dev.irq_asserted == 0);
	CHECK(g_irq_edges == 0);
	wb(ATA_REG_DEVCTRL, 0);                           // exposing pending INTRQ asserts
	CHECK(g_irq_edges == 1 && g_irq_level);
	(void)rb(ATA_REG_STATUS);
	CHECK(g_irq_edges == 2 && !g_irq_level);

	// =====================================================================
	// C3. INITIALIZE DEVICE PARAMETERS (0x91): latch CHS geometry + IRQ
	// =====================================================================
	fresh(0);
	g_irq_edges = 0; g_irq_level = false;
	AtaBindIRQOutput(&dev, irq_edge, NULL);
	wb(ATA_REG_SECCOUNT, 63);
	wb(ATA_REG_DEVICE, 0x0f);                         // head number 15 => 16 heads
	wb(ATA_REG_COMMAND, ATA_CMD_INIT_PARAMS);
	CHECK(dev.init_params_cmds == 1);
	CHECK(dev.active_heads == 16);
	CHECK(dev.active_sectors_per_track == 63);
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(dev.bad_cmds == 0);
	CHECK(g_irq_edges == 2 && !g_irq_level);           // command assert + Status ack

	// Exact QEMU/Core99 first-read taskfile: 16 heads, 63 sectors/track,
	// then CHS cylinder 0, head 0, sector 1. This must resolve to backend LBA 0.
	fresh(0);
	wb(ATA_REG_SECCOUNT, 63);
	wb(ATA_REG_DEVICE, 0x0f);
	wb(ATA_REG_COMMAND, ATA_CMD_INIT_PARAMS);
	wb(ATA_REG_SECCOUNT, 1);
	wb(ATA_REG_LBA_LOW, 1);
	wb(ATA_REG_LBA_MID, 0);
	wb(ATA_REG_LBA_HIGH, 0);
	wb(ATA_REG_DEVICE, 0);                              // CHS head 0
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) != 0);
	drain_sector(sec);
	{
		uint64_t got = 0;
		for (int i = 0; i < 8; i++) got |= (uint64_t)sec[i] << (8 * i);
		CHECK(got == 0);
	}
	CHECK(dev.sectors_read == 1);
	CHECK(dev.aborts == 0);

	// =====================================================================
	// C4. SET FEATURES (0xEF): same-driver QEMU success/ABRT sequence
	// =====================================================================
	fresh(0);
	wb(ATA_REG_FEATURES, ATA_FEAT_SET_TRANSFER_MODE);
	wb(ATA_REG_SECCOUNT, 0x08);                         // default PIO mode
	wb(ATA_REG_COMMAND, ATA_CMD_SET_FEATURES);
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(dev.transfer_mode == 0x08);
	CHECK(dev.set_features_ok == 1);

	const uint8_t unsupported_features[] = { 0x88, 0x99 };
	for (unsigned i = 0; i < sizeof(unsupported_features); i++) {
		const uint8_t unsupported = unsupported_features[i];
		wb(ATA_REG_FEATURES, unsupported);
		wb(ATA_REG_SECCOUNT, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_SET_FEATURES);
		CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_ERR));
		CHECK(rb(ATA_REG_ERROR) == ATA_ER_ABRT);
	}
	// DSC is not a SET FEATURES error result: preserve a cleared input too,
	// rather than manufacturing the bit solely to satisfy one guest driver.
	dev.status = ATA_SR_DRDY;
	wb(ATA_REG_FEATURES, 0x88);
	wb(ATA_REG_COMMAND, ATA_CMD_SET_FEATURES);
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_ERR));

	wb(ATA_REG_FEATURES, ATA_FEAT_ENABLE_READ_LOOKAHEAD);
	wb(ATA_REG_COMMAND, ATA_CMD_SET_FEATURES);
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(dev.read_lookahead_enabled == 1);
	wb(ATA_REG_FEATURES, ATA_FEAT_ENABLE_WRITE_CACHE);
	wb(ATA_REG_COMMAND, ATA_CMD_SET_FEATURES);
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(dev.write_cache_enabled == 1);
	wb(ATA_REG_FEATURES, ATA_FEAT_SET_TRANSFER_MODE);
	wb(ATA_REG_SECCOUNT, 0x08);
	wb(ATA_REG_COMMAND, ATA_CMD_SET_FEATURES);
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(dev.set_features_cmds == 7);
	CHECK(dev.set_features_ok == 4);
	CHECK(dev.bad_cmds == 3);

	// Nonzero CHS discriminator: C=1/H=2/S=3 at 16/63 maps to LBA 1136.
	fresh(0);
	wb(ATA_REG_SECCOUNT, 63);
	wb(ATA_REG_DEVICE, 0x0f);
	wb(ATA_REG_COMMAND, ATA_CMD_INIT_PARAMS);
	wb(ATA_REG_SECCOUNT, 1);
	wb(ATA_REG_LBA_LOW, 3);
	wb(ATA_REG_LBA_MID, 1);
	wb(ATA_REG_LBA_HIGH, 0);
	wb(ATA_REG_DEVICE, 2);
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	drain_sector(sec);
	{
		uint64_t got = 0;
		for (int i = 0; i < 8; i++) got |= (uint64_t)sec[i] << (8 * i);
		CHECK(got == 1136);
	}

	// A multi-sector CHS transfer advances linearly across a track boundary.
	// C=0/H=0/S=63,count=2 maps to LBAs 62 then 63.
	fresh(0);
	wb(ATA_REG_SECCOUNT, 63);
	wb(ATA_REG_DEVICE, 0x0f);
	wb(ATA_REG_COMMAND, ATA_CMD_INIT_PARAMS);
	wb(ATA_REG_SECCOUNT, 2);
	wb(ATA_REG_LBA_LOW, 63);
	wb(ATA_REG_LBA_MID, 0);
	wb(ATA_REG_LBA_HIGH, 0);
	wb(ATA_REG_DEVICE, 0);
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	for (uint64_t expected = 62; expected <= 63; expected++) {
		drain_sector(sec);
		uint64_t got = 0;
		for (int i = 0; i < 8; i++) got |= (uint64_t)sec[i] << (8 * i);
		CHECK(got == expected);
	}
	CHECK(dev.sectors_read == 2);

	// =====================================================================
	// D. READ SECTORS (0x20): single sector, LBA math + BSY/DRQ/RDY
	// =====================================================================
	fresh(0);
	set_lba(1234, 1);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) == 0);     // not yet
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) != 0);     // synchronous: DRQ up now
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_BSY) == 0);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRDY) != 0);
	drain_sector(sec);
	// First 8 bytes carry the LBA (little-endian) -> proves the LBA landed
	{
		uint64_t got = 0;
		for (int i = 0; i < 8; i++) got |= (uint64_t)sec[i] << (8 * i);
		CHECK(got == 1234);
		CHECK(sec[8]  == (uint8_t)((1234u * 31u + 8u) & 0xFF));
		CHECK(sec[100] == (uint8_t)((1234u * 31u + 100u) & 0xFF));
	}
	CHECK(memcmp(sec, g_img + 1234u * ATA_SECTOR_SIZE, ATA_SECTOR_SIZE) == 0);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) == 0);     // done -> DRQ clears
	CHECK(dev.cur_cmd == 0);
	CHECK(dev.sectors_read == 1);

	// =====================================================================
	// E. READ SECTORS: multi-sector streaming (count=3, consecutive LBAs)
	// =====================================================================
	fresh(0);
	set_lba(2000, 3);
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	for (uint64_t k = 0; k < 3; k++) {
		CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) != 0);
		drain_sector(sec);
		uint64_t got = 0;
		for (int i = 0; i < 8; i++) got |= (uint64_t)sec[i] << (8 * i);
		CHECK(got == 2000 + k);                         // LBA advances per sector
		CHECK(memcmp(sec, g_img + (2000 + k) * ATA_SECTOR_SIZE, ATA_SECTOR_SIZE) == 0);
	}
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) == 0);     // all 3 done
	CHECK(dev.sectors_read == 3);

	// LBA28 high-nibble path: read a sector whose LBA needs device[3:0]
	fresh(0);
	set_lba(0x0100000A, 1);                             // needs bit 24 in device reg
	// 0x0100000A >= NSECT(4096) -> out of range -> abort (exercised in G); use in range:
	set_lba(4095, 1);
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) != 0);
	drain_sector(sec);
	{
		uint64_t got = 0; for (int i = 0; i < 8; i++) got |= (uint64_t)sec[i] << (8*i);
		CHECK(got == 4095);
	}

	// =====================================================================
	// F. WRITE SECTORS (0x30): round-trip through the FIFO to the backend
	// =====================================================================
	fresh(0);
	set_lba(50, 1);
	wb(ATA_REG_COMMAND, ATA_CMD_WRITE_SECTORS);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) != 0);     // FIFO open for data
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) == 0);
	// Push a recognizable pattern (256 words)
	for (int i = 0; i < 256; i++) wdata16((uint16_t)(0xBE00 + i));
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) == 0);     // flushed -> DRQ clears
	CHECK(dev.cur_cmd == 0);
	CHECK(dev.sectors_written == 1);
	// Verify the backend sector now holds the pattern (LE words)
	{
		const uint8_t *w = g_img + 50u * ATA_SECTOR_SIZE;
		for (int i = 0; i < 256; i++) {
			uint16_t got = (uint16_t)(w[i * 2] | (w[i * 2 + 1] << 8));
			CHECK(got == (uint16_t)(0xBE00 + i));
		}
	}
	// Read it back through the device to close the loop
	set_lba(50, 1);
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	drain_sector(sec);
	CHECK((uint16_t)(sec[0] | (sec[1] << 8)) == 0xBE00);

	// CHS WRITE uses the same translation. C=2/H=3/S=4 at 16/63 => LBA 2208.
	fresh(0);
	wb(ATA_REG_SECCOUNT, 63);
	wb(ATA_REG_DEVICE, 0x0f);
	wb(ATA_REG_COMMAND, ATA_CMD_INIT_PARAMS);
	wb(ATA_REG_SECCOUNT, 1);
	wb(ATA_REG_LBA_LOW, 4);
	wb(ATA_REG_LBA_MID, 2);
	wb(ATA_REG_LBA_HIGH, 0);
	wb(ATA_REG_DEVICE, 3);
	wb(ATA_REG_COMMAND, ATA_CMD_WRITE_SECTORS);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) != 0);
	for (int i = 0; i < 256; i++) wdata16((uint16_t)(0xCA00 + i));
	CHECK(dev.sectors_written == 1);
	CHECK((uint16_t)(g_img[2208u * ATA_SECTOR_SIZE] |
	                 (g_img[2208u * ATA_SECTOR_SIZE + 1] << 8)) == 0xCA00);

	// =====================================================================
	// G. Error paths
	// =====================================================================
	// G1. Read past end of medium -> ERR + ABRT
	fresh(0);
	set_lba(NSECT + 5, 1);
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) == 0);
	CHECK((rb(ATA_REG_ERROR) & ATA_ER_ABRT) != 0);
	CHECK(dev.aborts == 1);
	CHECK(AtaTakePendingWarning(&dev) != NULL);

	// G2. CHS without initialized geometry -> ABRT
	fresh(0);
	wb(ATA_REG_SECCOUNT, 1);
	wb(ATA_REG_DEVICE, 0);                              // LBA bit clear
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
	CHECK((rb(ATA_REG_ERROR) & ATA_ER_ABRT) != 0);

	// G2b. Initialized geometry still rejects sector 0 and head >= active heads.
	fresh(0);
	wb(ATA_REG_SECCOUNT, 63);
	wb(ATA_REG_DEVICE, 0x03);                           // four active heads
	wb(ATA_REG_COMMAND, ATA_CMD_INIT_PARAMS);
	wb(ATA_REG_SECCOUNT, 1);
	wb(ATA_REG_LBA_LOW, 0);                             // CHS sectors are one-based
	wb(ATA_REG_DEVICE, 0);
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
	CHECK((rb(ATA_REG_ERROR) & ATA_ER_ABRT) != 0);
	wb(ATA_REG_LBA_LOW, 64);                            // exceeds 63 sectors/track
	wb(ATA_REG_DEVICE, 0);
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
	CHECK((rb(ATA_REG_ERROR) & ATA_ER_ABRT) != 0);
	wb(ATA_REG_LBA_LOW, 1);
	wb(ATA_REG_DEVICE, 4);                              // valid heads are 0..3
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
	CHECK((rb(ATA_REG_ERROR) & ATA_ER_ABRT) != 0);

	// G3. WRITE on a read-only backend -> ABRT, image untouched
	fresh(1);
	{
		uint8_t before[ATA_SECTOR_SIZE];
		memcpy(before, g_img + 50u * ATA_SECTOR_SIZE, ATA_SECTOR_SIZE);
		set_lba(50, 1);
		wb(ATA_REG_COMMAND, ATA_CMD_WRITE_SECTORS);
		CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
		CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) == 0);
		CHECK((rb(ATA_REG_ERROR) & ATA_ER_ABRT) != 0);
		CHECK(memcmp(before, g_img + 50u * ATA_SECTOR_SIZE, ATA_SECTOR_SIZE) == 0);
	}

	// G4. Unsupported command -> ABRT
	fresh(0);
	wb(ATA_REG_COMMAND, 0xB0);                          // SMART: not modeled
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
	CHECK((rb(ATA_REG_ERROR) & ATA_ER_ABRT) != 0);
	CHECK(dev.bad_cmds == 1);

	// =====================================================================
	// H. Software reset via DevControl re-arms the signature
	// =====================================================================
	fresh(0);
	set_lba(10, 1);
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) != 0);     // mid-transfer
	wb(ATA_REG_DEVCTRL, ATA_DC_SRST);
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC)); // aborted, back to idle
	CHECK(rb(ATA_REG_SECCOUNT) == 1);                  // reset signature
	CHECK(rb(ATA_REG_LBA_LOW) == 1);
	CHECK(dev.cur_cmd == 0);

	// =====================================================================
	// I. seccount == 0 means 256 sectors (spec)
	// =====================================================================
	fresh(0);
	set_lba(0, 0);                                      // count 0 -> 256
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	for (int s = 0; s < 256; s++) {
		CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) != 0);
		drain_sector(sec);
	}
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) == 0);
	CHECK(dev.sectors_read == 256);

	// =====================================================================
	// J. Stats formatting
	// =====================================================================
	CHECK(AtaFormatStats(&dev, buf, sizeof(buf)) > 0);
	CHECK(strstr(buf, "sec_rd=256") != NULL);
	CHECK(strstr(buf, "read=1") != NULL);

	// =====================================================================
	// K. Optional slave backend: selection, IDENTIFY capacity, reset rebind
	// =====================================================================
	memset(g_slave_img, 0xA5, sizeof(g_slave_img));
	fresh(0);
	AtaBackend slave = {};
	slave.read_sector = slave_read;
	slave.total_sectors = NSECT;
	slave.read_only = 1;
	AtaBindSlaveBackend(&dev, &slave);
	wb(ATA_REG_DEVICE, ATA_DEV_DRV | ATA_DEV_LBA);
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
	uint8_t identify[ATA_SECTOR_SIZE];
	drain_sector(identify);
	CHECK(dev.present_slave_commands == 1);
	CHECK(dev.present_slave_identify_cmds == 1);
	uint16_t cap_lo = (uint16_t)(identify[120] | (identify[121] << 8));
	CHECK(cap_lo == (uint16_t)NSECT);
	set_lba(3, 1);
	wb(ATA_REG_DEVICE, ATA_DEV_DRV | ATA_DEV_LBA | ((3 >> 24) & 0x0F));
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	CHECK(rdata16() == 0xA5A5);
	for (unsigned i = 1; i < ATA_SECTOR_SIZE / 2; i++) (void)rdata16();
	CHECK(dev.present_slave_commands == 2);
	CHECK(dev.present_slave_read_cmds == 1);
	CHECK(dev.present_slave_sectors_read == 1);
	CHECK(AtaFormatStats(&dev, buf, sizeof(buf)) > 0);
	CHECK(strstr(buf, "absent_slave_cmd=0") != NULL);
	CHECK(strstr(buf, "slave_cmd=2 identify=1 init_params=0 read=1 write=0") != NULL);
	AtaBackend primary = {};
	primary.read_sector = mem_read;
	primary.write_sector = mem_write;
	primary.total_sectors = NSECT;
	AtaReset(&dev, BASE, &primary);
	AtaBindSlaveBackend(&dev, &slave);
	wb(ATA_REG_DEVICE, ATA_DEV_DRV | ATA_DEV_LBA);
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));

	// K2. True-ATA removable device: identity, notification, eject, and reinsert.
	// This is intentionally device 1, matching the product Exchange Disk topology;
	// the fixed slave test above guards installer targets from inheriting it.
	fresh(0);
	AtaConfigureRemovableSlave(&dev, &slave);
	wb(ATA_REG_DEVICE, ATA_DEV_DRV | ATA_DEV_LBA);
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
	uint16_t removable_id[256];
	for (int i = 0; i < 256; i++) removable_id[i] = rdata16();
	CHECK((removable_id[0] & 0x0080) != 0);
	CHECK((removable_id[80] & (1u << 4)) != 0);
	CHECK((removable_id[80] & (1u << 5)) != 0);
	CHECK((removable_id[82] & (1u << 2)) != 0);
	CHECK((removable_id[83] & (1u << 4)) != 0);
	CHECK((removable_id[83] & 0xC000) == 0x4000);
	CHECK((removable_id[85] & (1u << 2)) != 0);
	CHECK((removable_id[86] & (1u << 4)) == 0);
	CHECK((removable_id[87] & 0xC000) == 0x4000);
	CHECK(removable_id[127] == 0x0001);

	// With notification reset-disabled the legacy lock protocol is active, but
	// MEDIA EJECT atomically unlocks and removes the medium.
	wb(ATA_REG_COMMAND, ATA_CMD_MEDIA_LOCK);
	CHECK(dev.slave_media_locked == 1);
	wb(ATA_REG_COMMAND, ATA_CMD_MEDIA_EJECT);
	CHECK(dev.slave_media_present == 0);
	CHECK(dev.slave_media_locked == 0);
	CHECK(dev.removable_eject_ok == 1);
	wb(ATA_REG_COMMAND, ATA_CMD_MEDIA_EJECT);
	CHECK(rb(ATA_REG_ERROR) == ATA_ER_NM);
	CHECK(dev.removable_eject_ok == 1);
	AtaSetRemovableSlaveMedia(&dev, &slave);
	wb(ATA_REG_COMMAND, ATA_CMD_MEDIA_LOCK);
	CHECK(dev.slave_media_locked == 1);

	// Enabling notification clears that legacy lock and reports version 0 plus
	// power-eject/lock capabilities. A repeat reports the prior-enable bit.
	wb(ATA_REG_FEATURES, ATA_FEAT_ENABLE_MEDIA_STATUS);
	wb(ATA_REG_COMMAND, ATA_CMD_SET_FEATURES);
	CHECK(dev.slave_media_status_enabled == 1);
	CHECK(dev.slave_media_locked == 0);
	CHECK(rb(ATA_REG_LBA_MID) == 0x00);
	CHECK(rb(ATA_REG_LBA_HIGH) == 0x06);
	wb(ATA_REG_FEATURES, ATA_FEAT_ENABLE_MEDIA_STATUS);
	wb(ATA_REG_COMMAND, ATA_CMD_SET_FEATURES);
	CHECK(rb(ATA_REG_LBA_HIGH) == 0x07);

	// Under notification, legacy lock/unlock commands succeed but are no-ops.
	wb(ATA_REG_COMMAND, ATA_CMD_MEDIA_LOCK);
	CHECK(dev.slave_media_locked == 0);
	wb(ATA_REG_COMMAND, ATA_CMD_MEDIA_UNLOCK);
	CHECK(dev.slave_media_locked == 0);
	wb(ATA_REG_COMMAND, ATA_CMD_MEDIA_EJECT);
	CHECK(dev.slave_media_present == 0);
	CHECK(dev.removable_eject_ok == 2);
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	wb(ATA_REG_COMMAND, ATA_CMD_GET_MEDIA_STATUS);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
	CHECK((rb(ATA_REG_ERROR) & ATA_ER_NM) != 0);
	wb(ATA_REG_SECCOUNT, 1);
	wb(ATA_REG_LBA_LOW, 1);
	wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
	CHECK(rb(ATA_REG_ERROR) == ATA_ER_NM);

	AtaSetRemovableSlaveMedia(&dev, &slave);
	CHECK(dev.slave_media_present == 1);
	wb(ATA_REG_COMMAND, ATA_CMD_GET_MEDIA_STATUS);
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
	CHECK(rb(ATA_REG_ERROR) == (ATA_ER_MC | ATA_ER_WP));
	wb(ATA_REG_COMMAND, ATA_CMD_GET_MEDIA_STATUS);
	CHECK(rb(ATA_REG_ERROR) == ATA_ER_WP); // MC is one-shot; WP persists.
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
	for (int i = 0; i < 256; i++) removable_id[i] = rdata16();
	CHECK((removable_id[0] & 0x0080) != 0);
	CHECK((removable_id[85] & (1u << 2)) == 0);
	CHECK((removable_id[86] & (1u << 4)) != 0);
	wb(ATA_REG_FEATURES, ATA_FEAT_DISABLE_MEDIA_STATUS);
	wb(ATA_REG_COMMAND, ATA_CMD_SET_FEATURES);
	CHECK(dev.slave_media_status_enabled == 0);
	CHECK(dev.slave_media_locked == 0);
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
	for (int i = 0; i < 256; i++) removable_id[i] = rdata16();
	CHECK((removable_id[85] & (1u << 2)) != 0);
	CHECK((removable_id[86] & (1u << 4)) == 0);
	CHECK(dev.removable_status_cmds == 3);
	CHECK(dev.removable_eject_cmds == 3);
	CHECK(dev.removable_eject_ok == 2);
	CHECK(dev.removable_lock_cmds == 3);
	CHECK(dev.removable_unlock_cmds == 1);

	// L. ATAPI master: measured IDENTIFY PACKET then a 12-byte READ CAPACITY CDB.
	fresh(0);
	memset(g_cd_img, 0, sizeof(g_cd_img));
	AtapiBackend cd = { NULL, cd_read, 2 };
	AtaBindAtapiBackend(&dev, &cd);
	AtaBindSlaveBackend(&dev, &slave);
	wb(ATA_REG_DEVICE, 0);
	wb(ATA_REG_SECCOUNT, 0x55); wb(ATA_REG_LBA_LOW, 0xaa);
	wb(ATA_REG_SECCOUNT, 0xaa); wb(ATA_REG_LBA_LOW, 0x55);
	wb(ATA_REG_SECCOUNT, 0x55); wb(ATA_REG_LBA_LOW, 0xaa);
	CHECK(rb(ATA_REG_STATUS) == 0);
	wb(ATA_REG_DEVICE, 0);
	CHECK(rb(ATA_REG_SECCOUNT) == 1 && rb(ATA_REG_LBA_LOW) == 1);
	CHECK(rb(ATA_REG_LBA_MID) == 0x14 && rb(ATA_REG_LBA_HIGH) == 0xeb);
	wb(ATA_REG_DEVICE, ATA_DEV_DRV);
	CHECK(rb(ATA_REG_SECCOUNT) == 1 && rb(ATA_REG_LBA_LOW) == 1);
	CHECK(rb(ATA_REG_LBA_MID) == 0 && rb(ATA_REG_LBA_HIGH) == 0);
	wb(ATA_REG_DEVICE, 0);
	wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY_PACKET);
	CHECK((rb(ATA_REG_STATUS) & (ATA_SR_DSC | ATA_SR_DRQ)) == (ATA_SR_DSC | ATA_SR_DRQ));
	CHECK(rdata16() == 0x85c0);
	for (unsigned i = 1; i < ATA_SECTOR_SIZE / 2; i++) (void)rdata16();
	CHECK((rb(ATA_REG_STATUS) & ATA_SR_DRQ) == 0);
	wb(ATA_REG_LBA_MID, 0x08); wb(ATA_REG_LBA_HIGH, 0x00);
	wb(ATA_REG_COMMAND, ATA_CMD_PACKET);
	CHECK((rb(ATA_REG_STATUS) & (ATA_SR_DSC | ATA_SR_DRQ)) == (ATA_SR_DSC | ATA_SR_DRQ));
	uint8_t cdb[12] = { ATAPI_SCSI_READ_CAPACITY };
	for (unsigned i = 0; i < sizeof(cdb); i += 2)
		wdata16((uint16_t)cdb[i] | ((uint16_t)cdb[i + 1] << 8));
	CHECK(rb(ATA_REG_LBA_MID) == 8 && rb(ATA_REG_LBA_HIGH) == 0);
	CHECK(rdata16() == 0x0000 && rdata16() == 0x0100);
	CHECK(rdata16() == 0x0000 && rdata16() == 0x0008);
	CHECK(dev.identify_packet_cmds == 1 && dev.packet_cmds == 1);

	// #464: an immediate GOOD completion must publish the ATAPI status-phase
	// interrupt reason through the shared taskfile.  Before this contract was
	// pinned, the stale command-phase value made the guest repeat TUR forever.
	wb(ATA_REG_LBA_MID, 0x08); wb(ATA_REG_LBA_HIGH, 0x00);
	wb(ATA_REG_COMMAND, ATA_CMD_PACKET);
	uint8_t tur[12] = { ATAPI_SCSI_TEST_UNIT_READY };
	for (unsigned i = 0; i < sizeof(tur); i += 2)
		wdata16((uint16_t)tur[i] | ((uint16_t)tur[i + 1] << 8));
	CHECK((rb(ATA_REG_STATUS) & (ATA_SR_ERR | ATA_SR_DRQ)) == 0);
	CHECK(rb(ATA_REG_SECCOUNT) == (ATAPI_IR_IO | ATAPI_IR_CD));
	CHECK(rb(ATA_REG_LBA_MID) == 0x08 && rb(ATA_REG_LBA_HIGH) == 0x00);
	CHECK(dev.atapi.test_unit_ready_cmds == 1);

	// #464: CHECK CONDITION must not leak into the following REQUEST SENSE
	// data phase.  The 9.2.2 CD probes READ DVD STRUCTURE, receives 0x41/0x50,
	// then expects REQUEST SENSE to present clean 0x58 data status.
	wb(ATA_REG_LBA_MID, 0x08); wb(ATA_REG_LBA_HIGH, 0x00);
	wb(ATA_REG_COMMAND, ATA_CMD_PACKET);
	uint8_t unsupported[12] = { 0xad };
	for (unsigned i = 0; i < sizeof(unsupported); i += 2)
		wdata16((uint16_t)unsupported[i] | ((uint16_t)unsupported[i + 1] << 8));
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_ERR));
	CHECK(rb(ATA_REG_ERROR) == (ATAPI_SK_ILLEGAL_REQUEST << 4));

	wb(ATA_REG_LBA_MID, 18); wb(ATA_REG_LBA_HIGH, 0);
	wb(ATA_REG_COMMAND, ATA_CMD_PACKET);
	uint8_t sense[12] = { ATAPI_SCSI_REQUEST_SENSE, 0, 0, 0, 18 };
	for (unsigned i = 0; i < sizeof(sense); i += 2)
		wdata16((uint16_t)sense[i] | ((uint16_t)sense[i + 1] << 8));
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_DRQ));
	CHECK(rb(ATA_REG_ERROR) == 0);
	CHECK(rb(ATA_REG_LBA_MID) == 18 && rb(ATA_REG_LBA_HIGH) == 0);
	CHECK(rdata16() == 0x0070);
	CHECK(rdata16() == ATAPI_SK_ILLEGAL_REQUEST);
	for (unsigned i = 2; i < 9; i++) (void)rdata16();
	CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
	CHECK(dev.atapi.request_sense_cmds == 1);

	// #958: exercise WRITE(10) through the shared ATA adapter, not only the
	// packet core. The production Zip topology is device 1 on this aperture.
	fresh(0);
	memset(g_zip_img, 0, sizeof(g_zip_img));
	AtapiBackend zip = {};
	zip.read_block = zip_read;
	zip.write_block = zip_write;
	zip.total_blocks = 8;
	zip.block_size = ATAPI_ZIP_BLOCK_SIZE;
	zip.writable = 1;
	AtaConfigureAtapi(&dev, &zip, true);
	AtapiConfigureZip(&dev.atapi);
	wb(ATA_REG_DEVICE, ATA_DEV_DRV);
	wb(ATA_REG_LBA_MID, 0x00); wb(ATA_REG_LBA_HIGH, 0x02);
	wb(ATA_REG_COMMAND, ATA_CMD_PACKET);
	uint8_t write10[12] = {ATAPI_SCSI_WRITE_10, 0, 0,0,0,2, 0,0,1};
	for (unsigned i = 0; i < sizeof(write10); i += 2)
		wdata16((uint16_t)write10[i] | ((uint16_t)write10[i + 1] << 8));
	CHECK(dev.atapi.data_out_active == 1);
	CHECK(rb(ATA_REG_SECCOUNT) == 0); // DATA OUT: C/D=0, I/O=0
	for (unsigned i = 0; i < ATAPI_ZIP_BLOCK_SIZE / 2; i++)
		wdata16((uint16_t)(i * 2) | ((uint16_t)(i * 2 + 1) << 8));
	CHECK(dev.cur_cmd == 0 && dev.atapi.data_out_active == 0);
	CHECK(dev.atapi.blocks_written == 1);
	for (unsigned i = 0; i < ATAPI_ZIP_BLOCK_SIZE; i++)
		CHECK(g_zip_img[2 * ATAPI_ZIP_BLOCK_SIZE + i] == (uint8_t)i);

	test_media_irq_topologies(cd, true);
	test_media_irq_topologies(cd, false);
	test_per_device_intrq_2604();

	test_ata_err_receipt_2524();
	test_ata_reset_abort_receipt_2524();
	test_ata_witness_holes_2524();
	test_ata_irq_cleared_before_iack();
	test_ata_nien_lowered_2604(true);
	test_ata_nien_lowered_2604(false);
	test_ata_power_mgmt_2524(true);
	test_ata_power_mgmt_2524(false);

	// #3242: exercise 32-bit and mixed 16/32-bit PIO Data-port fast paths
	// (WRITE SECTORS + READ SECTORS round-trip) and verify deferred ATAPI media
	// IRQ still delivers once the ATA disk sector write completes.
	{
		fresh(0);
		AtaConfigureAtapi(&dev, &cd, true);
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);
		wb(ATA_REG_SECCOUNT, 1);
		wb(ATA_REG_LBA_LOW, 12); wb(ATA_REG_LBA_MID, 0); wb(ATA_REG_LBA_HIGH, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_WRITE_SECTORS);
		CHECK(dev.cur_cmd == ATA_CMD_WRITE_SECTORS && dev.data_len == ATA_SECTOR_SIZE);
		// Queue a deferred ATAPI media IRQ while the disk write is mid-sector.
		dev.atapi_media_irq_deferred = 1;
		// Write first 256 bytes via 32-bit PIO, remaining 256 bytes via 16-bit PIO.
		for (unsigned i = 0; i < 256; i += 4) {
			uint32_t w = (uint32_t)(i) | ((uint32_t)(i + 1) << 8) |
			             ((uint32_t)(i + 2) << 16) | ((uint32_t)(i + 3) << 24);
			AtaWrite(&dev, BASE + ATA_REG_DATA, 4, w);
		}
		// Still mid-sector: deferred ATAPI media IRQ must remain deferred.
		CHECK(dev.data_idx == 256 && dev.atapi_media_irq_deferred == 1);
		for (unsigned i = 256; i < ATA_SECTOR_SIZE; i += 2) {
			uint16_t w = (uint16_t)((i & 0xFF) | (((i + 1) & 0xFF) << 8));
			wdata16(w);
		}
		CHECK(dev.cur_cmd == 0 && dev.sectors_written == 1);
		// Read back via 32-bit PIO and verify every byte matches.
		(void)rb(ATA_REG_STATUS); // ack disk completion IRQ -> delivers deferred media IRQ
		CHECK(dev.atapi_media_irq_deferred == 0);
		(void)rb(ATA_REG_STATUS); // ack media IRQ
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);
		wb(ATA_REG_SECCOUNT, 1);
		wb(ATA_REG_LBA_LOW, 12); wb(ATA_REG_LBA_MID, 0); wb(ATA_REG_LBA_HIGH, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
		for (unsigned i = 0; i < ATA_SECTOR_SIZE; i += 4) {
			uint32_t got = (uint32_t)AtaRead(&dev, BASE + ATA_REG_DATA, 4);
			uint32_t exp = (uint32_t)(i & 0xFF) | ((uint32_t)((i + 1) & 0xFF) << 8) |
			               ((uint32_t)((i + 2) & 0xFF) << 16) | ((uint32_t)((i + 3) & 0xFF) << 24);
			CHECK(got == exp);
		}
		CHECK(dev.cur_cmd == 0 && dev.sectors_read == 1);
	}

	// #3242 Step 4: per-command multi-sector file-backend PIO batching.
	// Verifies: (1) 16-sector and 256-sector (seccount=0) WRITE+READ round-trips
	// land byte-for-byte on the host file; (2) mid-command abandon flushes
	// already-accepted sectors without touching remaining sectors; (3) transfers
	// straddling total_sectors fall back to single-sector exact-LBA abort.
	{
		char img_path[] = "/tmp/test_dev_ata_batch.XXXXXX";
		int fd = mkstemp(img_path);
		assert(fd >= 0);
		const uint32_t total_sec = 270;
		CHECK(ftruncate(fd, (off_t)total_sec * (off_t)ATA_SECTOR_SIZE) == 0);
		AtaBackend fbe;
		CHECK(AtaBackendOpenFile(img_path, &fbe) == 0);
		AtaReset(&dev, BASE, &fbe);

		// 1. 16-sector WRITE SECTORS at LBA 4, then 16-sector READ SECTORS back.
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);
		wb(ATA_REG_SECCOUNT, 16);
		wb(ATA_REG_LBA_LOW, 4); wb(ATA_REG_LBA_MID, 0); wb(ATA_REG_LBA_HIGH, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_WRITE_SECTORS);
		CHECK(dev.batch_is_write == 1 && dev.batch_count == 16);
		for (unsigned s = 0; s < 16; s++) {
			for (unsigned i = 0; i < ATA_SECTOR_SIZE; i += 2) {
				uint8_t b0 = (uint8_t)((s * 17u + i) & 0xFFu);
				uint8_t b1 = (uint8_t)((s * 17u + i + 1u) & 0xFFu);
				wdata16((uint16_t)b0 | ((uint16_t)b1 << 8));
			}
		}
		CHECK(dev.cur_cmd == 0 && dev.batch_count == 0 && dev.sectors_written == 16);
		CHECK(dev.batch_write_syscalls == 1);
		// Verify directly on host fd.
		uint8_t secbuf[ATA_SECTOR_SIZE];
		for (unsigned s = 0; s < 16; s++) {
			CHECK(pread(fd, secbuf, ATA_SECTOR_SIZE, (off_t)(4u + s) * ATA_SECTOR_SIZE) == ATA_SECTOR_SIZE);
			for (unsigned i = 0; i < ATA_SECTOR_SIZE; i++)
				CHECK(secbuf[i] == (uint8_t)((s * 17u + i) & 0xFFu));
		}
		// Read back via batched 16-sector READ SECTORS.
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);
		wb(ATA_REG_SECCOUNT, 16);
		wb(ATA_REG_LBA_LOW, 4); wb(ATA_REG_LBA_MID, 0); wb(ATA_REG_LBA_HIGH, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
		CHECK(dev.batch_is_write == 0 && dev.batch_count == 16 && dev.batch_read_syscalls == 1);
		for (unsigned s = 0; s < 16; s++) {
			drain_sector(secbuf);
			for (unsigned i = 0; i < ATA_SECTOR_SIZE; i++)
				CHECK(secbuf[i] == (uint8_t)((s * 17u + i) & 0xFFu));
		}
		CHECK(dev.cur_cmd == 0 && dev.batch_count == 0 && dev.sectors_read == 16);

		// 2. Maximum LBA28 transfer: seccount=0 => 256 sectors at LBA 10.
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);
		wb(ATA_REG_SECCOUNT, 0);
		wb(ATA_REG_LBA_LOW, 10); wb(ATA_REG_LBA_MID, 0); wb(ATA_REG_LBA_HIGH, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_WRITE_SECTORS);
		CHECK(dev.batch_is_write == 1 && dev.batch_count == 256);
		for (unsigned s = 0; s < 256; s++) {
			uint16_t tag = (uint16_t)(0xA000u | s);
			for (unsigned i = 0; i < ATA_SECTOR_SIZE; i += 2)
				wdata16(tag);
		}
		CHECK(dev.cur_cmd == 0 && dev.batch_count == 0 && dev.sectors_written == 16 + 256);
		CHECK(dev.batch_write_syscalls == 2);
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);
		wb(ATA_REG_SECCOUNT, 0);
		wb(ATA_REG_LBA_LOW, 10); wb(ATA_REG_LBA_MID, 0); wb(ATA_REG_LBA_HIGH, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
		CHECK(dev.batch_is_write == 0 && dev.batch_count == 256 && dev.batch_read_syscalls == 2);
		for (unsigned s = 0; s < 256; s++) {
			drain_sector(secbuf);
			CHECK(secbuf[0] == (uint8_t)(s & 0xFFu) && secbuf[1] == 0xA0u);
			CHECK(secbuf[510] == (uint8_t)(s & 0xFFu) && secbuf[511] == 0xA0u);
		}
		CHECK(dev.cur_cmd == 0 && dev.batch_count == 0 && dev.sectors_read == 16 + 256);

		// 3. Mid-command abandon via SRST: write 3 of 8 sectors at LBA 0, then SRST.
		// Sectors 0..2 must be flushed to disk; sector 3 must remain 0x00.
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);
		wb(ATA_REG_SECCOUNT, 8);
		wb(ATA_REG_LBA_LOW, 0); wb(ATA_REG_LBA_MID, 0); wb(ATA_REG_LBA_HIGH, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_WRITE_SECTORS);
		for (unsigned s = 0; s < 3; s++) {
			uint16_t pat = (uint16_t)(0x5500u | (s + 1u));
			for (unsigned i = 0; i < ATA_SECTOR_SIZE; i += 2)
				wdata16(pat);
		}
		CHECK(dev.batch_is_write == 1 && dev.batch_sector_idx == 3);
		srst_pulse();
		CHECK(dev.batch_count == 0 && dev.batch_is_write == 0 && dev.cur_cmd == 0);
		CHECK(dev.batch_write_syscalls == 3);
		for (unsigned s = 0; s < 3; s++) {
			CHECK(pread(fd, secbuf, ATA_SECTOR_SIZE, (off_t)s * ATA_SECTOR_SIZE) == ATA_SECTOR_SIZE);
			CHECK(secbuf[0] == (uint8_t)(s + 1u) && secbuf[1] == 0x55u);
		}
		CHECK(pread(fd, secbuf, ATA_SECTOR_SIZE, (off_t)3 * ATA_SECTOR_SIZE) == ATA_SECTOR_SIZE);
		CHECK(secbuf[0] == 0 && secbuf[1] == 0);

		// 3b. Mid-command abandon via exec_command overwrite (IDENTIFY): write 2
		// of 4 sectors at LBA 266, then issue IDENTIFY. Sectors 266..267 must flush.
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);
		wb(ATA_REG_SECCOUNT, 4);
		wb(ATA_REG_LBA_LOW, 266 & 0xFF); wb(ATA_REG_LBA_MID, (266 >> 8) & 0xFF); wb(ATA_REG_LBA_HIGH, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_WRITE_SECTORS);
		for (unsigned s = 0; s < 2; s++) {
			uint16_t pat = (uint16_t)(0x6600u | (s + 1u));
			for (unsigned i = 0; i < ATA_SECTOR_SIZE; i += 2)
				wdata16(pat);
		}
		CHECK(dev.batch_is_write == 1 && dev.batch_sector_idx == 2);
		wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
		CHECK(dev.batch_count == 0 && dev.batch_is_write == 0 && dev.batch_write_syscalls == 4);
		drain_sector(secbuf);
		for (unsigned s = 0; s < 2; s++) {
			CHECK(pread(fd, secbuf, ATA_SECTOR_SIZE, (off_t)(266u + s) * ATA_SECTOR_SIZE) == ATA_SECTOR_SIZE);
			CHECK(secbuf[0] == (uint8_t)(s + 1u) && secbuf[1] == 0x66u);
		}

		// 3c. Mid-command flush on ATA_REG_DEVICE drive-select switch: write 1 of
		// 4 sectors at LBA 260, then switch DRV bit. Sector 260 must flush.
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);
		wb(ATA_REG_SECCOUNT, 4);
		wb(ATA_REG_LBA_LOW, 260 & 0xFF); wb(ATA_REG_LBA_MID, (260 >> 8) & 0xFF); wb(ATA_REG_LBA_HIGH, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_WRITE_SECTORS);
		for (unsigned i = 0; i < ATA_SECTOR_SIZE; i += 2)
			wdata16(0x7711u);
		CHECK(dev.batch_is_write == 1 && dev.batch_sector_idx == 1);
		wb(ATA_REG_DEVICE, ATA_DEV_LBA | ATA_DEV_DRV);
		CHECK(dev.batch_count == 0 && dev.batch_is_write == 0 && dev.batch_write_syscalls == 5);
		CHECK(pread(fd, secbuf, ATA_SECTOR_SIZE, (off_t)260 * ATA_SECTOR_SIZE) == ATA_SECTOR_SIZE);
		CHECK(secbuf[0] == 0x11u && secbuf[1] == 0x77u);
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);

		// 3d. Explicit AtaFlushPendingWrites() (used before ResetStorage/StopStorage):
		// write 1 of 4 sectors at LBA 3, flush explicitly, verify on disk.
		wb(ATA_REG_SECCOUNT, 4);
		wb(ATA_REG_LBA_LOW, 3); wb(ATA_REG_LBA_MID, 0); wb(ATA_REG_LBA_HIGH, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_WRITE_SECTORS);
		for (unsigned i = 0; i < ATA_SECTOR_SIZE; i += 2)
			wdata16(0x8822u);
		CHECK(dev.batch_is_write == 1 && dev.batch_sector_idx == 1);
		AtaFlushPendingWrites(&dev);
		CHECK(dev.batch_count == 0 && dev.batch_is_write == 0 && dev.batch_write_syscalls == 6);
		CHECK(pread(fd, secbuf, ATA_SECTOR_SIZE, (off_t)3 * ATA_SECTOR_SIZE) == ATA_SECTOR_SIZE);
		CHECK(secbuf[0] == 0x22u && secbuf[1] == 0x88u);

		// 4. Transfer straddling total_sectors (LBA 269, count 2): must NOT arm
		// batch mode, must deliver LBA 269, and abort on LBA 270.
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);
		wb(ATA_REG_SECCOUNT, 2);
		wb(ATA_REG_LBA_LOW, 269 & 0xFF); wb(ATA_REG_LBA_MID, (269 >> 8) & 0xFF); wb(ATA_REG_LBA_HIGH, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);
		CHECK(dev.batch_count == 0);
		CHECK((rb(ATA_REG_STATUS) & (ATA_SR_DRQ | ATA_SR_ERR)) == ATA_SR_DRQ);
		drain_sector(secbuf);
		CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0 && dev.cur_cmd == 0);

		// 5. When NS_STORAGE_IO_PROFILE=1 is armed, verify AtaBackendCaptureProfile
		// reports exact batched syscall counts and total guest-visible byte counts.
		AtaBackendProfileSnapshot prof;
		if (AtaBackendCaptureProfile(&fbe, &prof)) {
			CHECK(prof.read_calls == 3 && prof.read_bytes == 273u * ATA_SECTOR_SIZE);
			CHECK(prof.write_calls == 6 && prof.write_bytes == 279u * ATA_SECTOR_SIZE);
		}

		AtaBackendCloseFile(&fbe);
		close(fd);
		unlink(img_path);
	}

	// =====================================================================
	// RECALIBRATE (0x10..0x1F): accepted on fixed disk, aborted on ATAPI CD.
	// =====================================================================
	{
		fresh(0);
		AtaSetPowerCmds(&dev, true);
		g_irq_edges = 0; g_irq_level = false;
		AtaBindIRQOutput(&dev, irq_edge, NULL);
		wb(ATA_REG_DEVCTRL, 0);
		int irqs_before = g_irq_edges;
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);
		wb(ATA_REG_COMMAND, ATA_CMD_RECALIBRATE);
		CHECK(g_irq_level && g_irq_edges == irqs_before + 1);
		CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
		CHECK(!g_irq_level && g_irq_edges == irqs_before + 2);
		CHECK(rb(ATA_REG_ERROR) == 0);
		CHECK(dev.cur_cmd == 0);
		CHECK(dev.bad_cmds == 0 && dev.aborts == 0);

		irqs_before = g_irq_edges;
		wb(ATA_REG_COMMAND, (uint8_t)(ATA_CMD_RECALIBRATE | 0x0Fu));
		CHECK(g_irq_level && g_irq_edges == irqs_before + 1);
		CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
		CHECK(!g_irq_level && g_irq_edges == irqs_before + 2);
		CHECK(rb(ATA_REG_ERROR) == 0);
		CHECK(dev.bad_cmds == 0 && dev.aborts == 0);

		// Respect SLEEP state: RECALIBRATE aborts while disk is asleep.
		wb(ATA_REG_COMMAND, ATA_CMD_SLEEP);
		(void)rb(ATA_REG_STATUS);
		wb(ATA_REG_COMMAND, ATA_CMD_RECALIBRATE);
		CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
		CHECK(rb(ATA_REG_ERROR) == ATA_ER_ABRT);
		CHECK(dev.pm_sleep_aborts == 1 && dev.aborts == 1);

		fresh(0);
		memset(g_cd_img, 0, sizeof(g_cd_img));
		AtapiBackend cd = { NULL, cd_read, 2 };
		AtaBindAtapiBackend(&dev, &cd);
		wb(ATA_REG_DEVICE, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_RECALIBRATE);
		CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
		CHECK(rb(ATA_REG_ERROR) == ATA_ER_ABRT);
		CHECK(dev.bad_cmds == 1 && dev.aborts == 1);
	}

	// =====================================================================
	// FLUSH CACHE (0xE7) / FLUSH CACHE EXT (0xEA) + IDENTIFY words 83/86.
	// =====================================================================
	{
		struct FlushHookState { int calls; int rc; } fstate = { 0, 0 };
		auto flush_cb = [](void *opaque) -> int {
			FlushHookState *st = (FlushHookState *)opaque;
			st->calls++;
			return st->rc;
		};

		AtaBackend be = { &fstate, mem_read, mem_write, NSECT, 0, flush_cb };
		memset(g_img, 0, sizeof(g_img));
		AtaReset(&dev, ATA_CORE99_BASE, &be);
		g_irq_edges = 0; g_irq_level = false;
		AtaBindIRQOutput(&dev, irq_edge, NULL);
		wb(ATA_REG_DEVCTRL, 0);

		// Fixed-disk IDENTIFY advertises FLUSH CACHE in words 83 and 86 bit 12.
		wb(ATA_REG_DEVICE, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
		uint16_t id[256];
		for (int i = 0; i < 256; i++) id[i] = rdata16();
		CHECK((id[83] & ((1u << 14) | (1u << 12))) == ((1u << 14) | (1u << 12)));
		CHECK((id[86] & (1u << 12)) != 0);

		// 0xE7 FLUSH CACHE succeeds, clears ERR, sets DRDY|DSC, raises INTRQ, bumps flush_cmds.
		(void)rb(ATA_REG_STATUS);
		int irqs_before = g_irq_edges;
		wb(ATA_REG_COMMAND, ATA_CMD_FLUSH_CACHE);
		CHECK(fstate.calls == 1);
		CHECK(dev.flush_cmds == 1 && dev.aborts == 0 && dev.backend_errors == 0);
		CHECK(g_irq_level && g_irq_edges == irqs_before + 1);
		CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
		CHECK(!g_irq_level);
		CHECK(rb(ATA_REG_ERROR) == 0);
		CHECK(dev.cur_cmd == 0);

		// 0xEA FLUSH CACHE EXT succeeds identically.
		wb(ATA_REG_COMMAND, ATA_CMD_FLUSH_CACHE_EXT);
		CHECK(fstate.calls == 2 && dev.flush_cmds == 2);
		CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
		CHECK(rb(ATA_REG_ERROR) == 0);

		// Flush failure aborts loudly with ATA_SR_ERR | ATA_ER_ABRT (never silent success).
		fstate.rc = -1;
		irqs_before = g_irq_edges;
		wb(ATA_REG_COMMAND, ATA_CMD_FLUSH_CACHE);
		CHECK(fstate.calls == 3);
		CHECK(dev.flush_cmds == 2 && dev.aborts == 1 && dev.backend_errors == 1);
		CHECK(g_irq_level && g_irq_edges == irqs_before + 1);
		CHECK((rb(ATA_REG_STATUS) & (ATA_SR_ERR | ATA_SR_DRDY | ATA_SR_DRQ | ATA_SR_BSY)) ==
		      (ATA_SR_ERR | ATA_SR_DRDY));
		CHECK(rb(ATA_REG_ERROR) == ATA_ER_ABRT);
		CHECK(dev.cur_cmd == 0);

		// Removable slave IDENTIFY preserves bit 4 and advertises bit 12; absent medium aborts 0xE7.
		fstate.rc = 0;
		AtaBackend rbe = { &fstate, mem_read, mem_write, NSECT, 0, flush_cb };
		AtaConfigureRemovableSlave(&dev, &rbe);
		wb(ATA_REG_DEVICE, ATA_DEV_DRV);
		wb(ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
		for (int i = 0; i < 256; i++) id[i] = rdata16();
		CHECK((id[83] & ((1u << 14) | (1u << 12) | (1u << 4))) ==
		      ((1u << 14) | (1u << 12) | (1u << 4)));
		CHECK((id[86] & (1u << 12)) != 0);
		wb(ATA_REG_COMMAND, ATA_CMD_FLUSH_CACHE);
		CHECK(fstate.calls == 4 && dev.flush_cmds == 3);
		CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));

		AtaSetRemovableSlaveMedia(&dev, NULL);
		wb(ATA_REG_DEVICE, ATA_DEV_DRV);
		wb(ATA_REG_COMMAND, ATA_CMD_FLUSH_CACHE);
		CHECK(fstate.calls == 4);
		CHECK((rb(ATA_REG_STATUS) & ATA_SR_ERR) != 0);
		CHECK(rb(ATA_REG_ERROR) == ATA_ER_ABRT);
		CHECK(dev.aborts == 2);

		// Real file backend flush (exercises F_FULLFSYNC / fsync path end-to-end).
		char fpath[] = "/tmp/test_ata_flush_XXXXXX";
		int tfd = mkstemp(fpath);
		CHECK(tfd >= 0);
		CHECK(ftruncate(tfd, 8 * ATA_SECTOR_SIZE) == 0);
		close(tfd);
		AtaBackend fbe = {};
		CHECK(AtaBackendOpenFile(fpath, &fbe) == 0);
		AtaReset(&dev, ATA_CORE99_BASE, &fbe);
		wb(ATA_REG_DEVICE, ATA_DEV_LBA);
		wb(ATA_REG_SECCOUNT, 1);
		wb(ATA_REG_LBA_LOW, 0); wb(ATA_REG_LBA_MID, 0); wb(ATA_REG_LBA_HIGH, 0);
		wb(ATA_REG_COMMAND, ATA_CMD_WRITE_SECTORS);
		for (unsigned i = 0; i < ATA_SECTOR_SIZE; i += 2) wdata16(0xBEEFu);
		wb(ATA_REG_COMMAND, ATA_CMD_FLUSH_CACHE);
		CHECK(dev.flush_cmds == 1 && dev.aborts == 0);
		CHECK(rb(ATA_REG_STATUS) == (ATA_SR_DRDY | ATA_SR_DSC));
		CHECK(AtaBackendFlushFile(&fbe));
		AtaBackendCloseFile(&fbe);
		unlink(fpath);
	}

	// =====================================================================
	// 18. Snapshot SaveState/LoadState DMA hardening
	// =====================================================================
	{
		AtaBackend be = { NULL, mem_read, mem_write, NSECT, 0, NULL };
		AtaReset(&dev, ATA_CORE99_BASE, &be);
		dev.dma_dev = 1;
		dev.dma_start_lba = 0x1122334455667788ULL;

		// SaveState must reject any non-zero in-flight fixed-disk DMA fields.
		{
			AtaDevice bad = dev;
			bad.dma_active = 1;
			DeviceStateWriter w;
			CHECK(!bad.SaveState(w));
		}
		{
			AtaDevice bad = dev;
			bad.dma_total_bytes = 512;
			DeviceStateWriter w;
			CHECK(!bad.SaveState(w));
		}
		{
			AtaDevice bad = dev;
			bad.dma_offset = 512;
			DeviceStateWriter w;
			CHECK(!bad.SaveState(w));
		}

		// Idle post-DMA state saves and restores cleanly, preserving dma_dev and
		// dma_start_lba while clearing any stale target dma_stage_buf to NULL.
		DeviceStateWriter w_ok;
		CHECK(dev.SaveState(w_ok) && w_ok.Finalized());
		uint8_t dummy_stage[16] = {};
		AtaDevice dst = {};
		AtaReset(&dst, ATA_CORE99_BASE, &be);
		dst.dma_stage_buf = dummy_stage;
		DeviceStateReader r_ok(w_ok.Data());
		CHECK(dst.LoadState(r_ok) && r_ok.ExpectEOF());
		CHECK(dst.dma_active == 0 && dst.dma_total_bytes == 0 && dst.dma_offset == 0);
		CHECK(dst.dma_dev == 1 && dst.dma_start_lba == 0x1122334455667788ULL);
		CHECK(dst.dma_stage_buf == NULL);

		// Locate the unique dma_start_lba sentinel in the serialized stream so we
		// can craft in-flight DMA payloads directly for LoadState negative tests.
		const std::vector<uint8_t> good = w_ok.Data();
		const uint8_t needle[8] = { 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11 };
		size_t lba_pos = 0;
		int matches = 0;
		for (size_t i = 2; i + 16 <= good.size(); ++i) {
			if (memcmp(&good[i], needle, 8) == 0) {
				lba_pos = i;
				matches++;
			}
		}
		CHECK(matches == 1);
		CHECK(good[lba_pos - 2] == 0 && good[lba_pos - 1] == 1);

		auto expect_load_fail = [&](const std::vector<uint8_t> &buf) {
			AtaDevice target = {};
			AtaReset(&target, ATA_CORE99_BASE, &be);
			target.dma_stage_buf = dummy_stage;
			target.dma_start_lba = 999;
			DeviceStateReader r(buf);
			CHECK(!target.LoadState(r));
			CHECK(target.dma_start_lba == 999 && target.dma_stage_buf == dummy_stage);
		};

		// dma_active == 1 / 2 rejected.
		for (uint8_t act : { uint8_t(1), uint8_t(2) }) {
			std::vector<uint8_t> bad = good;
			bad[lba_pos - 2] = act;
			expect_load_fail(bad);
		}
		// dma_dev > 1 rejected.
		{
			std::vector<uint8_t> bad = good;
			bad[lba_pos - 1] = 2;
			expect_load_fail(bad);
		}
		// dma_total_bytes != 0 rejected even with dma_active == 0.
		{
			std::vector<uint8_t> bad = good;
			bad[lba_pos + 8] = 0x00;
			bad[lba_pos + 9] = 0x02; // 512
			expect_load_fail(bad);
		}
		// dma_offset != 0 rejected.
		{
			std::vector<uint8_t> bad = good;
			bad[lba_pos + 12] = 0x00;
			bad[lba_pos + 13] = 0x02; // 512
			expect_load_fail(bad);
		}
	}

	printf("test_dev_ata: RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
