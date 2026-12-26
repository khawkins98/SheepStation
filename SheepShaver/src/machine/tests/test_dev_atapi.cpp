/*
 *  test_dev_atapi.cpp - Unit tests for the native PIO ATAPI transport (#367).
 *
 *  Register-level, no emulator / no boot: an in-memory backend stands in for the
 *  CD image (the file backend is proven separately by inspection — it is not on any
 *  tested path). Mirrors test_dev_ata.cpp's style and conventions.
 */
#include "dev_atapi.h"
#include "device_state_codec.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>   // #2524 test: calloc/mkstemp
#include <unistd.h>   // #2524 test: dup/dup2/ftruncate

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

#define BASE 0xF3021000u

// --- In-memory backend: N 2048-byte blocks, each stamped with its own LBA ---
#define NBLOCKS 64u
static uint8_t g_img[NBLOCKS * ATAPI_BLOCK_SIZE];
static uint64_t g_backend_read_calls;
static uint8_t g_zip[NBLOCKS * ATAPI_ZIP_BLOCK_SIZE];
static uint64_t g_backend_write_calls;

static void stamp_block(uint64_t lba)
{
	uint8_t *s = g_img + lba * ATAPI_BLOCK_SIZE;
	for (int i = 0; i < 8; i++) s[i] = (uint8_t)((lba >> (8 * i)) & 0xFF);
	for (unsigned i = 8; i < ATAPI_BLOCK_SIZE; i++)
		s[i] = (uint8_t)((lba * 31u + i) & 0xFF);
}

static int mem_read(void *opaque, uint64_t lba, uint8_t *buf)
{
	(void)opaque;
	g_backend_read_calls++;
	if (lba >= NBLOCKS) return -1;
	memcpy(buf, g_img + lba * ATAPI_BLOCK_SIZE, ATAPI_BLOCK_SIZE);
	return 0;
}

static int zip_read(void *, uint64_t lba, uint8_t *buf)
{
	if (lba >= NBLOCKS) return -1;
	memcpy(buf, g_zip + lba * ATAPI_ZIP_BLOCK_SIZE, ATAPI_ZIP_BLOCK_SIZE);
	return 0;
}

static int zip_write(void *, uint64_t lba, const uint8_t *buf)
{
	if (lba >= NBLOCKS) return -1;
	memcpy(g_zip + lba * ATAPI_ZIP_BLOCK_SIZE, buf, ATAPI_ZIP_BLOCK_SIZE);
	g_backend_write_calls++;
	return 0;
}

static AtapiDevice dev;
static int g_irq_edges;
static bool g_irq_level;

static void irq_edge(void *, bool asserted)
{
	g_irq_edges++;
	g_irq_level = asserted;
}

static void fresh(bool present)
{
	for (uint64_t s = 0; s < NBLOCKS; s++) stamp_block(s);
	AtapiBackend be;
	memset(&be, 0, sizeof(be));
	be.opaque = NULL;
	be.read_block = mem_read;
	be.total_blocks = NBLOCKS;
	AtapiReset(&dev, BASE, &be);
	// Keep the counting backend installed even in the no-medium state. This makes
	// a stray backend read observable instead of letting a NULL callback hide it.
	dev.present = present;
	g_backend_read_calls = 0;
	g_irq_edges = 0; g_irq_level = false;
	AtapiBindIRQOutput(&dev, irq_edge, NULL);
}

static void fresh_zip(bool writable)
{
	memset(g_zip, 0x5a, sizeof(g_zip));
	AtapiBackend be = {};
	be.read_block = zip_read;
	be.write_block = writable ? zip_write : NULL;
	be.total_blocks = NBLOCKS;
	be.block_size = ATAPI_ZIP_BLOCK_SIZE;
	be.writable = writable ? 1 : 0;
	AtapiReset(&dev, BASE, &be);
	AtapiConfigureZip(&dev);
	g_backend_write_calls = 0;
	AtapiBindIRQOutput(&dev, irq_edge, NULL);
}

static uint8_t  rb(uint32_t off)              { return (uint8_t)AtapiRead(&dev, BASE + off, 1); }
static void     wb(uint32_t off, uint8_t v)   { AtapiWrite(&dev, BASE + off, 1, v); }
static uint16_t rdata16(void)                 { return (uint16_t)AtapiRead(&dev, BASE + ATAPI_REG_DATA, 2); }
static void     wdata16(uint16_t v)           { AtapiWrite(&dev, BASE + ATAPI_REG_DATA, 2, v); }

static void set_byte_count(uint16_t n)
{
	wb(ATAPI_REG_BYTECNT_LOW, (uint8_t)(n & 0xFF));
	wb(ATAPI_REG_BYTECNT_HIGH, (uint8_t)((n >> 8) & 0xFF));
}

// Issue a 12-byte CDB via the PACKET protocol: write Command=0xA0, then 6 words of CDB.
static void issue_cdb(const uint8_t cdb[12])
{
	wb(ATAPI_REG_COMMAND, ATAPI_CMD_PACKET);
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_DRQ) != 0);
	CHECK((rb(ATAPI_REG_INTRREASON) & ATAPI_IR_CD) != 0);   // command phase
	for (int i = 0; i < 6; i++) {
		// Data port is a little-endian byte FIFO (like dev_ata): low byte of the
		// word written lands at cdb[2i], high byte at cdb[2i+1].
		uint16_t w = (uint16_t)(cdb[i * 2] | (cdb[i * 2 + 1] << 8));
		wdata16(w);
	}
}

// Drain `n` bytes from the Data port into `out` (byte-for-byte, handling the
// 16-bit-word FIFO transparently).
static void drain_bytes(uint8_t *out, uint32_t n)
{
	uint32_t i = 0;
	while (i < n) {
		uint16_t w = rdata16();
		out[i++] = (uint8_t)(w & 0xFF);
		if (i < n) out[i++] = (uint8_t)(w >> 8);
	}
}

static void push_bytes(const uint8_t *in, uint32_t n)
{
	for (uint32_t i = 0; i < n; i += 2) {
		uint16_t w = in[i];
		if (i + 1 < n) w |= (uint16_t)in[i + 1] << 8;
		wdata16(w);
	}
}

// ---------------------------------------------------------------------------
// #2524 live error receipt. The receipt writes to fd 2 directly, so capture it
// by redirecting fd 2 to a temp file (stdio buffering is not involved).

static int g_cap_saved = -1, g_cap_fd = -1;
static char g_cap_path[64];

static void capture_begin(void)
{
	fflush(stderr);
	strcpy(g_cap_path, "/tmp/test_dev_atapi_cap.XXXXXX");
	g_cap_fd = mkstemp(g_cap_path);
	assert(g_cap_fd >= 0);
	g_cap_saved = dup(2);
	dup2(g_cap_fd, 2);
}

// Returns the captured bytes (NUL-terminated, truncated to cap-1).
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

static int fail_read_at5(void *, uint64_t lba, uint8_t *buf)
{
	if (lba == 5) return -1;
	memset(buf, 0, ATAPI_BLOCK_SIZE);
	return 0;
}

static void read_one(uint32_t lba)
{
	uint8_t cdb[12] = {ATAPI_SCSI_READ_10, 0, (uint8_t)(lba >> 24), (uint8_t)(lba >> 16),
	                   (uint8_t)(lba >> 8), (uint8_t)lba, 0, 0, 1};
	set_byte_count(ATAPI_BLOCK_SIZE);
	issue_cdb(cdb);
}

// #2524 witness hole: the UNIT ATTENTION / NOT READY allow-list used to match
// any opcode, so a READ refused mid-copy printed nothing. Data commands now
// print, except NOT READY on a drive that has never moved a block.
static void test_data_check_receipt_2524(void)
{
	static char out[8192];
	uint8_t blk[ATAPI_BLOCK_SIZE];
	AtapiErrReceiptCounters c;

	AtapiErrReceiptResetForTest();
	fresh(false);
	capture_begin();
	read_one(0);                               // empty since power-on: quiet
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) != 0);
	CHECK(dev.sense_key == ATAPI_SK_NOT_READY && dev.sense_asc == 0x3A);
	capture_end(out, sizeof(out));
	CHECK(out[0] == 0);

	dev.present = 1;
	capture_begin();
	read_one(2);
	drain_bytes(blk, sizeof(blk));
	{
		AtapiBackend be = {};
		be.read_block = mem_read;
		be.total_blocks = NBLOCKS;
		AtapiSetMedia(&dev, &be);              // host-side swap mid-copy
	}
	read_one(3);                               // refused: UNIT ATTENTION
	CHECK(dev.sense_key == ATAPI_SK_UNIT_ATTENTION);
	read_one(NBLOCKS);                         // refused: out of range
	dev.present = 0;
	read_one(4);                               // refused: no medium after data moved
	uint8_t tur[12] = {ATAPI_SCSI_TEST_UNIT_READY};
	issue_cdb(tur);                            // polling an empty drive: still quiet
	capture_end(out, sizeof(out));
	CHECK(count_substr(out, "[ATAPI-ERR] check opcode=0x28 sense=6/28/00 cur_lba=3 "
	                        "blocks_read=1 req_lba=3 req_len=1 (count=1)") == 1);
	char want[128];
	snprintf(want, sizeof(want), "[ATAPI-ERR] check opcode=0x28 sense=5/21/00 cur_lba=3 "
	         "blocks_read=1 req_lba=%u req_len=1 (count=2)", (unsigned)NBLOCKS);
	CHECK(count_substr(out, want) == 1);
	CHECK(count_substr(out, "[ATAPI-ERR] check opcode=0x28 sense=2/3a/00 ") == 1);
	CHECK(count_substr(out, "opcode=0x00") == 0);
	CHECK(count_substr(out, "[ATAPI-ERR]") == 3);
	AtapiErrReceiptSnapshot(&c);
	CHECK(c.checks == 3 && dev.nonbenign_checks == 3);
}

static void test_err_receipt_2524(void)
{
	static char out[8192];
	uint8_t blk[ATAPI_BLOCK_SIZE];
	AtapiErrReceiptCounters c;

	// 1. Success path prints nothing and counts nothing.
	AtapiErrReceiptResetForTest();
	fresh(true);
	capture_begin();
	read_one(3);
	drain_bytes(blk, sizeof(blk));
	capture_end(out, sizeof(out));
	CHECK(out[0] == 0);
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) == 0);
	AtapiErrReceiptSnapshot(&c);
	CHECK(c.read_errors == 0 && c.checks == 0 && c.short_reads == 0 && c.suppressed == 0);

	// 2. Benign senses are silent: GET CONFIGURATION (0x46) -> 5/20/00 every
	//    passing boot; UNIT ATTENTION after a media insert; NOT READY when empty.
	fresh(true);
	capture_begin();
	{
		static const uint8_t probes[] = {0x46, 0xAD, 0xA4, 0xBB};   // measured benign
		for (unsigned i = 0; i < sizeof(probes); i++) {
			uint8_t cdb[12] = {probes[i]};
			issue_cdb(cdb);
			CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) != 0);
			CHECK(dev.sense_key == ATAPI_SK_ILLEGAL_REQUEST && dev.sense_asc == 0x20);
		}
		AtapiBackend be = {};
		be.read_block = mem_read;
		be.total_blocks = NBLOCKS;
		AtapiSetMedia(&dev, &be);
		uint8_t tur[12] = {ATAPI_SCSI_TEST_UNIT_READY};
		issue_cdb(tur);
		CHECK(dev.sense_key == ATAPI_SK_UNIT_ATTENTION);
		dev.present = 0;
		issue_cdb(tur);
		CHECK(dev.sense_key == ATAPI_SK_NOT_READY && dev.sense_asc == 0x3A);
		// #2524: the installed target sends SET CD SPEED to the EMPTY drive
		// once per boot. Unmodelled, so 5/20/00 even with no disc; silent.
		uint8_t speed[12] = {0xBB};
		issue_cdb(speed);
		CHECK(dev.sense_key == ATAPI_SK_ILLEGAL_REQUEST && dev.sense_asc == 0x20 &&
		      dev.sense_ascq == 0x00);
	}
	capture_end(out, sizeof(out));
	CHECK(out[0] == 0);
	CHECK(dev.bad_cdbs == 5 && dev.nonbenign_checks == 0);
	AtapiErrReceiptSnapshot(&c);
	CHECK(c.checks == 0);

	// 3. Any other unsupported opcode is a non-benign CHECK and prints once.
	fresh(true);
	capture_begin();
	{
		uint8_t cdb[12] = {0x51};
		issue_cdb(cdb);
	}
	capture_end(out, sizeof(out));
	CHECK(count_substr(out, "[ATAPI-ERR] check opcode=0x51 sense=5/20/00") == 1);
	CHECK(dev.nonbenign_checks == 1);

	// 4. Backend read failure: one read-error line (not a second check line),
	//    sense 5/21/00 and berr unchanged in meaning.
	AtapiErrReceiptResetForTest();
	{
		AtapiBackend be = {};
		be.read_block = fail_read_at5;
		be.total_blocks = NBLOCKS;
		AtapiReset(&dev, BASE, &be);
	}
	capture_begin();
	read_one(5);
	capture_end(out, sizeof(out));
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) != 0);
	CHECK(dev.sense_key == ATAPI_SK_ILLEGAL_REQUEST && dev.sense_asc == 0x21);
	CHECK(dev.backend_errors == 1);
	CHECK(count_substr(out, "[ATAPI-ERR] read-error opcode=0x28 lba=5 ") == 1);
	CHECK(count_substr(out, "[ATAPI-ERR]") == 1);
	AtapiErrReceiptSnapshot(&c);
	CHECK(c.read_errors == 1 && c.checks == 0);

	// 5. Host short read via the real file backend: the guest still sees GOOD
	//    and a zero-filled tail (unchanged behaviour); the receipt prints the
	//    first ATAPI_ERR_RECEIPT_FIRST_N, then one suppression note, then counts.
	AtapiErrReceiptResetForTest();
	char img_path[] = "/tmp/test_dev_atapi_img.XXXXXX";
	int img = mkstemp(img_path);
	assert(img >= 0);
	{
		uint8_t fill[2 * ATAPI_BLOCK_SIZE];
		memset(fill, 0xA5, sizeof(fill));
		CHECK(write(img, fill, sizeof(fill)) == (ssize_t)sizeof(fill));
	}
	AtapiBackend fbe;
	CHECK(AtapiBackendOpenFile(img_path, &fbe) == 0);
	CHECK(ftruncate(img, ATAPI_BLOCK_SIZE + 100) == 0);   // shrinks under the open backend
	AtapiReset(&dev, BASE, &fbe);
	capture_begin();
	read_one(0);                                           // full block: silent
	drain_bytes(blk, sizeof(blk));
	CHECK(blk[0] == 0xA5 && blk[ATAPI_BLOCK_SIZE - 1] == 0xA5);
	const unsigned reps = ATAPI_ERR_RECEIPT_FIRST_N + 3;
	for (unsigned i = 0; i < reps; i++) {
		read_one(1);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) == 0);
		drain_bytes(blk, sizeof(blk));
		CHECK(blk[99] == 0xA5 && blk[100] == 0 && blk[ATAPI_BLOCK_SIZE - 1] == 0);
	}
	capture_end(out, sizeof(out));
	CHECK(count_substr(out, "[ATAPI-ERR] short-read lba=1 want=2048 got=100 zero_filled=1948 (count=1)") == 1);
	CHECK(count_substr(out, "[ATAPI-ERR] short-read ") == ATAPI_ERR_RECEIPT_FIRST_N);
	CHECK(count_substr(out, "[ATAPI-ERR] further short-read receipts suppressed") == 1);
	CHECK(count_substr(out, "[ATAPI-ERR]") == ATAPI_ERR_RECEIPT_FIRST_N + 1);
	AtapiErrReceiptSnapshot(&c);
	CHECK(c.short_reads == reps && c.short_zero_bytes == (uint64_t)reps * 1948u);
	CHECK(c.suppressed == reps - ATAPI_ERR_RECEIPT_FIRST_N);
	CHECK(dev.backend_errors == 0 && dev.nonbenign_checks == 0);

	// 6. Exit summary carries the counters and fits the 768-byte caller buffer
	//    with every counter at 10 digits (far above any real boot).
	{
		char sbuf[768];
		CHECK(AtapiFormatStats(&dev, sbuf, sizeof(sbuf)) > 0);
		char want[96];
		snprintf(want, sizeof(want), " nonbenign_chk=0 proc_short_rd=%u proc_short_zero_B=%u "
		         "proc_host_rd_fail=0", reps, reps * 1948u);
		CHECK(strstr(sbuf, want) != NULL);
		AtapiDevice *wide = (AtapiDevice *)calloc(1, sizeof(AtapiDevice));
		assert(wide);
		wide->reads = wide->writes = wide->packet_cmds = wide->identify_cmds = UINT64_C(9999999999);
		wide->bad_cdbs = wide->backend_errors = wide->test_unit_ready_cmds = UINT64_C(9999999999);
		wide->inquiry_cmds = wide->request_sense_cmds = wide->read_capacity_cmds = UINT64_C(9999999999);
		wide->read10_cmds = wide->read12_cmds = wide->mode_sense_cmds = UINT64_C(9999999999);
		wide->start_stop_cmds = wide->guest_ejects = wide->prevent_allow_cmds = UINT64_C(9999999999);
		wide->read_toc_cmds = wide->blocks_read = wide->write10_cmds = UINT64_C(9999999999);
		wide->blocks_written = wide->irq_raises = wide->irq_lowers = UINT64_C(9999999999);
		wide->nonbenign_checks = UINT64_C(9999999999);
		CHECK(AtapiFormatStats(wide, sbuf, sizeof(sbuf)) < sizeof(sbuf));
		free(wide);
	}

	AtapiBackendCloseFile(&fbe);
	close(img);
	unlink(img_path);
}

int main()
{
	char buf[512];
	uint8_t sec[ATAPI_BLOCK_SIZE];
	uint8_t resp[64];

	// =====================================================================
	// A. Reset signature — the ATAPI signature every driver probes for
	// =====================================================================
	fresh(true);
	CHECK(rb(ATAPI_REG_INTRREASON) == 0x01);       // "SectorCount" offset
	CHECK(rb(ATAPI_REG_UNUSED_SIG) == 0x01);       // "LBA_LOW" offset
	// #367 Task-0 F1/F4: the other half of the ATA-4/6 ATAPI signature this file's
	// own header documents (LBA_MID=0x14/LBA_HIGH=0xEB) was never asserted here —
	// a real gap (AtapiReset never set it) that let the guest's driver-discovery
	// see an all-zero, non-ATAPI-looking signature and abandon the device.
	CHECK(rb(ATAPI_REG_BYTECNT_LOW) == 0x14);      // "LBA_MID" offset
	CHECK(rb(ATAPI_REG_BYTECNT_HIGH) == 0xEB);     // "LBA_HIGH" offset
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_BSY) == 0);
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_DRDY) != 0);
	CHECK(AtapiTakePendingWarning(&dev) == NULL);

	// =====================================================================
	// B. IDENTIFY PACKET DEVICE (0xA1): ATAPI general-config word
	// =====================================================================
	fresh(true);
	wb(ATAPI_REG_COMMAND, ATAPI_CMD_IDENTIFY_PACKET);
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_DRQ) != 0);
	{
		uint16_t w0 = rdata16();
		CHECK((w0 & 0xC000) == 0x8000);            // bits 15:14 = 10 (ATAPI)
		CHECK(((w0 >> 8) & 0x1F) == 0x05);         // device type = CD-ROM
		for (int i = 1; i < 256; i++) rdata16();   // drain the rest of the block
	}
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_DRQ) == 0);  // fully drained -> DRQ clears
	CHECK(dev.identify_cmds == 1);

	// =====================================================================
	// C. TEST UNIT READY (0x00): present vs not-present medium
	// =====================================================================
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_TEST_UNIT_READY, 0,0,0,0,0,0,0,0,0,0,0};
		issue_cdb(cdb);
		CHECK(g_irq_edges == 1 && g_irq_level);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) == 0);   // GOOD
		CHECK((rb(ATAPI_REG_INTRREASON) & (ATAPI_IR_CD | ATAPI_IR_IO)) ==
		      (ATAPI_IR_CD | ATAPI_IR_IO));                   // status phase
		CHECK(g_irq_edges == 2 && !g_irq_level);              // Status read acked it
	}
	CHECK(dev.test_unit_ready_cmds == 1);

	fresh(false);   // no medium present
	{
		uint8_t cdb[12] = {ATAPI_SCSI_TEST_UNIT_READY, 0,0,0,0,0,0,0,0,0,0,0};
		issue_cdb(cdb);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) != 0);    // CHECK CONDITION
		CHECK((dev.error >> 4) == ATAPI_SK_NOT_READY);
		CHECK(g_backend_read_calls == 0);
		CHECK(dev.blocks_read == 0 && dev.backend_errors == 0);
	}

	// =====================================================================
	// D. REQUEST SENSE (0x03): retrieves the latched sense from the last error
	// =====================================================================
	fresh(false);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_TEST_UNIT_READY, 0,0,0,0,0,0,0,0,0,0,0};
		issue_cdb(cdb);
		(void)rb(ATAPI_REG_STATUS);   // ack the TUR's own CHECK CONDITION status
		CHECK(g_irq_edges == 2 && !g_irq_level);
		CHECK(g_backend_read_calls == 0);
		uint8_t sense_cdb[12] = {ATAPI_SCSI_REQUEST_SENSE, 0,0,0,18,0,0,0,0,0,0,0};
		issue_cdb(sense_cdb);
		CHECK((rb(ATAPI_REG_INTRREASON) & (ATAPI_IR_CD | ATAPI_IR_IO)) == ATAPI_IR_IO); // data-in
		CHECK(g_irq_edges == 3 && g_irq_level); // data phase asserted INTRQ
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) == 0); // REQUEST SENSE data is GOOD
		CHECK(g_irq_edges == 4 && !g_irq_level); // Status read acknowledged data-phase INTRQ
		drain_bytes(resp, 18);
		CHECK((resp[0] & 0x7F) == 0x70);
		CHECK((resp[2] & 0x0F) == ATAPI_SK_NOT_READY);
		CHECK(resp[12] == 0x3A);   // ASC: MEDIUM NOT PRESENT
		CHECK(g_irq_edges == 5 && g_irq_level); // draining data entered final status phase
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) == 0); // final status is GOOD
		CHECK(g_irq_edges == 6 && !g_irq_level); // final Status read acknowledged INTRQ
		CHECK((rb(ATAPI_REG_INTRREASON) & (ATAPI_IR_CD | ATAPI_IR_IO)) ==
		      (ATAPI_IR_CD | ATAPI_IR_IO));
		CHECK(g_backend_read_calls == 0 && dev.blocks_read == 0 && dev.backend_errors == 0);

		/* Independent test vector; DingusPPC 4055dd07 (GPL-3.0) consulted as a
		 * behavioural reference only, no code copied. This vector proves the pending sense survives TUR status
		 * acknowledgement long enough to construct the first REQUEST SENSE reply;
		 * it deliberately makes no claim about sense after retrieval.
		 * https://github.com/dingusdev/dingusppc/commit/4055dd07c4d7f82d6ef3b07f2327da8e0875a4b1 */
	}
	CHECK(dev.request_sense_cmds == 1);

	// =====================================================================
	// E. INQUIRY (0x12): standard inquiry data, CD-ROM peripheral type
	// =====================================================================
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_INQUIRY, 0,0,0,36,0,0,0,0,0,0,0};
		set_byte_count(0xF800);   // host maximum; device must publish actual reply length
		issue_cdb(cdb);
		CHECK(rb(ATAPI_REG_BYTECNT_LOW) == 36);
		CHECK(rb(ATAPI_REG_BYTECNT_HIGH) == 0);
		drain_bytes(resp, 36);
		CHECK((resp[0] & 0x1F) == 0x05);   // CD-ROM device type
		CHECK((resp[1] & 0x80) != 0);       // removable
		CHECK(memcmp(resp + 8, "NewSheep", 8) == 0);
	}
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) == 0);
	CHECK(dev.inquiry_cmds == 1);

	// INQUIRY with a small allocation length: exercise static-payload chaining.
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_INQUIRY, 0,0,0,8,0,0,0,0,0,0,0};
		set_byte_count(4);   // force multiple DRQ blocks even for an 8-byte allocation
		issue_cdb(cdb);
		drain_bytes(resp, 8);
		CHECK((resp[0] & 0x1F) == 0x05);
	}

	// =====================================================================
	// F. READ CAPACITY(10) (0x25): last LBA + block size
	// =====================================================================
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_READ_CAPACITY_10, 0,0,0,0,0,0,0,0,0,0,0};
		issue_cdb(cdb);
		drain_bytes(resp, 8);
		uint32_t last_lba = ((uint32_t)resp[0] << 24) | ((uint32_t)resp[1] << 16) |
		                     ((uint32_t)resp[2] << 8) | resp[3];
		uint32_t block_size = ((uint32_t)resp[4] << 24) | ((uint32_t)resp[5] << 16) |
		                       ((uint32_t)resp[6] << 8) | resp[7];
		CHECK(last_lba == NBLOCKS - 1);
		CHECK(block_size == ATAPI_BLOCK_SIZE);
	}
	CHECK(dev.read_capacity_cmds == 1);

	// =====================================================================
	// G. READ(10) (0x28): single block, LBA math + data content
	// =====================================================================
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_READ_10, 0, 0,0,0,5, 0, 0,1, 0, 0,0};  // LBA=5, count=1
		set_byte_count(ATAPI_BLOCK_SIZE);
		issue_cdb(cdb);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_DRQ) != 0);
		drain_bytes(sec, ATAPI_BLOCK_SIZE);
		uint64_t got = 0;
		for (int i = 0; i < 8; i++) got |= (uint64_t)sec[i] << (8 * i);
		CHECK(got == 5);
		CHECK(memcmp(sec, g_img + 5u * ATAPI_BLOCK_SIZE, ATAPI_BLOCK_SIZE) == 0);
	}
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_DRQ) == 0);   // done -> DRQ clears
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) == 0);
	CHECK(dev.blocks_read == 1);

	// =====================================================================
	// G2. READ(12) (0xA8): same LBA field as READ(10), 32-bit transfer length at
	// bytes 6-9 instead of READ(10)'s 16-bit bytes 7-8. #367: this is the exact
	// command the real installer-CD driver issues instead of READ(10) once the
	// ATAPI signature fix (H2) let it get this far.
	// =====================================================================
	fresh(true);
	{
		// LBA=7, count=1: cdb[2..5]=LBA, cdb[6..9]=count(32-bit), cdb[10]=group, cdb[11]=control
		uint8_t cdb[12] = {ATAPI_SCSI_READ_12, 0, 0,0,0,7, 0,0,0,1, 0,0};
		set_byte_count(ATAPI_BLOCK_SIZE);
		issue_cdb(cdb);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_DRQ) != 0);
		drain_bytes(sec, ATAPI_BLOCK_SIZE);
		uint64_t got = 0;
		for (int i = 0; i < 8; i++) got |= (uint64_t)sec[i] << (8 * i);
		CHECK(got == 7);
		CHECK(memcmp(sec, g_img + 7u * ATAPI_BLOCK_SIZE, ATAPI_BLOCK_SIZE) == 0);
	}
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_DRQ) == 0);
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) == 0);
	CHECK(dev.read12_cmds == 1);
	CHECK(dev.blocks_read == 1);

	// READ(12) past the end of the medium -> CHECK CONDITION, ILLEGAL REQUEST
	// (proves the 32-bit count field is actually read from bytes 6-9, not
	// accidentally aliasing READ(10)'s 16-bit bytes 7-8).
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_READ_12, 0, 0,0,0,(uint8_t)(NBLOCKS - 1), 0,0,0,5, 0,0};
		issue_cdb(cdb);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) != 0);
		CHECK((dev.error >> 4) == ATAPI_SK_ILLEGAL_REQUEST);
	}

	// =====================================================================
	// H. READ(10): multi-block, byte_count_limit smaller than the full transfer
	//    (forces the DRQ-block-chaining path — this is the #446-relevant case:
	//    a driver blob spanning multiple CD blocks, served across several DRQs).
	// =====================================================================
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_READ_10, 0, 0,0,0,10, 0, 0,5, 0, 0,0};  // LBA=10, count=5
		set_byte_count(ATAPI_BLOCK_SIZE * 2);   // 2 blocks per DRQ -> 3 DRQ rounds for 5 blocks
		issue_cdb(cdb);
		CHECK(rb(ATAPI_REG_BYTECNT_LOW) == 0x00);
		CHECK(rb(ATAPI_REG_BYTECNT_HIGH) == 0x10);  // first phase: 4096 bytes
		for (uint64_t k = 0; k < 5; k++) {
			CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_DRQ) != 0);
			drain_bytes(sec, ATAPI_BLOCK_SIZE);
			if (k == 1) {
				CHECK(rb(ATAPI_REG_BYTECNT_LOW) == 0x00);
				CHECK(rb(ATAPI_REG_BYTECNT_HIGH) == 0x10); // second phase: 4096
			} else if (k == 3) {
				CHECK(rb(ATAPI_REG_BYTECNT_LOW) == 0x00);
				CHECK(rb(ATAPI_REG_BYTECNT_HIGH) == 0x08); // final phase: 2048
			}
			uint64_t got = 0;
			for (int i = 0; i < 8; i++) got |= (uint64_t)sec[i] << (8 * i);
			CHECK(got == 10 + k);
			CHECK(memcmp(sec, g_img + (10 + k) * ATAPI_BLOCK_SIZE, ATAPI_BLOCK_SIZE) == 0);
		}
	}
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_DRQ) == 0);
	CHECK(dev.blocks_read == 5);

	// READ(10) past the end of the medium -> CHECK CONDITION, ILLEGAL REQUEST
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_READ_10, 0, 0,0,0,(uint8_t)(NBLOCKS - 1), 0, 0,5, 0, 0,0};
		issue_cdb(cdb);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) != 0);
		CHECK((dev.error >> 4) == ATAPI_SK_ILLEGAL_REQUEST);
	}

	// =====================================================================
	// I. MODE SENSE(10): write-protect bit set (CD-ROM is always read-only)
	// =====================================================================
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_MODE_SENSE_10, 0,0,0,0,0,0,0,8,0,0,0};
		issue_cdb(cdb);
		drain_bytes(resp, 8);
		CHECK((resp[3] & 0x80) != 0);
	}
	CHECK(dev.mode_sense_cmds == 1);

	// Finder relies on MMC page 0x2a's truthful tray/eject capability before it
	// emits START STOP UNIT with LOEJ. Header-only MODE SENSE must not claim success.
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_MODE_SENSE_10, 0, 0x2a, 0,0,0,0,0,28,0,0,0};
		issue_cdb(cdb);
		drain_bytes(resp, 28);
		CHECK(resp[8] == 0x2a && resp[9] == 0x12);
		CHECK(resp[14] == 0x29);
	}

	// =====================================================================
	// J. START STOP UNIT / PREVENT ALLOW MEDIUM REMOVAL
	// =====================================================================
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_START_STOP_UNIT, 0,0,0,1,0,0,0,0,0,0,0};
		issue_cdb(cdb);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) == 0);
	}
	{
		uint8_t cdb[12] = {ATAPI_SCSI_PREVENT_ALLOW, 0,0,0,1,0,0,0,0,0,0,0};
		issue_cdb(cdb);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) == 0);
	}
	{
		uint8_t sense[12] = {ATAPI_SCSI_MODE_SENSE_10, 0, 0x2a, 0,0,0,0,0,28};
		issue_cdb(sense);
		drain_bytes(resp, 28);
		CHECK(resp[14] == 0x2b); // Lock State set; Prevent Jumper remains clear.
		uint8_t allow[12] = {ATAPI_SCSI_PREVENT_ALLOW};
		issue_cdb(allow);
		issue_cdb(sense);
		drain_bytes(resp, 28);
		CHECK(resp[14] == 0x29); // ALLOW clears only the live Lock State bit.
	}
	CHECK(dev.start_stop_cmds == 1);
	CHECK(dev.prevent_allow_cmds == 2);

	// Host insertion preserves the drive, reports one UNIT ATTENTION, then
	// ordinary readiness. Guest eject honors PREVENT/ALLOW and removes media.
	fresh(false);
	g_irq_edges = 0; g_irq_level = false;
	AtapiBindIRQOutput(&dev, irq_edge, NULL);
	AtapiBackend inserted = { NULL, mem_read, NBLOCKS };
	AtapiSetMedia(&dev, &inserted);
	CHECK(dev.present == 1 && dev.media_generation == 1);
	CHECK(g_irq_edges == 1 && g_irq_level);
	CHECK(dev.irq_pending == 1 && dev.irq_asserted == 1);
	(void)rb(ATAPI_REG_STATUS);
	CHECK(g_irq_edges == 2 && !g_irq_level);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_TEST_UNIT_READY};
		issue_cdb(cdb);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) != 0);
		CHECK((dev.error >> 4) == ATAPI_SK_UNIT_ATTENTION);
		uint8_t sense_cdb[12] = {ATAPI_SCSI_REQUEST_SENSE, 0,0,0,18};
		issue_cdb(sense_cdb);
		drain_bytes(resp, 18);
		CHECK((resp[2] & 0x0f) == ATAPI_SK_UNIT_ATTENTION && resp[12] == 0x28);
		issue_cdb(cdb);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) == 0);
	}
	{
		uint8_t prevent[12] = {ATAPI_SCSI_PREVENT_ALLOW, 0,0,0,1};
		issue_cdb(prevent);
		uint8_t eject[12] = {ATAPI_SCSI_START_STOP_UNIT, 0,0,0,2};
		issue_cdb(eject);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) != 0 && dev.present == 1);
		uint8_t allow[12] = {ATAPI_SCSI_PREVENT_ALLOW};
		issue_cdb(allow);
		issue_cdb(eject);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) == 0);
		CHECK(dev.present == 0 && dev.guest_ejects == 1 && dev.media_generation == 2);
		CHECK(dev.last_start_stop_control == 2 && dev.prevent_removal == 0);
	}

	// =====================================================================
	// K. Unsupported SCSI command -> CHECK CONDITION, ILLEGAL REQUEST
	// =====================================================================
	fresh(true);
	{
		uint8_t cdb[12] = {0x4A};
		issue_cdb(cdb);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) != 0);
		CHECK((dev.error >> 4) == ATAPI_SK_ILLEGAL_REQUEST);
	}
	CHECK(dev.bad_cdbs == 1);
	CHECK(AtapiTakePendingWarning(&dev) != NULL);

	// =====================================================================
	// L. Software reset via DevControl re-arms the signature
	// =====================================================================
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_READ_10, 0, 0,0,0,0, 0, 0,1, 0, 0,0};
		issue_cdb(cdb);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_DRQ) != 0);   // mid-transfer
	}
	wb(ATAPI_REG_DEVCTRL, ATAPI_DC_SRST);
	CHECK(rb(ATAPI_REG_INTRREASON) == 0x01);
	CHECK(rb(ATAPI_REG_BYTECNT_LOW) == 0x14);      // #367 Task-0 F2: re-armed on SRST too
	CHECK(rb(ATAPI_REG_BYTECNT_HIGH) == 0xEB);
	CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_DRQ) == 0);

	// =====================================================================
	// N. READ TOC/PMA/ATIP (0x43), format 0: single data track + lead-out
	// =====================================================================
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_READ_TOC, 0, 0,0,0,0,0, 0,20, 0,0,0};   // LBA addressing, alloc=20
		issue_cdb(cdb);
		drain_bytes(resp, 20);
		uint16_t toc_len = ((uint16_t)resp[0] << 8) | resp[1];
		CHECK(toc_len == 18);          // 2 + 8 + 8, excludes these 2 length bytes
		CHECK(resp[2] == 1);           // first track
		CHECK(resp[3] == 1);           // last track
		CHECK(resp[4 + 2] == 1);       // track-1 descriptor: track number
		uint32_t track1_lba = ((uint32_t)resp[4 + 4] << 24) | ((uint32_t)resp[4 + 5] << 16) |
		                       ((uint32_t)resp[4 + 6] << 8) | resp[4 + 7];
		CHECK(track1_lba == 0);
		CHECK(resp[12 + 2] == 0xAA);   // lead-out descriptor: track number 0xAA
		uint32_t leadout_lba = ((uint32_t)resp[12 + 4] << 24) | ((uint32_t)resp[12 + 5] << 16) |
		                        ((uint32_t)resp[12 + 6] << 8) | resp[12 + 7];
		CHECK(leadout_lba == NBLOCKS);
	}
	CHECK(dev.read_toc_cmds == 1);

	// READ TOC, MSF addressing: lead-out address must equal LBA-to-MSF(total_blocks).
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_READ_TOC, 0x02, 0,0,0,0,0, 0,20, 0,0,0};   // MSF bit set
		issue_cdb(cdb);
		drain_bytes(resp, 20);
		CHECK(resp[12 + 4] == 0);      // reserved byte
		uint32_t frame = NBLOCKS + 150;
		CHECK(resp[12 + 5] == (uint8_t)(frame / (75 * 60)));
		CHECK(resp[12 + 6] == (uint8_t)((frame / 75) % 60));
		CHECK(resp[12 + 7] == (uint8_t)(frame % 75));
	}

	// READ TOC, unsupported format (e.g. full TOC=2) -> CHECK CONDITION
	fresh(true);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_READ_TOC, 0, 2, 0,0,0,0, 0,20, 0,0,0};
		issue_cdb(cdb);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) != 0);
		CHECK((dev.error >> 4) == ATAPI_SK_ILLEGAL_REQUEST);
	}

	// =====================================================================
	// M. Stats formatting
	// =====================================================================
	CHECK(AtapiFormatStats(&dev, buf, sizeof(buf)) > 0);
	CHECK(strstr(buf, "packet=") != NULL);

	// =====================================================================
	// O. Direct-access packet identity and writable 512-byte media (#958)
	// =====================================================================
	fresh_zip(true);
	wb(ATAPI_REG_COMMAND, ATAPI_CMD_IDENTIFY_PACKET);
	{
		uint16_t w0 = rdata16();
		CHECK(((w0 >> 8) & 0x1f) == ATAPI_PERIPHERAL_DIRECT_ACCESS);
		CHECK((w0 & 0x80) != 0); // removable-media device bit
		for (int i = 1; i < 256; i++) rdata16();
	}
	{
		uint8_t cdb[12] = {ATAPI_SCSI_INQUIRY, 0,0,0,36};
		issue_cdb(cdb); drain_bytes(resp, 36);
		CHECK((resp[0] & 0x1f) == ATAPI_PERIPHERAL_DIRECT_ACCESS);
		CHECK(memcmp(resp + 16, "Virtual Zip", 11) == 0);
	}
	{
		uint8_t cdb[12] = {ATAPI_SCSI_READ_CAPACITY_10};
		issue_cdb(cdb); drain_bytes(resp, 8);
		uint32_t size = ((uint32_t)resp[4] << 24) | ((uint32_t)resp[5] << 16) |
		                ((uint32_t)resp[6] << 8) | resp[7];
		CHECK(size == ATAPI_ZIP_BLOCK_SIZE);
	}
	{
		uint8_t cdb[12] = {ATAPI_SCSI_MODE_SENSE_10, 0,0,0,0,0,0,0,8};
		issue_cdb(cdb); drain_bytes(resp, 8);
		CHECK((resp[3] & 0x80) == 0);
	}
	{
		uint8_t payload[ATAPI_ZIP_BLOCK_SIZE * 3];
		for (unsigned i = 0; i < sizeof(payload); i++) payload[i] = (uint8_t)(i * 7u);
		uint8_t cdb[12] = {ATAPI_SCSI_WRITE_10, 0, 0,0,0,4, 0,0,3};
		set_byte_count(ATAPI_ZIP_BLOCK_SIZE * 2); // two DATA OUT phases: 1024 + 512
		issue_cdb(cdb);
		CHECK(rb(ATAPI_REG_INTRREASON) == 0 && dev.data_len == 1024);
		push_bytes(payload, 1024);
		CHECK(dev.data_out_active && dev.data_len == 512);
		push_bytes(payload + 1024, 512);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) == 0);
		CHECK(g_backend_write_calls == 3 && dev.blocks_written == 3);
		CHECK(memcmp(g_zip + 4 * ATAPI_ZIP_BLOCK_SIZE, payload, sizeof(payload)) == 0);
		uint8_t read_cdb[12] = {ATAPI_SCSI_READ_10, 0, 0,0,0,4, 0,0,3};
		set_byte_count(ATAPI_ZIP_BLOCK_SIZE * 2);
		issue_cdb(read_cdb);
		uint8_t roundtrip[sizeof(payload)];
		drain_bytes(roundtrip, sizeof(roundtrip));
		CHECK(memcmp(roundtrip, payload, sizeof(payload)) == 0);
	}
	{
		uint8_t cdb[12] = {ATAPI_SCSI_READ_TOC, 0,0,0,0,0,0,0,20};
		issue_cdb(cdb);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) != 0);
		CHECK((dev.error >> 4) == ATAPI_SK_ILLEGAL_REQUEST);
	}
	fresh_zip(false);
	{
		uint8_t cdb[12] = {ATAPI_SCSI_WRITE_10, 0,0,0,0,1,0,0,1};
		issue_cdb(cdb);
		CHECK((rb(ATAPI_REG_STATUS) & ATAPI_SR_CHK) != 0);
		CHECK((dev.error >> 4) == ATAPI_SK_DATA_PROTECT);
		CHECK(g_backend_write_calls == 0);
	}

	test_err_receipt_2524();
	test_data_check_receipt_2524();

	// =====================================================================
	// P. Read-only CD file backend 512-byte tail zero-padding
	// =====================================================================
	{
		char path[] = "/tmp/test_atapi_tail512_XXXXXX";
		int fd = mkstemp(path);
		CHECK(fd >= 0);
		uint8_t img[3072];
		for (size_t i = 0; i < sizeof(img); i++) img[i] = (uint8_t)(0x40u + (i & 0x3fu));
		CHECK(write(fd, img, sizeof(img)) == (ssize_t)sizeof(img));
		close(fd);

		AtapiErrReceiptResetForTest();
		AtapiBackend fb = {};
		CHECK(AtapiBackendOpenFile(path, &fb) == 0);
		CHECK(fb.total_blocks == 2);
		uint8_t sec[ATAPI_BLOCK_SIZE];
		memset(sec, 0xee, sizeof(sec));
		CHECK(fb.read_block(fb.opaque, 0, sec) == 0);
		CHECK(memcmp(sec, img, ATAPI_BLOCK_SIZE) == 0);
		memset(sec, 0xee, sizeof(sec));
		CHECK(fb.read_block(fb.opaque, 1, sec) == 0);
		CHECK(memcmp(sec, img + ATAPI_BLOCK_SIZE, 1024) == 0);
		bool tail_zero = true;
		for (size_t i = 1024; i < ATAPI_BLOCK_SIZE; i++)
			if (sec[i] != 0) tail_zero = false;
		CHECK(tail_zero);
		AtapiErrReceiptCounters c = {};
		AtapiErrReceiptSnapshot(&c);
		CHECK(c.short_reads == 0 && c.short_zero_bytes == 0 && c.host_read_fails == 0);
		AtapiBackendCloseFile(&fb);

		// Non-512-byte-aligned image must still be refused.
		FILE *fp2 = fopen(path, "ab");
		CHECK(fp2 != NULL);
		CHECK(fputc(0x55, fp2) == 0x55);
		fclose(fp2);
		CHECK(AtapiBackendOpenFile(path, &fb) != 0);
		unlink(path);
	}

	// =====================================================================
	// Q. Opt-in NS_ATAPI_PACING virtual-clock gating (default OFF, 0 delay)
	// =====================================================================
	{
		static uint64_t g_vclk_ns = 1000000ull;
		struct VClk {
			static uint64_t now(void *) { return g_vclk_ns; }
		};

		// 1. Default OFF (unset, "0", and invalid value) -> 0 delay.
		unsetenv(ATAPI_ENV_PACING);
		fresh(true);
		AtapiBindPacingClock(&dev, VClk::now, NULL);
		CHECK(dev.pacing_enabled == 0);
		CHECK(dev.pacing_ns_per_block == 0);
		CHECK(dev.pacing_seek_ns == 0);
		CHECK(AtapiDmaTransferReady(&dev));
		CHECK(AtapiPacingDeadlineNs(&dev) == 0);
		char stats_off[1024];
		CHECK(AtapiFormatStats(&dev, stats_off, sizeof(stats_off)) > 0);
		CHECK(strstr(stats_off, "pacing=on") == NULL);

		dev.dma_mode = 1;
		uint8_t cdb_read2[12] = {ATAPI_SCSI_READ_10, 0, 0,0,0,10, 0,0,2};
		CHECK(AtapiExecutePacket(&dev, cdb_read2) == 0);
		CHECK(AtapiDmaTransferReady(&dev));
		CHECK(AtapiPacingDeadlineNs(&dev) == 0);
		uint8_t out_off[4096];
		CHECK(AtapiDmaRead(&dev, out_off, sizeof(out_off)) == sizeof(out_off));
		CHECK(memcmp(out_off, g_img + 10 * ATAPI_BLOCK_SIZE, sizeof(out_off)) == 0);

		setenv(ATAPI_ENV_PACING, "0", 1);
		AtapiReloadPacingFromEnv(&dev);
		CHECK(dev.pacing_enabled == 0);

		setenv(ATAPI_ENV_PACING, "bogus", 1);
		AtapiReloadPacingFromEnv(&dev);
		CHECK(dev.pacing_enabled == 0);

		// 2. Opt-in NS_ATAPI_PACING=1 -> virtual-clock deadline + not-ready -> ready.
		setenv(ATAPI_ENV_PACING, "1", 1);
		fresh(true);
		g_vclk_ns = 1000000ull;
		AtapiBindPacingClock(&dev, VClk::now, NULL);
		CHECK(dev.pacing_enabled == 1);
		CHECK(dev.pacing_ns_per_block == ATAPI_DEFAULT_PACING_NS_PER_BLOCK);
		CHECK(dev.pacing_seek_ns == ATAPI_DEFAULT_PACING_SEEK_NS);

		dev.dma_mode = 1;
		CHECK(AtapiExecutePacket(&dev, cdb_read2) == 0);
		const uint64_t expected_deadline =
			1000000ull + ATAPI_DEFAULT_PACING_SEEK_NS +
			2ull * ATAPI_DEFAULT_PACING_NS_PER_BLOCK;
		CHECK(AtapiPacingDeadlineNs(&dev) == expected_deadline);
		CHECK(!AtapiDmaTransferReady(&dev));
		CHECK(!AtapiServicePacing(&dev));
		uint8_t out_paced[4096];
		memset(out_paced, 0, sizeof(out_paced));
		CHECK(AtapiDmaRead(&dev, out_paced, sizeof(out_paced)) == 0);
		CHECK(dev.pacing_stalls == 1);

		g_vclk_ns = expected_deadline - 1;
		CHECK(!AtapiDmaTransferReady(&dev));
		CHECK(AtapiDmaRead(&dev, out_paced, sizeof(out_paced)) == 0);
		CHECK(dev.pacing_stalls == 2);

		g_vclk_ns = expected_deadline;
		CHECK(AtapiDmaTransferReady(&dev));
		CHECK(AtapiServicePacing(&dev));
		CHECK(!AtapiServicePacing(&dev));   // one-shot per deadline
		CHECK(AtapiDmaRead(&dev, out_paced, sizeof(out_paced)) == sizeof(out_paced));
		CHECK(memcmp(out_paced, g_img + 10 * ATAPI_BLOCK_SIZE, sizeof(out_paced)) == 0);

		// 3. Sequential read at LBA 12 skips seek penalty; non-sequential at LBA 20 adds seek.
		dev.dma_mode = 1;
		uint8_t cdb_seq[12] = {ATAPI_SCSI_READ_10, 0, 0,0,0,12, 0,0,1};
		CHECK(AtapiExecutePacket(&dev, cdb_seq) == 0);
		CHECK(AtapiPacingDeadlineNs(&dev) == expected_deadline + ATAPI_DEFAULT_PACING_NS_PER_BLOCK);
		g_vclk_ns = AtapiPacingDeadlineNs(&dev);
		uint8_t out_one[2048];
		CHECK(AtapiDmaRead(&dev, out_one, sizeof(out_one)) == sizeof(out_one));
		CHECK(memcmp(out_one, g_img + 12 * ATAPI_BLOCK_SIZE, sizeof(out_one)) == 0);

		dev.dma_mode = 1;
		uint8_t cdb_seek[12] = {ATAPI_SCSI_READ_10, 0, 0,0,0,20, 0,0,1};
		CHECK(AtapiExecutePacket(&dev, cdb_seek) == 0);
		CHECK(AtapiPacingDeadlineNs(&dev) ==
		      g_vclk_ns + ATAPI_DEFAULT_PACING_SEEK_NS + ATAPI_DEFAULT_PACING_NS_PER_BLOCK);

		// SRST clears pending pacing deadline and NULL AtapiDmaRead stays safe.
		wb(ATAPI_REG_DEVCTRL, ATAPI_DC_SRST);
		wb(ATAPI_REG_DEVCTRL, 0);
		CHECK(dev.pacing_ready_ns == 0);
		CHECK(AtapiDmaRead(NULL, out_one, sizeof(out_one)) == 0);

		char stats_on[1024];
		CHECK(AtapiFormatStats(&dev, stats_on, sizeof(stats_on)) > 0);
		CHECK(strstr(stats_on, "pacing=on pacing_stalls=2") != NULL);

		unsetenv(ATAPI_ENV_PACING);
	}

	// =====================================================================
	// 12. Snapshot LoadState validation & runtime defense-in-depth hardening
	// =====================================================================
	{
		// 12a: Unconfigured/inert ATAPI round-trips ONLY into an unconfigured target.
		AtapiDevice inert_src = {};
		AtapiDevice inert_dst = {};
		DeviceStateWriter w_inert;
		CHECK(inert_src.SaveState(w_inert) && w_inert.Finalized());
		DeviceStateReader r_inert(w_inert.Data());
		CHECK(inert_dst.LoadState(r_inert) && r_inert.ExpectEOF());

		fresh(true);
		DeviceStateReader r_inert_into_cfg(w_inert.Data());
		CHECK(!dev.LoadState(r_inert_into_cfg));
		CHECK(dev.logical_block_size == ATAPI_BLOCK_SIZE);

		// logical_block_size == 0 with non-inert saved state rejected even on inert target.
		AtapiDevice bad_inert = {};
		bad_inert.status = ATAPI_SR_DRDY;
		DeviceStateWriter w_bad_inert;
		CHECK(bad_inert.SaveState(w_bad_inert) && w_bad_inert.Finalized());
		AtapiDevice inert_dst2 = {};
		DeviceStateReader r_bad_inert(w_bad_inert.Data());
		CHECK(!inert_dst2.LoadState(r_bad_inert));

		// 12b: Valid CD-ROM and writable Zip (including active data-out) round-trip.
		fresh(true);
		dev.mwdma_selected = 3; // max valid MWDMA selector
		DeviceStateWriter w_cd;
		CHECK(dev.SaveState(w_cd) && w_cd.Finalized());
		AtapiDevice cd_dst = {};
		AtapiBackend cd_be = {};
		cd_be.read_block = mem_read;
		cd_be.total_blocks = NBLOCKS;
		cd_be.block_size = ATAPI_BLOCK_SIZE;
		AtapiReset(&cd_dst, BASE, &cd_be);
		DeviceStateReader r_cd(w_cd.Data());
		CHECK(cd_dst.LoadState(r_cd) && r_cd.ExpectEOF());
		CHECK(cd_dst.mwdma_selected == 3);

		fresh_zip(true);
		dev.data_out_active = 1;
		dev.xfer_active = 1;
		dev.data_len = ATAPI_ZIP_BLOCK_SIZE;
		dev.data_idx = 0;
		dev.blocks_left = 2;
		dev.bytes_remaining = 2 * ATAPI_ZIP_BLOCK_SIZE;
		DeviceStateWriter w_zip;
		CHECK(dev.SaveState(w_zip) && w_zip.Finalized());
		AtapiDevice zip_dst = {};
		AtapiBackend zip_be = {};
		zip_be.read_block = zip_read;
		zip_be.write_block = zip_write;
		zip_be.total_blocks = NBLOCKS;
		zip_be.block_size = ATAPI_ZIP_BLOCK_SIZE;
		zip_be.writable = 1;
		AtapiReset(&zip_dst, BASE, &zip_be);
		AtapiConfigureZip(&zip_dst);
		DeviceStateReader r_zip(w_zip.Data());
		CHECK(zip_dst.LoadState(r_zip) && r_zip.ExpectEOF());
		CHECK(zip_dst.data_out_active == 1 && zip_dst.logical_block_size == ATAPI_ZIP_BLOCK_SIZE);

		// Mismatched backend.block_size (Zip state loaded into 2048-byte CD target) rejected.
		DeviceStateReader r_zip_into_cd(w_zip.Data());
		CHECK(!cd_dst.LoadState(r_zip_into_cd));

		// 12c: Corrupt boolean/enum fields rejected.
		auto try_load_corrupt = [&](void (*mutate)(AtapiDevice &)) {
			fresh(true);
			AtapiDevice src = dev;
			mutate(src);
			DeviceStateWriter w;
			CHECK(src.SaveState(w) && w.Finalized());
			AtapiDevice dst = {};
			AtapiReset(&dst, BASE, &cd_be);
			dst.media_generation = 0x1234u;
			DeviceStateReader r(w.Data());
			CHECK(!dst.LoadState(r));
			CHECK(dst.media_generation == 0x1234u); // atomic: target untouched
		};
		try_load_corrupt([](AtapiDevice &s) { s.present = 2; });
		try_load_corrupt([](AtapiDevice &s) { s.awaiting_cdb = 2; });
		try_load_corrupt([](AtapiDevice &s) { s.xfer_active = 2; });
		try_load_corrupt([](AtapiDevice &s) { s.data_out_active = 2; });
		try_load_corrupt([](AtapiDevice &s) { s.mwdma_selected = 4; });
		try_load_corrupt([](AtapiDevice &s) { s.logical_block_size = 1024; });
		try_load_corrupt([](AtapiDevice &s) { s.logical_block_size = 0; });
		// Static continuation (blocks_left == 0 && bytes_remaining != 0) rejected.
		try_load_corrupt([](AtapiDevice &s) {
			s.xfer_active = 1;
			s.blocks_left = 0;
			s.data_len = 4;
			s.bytes_remaining = 0xffffffffu;
		});
		// data_out_active against read-only target rejected.
		try_load_corrupt([](AtapiDevice &s) {
			s.data_out_active = 1;
			s.data_len = ATAPI_BLOCK_SIZE;
			s.blocks_left = 1;
		});

		// data_out_active invariants against writable Zip target.
		auto try_load_corrupt_zip = [&](void (*mutate)(AtapiDevice &)) {
			fresh_zip(true);
			AtapiDevice src = dev;
			src.data_out_active = 1;
			src.data_len = ATAPI_ZIP_BLOCK_SIZE;
			src.blocks_left = 2;
			mutate(src);
			DeviceStateWriter w;
			CHECK(src.SaveState(w) && w.Finalized());
			AtapiDevice dst = {};
			AtapiReset(&dst, BASE, &zip_be);
			AtapiConfigureZip(&dst);
			DeviceStateReader r(w.Data());
			CHECK(!dst.LoadState(r));
		};
		try_load_corrupt_zip([](AtapiDevice &s) { s.data_len = 0; });
		try_load_corrupt_zip([](AtapiDevice &s) { s.data_len = 100; });
		try_load_corrupt_zip([](AtapiDevice &s) { s.blocks_left = 0; });
		try_load_corrupt_zip([](AtapiDevice &s) {
			s.data_len = 3 * ATAPI_ZIP_BLOCK_SIZE;
			s.blocks_left = 2;
		});

		// 12d: Direct runtime defense-in-depth in advance_data_in (no OOB memmove).
		fresh(true);
		dev.xfer_active = 1;
		dev.blocks_left = 0;
		dev.data_idx = 0;
		dev.data_len = 2;
		dev.bytes_remaining = 0xffffffffu;
		(void)AtapiTakePendingWarning(&dev);
		(void)AtapiRead(&dev, BASE + ATAPI_REG_DATA, 2);
		CHECK(AtapiTakePendingWarning(&dev) != NULL);
		CHECK(dev.xfer_active == 0 && dev.bytes_remaining == 0);

		// 12e: Direct runtime defense-in-depth in AtapiWrite (no SIGFPE / NULL write_block).
		fresh(true);
		dev.data_out_active = 1;
		dev.logical_block_size = 0;
		dev.data_len = 4;
		dev.data_idx = 0;
		(void)AtapiTakePendingWarning(&dev);
		AtapiWrite(&dev, BASE + ATAPI_REG_DATA, 2, 0x1234u);
		CHECK(AtapiTakePendingWarning(&dev) != NULL);
		CHECK(dev.data_out_active == 0 && (dev.status & ATAPI_SR_CHK) != 0);

		fresh_zip(true);
		dev.data_out_active = 1;
		dev.data_len = ATAPI_ZIP_BLOCK_SIZE;
		dev.data_idx = ATAPI_ZIP_BLOCK_SIZE - 2;
		dev.blocks_left = 0; // blocks > blocks_left guard
		(void)AtapiTakePendingWarning(&dev);
		const uint64_t writes_before = g_backend_write_calls;
		AtapiWrite(&dev, BASE + ATAPI_REG_DATA, 2, 0x5678u);
		CHECK(AtapiTakePendingWarning(&dev) != NULL);
		CHECK(g_backend_write_calls == writes_before);
		CHECK(dev.data_out_active == 0 && (dev.status & ATAPI_SR_CHK) != 0);
	}

	printf("test_dev_atapi: RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
